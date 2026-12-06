#include "scene/effect.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/array.h"

/* The keys whose values are numbers: where they go in ParticleEmitter, and
 * how many (life and size are two floats side by side, as are a Vec3's). */
typedef struct NumberKey {
    const char* name;
    size_t offset;
    uint32_t count;
} NumberKey;

#define FIELD(name, field, count) {name, offsetof(ParticleEmitter, field), count}
static const NumberKey NUMBER_KEYS[] = {
    FIELD("position", position, 3),     FIELD("radius", radius, 1),         FIELD("velocity", velocity, 3),
    FIELD("spread", spread, 1),         FIELD("acceleration", acceleration, 3), FIELD("drag", drag, 1),
    FIELD("life", life_min, 2),         FIELD("size", size_start, 2),       FIELD("color_start", color_start, 4),
    FIELD("color_end", color_end, 4),   FIELD("emissive", emissive, 1),     FIELD("bounce", bounce, 1),
    FIELD("anisotropy", anisotropy, 1), FIELD("spin", spin, 1),             FIELD("stretch", stretch, 1),
    FIELD("flipbook_fps", flipbook_fps, 1),
};
#undef FIELD
_Static_assert(offsetof(ParticleEmitter, life_max) == offsetof(ParticleEmitter, life_min) + sizeof(float),
               "life is read as two floats side by side");
_Static_assert(offsetof(ParticleEmitter, size_end) == offsetof(ParticleEmitter, size_start) + sizeof(float),
               "size is read as two floats side by side");

static bool fail(char* error, size_t size, uint32_t line, const char* format, ...) {
    va_list args;
    va_start(args, format);
    int n = snprintf(error, size, "line %u: ", line);
    if (n >= 0 && (size_t)n < size) vsnprintf(error + n, size - (size_t)n, format, args);
    va_end(args);
    return false;
}

/* Reads up to `max` numbers from text; returns how many, or -1 if
 * something else is there. */
static int read_numbers(const char* text, float* out, int max) {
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

static char* trim(char* s) {
    while (isspace((unsigned char)*s)) ++s;
    char* end = s + strlen(s);
    while (end > s && isspace((unsigned char)end[-1])) --end;
    *end = '\0';
    return s;
}

bool effect_parse(const char* text, Effect* out, char* error, size_t error_size) {
    memset(out, 0, sizeof(*out));
    if (error_size) error[0] = '\0';
    EffectEmitter* current = NULL;
    uint32_t line = 0;
    const char* p = text;
    while (*p) {
        ++line;
        const char* end = strchr(p, '\n');
        size_t length = end ? (size_t)(end - p) : strlen(p);
        char buffer[512];
        if (length >= sizeof(buffer)) return fail(error, error_size, line, "too long");
        memcpy(buffer, p, length);
        buffer[length] = '\0';
        p += length + (end ? 1 : 0);
        char* hash = strchr(buffer, '#');
        if (hash) *hash = '\0';
        char* s = trim(buffer);
        if (*s == '\0') continue;

        if (*s == '[') {
            if (strcmp(s, "[emitter]") != 0) return fail(error, error_size, line, "unknown section %s", s);
            if (out->count == EFFECT_EMITTERS_MAX) {
                return fail(error, error_size, line, "more than %d emitters", EFFECT_EMITTERS_MAX);
            }
            current = &out->emitters[out->count++];
            current->emitter = particle_emitter_default();
            continue;
        }
        char* equals = strchr(s, '=');
        if (!equals) return fail(error, error_size, line, "expected key = value");
        *equals = '\0';
        char* key = trim(s);
        char* value = trim(equals + 1);
        if (!current) return fail(error, error_size, line, "'%s' before any [emitter]", key);

        if (strcmp(key, "count") == 0) {
            float v;
            if (read_numbers(value, &v, 1) != 1 || v < 1.0f || v > (float)PARTICLE_COUNT_MAX) {
                return fail(error, error_size, line, "count wants a number from 1 to %d", PARTICLE_COUNT_MAX);
            }
            current->emitter.count = (uint32_t)v;
            continue;
        }
        if (strcmp(key, "flipbook") == 0) {
            /* A name, then for a picture its columns and rows. */
            char name[EFFECT_NAME_MAX] = "";
            unsigned columns = 0, rows = 0;
            _Static_assert(EFFECT_NAME_MAX == 256, "the width in the format is EFFECT_NAME_MAX - 1");
            int fields = sscanf(value, "%255s %u %u", name, &columns, &rows);
            bool built_in = strcmp(name, "smoke") == 0 || strcmp(name, "fire") == 0;
            if (fields < 1 || (built_in && fields != 1) || (!built_in && (fields != 3 || !columns || !rows))) {
                return fail(error, error_size, line, "flipbook wants smoke, fire, or a picture with its columns and rows");
            }
            snprintf(current->flipbook, sizeof(current->flipbook), "%s", name);
            current->columns = columns;
            current->rows = rows;
            continue;
        }
        const NumberKey* k = NULL;
        for (size_t i = 0; i < ARRAY_COUNT(NUMBER_KEYS); ++i) {
            if (strcmp(key, NUMBER_KEYS[i].name) == 0) k = &NUMBER_KEYS[i];
        }
        if (!k) return fail(error, error_size, line, "unknown key '%s'", key);
        float values[4];
        if (read_numbers(value, values, 4) != (int)k->count) {
            return fail(error, error_size, line, "'%s' wants %u number%s", key, k->count, k->count > 1 ? "s" : "");
        }
        memcpy((char*)&current->emitter + k->offset, values, sizeof(float) * k->count);
    }
    if (out->count == 0) return fail(error, error_size, line, "no [emitter]");
    return true;
}

ParticleEmitter effect_place(const EffectEmitter* e, float x, float y, float z, float scale) {
    ParticleEmitter m = e->emitter;
    m.position = vec3_add(vec3(x, y, z), vec3_scale(m.position, scale));
    m.radius *= scale;
    m.velocity = vec3_scale(m.velocity, scale);
    m.spread *= scale;
    m.acceleration = vec3_scale(m.acceleration, scale);
    m.size_start *= scale;
    m.size_end *= scale;
    return m;
}
