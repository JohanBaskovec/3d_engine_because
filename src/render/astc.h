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
 * - how many partitions it has: its texels split into up to four groups,
 *   each with colours of its own, by a pattern chosen from 1024 (a 10-bit
 *   seed, see astc_partition); and the endpoint mode, what the colours are
 *   (here RGB or RGBA, mode 8 or 12, the same for every partition);
 * - the endpoints: two colours per partition, each channel stored in a range
 *   of `endpoint_range` values (6 to 256);
 * - a grid of weights in a range of `weight_range` values (2 to 32), each
 *   placing a texel between its partition's two endpoints. The grid can be
 *   smaller than the block (a 5x5 grid over a 6x6 block): the decoder
 *   interpolates each texel's weight from the four nearest (astc_infill),
 *   so fewer weights leave more bits for finer ones. With two planes, one
 *   channel (here alpha) gets weights of its own.
 *
 * The ranges needn't be powers of two: a range of 3 * 2^n or 5 * 2^n values
 * stores n plain bits per value plus a trit (0..2) or quint (0..4), and five
 * trits are packed in 8 bits (3^5 = 243 <= 256), three quints in 7 (125 <=
 * 128) -- "integer sequence encoding". The endpoints get whatever bits the
 * weights leave: the decoder works out their range from what's left.
 *
 * The encoder (texture_encode.comp) tries a few modes per block and keeps the
 * one that comes closest; texture_compress.c lists them per footprint.
 */

typedef struct AstcMode {
    /* The block's first 17 bits (one partition: mode, count, endpoint mode)
     * or 29 (more: the seed's 10 bits, left 0 here, then the endpoint mode). */
    uint32_t header;
    uint32_t grid_w, grid_h;  /* the weight grid */
    uint32_t partitions;      /* 1 to 4 */
    uint32_t weight_range;    /* values a weight can take */
    uint32_t endpoint_range;  /* values an endpoint channel can take */
    uint32_t weight_bits;     /* bits the weights take */
    bool dual;                /* a second plane of weights, for alpha */
    bool alpha;               /* endpoint mode 12 (RGBA) rather than 8 (RGB) */
} AstcMode;

/* The mode with a `grid_w` x `grid_h` grid of weights (one more per point
 * for alpha with `dual`), each in `weight_range`, and `partitions`
 * partitions. False if no block mode has that grid and range, or it leaves
 * the endpoints too few bits. */
bool astc_mode_make(uint32_t grid_w, uint32_t grid_h, uint32_t partitions, bool alpha, bool dual,
                    uint32_t weight_range, AstcMode* out);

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

/* The stored code whose meaning is nearest `value` (0..255 for an
 * endpoint, 0..64 for a weight); the lower code on a tie. */
uint32_t astc_endpoint_code(uint32_t value, uint32_t range);
uint32_t astc_weight_code(uint32_t value, uint32_t range);

/* Which of `partitions` partitions texel (x, y) of a 2D block is in, for
 * pattern `seed` (0..1023). `small_block`: fewer than 32 texels. */
uint32_t astc_partition(uint32_t seed, uint32_t x, uint32_t y, uint32_t partitions, bool small_block);

/* How texel (x, y) of a `block_w` x `block_h` block takes its weight from a
 * `grid_w` x `grid_h` grid: four grid points (row by row) and their shares in
 * sixteenths, which add up to 16; the weight is (8 + sum of share * grid
 * weight) >> 4. A share of 0 can come with an index past the grid. */
void astc_infill(uint32_t block_w, uint32_t block_h, uint32_t grid_w, uint32_t grid_h, uint32_t x, uint32_t y,
                 uint32_t index[4], uint32_t weight[4]);

/* For a weight grid smaller than its block: the matrix (points x texels,
 * row by row) that turns the weights the texels want into the grid that
 * gives them most closely, by least squares through astc_infill. False if
 * the grid doesn't fit the block. Not thread-safe (static scratch). */
bool astc_decimation_matrix(uint32_t block_w, uint32_t block_h, uint32_t grid_w, uint32_t grid_h, float* out);

/* A block from its stored values: `endpoints` (6 or 8 per partition, each
 * r0 r1 g0 g1 b0 b1 [a0 a1]), and `weights` (one per grid point, row by
 * row; with `dual`, point i's are at 2i and 2i + 1, the second for alpha).
 * `seed` picks the partition pattern when there's more than one. */
void astc_pack(const AstcMode* mode, uint32_t seed, const uint32_t* endpoints, const uint32_t* weights,
               uint8_t out[16]);

/* The texels (RGBA8, row by row) of a `width` x `height` block, as a GPU
 * decodes it to 8 bits per channel (sRGB ones before they're made linear).
 * Covers the LDR endpoint modes 8 and 12 with up to four partitions sharing
 * one, any weight grid, and constant-colour blocks; false for anything else
 * (other endpoint modes, partitions with different ones, HDR). */
bool astc_decode(const uint8_t block[16], uint32_t width, uint32_t height, bool srgb, uint8_t* out);

#endif
