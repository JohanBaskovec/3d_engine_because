#include "core/log.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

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
    va_list args;
    va_start(args, fmt);
    __android_log_vprint(android_priority(level), ANDROID_TAG, fmt, args);
    va_end(args);
}

void engine_fatal(const char* file, int line, const char* fmt, ...) {
    char message[1024];
    va_list args;
    va_start(args, fmt);
    vsnprintf(message, sizeof(message), fmt, args);
    va_end(args);
    __android_log_print(ANDROID_LOG_FATAL, ANDROID_TAG, "%s:%d: %s", file, line, message);
    exit(EXIT_FAILURE);
}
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
    va_list args;
    va_start(args, fmt);
    vfprintf(out, fmt, args);
    va_end(args);
    fputc('\n', out);
    fflush(out);
}

void engine_fatal(const char* file, int line, const char* fmt, ...) {
    fprintf(stderr, "[fatal] %s:%d: ", file, line);
    va_list args;
    va_start(args, fmt);
    vfprintf(stderr, fmt, args);
    va_end(args);
    fputc('\n', stderr);
    fflush(stderr);
    exit(EXIT_FAILURE);
}
#endif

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
#undef CASE
        default: return "VK_ERROR_<unknown>";
    }
}
