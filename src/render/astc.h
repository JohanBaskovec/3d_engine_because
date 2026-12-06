#ifndef ENGINE_ASTC_H
#define ENGINE_ASTC_H

#include <stdbool.h>
#include <stdint.h>

/*
 * ASTC (Adaptive Scalable Texture Compression) on the CPU: choosing the
 * block modes texture_encode.comp writes, and a decoder for those blocks,
 * so the GPU encoder can be checked on a GPU that can't sample ASTC
 * (`--astc-check`) and in the unit tests.
 *
 * Every ASTC block is 128 bits, whatever its footprint (4x4 to 12x12
 * texels): the footprint sets the bit rate, 8 bits per texel at 4x4 down
 * to 0.89 at 12x12. Inside, a block holds
 *
 * - its mode (11 bits): the size of its grid of weights, how finely each
 *   weight is stored, and whether there are two planes of them;
 * - how many partitions it has (texels split into up to four groups, each
 *   with its own colours; here always one) and the endpoint mode, what the
 *   colours are (here RGB or RGBA, mode 8 or 12);
 * - the endpoints: two colours, each channel stored in a range of
 *   `endpoint_range` values (6 to 256);
 * - per texel a weight in a range of `weight_range` values (2 to 32),
 *   which places it between the two endpoints. With two planes, one channel
 *   (here alpha) gets weights of its own.
 *
 * The ranges needn't be powers of two: a range of 3 * 2^n or 5 * 2^n values
 * stores n plain bits per value plus a trit (0..2) or quint (0..4), and five
 * trits are packed in 8 bits (3^5 = 243 <= 256), three quints in 7 (125 <=
 * 128) -- "integer sequence encoding". The endpoints get whatever bits the
 * weights leave: the decoder works out their range from what's left.
 *
 * The encoder's choice (measured on Sponza's textures, see the README):
 *
 *   format          block  plane(s)     weights  endpoints
 *   RGB  (8 bpp)    4x4    one          12       256
 *   RGBA (8 bpp)    4x4    one / two    10 / 4   128 / 48 (per block, best)
 *   RGB  (5.1 bpp)  5x5    one          8        64
 *   RGB  (3.6 bpp)  6x6    one          4        80
 */

typedef struct AstcMode {
    uint32_t header;         /* the block's first 17 bits: mode, one partition, endpoint mode */
    uint32_t weight_range;   /* values a weight can take */
    uint32_t endpoint_range; /* values an endpoint channel can take */
    uint32_t weight_bits;    /* bits the weights take */
    bool dual;               /* a second plane of weights, for alpha */
    bool alpha;              /* endpoint mode 12 (RGBA) rather than 8 (RGB) */
} AstcMode;

/* The mode for a `width` x `height` block with a weight per texel (and one
 * more per texel for alpha with `dual`), each in `weight_range`. False if no
 * block mode has that grid and range, or it leaves the endpoints too few
 * bits. */
bool astc_mode_make(uint32_t width, uint32_t height, bool alpha, bool dual, uint32_t weight_range, AstcMode* out);

/* The weight grid, planes and weight range a block mode (11 bits) gives;
 * false for the reserved ones. */
bool astc_block_mode_decode(uint32_t mode, uint32_t* grid_w, uint32_t* grid_h, bool* dual, uint32_t* weight_range);

/* Bits taken by `count` values in a range of `range` values. */
uint32_t astc_ise_bits(uint32_t count, uint32_t range);

/* Five trits (each 0..2) in 8 bits and back; three quints (0..4) in 7. */
uint32_t astc_trits_pack(const uint32_t t[5]);
void astc_trits_unpack(uint32_t packed, uint32_t t[5]);
uint32_t astc_quints_pack(const uint32_t q[3]);
void astc_quints_unpack(uint32_t packed, uint32_t q[3]);

/* What a stored value means: an endpoint channel 0..255, a weight 0..64. */
uint32_t astc_endpoint_value(uint32_t code, uint32_t range);
uint32_t astc_weight_value(uint32_t code, uint32_t range);

/* A block from its stored values: `endpoints` (6 or 8: r0 r1 g0 g1 b0 b1
 * [a0 a1]) and `weights` (one per texel, row by row; with `dual`, texel
 * i's are at 2i and 2i + 1, the second for alpha). */
void astc_pack(const AstcMode* mode, const uint32_t* endpoints, const uint32_t* weights, uint32_t texels,
               uint8_t out[16]);

/* The texels (RGBA8, row by row) of a `width` x `height` block, as a GPU
 * decodes it to 8 bits per channel (sRGB ones before they're made linear).
 * Covers what the encoder writes and constant-colour blocks; false for
 * anything else (more partitions, other endpoint modes, HDR, a weight grid
 * smaller than the block). */
bool astc_decode(const uint8_t block[16], uint32_t width, uint32_t height, bool srgb, uint8_t* out);

#endif
