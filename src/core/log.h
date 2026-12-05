#ifndef ENGINE_LOG_H
#define ENGINE_LOG_H

#include <stddef.h>
#include <vulkan/vulkan.h>

typedef enum LogLevel { LOG_LEVEL_INFO, LOG_LEVEL_WARN, LOG_LEVEL_ERROR } LogLevel;

#if defined(__GNUC__) || defined(__clang__)
#define ENGINE_PRINTF(fmt_idx, arg_idx) __attribute__((format(printf, fmt_idx, arg_idx)))
#define ENGINE_NORETURN __attribute__((noreturn))
#else
#define ENGINE_PRINTF(fmt_idx, arg_idx)
#define ENGINE_NORETURN
#endif

void log_message(LogLevel level, const char* fmt, ...) ENGINE_PRINTF(2, 3);
ENGINE_NORETURN void engine_fatal(const char* file, int line, const char* fmt, ...) ENGINE_PRINTF(3, 4);
const char* vk_result_string(VkResult result);

/*
 * Error reports. The most recent messages are also kept in memory, so that
 * when something goes wrong a platform without a terminal (Android) can show
 * them or save them to a file.
 */
#define LOG_HISTORY_LINES 256
#define LOG_LINE_LENGTH 240
/* Copies the kept messages, oldest first, one per line, into `out` (always
 * NUL-terminated, cut short if it doesn't fit). */
void log_history(char* out, size_t size);
#ifndef _WIN32
/* Writes them to a file descriptor with nothing but write(): safe to call
 * from a signal handler, after a crash, when malloc and stdio may be broken. */
void log_history_write(int fd);
#endif

/* Called by FATAL with the error message, after it is logged and before the
 * program exits. Android uses it to put the error on screen. */
typedef void (*FatalHandler)(const char* message);
void log_set_fatal_handler(FatalHandler handler);

#define LOG_INFO(...) log_message(LOG_LEVEL_INFO, __VA_ARGS__)
#define LOG_WARN(...) log_message(LOG_LEVEL_WARN, __VA_ARGS__)
#define LOG_ERROR(...) log_message(LOG_LEVEL_ERROR, __VA_ARGS__)

/* Unrecoverable error: log and exit. */
#define FATAL(...) engine_fatal(__FILE__, __LINE__, __VA_ARGS__)

/* Any Vulkan call that is not expected to fail goes through VK_CHECK. */
#define VK_CHECK(call)                                                            \
    do {                                                                          \
        VkResult vk_check_result_ = (call);                                       \
        if (vk_check_result_ != VK_SUCCESS) {                                     \
            FATAL("%s failed: %s", #call, vk_result_string(vk_check_result_));    \
        }                                                                         \
    } while (0)

#endif
