#ifndef ENGINE_IMAGE_DECODER_H
#define ENGINE_IMAGE_DECODER_H

#include <stddef.h>
#include <stdint.h>

/*
 * Decoding a model's images (PNG, JPEG) on worker threads while the main
 * thread makes textures from the ones already decoded. Decoding is plain CPU
 * work, a few tens of milliseconds for a 2048x2048 image, and each image is
 * independent of the others: a phone has eight cores, and the loader used
 * one.
 *
 * The images are decoded in the order given, which should be the order
 * they'll be asked for, and the workers stay at most a few images ahead of
 * the ones taken, so only a few decoded images (16 MiB each at 2048x2048)
 * wait in memory at a time. An image asked for before a worker got to it
 * is decoded by the caller instead.
 */

typedef struct ImageDecoder ImageDecoder;

/* Starts decoding `count` encoded images. The bytes must stay valid until
 * image_decoder_finish. */
ImageDecoder* image_decoder_start(const void* const* bytes, const size_t* sizes, uint32_t count);

/* Waits for image `i` and hands its RGBA8 pixels over (free them with
 * stbi_image_free), or NULL if it couldn't be decoded. Each image can be
 * taken once. */
uint8_t* image_decoder_take(ImageDecoder* d, uint32_t i, int* width, int* height);

/* Stops the workers and frees what wasn't taken. */
void image_decoder_finish(ImageDecoder* d);

#endif
