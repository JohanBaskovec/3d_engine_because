#include "scene/scene_edit.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The camera's right and up, from its forward and the world's up (as
 * mat4_look_at builds the view). */
static void camera_axes(Vec3 forward, Vec3* right, Vec3* up) {
    *right = vec3_normalize(vec3_cross(forward, vec3(0.0f, 1.0f, 0.0f)));
    *up = vec3_cross(*right, forward);
}

Vec3 scene_edit_pixel_ray(Vec3 forward, float fov_y_radians, float x, float y, float width, float height) {
    Vec3 right, up;
    camera_axes(forward, &right, &up);
    /* The pixel's place on the picture, -1..1 each way, then on a screen one
     * unit in front of the camera: tan(fov/2) high, tan(fov/2) x aspect
     * wide. Pixels count down; the camera's up points up. */
    float ndc_x = 2.0f * x / width - 1.0f;
    float ndc_y = 2.0f * y / height - 1.0f;
    float h = tanf(0.5f * fov_y_radians);
    Vec3 d = vec3_add(forward, vec3_scale(right, ndc_x * h * width / height));
    return vec3_normalize(vec3_add(d, vec3_scale(up, -ndc_y * h)));
}

bool scene_edit_project(Vec3 camera, Vec3 forward, float fov_y_radians, float width, float height, Vec3 point,
                        float* x, float* y) {
    Vec3 right, up;
    camera_axes(forward, &right, &up);
    Vec3 v = vec3_sub(point, camera);
    float z = vec3_dot(v, forward);
    if (z <= 1e-4f) return false;
    float h = tanf(0.5f * fov_y_radians);
    float ndc_x = vec3_dot(v, right) / (z * h * width / height);
    float ndc_y = -vec3_dot(v, up) / (z * h);
    *x = 0.5f * (ndc_x + 1.0f) * width;
    *y = 0.5f * (ndc_y + 1.0f) * height;
    return true;
}

float scene_edit_ray_box(Vec3 o, Vec3 d, Mat4 world, Vec3 lo, Vec3 hi) {
    /* Into the box's own space, where it's square to the axes. The direction
     * isn't normalised there, so distances along it are still the world's. */
    Mat4 inv = mat4_inverse(world);
    Vec4 lo4 = mat4_mul_vec4(inv, vec4_from_vec3(o, 1.0f));
    Vec4 ld4 = mat4_mul_vec4(inv, vec4_from_vec3(d, 0.0f));
    float origin[3] = {lo4.x, lo4.y, lo4.z}, dir[3] = {ld4.x, ld4.y, ld4.z};
    float box_lo[3] = {lo.x, lo.y, lo.z}, box_hi[3] = {hi.x, hi.y, hi.z};
    /* Slabs (Kay and Kajiya): the ray is inside the box where it's between
     * all three pairs of planes at once. */
    float t_in = 0.0f, t_out = INFINITY;
    for (int a = 0; a < 3; ++a) {
        if (fabsf(dir[a]) < 1e-12f) {
            if (origin[a] < box_lo[a] || origin[a] > box_hi[a]) return -1.0f;
            continue;
        }
        float t0 = (box_lo[a] - origin[a]) / dir[a];
        float t1 = (box_hi[a] - origin[a]) / dir[a];
        if (t0 > t1) {
            float s = t0;
            t0 = t1;
            t1 = s;
        }
        t_in = fmaxf(t_in, t0);
        t_out = fminf(t_out, t1);
        if (t_in > t_out) return -1.0f;
    }
    return t_in;
}

float scene_edit_ray_sphere(Vec3 o, Vec3 d, Vec3 centre, float radius) {
    Vec3 m = vec3_sub(o, centre);
    float b = vec3_dot(m, d);
    float c = vec3_dot(m, m) - radius * radius;
    if (c <= 0.0f) return 0.0f; /* inside */
    float disc = b * b - c;
    if (b > 0.0f || disc < 0.0f) return -1.0f;
    return -b - sqrtf(disc);
}

float scene_edit_ray_plane(Vec3 o, Vec3 d, Vec3 point, Vec3 normal) {
    float along = vec3_dot(d, normal);
    if (fabsf(along) < 1e-6f) return -1.0f; /* parallel */
    return vec3_dot(vec3_sub(point, o), normal) / along;
}

Vec3 scene_edit_to_parent(const SceneDesc* desc, uint32_t index, Vec3 p) {
    int32_t parent = desc->entities[index].parent;
    if (parent < 0) return p;
    Vec4 local = mat4_mul_vec4(mat4_inverse(desc->entities[parent].world), vec4_from_vec3(p, 1.0f));
    return vec3(local.x, local.y, local.z);
}

/* ---- Saving ---- */

/* x y z with at most `decimals` decimals, trailing zeros dropped: "0 1.25 -3". */
static void format_vec3(char* out, size_t size, Vec3 v, int decimals) {
    float c[3] = {v.x, v.y, v.z};
    size_t n = 0;
    out[0] = '\0';
    for (int i = 0; i < 3; ++i) {
        char s[48];
        snprintf(s, sizeof(s), "%.*f", decimals, (double)c[i]);
        char* dot = strchr(s, '.');
        if (dot) {
            char* end = s + strlen(s);
            while (end > dot && (end[-1] == '0' || end[-1] == '.')) *--end = '\0';
        }
        if (strcmp(s, "-0") == 0) strcpy(s, "0");
        n += (size_t)snprintf(out + n, n < size ? size - n : 0, "%s%s", i ? " " : "", s);
    }
}

#define POSITION_DECIMALS 4 /* a tenth of a millimetre, in metres */
#define ROTATION_DECIMALS 2 /* degrees */

/* One line of the file, as far as saving cares. */
typedef enum LineKind { LINE_OTHER, LINE_ENTITY, LINE_SECTION, LINE_ANCHOR, LINE_POSITION, LINE_ROTATION } LineKind;

typedef struct Line {
    const char* start;
    size_t length; /* without the newline (or a \r before it) */
    LineKind kind;
} Line;

/* What kind of line it is, the way key_value.c reads it: comments cut off,
 * spaces trimmed. */
static LineKind line_kind(const char* s, size_t n) {
    while (n > 0 && (*s == ' ' || *s == '\t')) ++s, --n;
    const char* hash = memchr(s, '#', n);
    if (hash) n = (size_t)(hash - s);
    while (n > 0 && (s[n - 1] == ' ' || s[n - 1] == '\t')) --n;
    if (n == 0) return LINE_OTHER;
    if (s[0] == '[') {
        const char* p = s + 1;
        size_t m = n - 1;
        while (m > 0 && (*p == ' ' || *p == '\t')) ++p, --m;
        return m >= 6 && strncmp(p, "entity", 6) == 0 ? LINE_ENTITY : LINE_SECTION;
    }
    const char* eq = memchr(s, '=', n);
    if (!eq) return LINE_OTHER;
    size_t k = (size_t)(eq - s);
    while (k > 0 && (s[k - 1] == ' ' || s[k - 1] == '\t')) --k;
#define KEY_IS(name) (k == strlen(name) && strncmp(s, name, k) == 0)
    if (KEY_IS("position")) return LINE_POSITION;
    if (KEY_IS("rotation")) return LINE_ROTATION;
    if (KEY_IS("name") || KEY_IS("parent") || KEY_IS("model")) return LINE_ANCHOR;
#undef KEY_IS
    return LINE_OTHER;
}

typedef struct Text {
    char* data;
    size_t length, capacity;
} Text;

static void put(Text* t, const char* s, size_t n) {
    if (!t->data) return; /* out of memory earlier */
    if (t->length + n + 1 > t->capacity) {
        size_t capacity = (t->capacity + n + 1) * 2;
        char* data = realloc(t->data, capacity);
        if (!data) {
            free(t->data);
            t->data = NULL;
            return;
        }
        t->data = data;
        t->capacity = capacity;
    }
    memcpy(t->data + t->length, s, n);
    t->length += n;
    t->data[t->length] = '\0';
}

static void put_str(Text* t, const char* s) { put(t, s, strlen(s)); }

/* The line again with `value` in place of its value, its comment kept where
 * it was if there's room. */
static void put_replaced(Text* t, const Line* line, const char* value) {
    const char* s = line->start;
    const char* end = s + line->length;
    const char* eq = memchr(s, '=', line->length);
    const char* v = eq + 1;
    while (v < end && (*v == ' ' || *v == '\t')) ++v;
    const char* hash = memchr(v, '#', (size_t)(end - v));
    put(t, s, (size_t)(v - s));
    put_str(t, value);
    if (hash) {
        size_t column = (size_t)(hash - v), used = strlen(value);
        size_t pad = column > used ? column - used : 1;
        for (size_t i = 0; i < pad; ++i) put(t, " ", 1);
        put(t, hash, (size_t)(end - hash));
    }
}

char* scene_edit_text(const char* text, const SceneDesc* desc, uint32_t* changed) {
    if (changed) *changed = 0;
    /* What the file says now: the values to compare with, and a check that
     * its entities are still the ones being edited. */
    SceneDesc file;
    char error[256];
    if (!scene_desc_parse(text, &file, error, sizeof(error))) return NULL;
    if (file.count != desc->count) {
        scene_desc_free(&file);
        return NULL;
    }
    /* Which entities need which line: a value that would be written
     * differently from what the file reads (so saving twice changes nothing,
     * and nothing is written for a float's last bit). */
    bool* write_position = calloc(desc->count + 1, sizeof(bool));
    bool* write_rotation = calloc(desc->count + 1, sizeof(bool));
    char (*positions)[96] = calloc(desc->count + 1, sizeof(*positions));
    char (*rotations)[96] = calloc(desc->count + 1, sizeof(*rotations));
    Line* lines = NULL;
    Text out = {0};
    if (!write_position || !write_rotation || !positions || !rotations) goto done;
    for (uint32_t i = 0; i < desc->count; ++i) {
        char was[96];
        format_vec3(positions[i], sizeof(positions[i]), desc->entities[i].position, POSITION_DECIMALS);
        format_vec3(was, sizeof(was), file.entities[i].position, POSITION_DECIMALS);
        write_position[i] = strcmp(positions[i], was) != 0;
        format_vec3(rotations[i], sizeof(rotations[i]), desc->entities[i].rotation, ROTATION_DECIMALS);
        format_vec3(was, sizeof(was), file.entities[i].rotation, ROTATION_DECIMALS);
        write_rotation[i] = strcmp(rotations[i], was) != 0;
        if (changed && (write_position[i] || write_rotation[i])) ++*changed;
    }

    /* Cut into lines, each with its kind and its entity. */
    size_t count = 1;
    for (const char* p = text; *p; ++p) count += *p == '\n';
    lines = calloc(count, sizeof(Line));
    int32_t* owner = calloc(count, sizeof(int32_t));
    if (!lines || !owner) {
        free(owner);
        goto done;
    }
    size_t n = 0;
    int32_t seen = 0;     /* [entity] lines so far */
    bool in_entity = false; /* the last section was an [entity] */
    for (const char* p = text; n < count;) {
        const char* nl = strchr(p, '\n');
        size_t length = nl ? (size_t)(nl - p) : strlen(p);
        lines[n].start = p;
        lines[n].length = length > 0 && p[length - 1] == '\r' ? length - 1 : length;
        lines[n].kind = line_kind(p, lines[n].length);
        if (lines[n].kind == LINE_ENTITY) ++seen, in_entity = true;
        else if (lines[n].kind == LINE_SECTION) in_entity = false;
        owner[n] = in_entity ? seen - 1 : -1;
        ++n;
        if (!nl) break;
        p = nl + 1;
    }
    /* Where a missing line goes: after the entity's last name, parent or
     * model line, or its [entity] line. */
    size_t* anchor = calloc(desc->count + 1, sizeof(size_t));
    bool* has_position = calloc(desc->count + 1, sizeof(bool));
    bool* has_rotation = calloc(desc->count + 1, sizeof(bool));
    if (!anchor || !has_position || !has_rotation) {
        free(anchor), free(has_position), free(has_rotation), free(owner);
        goto done;
    }
    for (size_t i = 0; i < n; ++i) {
        int32_t e = owner[i];
        if (e < 0 || (uint32_t)e >= desc->count) continue;
        if (lines[i].kind == LINE_ENTITY || lines[i].kind == LINE_ANCHOR) anchor[e] = i;
        if (lines[i].kind == LINE_POSITION) has_position[e] = true;
        if (lines[i].kind == LINE_ROTATION) has_rotation[e] = true;
    }

    out.capacity = strlen(text) + 256;
    out.data = malloc(out.capacity);
    if (out.data) out.data[0] = '\0';
    for (size_t i = 0; i < n; ++i) {
        const Line* line = &lines[i];
        int32_t e = owner[i];
        bool mine = e >= 0 && (uint32_t)e < desc->count;
        const char* eol_start = line->start + line->length;
        size_t eol = (i + 1 < n) ? (size_t)(lines[i + 1].start - eol_start) : strlen(eol_start);
        if (mine && line->kind == LINE_POSITION && write_position[e]) put_replaced(&out, line, positions[e]);
        else if (mine && line->kind == LINE_ROTATION && write_rotation[e]) put_replaced(&out, line, rotations[e]);
        else put(&out, line->start, line->length);
        put(&out, eol_start, eol);
        if (mine && anchor[e] == i) {
            /* The newline the file uses ("\n" if this line is its last). */
            const char* newline = eol >= 2 ? "\r\n" : "\n";
            if (eol == 0) put_str(&out, "\n");
            if (write_position[e] && !has_position[e]) {
                put_str(&out, "position = ");
                put_str(&out, positions[e]);
                put_str(&out, newline);
            }
            if (write_rotation[e] && !has_rotation[e]) {
                put_str(&out, "rotation = ");
                put_str(&out, rotations[e]);
                put_str(&out, newline);
            }
        }
    }
    free(anchor), free(has_position), free(has_rotation), free(owner);

done:
    free(write_position), free(write_rotation), free(positions), free(rotations), free(lines);
    scene_desc_free(&file);
    return out.data;
}
