#ifndef ENGINE_LOG_H
#define ENGINE_LOG_H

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
