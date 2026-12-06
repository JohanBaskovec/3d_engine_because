#include "render/astc.h"

#include <math.h>
#include <string.h>

#include "core/array.h"

/* The ranges a weight or endpoint can be stored in, in the order block modes
 * and the decoder number them: 2^n, 3 * 2^n and 5 * 2^n. Weights use the
 * first twelve. */
static const uint32_t k_ranges[] = {2, 3, 4, 5, 6, 8, 10, 12, 16, 20, 24, 32, 40, 48, 64, 80, 96, 128, 160, 192, 256};

/* A range as plain bits per value plus a trit or a quint. */
static uint32_t range_bits(uint32_t range, bool* trit, bool* quint) {
    *trit = range % 3 == 0;
    *quint = range % 5 == 0;
    uint32_t m = *trit ? range / 3 : *quint ? range / 5 : range, bits = 0;
    while (m > 1) {
        m >>= 1;
        ++bits;
    }
    return bits;
}

uint32_t astc_ise_bits(uint32_t count, uint32_t range) {
    bool trit, quint;
    uint32_t bits = range_bits(range, &trit, &quint) * count;
    /* Five trits in 8 bits, three quints in 7; a group cut short takes
     * only the bits its values need. */
    if (trit) bits += (8 * count + 4) / 5;
    if (quint) bits += (7 * count + 2) / 3;
    return bits;
}

/* --- Trits and quints ----------------------------------------------------- */

/* The packing is the specification's: not a plain base-3 or base-5 number,
 * but one a decoder unpacks with a few bit tests. These are its inverse,
 * worked out case by case (and checked exhaustively in the unit tests). */
uint32_t astc_trits_pack(const uint32_t t[5]) {
    uint32_t c;
    if (t[2] == 2 && t[1] == 2) c = 12 | t[0];
    else if (t[2] == 2) c = t[1] << 4 | t[0] << 2 | 3;
    else c = t[2] << 4 | t[1] << 2 | t[0];
    if (t[3] == 2 && t[4] == 2) return (c >> 2) << 5 | 0x1c | (c & 3);
    if (t[4] == 2) return t[3] << 7 | 3 << 5 | c;
    return t[4] << 7 | t[3] << 5 | c;
}

static uint32_t bits_of(uint32_t v, uint32_t hi, uint32_t lo) {
    return (v >> lo) & ((1u << (hi - lo + 1)) - 1);
}

void astc_trits_unpack(uint32_t p, uint32_t t[5]) {
    uint32_t c;
    if (bits_of(p, 4, 2) == 7) {
        c = bits_of(p, 7, 5) << 2 | bits_of(p, 1, 0);
        t[4] = t[3] = 2;
    } else {
        c = bits_of(p, 4, 0);
        if (bits_of(p, 6, 5) == 3) {
            t[4] = 2;
            t[3] = bits_of(p, 7, 7);
        } else {
            t[4] = bits_of(p, 7, 7);
            t[3] = bits_of(p, 6, 5);
        }
    }
    if (bits_of(c, 1, 0) == 3) {
        t[2] = 2;
        t[1] = bits_of(c, 4, 4);
        t[0] = bits_of(c, 3, 3) << 1 | (bits_of(c, 2, 2) & ~bits_of(c, 3, 3) & 1);
    } else if (bits_of(c, 3, 2) == 3) {
        t[2] = t[1] = 2;
        t[0] = bits_of(c, 1, 0);
    } else {
        t[2] = bits_of(c, 4, 4);
        t[1] = bits_of(c, 3, 2);
        t[0] = bits_of(c, 1, 1) << 1 | (bits_of(c, 0, 0) & ~bits_of(c, 1, 1) & 1);
    }
}

uint32_t astc_quints_pack(const uint32_t q[3]) {
    if (q[1] == 4 && q[0] == 4) return q[2] == 4 ? 7 : ((q[2] >> 1) & 1) << 4 | (q[2] & 1) << 3 | 6;
    uint32_t c = q[1] == 4 ? q[0] << 3 | 5 : q[1] << 3 | q[0];
    if (q[2] == 4) return bits_of(c, 4, 3) << 3 | (~bits_of(c, 2, 1) & 3) << 5 | 6 | bits_of(c, 0, 0);
    return q[2] << 5 | c;
}

void astc_quints_unpack(uint32_t p, uint32_t q[3]) {
    if (bits_of(p, 2, 1) == 3 && bits_of(p, 6, 5) == 0) {
        uint32_t low = bits_of(p, 0, 0);
        q[2] = low << 2 | (bits_of(p, 4, 4) & ~low & 1) << 1 | (bits_of(p, 3, 3) & ~low & 1);
        q[1] = q[0] = 4;
        return;
    }
    uint32_t c;
    if (bits_of(p, 2, 1) == 3) {
        q[2] = 4;
        c = bits_of(p, 4, 3) << 3 | (~bits_of(p, 6, 5) & 3) << 1 | bits_of(p, 0, 0);
    } else {
        q[2] = bits_of(p, 6, 5);
        c = bits_of(p, 4, 0);
    }
    if (bits_of(c, 2, 0) == 5) {
        q[1] = 4;
        q[0] = bits_of(c, 4, 3);
    } else {
        q[1] = bits_of(c, 4, 3);
        q[0] = bits_of(c, 2, 0);
    }
}

/* --- Values ------------------------------------------------------------------ */

/* `code`'s `bits` bits repeated down to fill `width` bits. */
static uint32_t replicate(uint32_t code, uint32_t bits, uint32_t width) {
    uint32_t v = code << (width - bits), r = v;
    for (uint32_t s = bits; s < width; s += bits) r |= v >> s;
    return r & ((1u << width) - 1);
}

/* A trit or quint range doesn't map its values evenly by a formula: the
 * value's low bit decides the top half (mirrored), the trit or quint and the
 * other bits step through the rest, with constants (C, and the bit pattern B)
 * from the specification's table. */
uint32_t astc_endpoint_value(uint32_t code, uint32_t range) {
    bool trit, quint;
    uint32_t b = range_bits(range, &trit, &quint);
    if (!trit && !quint) return replicate(code, b, 8);
    uint32_t d = code >> b, m = code & ((1u << b) - 1);
    uint32_t a = (m & 1) ? 0x1ff : 0;
    uint32_t b1 = (m >> 1) & 1, c1 = (m >> 2) & 1, d1 = (m >> 3) & 1, e1 = (m >> 4) & 1, f1 = (m >> 5) & 1;
    uint32_t c, pattern;
    if (trit) {
        static const uint32_t k_c[7] = {0, 204, 93, 44, 22, 11, 5};
        c = k_c[b];
        pattern = b == 1   ? 0
                  : b == 2 ? b1 << 8 | b1 << 4 | b1 << 2 | b1 << 1
                  : b == 3 ? c1 << 8 | b1 << 7 | c1 << 3 | b1 << 2 | c1 << 1 | b1
                  : b == 4 ? d1 << 8 | c1 << 7 | b1 << 6 | d1 << 2 | c1 << 1 | b1
                  : b == 5 ? e1 << 8 | d1 << 7 | c1 << 6 | b1 << 5 | e1 << 1 | d1
                           : f1 << 8 | e1 << 7 | d1 << 6 | c1 << 5 | b1 << 4 | f1;
    } else {
        static const uint32_t k_c[6] = {0, 113, 54, 26, 13, 6};
        c = k_c[b];
        pattern = b == 1   ? 0
                  : b == 2 ? b1 << 8 | b1 << 3 | b1 << 2
                  : b == 3 ? c1 << 8 | b1 << 7 | c1 << 2 | b1 << 1 | c1
                  : b == 4 ? d1 << 8 | c1 << 7 | b1 << 6 | d1 << 1 | c1
                           : e1 << 8 | d1 << 7 | c1 << 6 | b1 << 5 | e1;
    }
    uint32_t t = (d * c + pattern) ^ a;
    return (a & 0x80) | (t >> 2);
}

uint32_t astc_weight_value(uint32_t code, uint32_t range) {
    bool trit, quint;
    uint32_t b = range_bits(range, &trit, &quint), v;
    if (!trit && !quint) {
        v = replicate(code, b, 6);
    } else if (b == 0) {
        return code * (trit ? 32 : 16); /* 0, 32, 64 or 0, 16, ..., 64 */
    } else {
        uint32_t d = code >> b, m = code & ((1u << b) - 1);
        uint32_t a = (m & 1) ? 0x7f : 0, b1 = (m >> 1) & 1, c1 = (m >> 2) & 1, c, pattern;
        if (trit) {
            c = b == 1 ? 50 : b == 2 ? 23 : 11;
            pattern = b == 1 ? 0 : b == 2 ? b1 << 6 | b1 << 2 | b1 : c1 << 6 | b1 << 5 | c1 << 1 | b1;
        } else {
            c = b == 1 ? 28 : 13;
            pattern = b == 1 ? 0 : b1 << 6 | b1 << 1;
        }
        uint32_t t = (d * c + pattern) ^ a;
        v = (a & 0x20) | (t >> 2);
    }
    return v > 32 ? v + 1 : v; /* 0..63 stretched to 0..64 */
}

/* --- Bits ------------------------------------------------------------------- */

/* A stream of bits in a block: the endpoints run up from bit 17, the weights
 * down from bit 127 (their bits reversed), and they meet in the middle. */
typedef struct BitStream {
    uint8_t* block;
    const uint8_t* read;
    uint32_t pos;
    bool reversed;
} BitStream;

static uint32_t block_bit(const BitStream* s, uint32_t i) {
    return s->reversed ? 127 - i : i;
}

static void put(BitStream* s, uint32_t value, uint32_t count) {
    for (uint32_t j = 0; j < count; ++j, ++s->pos) {
        uint32_t bit = block_bit(s, s->pos);
        if ((value >> j) & 1) s->block[bit >> 3] |= (uint8_t)(1u << (bit & 7));
    }
}

static uint32_t get(BitStream* s, uint32_t count) {
    uint32_t value = 0;
    for (uint32_t j = 0; j < count; ++j, ++s->pos) {
        uint32_t bit = block_bit(s, s->pos);
        value |= (uint32_t)((s->read[bit >> 3] >> (bit & 7)) & 1) << j;
    }
    return value;
}

static uint32_t read_bits(const uint8_t block[16], uint32_t pos, uint32_t count) {
    BitStream s = {.read = block, .pos = pos};
    return get(&s, count);
}

/* Integer sequence encoding: each value's plain bits, with the packed trits
 * (after each value 2, 2, 1, 2, 1 bits of their 8) or quints (3, 2, 2 of 7)
 * between them. A group cut short at the end writes only its values' bits;
 * the trits or quints of the missing ones are 0, which keeps the packed
 * bits that would follow them 0 too. */
static void ise_write(BitStream* s, const uint32_t* values, uint32_t count, uint32_t range) {
    bool trit, quint;
    uint32_t b = range_bits(range, &trit, &quint), mask = (1u << b) - 1;
    uint32_t group = trit ? 5 : quint ? 3 : 1;
    for (uint32_t first = 0; first < count; first += group) {
        uint32_t n = count - first < group ? count - first : group, high[5] = {0}, packed = 0;
        for (uint32_t j = 0; j < n; ++j) high[j] = values[first + j] >> b;
        if (trit) packed = astc_trits_pack(high);
        if (quint) packed = astc_quints_pack(high);
        static const uint32_t k_trit_bits[5] = {2, 2, 1, 2, 1}, k_quint_bits[3] = {3, 2, 2};
        for (uint32_t j = 0; j < n; ++j) {
            put(s, values[first + j] & mask, b);
            uint32_t extra = trit ? k_trit_bits[j] : quint ? k_quint_bits[j] : 0;
            put(s, packed & ((1u << extra) - 1), extra);
            packed >>= extra;
        }
    }
}

static void ise_read(BitStream* s, uint32_t* values, uint32_t count, uint32_t range) {
    bool trit, quint;
    uint32_t b = range_bits(range, &trit, &quint);
    uint32_t group = trit ? 5 : quint ? 3 : 1;
    for (uint32_t first = 0; first < count; first += group) {
        uint32_t n = count - first < group ? count - first : group, packed = 0, shift = 0, high[5] = {0};
        static const uint32_t k_trit_bits[5] = {2, 2, 1, 2, 1}, k_quint_bits[3] = {3, 2, 2};
        for (uint32_t j = 0; j < n; ++j) {
            values[first + j] = get(s, b);
            uint32_t extra = trit ? k_trit_bits[j] : quint ? k_quint_bits[j] : 0;
            packed |= get(s, extra) << shift;
            shift += extra;
        }
        if (trit) astc_trits_unpack(packed, high);
        if (quint) astc_quints_unpack(packed, high);
        for (uint32_t j = 0; j < n; ++j) values[first + j] |= high[j] << b;
    }
}

/* --- Block modes ------------------------------------------------------------ */

bool astc_block_mode_decode(uint32_t mode, uint32_t* grid_w, uint32_t* grid_h, bool* dual, uint32_t* weight_range) {
    /* The weight range is 3 bits R (with a high-precision bit H choosing
     * between the first and last six ranges); the grid size is A and B,
     * whose meaning depends on the layout. D is the second plane. */
    uint32_t r = (mode >> 4) & 1, h = (mode >> 9) & 1, d = (mode >> 10) & 1, a = (mode >> 5) & 3, w = 0, g = 0;
    if (mode & 3) {
        r |= (mode & 3) << 1;
        uint32_t b = (mode >> 7) & 3;
        switch ((mode >> 2) & 3) {
            case 0: w = b + 4, g = a + 2; break;
            case 1: w = b + 8, g = a + 2; break;
            case 2: w = a + 2, g = b + 8; break;
            default:
                b &= 1;
                if (mode & 0x100) w = b + 2, g = a + 2;
                else w = a + 2, g = b + 6;
                break;
        }
    } else {
        r |= ((mode >> 2) & 3) << 1;
        if (((mode >> 2) & 3) == 0) return false; /* void extent and reserved */
        uint32_t b = (mode >> 9) & 3;
        switch ((mode >> 7) & 3) {
            case 0: w = 12, g = a + 2; break;
            case 1: w = a + 2, g = 12; break;
            case 2: w = a + 6, g = b + 6, d = 0, h = 0; break; /* B took D and H's bits */
            default:
                if (((mode >> 5) & 3) >= 2) return false;
                w = ((mode >> 5) & 3) ? 10 : 6;
                g = ((mode >> 5) & 3) ? 6 : 10;
                break;
        }
    }
    uint32_t count = w * g * (d + 1), range = k_ranges[r - 2 + 6 * h];
    uint32_t bits = astc_ise_bits(count, range);
    *grid_w = w;
    *grid_h = g;
    *dual = d != 0;
    *weight_range = range;
    return count <= 64 && bits >= 24 && bits <= 96;
}

/* The endpoints' range: the largest whose `count` values fit in `bits`, as
 * the decoder works it out; 0 if not even 6 values do. */
static uint32_t endpoint_range(uint32_t count, int32_t bits) {
    uint32_t best = 0;
    for (uint32_t i = 4; i < ARRAY_COUNT(k_ranges); ++i) {
        if ((int32_t)astc_ise_bits(count, k_ranges[i]) <= bits) best = k_ranges[i];
    }
    return best;
}

bool astc_mode_make(uint32_t grid_w, uint32_t grid_h, uint32_t partitions, bool alpha, bool dual,
                    uint32_t weight_range, AstcMode* out) {
    uint32_t endpoint_count = (alpha ? 8 : 6) * partitions;
    /* At most 18 endpoint values, and two planes need fewer than four partitions. */
    if (partitions < 1 || partitions > 4 || endpoint_count > 18 || (dual && partitions == 4)) return false;
    for (uint32_t mode = 0; mode < 2048; ++mode) {
        uint32_t w, h, range;
        bool d;
        if (!astc_block_mode_decode(mode, &w, &h, &d, &range) || w != grid_w || h != grid_h || d != dual ||
            range != weight_range) {
            continue;
        }
        memset(out, 0, sizeof(*out));
        out->weight_bits = astc_ise_bits(w * h * (dual ? 2 : 1), range);
        out->endpoint_range = endpoint_range(endpoint_count, 128 - (partitions > 1 ? 29 : 17) - (dual ? 2 : 0) -
                                                                 (int32_t)out->weight_bits);
        if (!out->endpoint_range) return false;
        /* Then the partition count less one (bits 11..12), and the endpoint
         * mode: in bits 13..16 with one partition; with more, the partition
         * pattern's seed takes bits 13..22 (0 here, set per block) and the
         * mode, shared by every partition, sits in 25..28 (bits 23..24 at 0
         * say "all the same"). */
        uint32_t cem = alpha ? 12u : 8u;
        out->header = mode | (partitions - 1) << 11 | (partitions > 1 ? cem << 25 : cem << 13);
        out->grid_w = w;
        out->grid_h = h;
        out->partitions = partitions;
        out->weight_range = range;
        out->dual = dual;
        out->alpha = alpha;
        return true;
    }
    return false;
}

void astc_pack(const AstcMode* mode, uint32_t seed, const uint32_t* endpoints, const uint32_t* weights,
               uint8_t out[16]) {
    memset(out, 0, 16);
    BitStream s = {.block = out};
    bool partitioned = mode->partitions > 1;
    put(&s, mode->header | (partitioned ? (seed & 0x3ff) << 13 : 0), partitioned ? 29 : 17);
    ise_write(&s, endpoints, (mode->alpha ? 8 : 6) * mode->partitions, mode->endpoint_range);
    BitStream w = {.block = out, .reversed = true};
    ise_write(&w, weights, mode->grid_w * mode->grid_h * (mode->dual ? 2 : 1), mode->weight_range);
    if (mode->dual) {
        /* Which channel the second plane is for (3: alpha), just below the weights. */
        BitStream ccs = {.block = out, .pos = 128 - mode->weight_bits - 2};
        put(&ccs, 3, 2);
    }
}

/* --- Partitions and weight grids --------------------------------------------- */

/* The specification's hash: mixes a 32-bit number so that nearby seeds give
 * unrelated patterns. */
static uint32_t hash52(uint32_t v) {
    v ^= v >> 15;
    v *= 0xEEDE0891u;
    v ^= v >> 5;
    v += v << 16;
    v ^= v >> 7;
    v ^= v >> 3;
    v ^= v << 6;
    v ^= v >> 17;
    return v;
}

uint32_t astc_partition(uint32_t seed, uint32_t x, uint32_t y, uint32_t partitions, bool small_block) {
    if (partitions <= 1) return 0;
    /* Small blocks spread their texels out, so the lines below cross them as
     * they would a larger block. */
    if (small_block) x <<= 1, y <<= 1;
    seed += (partitions - 1) * 1024;
    uint32_t r = hash52(seed);
    /* Twelve 4-bit numbers from the hash, squared (biasing them towards 0)
     * and shifted down: the slopes of up to four lines (a z term for 3D
     * textures, unused here); the hash's other bits are their offsets. */
    uint32_t s1 = r & 0xF, s2 = (r >> 4) & 0xF, s3 = (r >> 8) & 0xF, s4 = (r >> 12) & 0xF;
    uint32_t s5 = (r >> 16) & 0xF, s6 = (r >> 20) & 0xF, s7 = (r >> 24) & 0xF, s8 = (r >> 28) & 0xF;
    s1 *= s1, s2 *= s2, s3 *= s3, s4 *= s4, s5 *= s5, s6 *= s6, s7 *= s7, s8 *= s8;
    uint32_t sh1, sh2;
    if (seed & 1) {
        sh1 = (seed & 2) ? 4 : 5;
        sh2 = partitions == 3 ? 6 : 5;
    } else {
        sh1 = partitions == 3 ? 6 : 5;
        sh2 = (seed & 2) ? 4 : 5;
    }
    s1 >>= sh1, s3 >>= sh1, s5 >>= sh1, s7 >>= sh1;
    s2 >>= sh2, s4 >>= sh2, s6 >>= sh2, s8 >>= sh2;
    /* Four sawtooth ramps across the block; the texel goes to the partition
     * whose ramp is highest there (ties to the lower one). */
    uint32_t a = (s1 * x + s2 * y + (r >> 14)) & 0x3F;
    uint32_t b = (s3 * x + s4 * y + (r >> 10)) & 0x3F;
    uint32_t c = partitions >= 3 ? (s5 * x + s6 * y + (r >> 6)) & 0x3F : 0;
    uint32_t d = partitions >= 4 ? (s7 * x + s8 * y + (r >> 2)) & 0x3F : 0;
    if (a >= b && a >= c && a >= d) return 0;
    if (b >= c && b >= d) return 1;
    return c >= d ? 2 : 3;
}

void astc_infill(uint32_t block_w, uint32_t block_h, uint32_t grid_w, uint32_t grid_h, uint32_t x, uint32_t y,
                 uint32_t index[4], uint32_t weight[4]) {
    /* The texel's position on the grid in sixteenths: (block_w - 1) texel
     * steps span (grid_w - 1) grid steps, in fixed point. */
    uint32_t gx = (((1024 + block_w / 2) / (block_w - 1)) * x * (grid_w - 1) + 32) >> 6;
    uint32_t gy = (((1024 + block_h / 2) / (block_h - 1)) * y * (grid_h - 1) + 32) >> 6;
    uint32_t fx = gx & 0xF, fy = gy & 0xF, q = (gx >> 4) + (gy >> 4) * grid_w;
    /* Bilinear, in sixteenths that always add up to 16. */
    weight[3] = (fx * fy + 8) >> 4;
    weight[1] = fx - weight[3];
    weight[2] = fy - weight[3];
    weight[0] = 16 - fx - fy + weight[3];
    index[0] = q;
    index[1] = q + 1;
    index[2] = q + grid_w;
    index[3] = q + grid_w + 1;
}

uint32_t astc_endpoint_code(uint32_t value, uint32_t range) {
    uint32_t best = 0, best_error = ~0u;
    for (uint32_t code = 0; code < range; ++code) {
        uint32_t v = astc_endpoint_value(code, range), error = v > value ? v - value : value - v;
        if (error < best_error) best = code, best_error = error;
    }
    return best;
}

uint32_t astc_weight_code(uint32_t value, uint32_t range) {
    uint32_t best = 0, best_error = ~0u;
    for (uint32_t code = 0; code < range; ++code) {
        uint32_t v = astc_weight_value(code, range), error = v > value ? v - value : value - v;
        if (error < best_error) best = code, best_error = error;
    }
    return best;
}

bool astc_decimation_matrix(uint32_t block_w, uint32_t block_h, uint32_t grid_w, uint32_t grid_h, float* out) {
    uint32_t texels = block_w * block_h, points = grid_w * grid_h;
    if (texels > 144 || points > 64 || grid_w > block_w || grid_h > block_h) return false;
    /* M (texels x points): each texel's shares of the grid points, 0..1. */
    static double m[144][64];
    memset(m, 0, sizeof(m));
    for (uint32_t t = 0; t < texels; ++t) {
        uint32_t index[4], share[4];
        astc_infill(block_w, block_h, grid_w, grid_h, t % block_w, t / block_w, index, share);
        for (uint32_t k = 0; k < 4; ++k) {
            if (share[k]) m[t][index[k]] += share[k] / 16.0;
        }
    }
    /* The grid that best fits weights w (least squares) solves
     * (M^T M) g = M^T w: g = (M^T M)^-1 M^T w. Invert M^T M (points x
     * points, symmetric and positive definite as every point has a share in
     * some texel) by Gauss-Jordan elimination beside the identity. */
    static double a[64][128];
    for (uint32_t i = 0; i < points; ++i) {
        for (uint32_t j = 0; j < points; ++j) {
            double sum = 0.0;
            for (uint32_t t = 0; t < texels; ++t) sum += m[t][i] * m[t][j];
            a[i][j] = sum;
            a[i][points + j] = i == j ? 1.0 : 0.0;
        }
    }
    for (uint32_t c = 0; c < points; ++c) {
        uint32_t pivot = c;
        for (uint32_t r = c + 1; r < points; ++r) {
            if (fabs(a[r][c]) > fabs(a[pivot][c])) pivot = r;
        }
        if (fabs(a[pivot][c]) < 1e-12) return false;
        for (uint32_t j = 0; j < 2 * points; ++j) {
            double t = a[c][j];
            a[c][j] = a[pivot][j];
            a[pivot][j] = t;
        }
        double inv = 1.0 / a[c][c];
        for (uint32_t j = 0; j < 2 * points; ++j) a[c][j] *= inv;
        for (uint32_t r = 0; r < points; ++r) {
            if (r == c || a[r][c] == 0.0) continue;
            double f = a[r][c];
            for (uint32_t j = 0; j < 2 * points; ++j) a[r][j] -= f * a[c][j];
        }
    }
    for (uint32_t q = 0; q < points; ++q) {
        for (uint32_t t = 0; t < texels; ++t) {
            double sum = 0.0;
            for (uint32_t j = 0; j < points; ++j) sum += a[q][points + j] * m[t][j];
            out[q * texels + t] = (float)sum;
        }
    }
    return true;
}

/* --- Decoding ----------------------------------------------------------------- */

/* A partition's two endpoints from its stored values (as in the block). */
static void decode_endpoints(const uint32_t* v, uint32_t range, bool alpha, uint32_t e0[4], uint32_t e1[4]) {
    for (uint32_t c = 0; c < 4; ++c) {
        bool stored = c < 3 || alpha;
        e0[c] = stored ? astc_endpoint_value(v[2 * c], range) : 255;
        e1[c] = stored ? astc_endpoint_value(v[2 * c + 1], range) : 255;
    }
    /* Endpoints stored in decreasing order of brightness mean "blue
     * contraction": swap them, and read red and green as halfway to blue
     * (more precision for colours near grey). The encoder never asks for it,
     * but a decoder must follow it. */
    if (e0[0] + e0[1] + e0[2] > e1[0] + e1[1] + e1[2]) {
        for (uint32_t c = 0; c < 4; ++c) {
            uint32_t t = e0[c];
            e0[c] = e1[c];
            e1[c] = t;
        }
        e0[0] = (e0[0] + e0[2]) >> 1, e0[1] = (e0[1] + e0[2]) >> 1;
        e1[0] = (e1[0] + e1[2]) >> 1, e1[1] = (e1[1] + e1[2]) >> 1;
    }
}

bool astc_decode(const uint8_t block[16], uint32_t width, uint32_t height, bool srgb, uint8_t* out) {
    uint32_t texels = width * height;
    uint32_t mode = read_bits(block, 0, 11);
    if ((mode & 0x1ff) == 0x1fc) {
        /* A constant-colour block: four 16-bit channels in its second half. */
        if (mode & 0x200) return false; /* HDR */
        for (uint32_t i = 0; i < texels; ++i) {
            for (uint32_t c = 0; c < 4; ++c) out[i * 4 + c] = (uint8_t)(read_bits(block, 64 + 16 * c, 16) >> 8);
        }
        return true;
    }
    uint32_t grid_w, grid_h, weight_range;
    bool dual;
    if (width < 2 || height < 2 || texels > 144 ||
        !astc_block_mode_decode(mode, &grid_w, &grid_h, &dual, &weight_range) || grid_w > width ||
        grid_h > height) {
        return false;
    }
    uint32_t partitions = read_bits(block, 11, 2) + 1, seed = 0, cem;
    if (partitions == 1) {
        cem = read_bits(block, 13, 4);
    } else {
        /* Only partitions sharing one endpoint mode (the low two bits 0). */
        uint32_t field = read_bits(block, 23, 6);
        if (field & 3) return false;
        cem = field >> 2;
        seed = read_bits(block, 13, 10);
    }
    if ((cem != 8 && cem != 12) || (dual && partitions == 4)) return false;
    uint32_t grid = grid_w * grid_h, weight_count = grid * (dual ? 2 : 1);
    uint32_t weight_bits = astc_ise_bits(weight_count, weight_range);
    uint32_t per_partition = cem == 12 ? 8 : 6, endpoint_count = per_partition * partitions;
    uint32_t start = partitions == 1 ? 17 : 29;
    uint32_t range = endpoint_range(endpoint_count, 128 - (int32_t)start - (dual ? 2 : 0) - (int32_t)weight_bits);
    if (!range || endpoint_count > 18) return false;

    uint32_t v[18], weights[64];
    BitStream s = {.read = block, .pos = start};
    ise_read(&s, v, endpoint_count, range);
    BitStream w = {.read = block, .reversed = true};
    ise_read(&w, weights, weight_count, weight_range);
    for (uint32_t i = 0; i < weight_count; ++i) weights[i] = astc_weight_value(weights[i], weight_range);
    uint32_t plane2 = dual ? read_bits(block, 128 - weight_bits - 2, 2) : 4;

    uint32_t e0[4][4], e1[4][4];
    for (uint32_t p = 0; p < partitions; ++p) {
        decode_endpoints(v + p * per_partition, range, cem == 12, e0[p], e1[p]);
    }
    for (uint32_t y = 0; y < height; ++y) {
        for (uint32_t x = 0; x < width; ++x) {
            uint32_t i = y * width + x, p = astc_partition(seed, x, y, partitions, texels < 32);
            /* The texel's weights, from the grid's four nearest (each plane). */
            uint32_t index[4], share[4], plane_weight[2] = {0, 0};
            astc_infill(width, height, grid_w, grid_h, x, y, index, share);
            for (uint32_t plane = 0; plane < (dual ? 2u : 1u); ++plane) {
                uint32_t sum = 8;
                for (uint32_t k = 0; k < 4; ++k) {
                    if (share[k] && index[k] < grid) sum += weights[index[k] * (dual ? 2 : 1) + plane] * share[k];
                }
                plane_weight[plane] = sum >> 4;
            }
            for (uint32_t c = 0; c < 4; ++c) {
                /* Interpolation is on 16-bit values: sRGB colour widened
                 * with a half step below (e * 256 + 128), everything else to
                 * the full range (e * 257). The result's top 8 bits are what's
                 * read. */
                bool widen_srgb = srgb && c < 3;
                uint32_t a = widen_srgb ? e0[p][c] << 8 | 0x80 : e0[p][c] * 257;
                uint32_t b = widen_srgb ? e1[p][c] << 8 | 0x80 : e1[p][c] * 257;
                uint32_t weight = c == plane2 ? plane_weight[1] : plane_weight[0];
                out[i * 4 + c] = (uint8_t)(((a * (64 - weight) + b * weight + 32) >> 6) >> 8);
            }
        }
    }
    return true;
}
