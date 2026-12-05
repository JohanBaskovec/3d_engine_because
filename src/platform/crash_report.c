#define _GNU_SOURCE /* dladdr */
#include "platform/crash_report.h"

#include <dlfcn.h>
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <unwind.h>

#include "core/log.h"

#define PATH_LENGTH 512
#define BACKTRACE_DEPTH 32

static char g_path[PATH_LENGTH];
static char g_fallback_path[PATH_LENGTH];
static char g_device[256];

static const int k_crash_signals[] = {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT};
#define CRASH_SIGNAL_COUNT (int)(sizeof(k_crash_signals) / sizeof(k_crash_signals[0]))
static struct sigaction g_previous[CRASH_SIGNAL_COUNT];

/* ---------------------------------------------------------------------------
 * Writing, with nothing that can allocate or take a lock. In a signal
 * handler only "async-signal-safe" functions may be called: open, write and
 * close are, printf and malloc are not (the crash may have happened inside
 * malloc, holding its lock).
 * ------------------------------------------------------------------------- */

static void put(int fd, const char* text) {
    if (write(fd, text, strlen(text)) < 0) return;
}

static void put_hex(int fd, uintptr_t value) {
    char digits[2 + 2 * sizeof(value) + 1];
    char* p = digits + sizeof(digits) - 1;
    *p = '\0';
    do {
        *--p = "0123456789abcdef"[value & 0xF];
        value >>= 4;
    } while (value);
    *--p = 'x';
    *--p = '0';
    put(fd, p);
}

static int open_file(const char* path, const char* fallback_path, const char** opened) {
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    *opened = path;
    if (fd < 0 && fallback_path && fallback_path[0]) {
        fd = open(fallback_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        *opened = fallback_path;
    }
    return fd;
}

static int open_report(const char** opened) { return open_file(g_path, g_fallback_path, opened); }

static void put_header(int fd, const char* what) {
    put(fd, what);
    put(fd, "\n\nDevice: ");
    put(fd, g_device);
    put(fd, "\n\nLast log lines (I info, W warning, E error, F fatal):\n");
    log_history_write(fd);
}

const char* crash_report_write(const char* reason) {
    if (!g_path[0]) return NULL;
    const char* opened;
    int fd = open_report(&opened);
    if (fd < 0) return NULL;
    put(fd, "The engine stopped because of an error:\n");
    put_header(fd, reason);
    close(fd);
    return opened;
}

const char* crash_report_save_log(const char* path, const char* fallback_path) {
    const char* opened;
    int fd = open_file(path, fallback_path, &opened);
    if (fd < 0) return NULL;
    put_header(fd, "The engine's log so far (no error).");
    close(fd);
    return opened;
}

/* ---------------------------------------------------------------------------
 * Crashes
 * ------------------------------------------------------------------------- */

/* The call stack, from the unwinder the compiler's exception support uses:
 * it walks back through the frames, up through the signal handler into the
 * code that crashed. Each frame is named by the library it is in and, when
 * it is exported, the function. dladdr isn't strictly signal-safe, so this
 * goes last: by then the rest of the report is on disk. */
typedef struct Unwind {
    int fd, depth;
} Unwind;

static _Unwind_Reason_Code put_frame(struct _Unwind_Context* context, void* arg) {
    Unwind* u = arg;
    uintptr_t pc = _Unwind_GetIP(context);
    if (!pc) return _URC_END_OF_STACK;
    put(u->fd, "  ");
    put_hex(u->fd, pc);
    Dl_info info;
    if (dladdr((void*)pc, &info) && info.dli_fname) {
        const char* name = strrchr(info.dli_fname, '/');
        put(u->fd, " ");
        put(u->fd, name ? name + 1 : info.dli_fname);
        put(u->fd, " +");
        put_hex(u->fd, pc - (uintptr_t)info.dli_fbase);
        if (info.dli_sname) {
            put(u->fd, " (");
            put(u->fd, info.dli_sname);
            put(u->fd, ")");
        }
    }
    put(u->fd, "\n");
    return ++u->depth < BACKTRACE_DEPTH ? _URC_NO_REASON : _URC_END_OF_STACK;
}

static const char* signal_name(int sig) {
    switch (sig) {
        case SIGSEGV: return "SIGSEGV (bad memory access)";
        case SIGBUS: return "SIGBUS (bad memory access)";
        case SIGILL: return "SIGILL (illegal instruction)";
        case SIGFPE: return "SIGFPE (arithmetic error)";
        case SIGABRT: return "SIGABRT (aborted)";
        default: return "a signal";
    }
}

static void on_crash(int sig, siginfo_t* info, void* context) {
    (void)context;
    const char* opened;
    int fd = open_report(&opened);
    if (fd >= 0) {
        put(fd, "The engine crashed: ");
        put(fd, signal_name(sig));
        put(fd, ", address ");
        put_hex(fd, (uintptr_t)info->si_addr);
        put_header(fd, "");
        put(fd, "\nBacktrace (newest call first):\n");
        fsync(fd);
        Unwind u = {.fd = fd};
        _Unwind_Backtrace(put_frame, &u);
        close(fd);
    }
    /* Hand the crash on to whoever handled it before us (on Android, the
     * system's crash reporter): put its handler back and return. The faulty
     * instruction runs again and faults again, into that handler. */
    for (int i = 0; i < CRASH_SIGNAL_COUNT; ++i) {
        if (k_crash_signals[i] == sig) sigaction(sig, &g_previous[i], NULL);
    }
}

void crash_report_init(const char* path, const char* fallback_path, const char* device) {
    snprintf(g_path, sizeof(g_path), "%s", path);
    snprintf(g_fallback_path, sizeof(g_fallback_path), "%s", fallback_path ? fallback_path : "");
    snprintf(g_device, sizeof(g_device), "%s", device);

    /* A crash from running out of stack needs a stack of its own to run on. */
    static char alternate_stack[64 * 1024];
    stack_t stack = {.ss_sp = alternate_stack, .ss_size = sizeof(alternate_stack)};
    sigaltstack(&stack, NULL);

    struct sigaction action = {.sa_flags = SA_SIGINFO | SA_ONSTACK};
    action.sa_sigaction = on_crash;
    sigemptyset(&action.sa_mask);
    for (int i = 0; i < CRASH_SIGNAL_COUNT; ++i) sigaction(k_crash_signals[i], &action, &g_previous[i]);
}
