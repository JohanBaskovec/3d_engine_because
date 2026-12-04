#include "core/log.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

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
