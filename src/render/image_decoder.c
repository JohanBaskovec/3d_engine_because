#define _POSIX_C_SOURCE 200809L /* sysconf */
#include "render/image_decoder.h"

#include <pthread.h>
#include <stdbool.h>
#include <stdlib.h>
#ifndef _WIN32
#include <unistd.h>
#endif

#include "core/log.h"
#include "stb/stb_image.h"

#define MAX_THREADS 4
/* How many images the workers may decode beyond the ones taken. */
#define AHEAD 6

typedef enum JobState { JOB_WAITING, JOB_DECODING, JOB_DONE, JOB_TAKEN } JobState;

typedef struct DecodeJob {
    const void* bytes;
    size_t size;
    uint8_t* pixels;
    int width, height;
    JobState state;
} DecodeJob;

struct ImageDecoder {
    pthread_mutex_t mutex;
    pthread_cond_t changed; /* a job finished, one was taken, or stop */
    pthread_t threads[MAX_THREADS];
    uint32_t thread_count;
    DecodeJob* jobs;
    uint32_t count;
    uint32_t next;  /* the first job that may still be waiting */
    uint32_t taken; /* one past the last job taken: the workers keep within AHEAD of it */
    bool stop;
};

static void decode(DecodeJob* job) {
    int channels = 0;
    job->pixels = stbi_load_from_memory(job->bytes, (int)job->size, &job->width, &job->height, &channels, 4);
}

/* A worker: takes the next waiting job, unless it's too far ahead of the
 * ones taken. It doesn't log (only the main thread does). */
static void* worker_main(void* arg) {
    ImageDecoder* d = arg;
    pthread_mutex_lock(&d->mutex);
    for (;;) {
        while (d->next < d->count && d->jobs[d->next].state != JOB_WAITING) ++d->next;
        if (d->stop || d->next >= d->count) break;
        if (d->next >= d->taken + AHEAD) {
            pthread_cond_wait(&d->changed, &d->mutex);
            continue;
        }
        DecodeJob* job = &d->jobs[d->next++];
        job->state = JOB_DECODING;
        pthread_mutex_unlock(&d->mutex);
        decode(job);
        pthread_mutex_lock(&d->mutex);
        job->state = JOB_DONE;
        pthread_cond_broadcast(&d->changed);
    }
    pthread_mutex_unlock(&d->mutex);
    return NULL;
}

static uint32_t worker_count(void) {
    long cores = 2;
#ifdef _SC_NPROCESSORS_ONLN
    cores = sysconf(_SC_NPROCESSORS_ONLN);
#endif
    /* One core is the main thread's, making textures meanwhile. */
    long n = cores - 1;
    return n < 1 ? 1u : n > MAX_THREADS ? MAX_THREADS : (uint32_t)n;
}

ImageDecoder* image_decoder_start(const void* const* bytes, const size_t* sizes, uint32_t count) {
    ImageDecoder* d = calloc(1, sizeof(*d));
    if (!d) FATAL("Out of memory");
    d->jobs = calloc(count ? count : 1, sizeof(DecodeJob));
    if (!d->jobs) FATAL("Out of memory");
    d->count = count;
    for (uint32_t i = 0; i < count; ++i) d->jobs[i] = (DecodeJob){.bytes = bytes[i], .size = sizes[i]};
    if (pthread_mutex_init(&d->mutex, NULL) != 0 || pthread_cond_init(&d->changed, NULL) != 0) {
        FATAL("Could not create the image decoder's lock");
    }
    uint32_t wanted = count < worker_count() ? count : worker_count();
    for (uint32_t i = 0; i < wanted; ++i) {
        /* Without threads, every image is decoded by image_decoder_take. */
        if (pthread_create(&d->threads[d->thread_count], NULL, worker_main, d) == 0) ++d->thread_count;
    }
    return d;
}

uint8_t* image_decoder_take(ImageDecoder* d, uint32_t i, int* width, int* height) {
    DecodeJob* job = &d->jobs[i];
    pthread_mutex_lock(&d->mutex);
    bool mine = job->state == JOB_WAITING;
    if (mine) job->state = JOB_DECODING; /* no worker got to it yet: decode it here */
    while (!mine && job->state == JOB_DECODING) pthread_cond_wait(&d->changed, &d->mutex);
    pthread_mutex_unlock(&d->mutex);
    if (mine) decode(job);

    pthread_mutex_lock(&d->mutex);
    uint8_t* pixels = job->state == JOB_TAKEN ? NULL : job->pixels;
    job->state = JOB_TAKEN;
    job->pixels = NULL;
    if (i + 1 > d->taken) d->taken = i + 1;
    pthread_cond_broadcast(&d->changed);
    pthread_mutex_unlock(&d->mutex);
    *width = job->width;
    *height = job->height;
    return pixels;
}

void image_decoder_finish(ImageDecoder* d) {
    if (!d) return;
    pthread_mutex_lock(&d->mutex);
    d->stop = true;
    pthread_cond_broadcast(&d->changed);
    pthread_mutex_unlock(&d->mutex);
    for (uint32_t i = 0; i < d->thread_count; ++i) pthread_join(d->threads[i], NULL);
    for (uint32_t i = 0; i < d->count; ++i) stbi_image_free(d->jobs[i].pixels);
    pthread_mutex_destroy(&d->mutex);
    pthread_cond_destroy(&d->changed);
    free(d->jobs);
    free(d);
}
