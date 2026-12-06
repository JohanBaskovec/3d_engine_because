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

/* ---- Adding, copying and deleting ---- */

float scene_edit_snap(float v, float step) { return step > 0.0f ? roundf(v / step) * step : v; }

static bool name_taken(const SceneDesc* desc, const char* name) {
    for (uint32_t i = 0; i < desc->count; ++i) {
        if (strcmp(desc->entities[i].name, name) == 0) return true;
    }
    return false;
}

void scene_edit_unique_name(const SceneDesc* desc, const char* base, char* out, size_t size) {
    /* What the file can hold as a name: letters, digits, '_' and '-' (no
     * '#', which starts a comment, or '=' and spaces). */
    char stem[ENTITY_NAME_MAX - 8];
    size_t n = 0;
    for (const char* c = base; *c && n + 1 < sizeof(stem); ++c) {
        bool plain = (*c >= 'a' && *c <= 'z') || (*c >= 'A' && *c <= 'Z') || (*c >= '0' && *c <= '9') || *c == '-';
        stem[n++] = plain ? *c : '_';
    }
    stem[n] = '\0';
    /* A copy of "rook_2" is "rook_3", not "rook_2_2". */
    size_t digits = n;
    while (digits > 0 && stem[digits - 1] >= '0' && stem[digits - 1] <= '9') --digits;
    if (digits > 1 && digits < n && stem[digits - 1] == '_') stem[digits - 1] = '\0';
    if (!stem[0]) snprintf(stem, sizeof(stem), "entity");
    snprintf(out, size, "%s", stem);
    for (uint32_t k = 2; name_taken(desc, out); ++k) snprintf(out, size, "%s_%u", stem, k);
}

/* Which entities are `index` or placed in it (at any depth): children come
 * after their parents, so one pass in order finds them all. */
static uint32_t mark_subtree(const SceneDesc* desc, uint32_t index, bool* in_tree) {
    uint32_t n = 0;
    for (uint32_t i = 0; i < desc->count; ++i) {
        int32_t parent = desc->entities[i].parent;
        in_tree[i] = i == index || (i > index && parent >= 0 && in_tree[parent]);
        n += in_tree[i];
    }
    return n;
}

int32_t scene_edit_duplicate(SceneDesc* desc, uint32_t index) {
    if (index >= desc->count) return -1;
    bool* in_tree = calloc(desc->count, sizeof(bool));
    int32_t* copy_of = calloc(desc->count, sizeof(int32_t));
    int32_t result = -1;
    uint32_t original_count = desc->count;
    if (!in_tree || !copy_of || desc->count + mark_subtree(desc, index, in_tree) > ENTITIES_MAX) goto done;
    /* The copies go at the end, in the same order, so a copied parent still
     * comes before its copied children. */
    for (uint32_t i = 0; i < original_count; ++i) {
        if (!in_tree[i]) continue;
        Entity copy = desc->entities[i];
        copy.source = -1;
        if (copy.parent >= 0 && in_tree[copy.parent]) copy.parent = copy_of[copy.parent];
        if (copy.name[0]) scene_edit_unique_name(desc, desc->entities[i].name, copy.name, sizeof(copy.name));
        copy_of[i] = (int32_t)desc->count;
        desc->entities[desc->count++] = copy;
    }
    result = copy_of[index];
done:
    free(in_tree);
    free(copy_of);
    return result;
}

uint32_t scene_edit_delete(SceneDesc* desc, uint32_t index, int32_t* remap) {
    if (index >= desc->count) return 0;
    bool* in_tree = calloc(desc->count, sizeof(bool));
    int32_t* moved = remap ? remap : calloc(desc->count, sizeof(int32_t));
    if (!in_tree || !moved) {
        free(in_tree);
        if (moved != remap) free(moved);
        return 0;
    }
    uint32_t removed = mark_subtree(desc, index, in_tree);
    uint32_t kept = 0;
    for (uint32_t i = 0; i < desc->count; ++i) {
        if (in_tree[i]) {
            moved[i] = -1;
            continue;
        }
        Entity e = desc->entities[i];
        /* A parent is earlier, so it has already moved (and isn't taken
         * out: then this one would be too). */
        if (e.parent >= 0) e.parent = moved[e.parent];
        moved[i] = (int32_t)kept;
        desc->entities[kept++] = e;
    }
    desc->count = kept;
    free(in_tree);
    if (moved != remap) free(moved);
    return removed;
}

/* A path cut into its folders and name, "." dropped and "folder/.." folded
 * away. Returns how many parts, at most `max`. */
static uint32_t split_path(const char* path, char parts[][ENTITY_PATH_MAX], uint32_t max) {
    uint32_t n = 0;
    for (const char* p = path; *p;) {
        const char* slash = strchr(p, '/');
        size_t length = slash ? (size_t)(slash - p) : strlen(p);
        if (length == 0 || (length == 1 && p[0] == '.')) {
            /* "//" or "./" */
        } else if (length == 2 && p[0] == '.' && p[1] == '.' && n > 0 && strcmp(parts[n - 1], "..") != 0) {
            --n;
        } else if (n < max && length < ENTITY_PATH_MAX) {
            memcpy(parts[n], p, length);
            parts[n++][length] = '\0';
        }
        if (!slash) break;
        p = slash + 1;
    }
    return n;
}

#define PATH_PARTS_MAX 32

bool scene_edit_relative_path(const char* scene_path, const char* path, char* out, size_t size) {
    bool scene_absolute = scene_path[0] == '/', path_absolute = path[0] == '/';
    if (scene_absolute != path_absolute) {
        /* From an absolute scene to a relative path would need the working
         * folder's own name; the other way, the absolute path does. */
        if (!path_absolute) return false;
        snprintf(out, size, "%s", path);
        return true;
    }
    static char from[PATH_PARTS_MAX][ENTITY_PATH_MAX], to[PATH_PARTS_MAX][ENTITY_PATH_MAX];
    uint32_t nf = split_path(scene_path, from, PATH_PARTS_MAX);
    uint32_t nt = split_path(path, to, PATH_PARTS_MAX);
    if (nf == 0 || nt == 0) return false;
    --nf; /* the scene's folder, without its file name */
    uint32_t common = 0;
    while (common < nf && common + 1 < nt && strcmp(from[common], to[common]) == 0) ++common;
    size_t used = 0;
    out[0] = '\0';
    for (uint32_t i = common; i < nf; ++i) {
        /* Climbing out of a ".." would need to know the folder it left. */
        if (strcmp(from[i], "..") == 0) return false;
        used += (size_t)snprintf(out + used, used < size ? size - used : 0, "../");
    }
    for (uint32_t i = common; i < nt; ++i) {
        used += (size_t)snprintf(out + used, used < size ? size - used : 0, "%s%s", to[i], i + 1 < nt ? "/" : "");
    }
    return used < size;
}

/* ---- Saving ---- */

/* x y z with at most `decimals` decimals, trailing zeros dropped: "0 1.25 -3". */
static void format_numbers(char* out, size_t size, const float* c, int count, int decimals) {
    size_t n = 0;
    out[0] = '\0';
    for (int i = 0; i < count; ++i) {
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

static void format_vec3(char* out, size_t size, Vec3 v, int decimals) {
    float c[3] = {v.x, v.y, v.z};
    format_numbers(out, size, c, 3, decimals);
}

#define POSITION_DECIMALS 4 /* a tenth of a millimetre, in metres */
#define ROTATION_DECIMALS 2 /* degrees */
#define SCALE_DECIMALS 4
#define VALUE_DECIMALS 4    /* a light's or a spin's numbers, written for a new entity */

/* One number when the three are written the same, as the file allows. */
static void format_scale(char* out, size_t size, Vec3 v) {
    char x[48], y[48], z[48];
    format_numbers(x, sizeof(x), &v.x, 1, SCALE_DECIMALS);
    format_numbers(y, sizeof(y), &v.y, 1, SCALE_DECIMALS);
    format_numbers(z, sizeof(z), &v.z, 1, SCALE_DECIMALS);
    if (strcmp(x, y) == 0 && strcmp(x, z) == 0) format_numbers(out, size, &v.x, 1, SCALE_DECIMALS);
    else format_vec3(out, size, v, SCALE_DECIMALS);
}

/* One line of the file, as far as saving cares. */
typedef enum LineKind {
    LINE_OTHER,
    LINE_BLANK,
    LINE_COMMENT,
    LINE_ENTITY,
    LINE_SECTION,
    LINE_ANCHOR,
    LINE_POSITION,
    LINE_ROTATION,
    LINE_SCALE,
} LineKind;

typedef struct Line {
    const char* start;
    size_t length; /* without the newline (or a \r before it) */
    LineKind kind;
} Line;

/* What kind of line it is, the way key_value.c reads it: comments cut off,
 * spaces trimmed. */
static LineKind line_kind(const char* s, size_t n) {
    while (n > 0 && (*s == ' ' || *s == '\t')) ++s, --n;
    if (n == 0) return LINE_BLANK;
    if (s[0] == '#') return LINE_COMMENT;
    const char* hash = memchr(s, '#', n);
    if (hash) n = (size_t)(hash - s);
    while (n > 0 && (s[n - 1] == ' ' || s[n - 1] == '\t')) --n;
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
    if (KEY_IS("scale")) return LINE_SCALE;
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

/* "key = value" and the file's newline. */
static void put_line(Text* t, const char* key, const char* value, const char* newline) {
    put_str(t, key);
    put_str(t, " = ");
    put_str(t, value);
    put_str(t, newline);
}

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

/* An entity the editor added, as a section of the file: every part that
 * isn't the default, in the order entity.h lists them. */
static void put_entity(Text* t, const SceneDesc* desc, uint32_t index, const char* newline) {
    const Entity* e = &desc->entities[index];
    char v[128];
    put_str(t, "[entity]");
    put_str(t, newline);
    if (e->name[0]) put_line(t, "name", e->name, newline);
    if (e->parent >= 0) put_line(t, "parent", desc->entities[e->parent].name, newline);
    if (e->model[0]) put_line(t, "model", e->model, newline);
    format_vec3(v, sizeof(v), e->position, POSITION_DECIMALS);
    put_line(t, "position", v, newline);
    format_vec3(v, sizeof(v), e->rotation, ROTATION_DECIMALS);
    if (strcmp(v, "0 0 0") != 0) put_line(t, "rotation", v, newline);
    format_scale(v, sizeof(v), e->scale);
    if (strcmp(v, "1") != 0) put_line(t, "scale", v, newline);
    format_numbers(v, sizeof(v), &e->spin, 1, VALUE_DECIMALS);
    if (strcmp(v, "0") != 0) put_line(t, "spin", v, newline);
    if (e->animation[0]) put_line(t, "animation", e->animation, newline);
    format_numbers(v, sizeof(v), &e->anim_speed, 1, VALUE_DECIMALS);
    if (strcmp(v, "1") != 0) put_line(t, "anim_speed", v, newline);
    if (e->has_light) {
        const Light* l = &e->light;
        put_line(t, "light", l->type == LIGHT_SPOT ? "spot" : "point", newline);
        format_vec3(v, sizeof(v), l->color, VALUE_DECIMALS);
        put_line(t, "color", v, newline);
        format_numbers(v, sizeof(v), &l->intensity, 1, VALUE_DECIMALS);
        put_line(t, "intensity", v, newline);
        if (l->range > 0.0f) {
            format_numbers(v, sizeof(v), &l->range, 1, VALUE_DECIMALS);
            put_line(t, "range", v, newline);
        }
        if (l->type == LIGHT_SPOT) {
            float cone[2] = {l->inner_cone * (180.0f / VM_PI), l->outer_cone * (180.0f / VM_PI)};
            format_numbers(v, sizeof(v), cone, 2, ROTATION_DECIMALS);
            put_line(t, "cone", v, newline);
        }
        if (l->no_shadow) put_line(t, "shadow", "false", newline);
    }
    if (e->effect[0]) put_line(t, "effect", e->effect, newline);
}

/* What's rewritten in an entity that was in the file. */
typedef struct EntityEdit {
    char position[96], rotation[96], scale[96];
    bool write_position, write_rotation, write_scale;
    bool has_position, has_rotation, has_scale; /* the file has the line */
    size_t anchor; /* the line missing ones go after */
} EntityEdit;

char* scene_edit_text(const char* text, const SceneDesc* desc, uint32_t* changed) {
    if (changed) *changed = 0;
    /* What the file says now: the values to compare with, and a check that
     * its entities are still the ones being edited. */
    SceneDesc file;
    char error[256];
    if (!scene_desc_parse(text, &file, error, sizeof(error))) return NULL;
    Text out = {0};
    Line* lines = NULL;
    int32_t *owner = NULL, *block = NULL;
    EntityEdit* edits = NULL;
    /* For each of the file's entities, the one in `desc` it became, or -1 if
     * it was deleted. Those kept are in the file's order, and the added ones
     * come after them, so the file written lists them as `desc` does. */
    int32_t* kept = malloc((file.count + 1) * sizeof(int32_t));
    if (!kept || file.count != desc->file_count) goto done;
    for (uint32_t j = 0; j < file.count; ++j) kept[j] = -1;
    int32_t last = -1;
    bool added = false;
    uint32_t count_changed = 0;
    for (uint32_t i = 0; i < desc->count; ++i) {
        int32_t s = desc->entities[i].source;
        if (s < 0) {
            added = true;
            ++count_changed;
            continue;
        }
        if (added || s <= last || (uint32_t)s >= file.count) goto done;
        kept[s] = (int32_t)i;
        last = s;
    }

    /* Which lines of the kept entities need rewriting: a value that would be
     * written differently from what the file reads (so saving twice changes
     * nothing, and nothing is written for a float's last bit). */
    edits = calloc(file.count + 1, sizeof(EntityEdit));
    if (!edits) goto done;
    for (uint32_t j = 0; j < file.count; ++j) {
        if (kept[j] < 0) {
            ++count_changed; /* deleted */
            continue;
        }
        const Entity* e = &desc->entities[kept[j]];
        EntityEdit* ed = &edits[j];
        char was[96];
        format_vec3(ed->position, sizeof(ed->position), e->position, POSITION_DECIMALS);
        format_vec3(was, sizeof(was), file.entities[j].position, POSITION_DECIMALS);
        ed->write_position = strcmp(ed->position, was) != 0;
        format_vec3(ed->rotation, sizeof(ed->rotation), e->rotation, ROTATION_DECIMALS);
        format_vec3(was, sizeof(was), file.entities[j].rotation, ROTATION_DECIMALS);
        ed->write_rotation = strcmp(ed->rotation, was) != 0;
        format_scale(ed->scale, sizeof(ed->scale), e->scale);
        format_scale(was, sizeof(was), file.entities[j].scale);
        ed->write_scale = strcmp(ed->scale, was) != 0;
        count_changed += ed->write_position || ed->write_rotation || ed->write_scale;
    }

    /* Cut into lines, each with its kind and the entity whose section it's
     * in (owner). */
    size_t count = 1;
    for (const char* p = text; *p; ++p) count += *p == '\n';
    lines = calloc(count, sizeof(Line));
    owner = calloc(count, sizeof(int32_t));
    block = calloc(count, sizeof(int32_t));
    if (!lines || !owner || !block) goto done;
    size_t n = 0;
    int32_t seen = 0;       /* [entity] lines so far */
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
        block[n] = owner[n];
        ++n;
        if (!nl) break;
        p = nl + 1;
    }
    /* What goes when an entity is deleted (block): its section, and the
     * comment lines just above its [entity] line, which are about it. */
    for (size_t i = 0; i < n; ++i) {
        if (lines[i].kind != LINE_ENTITY) continue;
        for (size_t k = i; k > 0 && lines[k - 1].kind == LINE_COMMENT; --k) block[k - 1] = owner[i];
    }
    /* Where a missing line goes: after the entity's last name, parent or
     * model line, or its [entity] line. */
    for (size_t i = 0; i < n; ++i) {
        int32_t e = owner[i];
        if (e < 0 || (uint32_t)e >= file.count) continue;
        if (lines[i].kind == LINE_ENTITY || lines[i].kind == LINE_ANCHOR) edits[e].anchor = i;
        if (lines[i].kind == LINE_POSITION) edits[e].has_position = true;
        if (lines[i].kind == LINE_ROTATION) edits[e].has_rotation = true;
        if (lines[i].kind == LINE_SCALE) edits[e].has_scale = true;
    }
    /* The newline the file uses. */
    const char* newline = strstr(text, "\r\n") ? "\r\n" : "\n";

    out.capacity = strlen(text) + 256;
    out.data = malloc(out.capacity);
    if (out.data) out.data[0] = '\0';
    for (size_t i = 0; i < n; ++i) {
        const Line* line = &lines[i];
        const char* eol_start = line->start + line->length;
        size_t eol = (i + 1 < n) ? (size_t)(lines[i + 1].start - eol_start) : strlen(eol_start);
        if (block[i] >= 0 && (uint32_t)block[i] < file.count && kept[block[i]] < 0) continue; /* deleted */
        int32_t e = owner[i];
        const EntityEdit* ed = e >= 0 && (uint32_t)e < file.count && kept[e] >= 0 ? &edits[e] : NULL;
        if (ed && line->kind == LINE_POSITION && ed->write_position) put_replaced(&out, line, ed->position);
        else if (ed && line->kind == LINE_ROTATION && ed->write_rotation) put_replaced(&out, line, ed->rotation);
        else if (ed && line->kind == LINE_SCALE && ed->write_scale) put_replaced(&out, line, ed->scale);
        else put(&out, line->start, line->length);
        put(&out, eol_start, eol);
        if (ed && ed->anchor == i) {
            if (eol == 0) put_str(&out, newline); /* this line was the file's last */
            if (ed->write_position && !ed->has_position) put_line(&out, "position", ed->position, newline);
            if (ed->write_rotation && !ed->has_rotation) put_line(&out, "rotation", ed->rotation, newline);
            if (ed->write_scale && !ed->has_scale) put_line(&out, "scale", ed->scale, newline);
        }
    }
    /* The added entities, at the end, a blank line before each. */
    for (uint32_t i = 0; i < desc->count; ++i) {
        if (desc->entities[i].source >= 0) continue;
        if (out.data && out.length > 0 && out.data[out.length - 1] != '\n') put_str(&out, newline);
        put_str(&out, newline);
        put_entity(&out, desc, i, newline);
    }
    if (changed) *changed = count_changed;

done:
    free(kept), free(edits), free(lines), free(owner), free(block);
    scene_desc_free(&file);
    return out.data;
}

void scene_edit_saved(SceneDesc* desc) {
    for (uint32_t i = 0; i < desc->count; ++i) desc->entities[i].source = (int32_t)i;
    desc->file_count = desc->count;
}
