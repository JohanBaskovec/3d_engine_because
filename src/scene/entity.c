#include "scene/entity.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/key_value.h"

static bool fail(char* error, size_t size, uint32_t line, const char* format, ...) {
    va_list args;
    va_start(args, format);
    int n = snprintf(error, size, "line %u: ", line);
    if (n >= 0 && (size_t)n < size) vsnprintf(error + n, size - (size_t)n, format, args);
    va_end(args);
    return false;
}

Entity entity_default(void) {
    Entity e;
    memset(&e, 0, sizeof(e));
    e.parent = -1;
    e.scale = vec3(1.0f, 1.0f, 1.0f);
    e.anim_speed = 1.0f;
    e.light = (Light){.type = LIGHT_POINT, .color = {1.0f, 1.0f, 1.0f}, .intensity = 10.0f,
                      .inner_cone = vm_radians(20.0f), .outer_cone = vm_radians(30.0f)};
    e.source = -1;
    e.world = mat4_identity();
    return e;
}

/* Copies a value into a fixed-size field; false if it doesn't fit. */
static bool copy_text(char* to, size_t size, const char* value) {
    if (strlen(value) >= size) return false;
    memcpy(to, value, strlen(value) + 1);
    return true;
}

/* A [scene] line. */
static bool scene_key(SceneDesc* d, const char* key, const char* value, uint32_t line, char* error, size_t size) {
    if (strcmp(key, "camera") == 0) {
        if (key_value_numbers(value, d->camera, 5) != 5) return fail(error, size, line, "camera wants x y z yaw pitch");
        d->has_camera = true;
    } else if (strcmp(key, "sun") == 0) {
        float v[3];
        if (key_value_numbers(value, v, 3) != 3 || (v[0] == 0.0f && v[1] == 0.0f && v[2] == 0.0f)) {
            return fail(error, size, line, "sun wants a direction x y z");
        }
        d->sun = vec3(v[0], v[1], v[2]);
        d->has_sun = true;
    } else if (strcmp(key, "sun_intensity") == 0) {
        if (key_value_numbers(value, &d->sun_intensity, 1) != 1 || d->sun_intensity < 0.0f) {
            return fail(error, size, line, "sun_intensity wants a number, 0 or more");
        }
    } else if (strcmp(key, "floor") == 0) {
        if (!key_value_bool(value, &d->floor)) return fail(error, size, line, "floor wants true or false");
    } else if (strcmp(key, "night") == 0) {
        if (!key_value_bool(value, &d->night)) return fail(error, size, line, "night wants true or false");
    } else if (strcmp(key, "level") == 0) {
        if (!*value || !copy_text(d->level, sizeof(d->level), value)) return fail(error, size, line, "path too long or empty");
    } else if (strcmp(key, "character") == 0) {
        if (!*value || !copy_text(d->character, sizeof(d->character), value)) {
            return fail(error, size, line, "path too long or empty");
        }
    } else if (strcmp(key, "spawn") == 0) {
        float v[4] = {0};
        int n = key_value_numbers(value, v, 4);
        if (n != 3 && n != 4) return fail(error, size, line, "spawn wants x y z, or x y z heading");
        d->spawn = vec3(v[0], v[1], v[2]);
        d->spawn_heading = v[3];
        d->has_spawn = true;
    } else if (strcmp(key, "character_height") == 0) {
        if (key_value_numbers(value, &d->character_height, 1) != 1 || !(d->character_height > 0.0f)) {
            return fail(error, size, line, "character_height wants a number above 0");
        }
    } else if (strcmp(key, "play") == 0) {
        if (!key_value_bool(value, &d->play)) return fail(error, size, line, "play wants true or false");
    } else if (strcmp(key, "npcs") == 0) {
        float n;
        if (key_value_numbers(value, &n, 1) != 1 || n < 0.0f || n > 64.0f || n != floorf(n)) {
            return fail(error, size, line, "npcs wants a whole number, 0 to 64");
        }
        d->npcs = (uint32_t)n;
    } else {
        return fail(error, size, line, "unknown key '%s' in [scene]", key);
    }
    return true;
}

/* An [entity] line. */
static bool entity_key(SceneDesc* d, Entity* e, const char* key, const char* value, uint32_t line, char* error,
                       size_t size) {
    float v[3];
    int n;
    if (strcmp(key, "name") == 0) {
        if (!*value || !copy_text(e->name, sizeof(e->name), value)) return fail(error, size, line, "name too long or empty");
        for (const Entity* other = d->entities; other < e; ++other) {
            if (strcmp(other->name, value) == 0) return fail(error, size, line, "a second entity named '%s'", value);
        }
    } else if (strcmp(key, "parent") == 0) {
        e->parent = -1;
        for (uint32_t i = 0; i + 1 < d->count; ++i) {
            if (strcmp(d->entities[i].name, value) == 0) e->parent = (int32_t)i;
        }
        if (e->parent < 0) return fail(error, size, line, "no entity named '%s' before this one", value);
    } else if (strcmp(key, "position") == 0) {
        if (key_value_numbers(value, v, 3) != 3) return fail(error, size, line, "position wants x y z");
        e->position = vec3(v[0], v[1], v[2]);
    } else if (strcmp(key, "rotation") == 0) {
        if (key_value_numbers(value, v, 3) != 3) return fail(error, size, line, "rotation wants yaw pitch roll");
        e->rotation = vec3(v[0], v[1], v[2]);
    } else if (strcmp(key, "scale") == 0) {
        n = key_value_numbers(value, v, 3);
        if (n == 1) e->scale = vec3(v[0], v[0], v[0]);
        else if (n == 3) e->scale = vec3(v[0], v[1], v[2]);
        else return fail(error, size, line, "scale wants one number or x y z");
    } else if (strcmp(key, "spin") == 0) {
        if (key_value_numbers(value, &e->spin, 1) != 1) return fail(error, size, line, "spin wants degrees a second");
    } else if (strcmp(key, "model") == 0) {
        if (!copy_text(e->model, sizeof(e->model), value)) return fail(error, size, line, "path too long");
    } else if (strcmp(key, "animation") == 0) {
        if (!copy_text(e->animation, sizeof(e->animation), value)) return fail(error, size, line, "name too long");
    } else if (strcmp(key, "anim_speed") == 0) {
        if (key_value_numbers(value, &e->anim_speed, 1) != 1) return fail(error, size, line, "anim_speed wants a number");
    } else if (strcmp(key, "light") == 0) {
        if (strcmp(value, "point") == 0) e->light.type = LIGHT_POINT;
        else if (strcmp(value, "spot") == 0) e->light.type = LIGHT_SPOT;
        else return fail(error, size, line, "light wants point or spot");
        e->has_light = true;
    } else if (strcmp(key, "color") == 0) {
        if (key_value_numbers(value, v, 3) != 3) return fail(error, size, line, "color wants r g b");
        e->light.color = vec3(v[0], v[1], v[2]);
    } else if (strcmp(key, "intensity") == 0) {
        if (key_value_numbers(value, &e->light.intensity, 1) != 1) return fail(error, size, line, "intensity wants a number");
    } else if (strcmp(key, "range") == 0) {
        if (key_value_numbers(value, &e->light.range, 1) != 1) return fail(error, size, line, "range wants a number");
    } else if (strcmp(key, "cone") == 0) {
        if (key_value_numbers(value, v, 2) != 2 || v[0] < 0.0f || v[0] > v[1] || v[1] >= 90.0f) {
            return fail(error, size, line, "cone wants inner and outer angles, 0 <= inner <= outer < 90");
        }
        e->light.inner_cone = vm_radians(v[0]);
        e->light.outer_cone = vm_radians(v[1]);
    } else if (strcmp(key, "shadow") == 0) {
        bool shadow;
        if (!key_value_bool(value, &shadow)) return fail(error, size, line, "shadow wants true or false");
        e->light.no_shadow = !shadow;
    } else if (strcmp(key, "effect") == 0) {
        if (!copy_text(e->effect, sizeof(e->effect), value)) return fail(error, size, line, "path too long");
    } else {
        return fail(error, size, line, "unknown key '%s' in [entity]", key);
    }
    return true;
}

bool scene_desc_parse(const char* text, SceneDesc* out, char* error, size_t error_size) {
    memset(out, 0, sizeof(*out));
    if (error_size) error[0] = '\0';
    out->entities = malloc(sizeof(Entity) * ENTITIES_MAX);
    if (!out->entities) return fail(error, error_size, 0, "out of memory");
    out->sun_intensity = -1.0f;
    enum { NONE, SCENE, ENTITY } section = NONE;
    KeyValueReader r;
    key_value_begin(&r, text);
    bool ok = true;
    for (KeyValueKind kind; ok && (kind = key_value_next(&r)) != KEY_VALUE_END;) {
        if (kind == KEY_VALUE_ERROR) {
            ok = fail(error, error_size, r.line, "%s", r.error);
        } else if (kind == KEY_VALUE_SECTION) {
            if (strcmp(r.section, "scene") == 0) {
                section = SCENE;
            } else if (strcmp(r.section, "entity") == 0) {
                if (out->count == ENTITIES_MAX) ok = fail(error, error_size, r.line, "more than %d entities", ENTITIES_MAX);
                else {
                    out->entities[out->count] = entity_default();
                    out->entities[out->count].source = (int32_t)out->count;
                    ++out->count;
                }
                section = ENTITY;
            } else {
                ok = fail(error, error_size, r.line, "unknown section [%s]", r.section);
            }
        } else if (section == SCENE) {
            ok = scene_key(out, r.key, r.value, r.line, error, error_size);
        } else if (section == ENTITY) {
            ok = entity_key(out, &out->entities[out->count - 1], r.key, r.value, r.line, error, error_size);
        } else {
            ok = fail(error, error_size, r.line, "'%s' before any [scene] or [entity]", r.key);
        }
    }
    /* Something to show: an entity, or a level or character. */
    if (ok && out->count == 0 && !out->level[0] && !out->character[0]) ok = fail(error, error_size, r.line, "no [entity]");
    if (ok && (out->play || out->has_spawn || out->character_height > 0.0f || out->npcs > 0) && !out->character[0]) {
        ok = fail(error, error_size, r.line, "play, spawn, character_height and npcs need a character");
    }
    if (!ok) scene_desc_free(out);
    else out->file_count = out->count;
    return ok;
}

void scene_resolve_path(const char* scene_path, const char* path, char* out, size_t size) {
    const char* slash = strrchr(scene_path, '/');
    if (path[0] == '/' || !slash) snprintf(out, size, "%s", path);
    else snprintf(out, size, "%.*s/%s", (int)(slash - scene_path), scene_path, path);
    /* Fold "folder/.." away: Android's asset manager opens "scenes/../models/
     * Fox.glb" as a name, not a path, and doesn't find it. A ".." with no
     * folder before it to undo stays. */
    char* p = out;
    while ((p = strstr(p, "/../")) != NULL) {
        char* start = p;
        while (start > out && start[-1] != '/') --start;
        if (start == p || (p - start == 2 && start[0] == '.' && start[1] == '.')) {
            p += 3; /* "/../" at the root, or "../..": nothing to undo */
            continue;
        }
        memmove(start, p + 4, strlen(p + 4) + 1);
        p = start > out ? start - 1 : out;
    }
}

void scene_desc_free(SceneDesc* desc) {
    free(desc->entities);
    memset(desc, 0, sizeof(*desc));
}

Mat4 entity_local_matrix(const Entity* e) {
    /* Scale first, then roll, pitch and yaw, then move: read right to left. */
    Mat4 m = mat4_translate(e->position);
    m = mat4_mul(m, mat4_rotate(vec3(0.0f, 1.0f, 0.0f), vm_radians(e->rotation.x + e->spun)));
    m = mat4_mul(m, mat4_rotate(vec3(1.0f, 0.0f, 0.0f), vm_radians(e->rotation.y)));
    m = mat4_mul(m, mat4_rotate(vec3(0.0f, 0.0f, 1.0f), vm_radians(e->rotation.z)));
    return mat4_mul(m, mat4_scale(e->scale));
}

void entity_update_transforms(SceneDesc* desc, float dt) {
    for (uint32_t i = 0; i < desc->count; ++i) {
        Entity* e = &desc->entities[i];
        /* Kept within a turn, so the angle doesn't lose precision over hours. */
        e->spun = fmodf(e->spun + e->spin * dt, 360.0f);
        Mat4 local = entity_local_matrix(e);
        /* Parents come first, so theirs is already this frame's. */
        e->world = e->parent >= 0 ? mat4_mul(desc->entities[e->parent].world, local) : local;
    }
}

Light entity_light(const Entity* e) {
    Light l = e->light;
    l.position = vec3(MAT4_AT(e->world, 0, 3), MAT4_AT(e->world, 1, 3), MAT4_AT(e->world, 2, 3));
    /* -Z, the way glTF's lights and cameras look. */
    Vec3 z = vec3(MAT4_AT(e->world, 0, 2), MAT4_AT(e->world, 1, 2), MAT4_AT(e->world, 2, 2));
    l.direction = vec3_normalize(vec3_scale(z, -1.0f));
    return l;
}

float entity_world_scale(const Entity* e) {
    return vec3_length(vec3(MAT4_AT(e->world, 0, 0), MAT4_AT(e->world, 1, 0), MAT4_AT(e->world, 2, 0)));
}
