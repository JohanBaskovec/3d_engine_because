#include "core/key_value.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

static char* trim(char* s) {
    while (isspace((unsigned char)*s)) ++s;
    char* end = s + strlen(s);
    while (end > s && isspace((unsigned char)end[-1])) --end;
    *end = '\0';
    return s;
}

void key_value_begin(KeyValueReader* r, const char* text) {
    memset(r, 0, sizeof(*r));
    r->next = text;
}

KeyValueKind key_value_next(KeyValueReader* r) {
    while (*r->next) {
        ++r->line;
        const char* end = strchr(r->next, '\n');
        size_t length = end ? (size_t)(end - r->next) : strlen(r->next);
        const char* start = r->next;
        r->next += length + (end ? 1 : 0);
        if (length >= sizeof(r->buffer)) {
            r->error = "too long";
            return KEY_VALUE_ERROR;
        }
        memcpy(r->buffer, start, length);
        r->buffer[length] = '\0';
        char* hash = strchr(r->buffer, '#');
        if (hash) *hash = '\0';
        char* s = trim(r->buffer);
        if (*s == '\0') continue;
        if (*s == '[') {
            size_t n = strlen(s);
            if (s[n - 1] != ']') {
                r->error = "expected [section]";
                return KEY_VALUE_ERROR;
            }
            s[n - 1] = '\0';
            r->section = trim(s + 1);
            return KEY_VALUE_SECTION;
        }
        char* equals = strchr(s, '=');
        if (!equals) {
            r->error = "expected key = value";
            return KEY_VALUE_ERROR;
        }
        *equals = '\0';
        r->key = trim(s);
        r->value = trim(equals + 1);
        return KEY_VALUE_PAIR;
    }
    return KEY_VALUE_END;
}

int key_value_numbers(const char* text, float* out, int max) {
    int n = 0;
    for (;;) {
        while (*text == ' ' || *text == '\t') ++text;
        if (*text == '\0') return n;
        char* end;
        float v = strtof(text, &end);
        if (end == text || n == max) return -1;
        out[n++] = v;
        text = end;
    }
}

bool key_value_bool(const char* text, bool* out) {
    if (strcmp(text, "true") == 0 || strcmp(text, "1") == 0) *out = true;
    else if (strcmp(text, "false") == 0 || strcmp(text, "0") == 0) *out = false;
    else return false;
    return true;
}
