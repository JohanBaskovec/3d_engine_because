#include "core/log.h"

#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifndef _WIN32
#include <unistd.h>
#endif

/* ---------------------------------------------------------------------------
 * History: a ring of the last LOG_HISTORY_LINES messages
 * ------------------------------------------------------------------------- */

static char g_history[LOG_HISTORY_LINES][LOG_LINE_LENGTH];
static unsigned g_history_count; /* messages ever logged; the next one goes to [count % LINES] */
static FatalHandler g_fatal_handler;

static void remember(char level, const char* fmt, va_list args) {
    char* line = g_history[g_history_count % LOG_HISTORY_LINES];
    line[0] = level;
    line[1] = ' ';
    vsnprintf(line + 2, LOG_LINE_LENGTH - 2, fmt, args);
    g_history_count++;
}

static void remember_text(char level, const char* text) {
    char* line = g_history[g_history_count % LOG_HISTORY_LINES];
    size_t length = strlen(text);
    if (length > LOG_LINE_LENGTH - 3) length = LOG_LINE_LENGTH - 3; /* cut long messages short */
    line[0] = level;
    line[1] = ' ';
    memcpy(line + 2, text, length);
    line[2 + length] = '\0';
    g_history_count++;
}

static unsigned history_first(void) {
    return g_history_count > LOG_HISTORY_LINES ? g_history_count - LOG_HISTORY_LINES : 0;
}

void log_history(char* out, size_t size) {
    if (size == 0) return;
    size_t used = 0;
    out[0] = '\0';
    for (unsigned i = history_first(); i < g_history_count && used + 1 < size; ++i) {
        int n = snprintf(out + used, size - used, "%s\n", g_history[i % LOG_HISTORY_LINES]);
        if (n < 0) break;
        used += (size_t)n < size - used ? (size_t)n : size - used - 1;
    }
}

#ifndef _WIN32
void log_history_write(int fd) {
    for (unsigned i = history_first(); i < g_history_count; ++i) {
        const char* line = g_history[i % LOG_HISTORY_LINES];
        if (write(fd, line, strlen(line)) < 0 || write(fd, "\n", 1) < 0) return;
    }
}
#endif

void log_set_fatal_handler(FatalHandler handler) { g_fatal_handler = handler; }

static const char* level_letters = "IWE";

#ifdef __ANDROID__
/* Apps have no terminal on Android: messages go to the system log, read with
 * `adb logcat -s engine`. */
#include <android/log.h>
#define ANDROID_TAG "engine"

static int android_priority(LogLevel level) {
    switch (level) {
        case LOG_LEVEL_INFO: return ANDROID_LOG_INFO;
        case LOG_LEVEL_WARN: return ANDROID_LOG_WARN;
        case LOG_LEVEL_ERROR: return ANDROID_LOG_ERROR;
    }
    return ANDROID_LOG_INFO;
}

void log_message(LogLevel level, const char* fmt, ...) {
    va_list args, copy;
    va_start(args, fmt);
    va_copy(copy, args);
    __android_log_vprint(android_priority(level), ANDROID_TAG, fmt, args);
    remember(level_letters[level], fmt, copy);
    va_end(copy);
    va_end(args);
}

static void print_fatal(const char* message) { __android_log_write(ANDROID_LOG_FATAL, ANDROID_TAG, message); }
#else
static const char* level_prefix(LogLevel level) {
    switch (level) {
        case LOG_LEVEL_INFO: return "[info] ";
        case LOG_LEVEL_WARN: return "[warn] ";
        case LOG_LEVEL_ERROR: return "[error]";
    }
    return "";
}

void log_message(LogLevel level, const char* fmt, ...) {
    FILE* out = level == LOG_LEVEL_INFO ? stdout : stderr;
    fprintf(out, "%s ", level_prefix(level));
    va_list args, copy;
    va_start(args, fmt);
    va_copy(copy, args);
    vfprintf(out, fmt, args);
    remember(level_letters[level], fmt, copy);
    va_end(copy);
    va_end(args);
    fputc('\n', out);
    fflush(out);
}

static void print_fatal(const char* message) {
    fprintf(stderr, "[fatal] %s\n", message);
    fflush(stderr);
}
#endif

void engine_fatal(const char* file, int line, const char* fmt, ...) {
    char text[LOG_LINE_LENGTH * 2];
    int n = snprintf(text, sizeof(text), "%s:%d: ", file, line);
    va_list args;
    va_start(args, fmt);
    vsnprintf(text + n, sizeof(text) - (size_t)n, fmt, args);
    va_end(args);
    print_fatal(text);
    remember_text('F', text);

    /* An error inside the handler must not call it again. */
    static bool in_handler = false;
    if (g_fatal_handler && !in_handler) {
        in_handler = true;
        g_fatal_handler(text);
    }
    exit(EXIT_FAILURE);
}

const char* vk_result_string(VkResult result) {
    switch (result) {
#define CASE(r) case r: return #r
        CASE(VK_SUCCESS);
        CASE(VK_NOT_READY);
        CASE(VK_TIMEOUT);
        CASE(VK_EVENT_SET);
        CASE(VK_EVENT_RESET);
        CASE(VK_INCOMPLETE);
        CASE(VK_ERROR_OUT_OF_HOST_MEMORY);
        CASE(VK_ERROR_OUT_OF_DEVICE_MEMORY);
        CASE(VK_ERROR_INITIALIZATION_FAILED);
        CASE(VK_ERROR_DEVICE_LOST);
        CASE(VK_ERROR_MEMORY_MAP_FAILED);
        CASE(VK_ERROR_LAYER_NOT_PRESENT);
        CASE(VK_ERROR_EXTENSION_NOT_PRESENT);
        CASE(VK_ERROR_FEATURE_NOT_PRESENT);
        CASE(VK_ERROR_INCOMPATIBLE_DRIVER);
        CASE(VK_ERROR_TOO_MANY_OBJECTS);
        CASE(VK_ERROR_FORMAT_NOT_SUPPORTED);
        CASE(VK_ERROR_SURFACE_LOST_KHR);
        CASE(VK_ERROR_NATIVE_WINDOW_IN_USE_KHR);
        CASE(VK_SUBOPTIMAL_KHR);
        CASE(VK_ERROR_OUT_OF_DATE_KHR);
        CASE(VK_ERROR_FRAGMENTED_POOL);
        CASE(VK_ERROR_OUT_OF_POOL_MEMORY); /* Vulkan 1.1 */
        CASE(VK_ERROR_INVALID_EXTERNAL_HANDLE);
        CASE(VK_ERROR_INCOMPATIBLE_DISPLAY_KHR);
        CASE(VK_ERROR_VALIDATION_FAILED_EXT);
        CASE(VK_ERROR_UNKNOWN);
#undef CASE
        default: {
            /* Not one we know: at least give its number, to look up. */
            static char unknown[32];
            snprintf(unknown, sizeof(unknown), "VkResult %d", (int)result);
            return unknown;
        }
    }
}
