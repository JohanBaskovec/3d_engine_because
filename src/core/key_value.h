#ifndef ENGINE_KEY_VALUE_H
#define ENGINE_KEY_VALUE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * Reading the engine's small text files (effects, scenes) line by line:
 *
 *   # a comment, to the end of the line
 *   [section]
 *   key = value
 *
 * Blank lines and comments are skipped, and spaces around names and values
 * trimmed. What the keys mean is up to the file's own parser.
 */

typedef enum KeyValueKind {
    KEY_VALUE_END,     /* no more lines */
    KEY_VALUE_SECTION, /* `section` is the name between the brackets */
    KEY_VALUE_PAIR,    /* `key` and `value` */
    KEY_VALUE_ERROR,   /* a line that's neither (or too long): `error` says which */
} KeyValueKind;

typedef struct KeyValueReader {
    const char* next; /* the rest of the text */
    uint32_t line;    /* the line just read, from 1 */
    char buffer[512]; /* that line, cut up: section, key and value point into it */
    const char* section;
    const char* key;
    const char* value;
    const char* error;
} KeyValueReader;

void key_value_begin(KeyValueReader* r, const char* text);
/* The next section or pair. */
KeyValueKind key_value_next(KeyValueReader* r);

/* Reads up to `max` numbers separated by spaces; returns how many, or -1 if
 * something else is there or there are more. */
int key_value_numbers(const char* text, float* out, int max);
/* "true", "false", "1" or "0" into *out; false if it's none of them. */
bool key_value_bool(const char* text, bool* out);

#endif
