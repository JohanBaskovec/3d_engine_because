#include "scene/effect_instance.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/file.h"
#include "core/log.h"
#include "render/flipbook.h"
#include "stb/stb_image.h"

bool effect_read_file(const char* path, Effect* out) {
    size_t size = 0;
    char* bytes = file_read_all(path, &size);
    if (!bytes) {
        LOG_WARN("Could not read the effect %s", path);
        return false;
    }
    /* effect_parse wants a string: copy with a terminating zero. */
    char* text = malloc(size + 1);
    if (!text) {
        free(bytes);
        return false;
    }
    memcpy(text, bytes, size);
    text[size] = '\0';
    free(bytes);
    char error[256];
    bool ok = effect_parse(text, out, error, sizeof(error));
    free(text);
    if (!ok) LOG_WARN("%s: %s", path, error);
    return ok;
}

/* An emitter's flipbook: one the engine draws (smoke, fire), or a picture,
 * found next to the effect file unless its path is absolute. False (and the
 * particles stay soft discs) if the picture can't be read. */
static bool make_flipbook(Renderer* r, const EffectEmitter* e, const char* effect_path, ParticleFlipbook* out) {
    FlipbookKind kind = flipbook_kind_from_name(e->flipbook);
    if (kind != FLIPBOOK_NONE) {
        uint32_t w, h;
        uint8_t* pixels = flipbook_make(kind, &w, &h);
        if (!pixels) return false;
        particle_flipbook_create(&r->ctx, pixels, w, h, FLIPBOOK_COLUMNS, FLIPBOOK_ROWS, out);
        free(pixels);
        return true;
    }
    char path[1024];
    const char* slash = strrchr(effect_path, '/');
    if (e->flipbook[0] == '/' || !slash) snprintf(path, sizeof(path), "%s", e->flipbook);
    else snprintf(path, sizeof(path), "%.*s/%s", (int)(slash - effect_path), effect_path, e->flipbook);
    size_t size = 0;
    uint8_t* file = file_read_all(path, &size);
    int w = 0, h = 0, channels = 0;
    uint8_t* pixels = file ? stbi_load_from_memory(file, (int)size, &w, &h, &channels, STBI_rgb_alpha) : NULL;
    free(file);
    if (!pixels) {
        LOG_WARN("Could not load the flipbook %s", path);
        return false;
    }
    particle_flipbook_create(&r->ctx, pixels, (uint32_t)w, (uint32_t)h, e->columns, e->rows, out);
    stbi_image_free(pixels);
    return true;
}

void effect_instance_create(Renderer* r, const Effect* effect, const char* effect_path, Vec3 origin, float scale,
                            EffectInstance* out) {
    memset(out, 0, sizeof(*out));
    out->effect = *effect;
    for (uint32_t i = 0; i < effect->count; ++i) {
        const EffectEmitter* e = &effect->emitters[i];
        ParticleEmitter emitter = effect_place(e, origin.x, origin.y, origin.z, scale);
        if (e->flipbook[0]) {
            /* Emitters with the same flipbook share one texture. */
            for (uint32_t j = 0; j < i && !emitter.flipbook; ++j) {
                if (strcmp(effect->emitters[j].flipbook, e->flipbook) == 0 && out->flipbooks[j].image.handle) {
                    emitter.flipbook = &out->flipbooks[j];
                }
            }
            if (!emitter.flipbook && make_flipbook(r, e, effect_path, &out->flipbooks[i])) {
                emitter.flipbook = &out->flipbooks[i];
            }
        }
        renderer_create_particles(r, &emitter, &out->systems[i]);
    }
    out->count = effect->count;
}

void effect_instance_move(EffectInstance* instance, Vec3 origin, float scale) {
    for (uint32_t i = 0; i < instance->count; ++i) {
        ParticleSystem* s = &instance->systems[i];
        ParticleEmitter m = effect_place(&instance->effect.emitters[i], origin.x, origin.y, origin.z, scale);
        m.flipbook = s->emitter.flipbook; /* fixed once the system exists, like count */
        s->emitter = m;
    }
}

void effect_instance_draw(Renderer* r, EffectInstance* instance) {
    for (uint32_t i = 0; i < instance->count; ++i) renderer_draw_particles(r, &instance->systems[i]);
}

void effect_instance_destroy(Renderer* r, EffectInstance* instance) {
    for (uint32_t i = 0; i < instance->count; ++i) {
        renderer_destroy_particles(r, &instance->systems[i]);
        particle_flipbook_destroy(&r->ctx, &instance->flipbooks[i]);
    }
    instance->count = 0;
}
