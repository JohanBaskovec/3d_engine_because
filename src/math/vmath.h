#ifndef ENGINE_VMATH_H
#define ENGINE_VMATH_H

/*
 * Small header-only vector/matrix library.
 *
 * Conventions (chosen to match GLSL and Vulkan):
 *   - Right-handed world space, +Y up, camera looks down -Z.
 *   - Matrices are column-major: element (row r, column c) is m[c * 4 + r].
 *     This is the layout GLSL expects, so a Mat4 can be memcpy'd to the GPU.
 *   - Vectors are column vectors: transformed = M * v.
 *   - Projection targets Vulkan clip space: depth in [0, 1] and Y pointing
 *     down in framebuffer space (the projection flips Y so +Y is up on screen).
 */

#include <math.h>
#include <stdint.h>
#include <stdbool.h>

#ifndef VM_PI
#define VM_PI 3.14159265358979323846f
#endif

typedef struct Vec2 { float x, y; } Vec2;
typedef struct Vec3 { float x, y, z; } Vec3;
typedef struct Vec4 { float x, y, z, w; } Vec4;
typedef struct Mat4 { float m[16]; } Mat4;

static inline float vm_radians(float degrees) { return degrees * (VM_PI / 180.0f); }

/* ---- Vec3 -------------------------------------------------------------- */

static inline Vec3 vec3(float x, float y, float z) { return (Vec3){x, y, z}; }
static inline Vec3 vec3_add(Vec3 a, Vec3 b) { return (Vec3){a.x + b.x, a.y + b.y, a.z + b.z}; }
static inline Vec3 vec3_sub(Vec3 a, Vec3 b) { return (Vec3){a.x - b.x, a.y - b.y, a.z - b.z}; }
static inline Vec3 vec3_scale(Vec3 v, float s) { return (Vec3){v.x * s, v.y * s, v.z * s}; }
static inline Vec3 vec3_neg(Vec3 v) { return (Vec3){-v.x, -v.y, -v.z}; }
static inline float vec3_dot(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
static inline float vec3_length(Vec3 v) { return sqrtf(vec3_dot(v, v)); }

static inline Vec3 vec3_cross(Vec3 a, Vec3 b) {
    return (Vec3){a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}

static inline Vec3 vec3_normalize(Vec3 v) {
    float len = vec3_length(v);
    return len > 0.0f ? vec3_scale(v, 1.0f / len) : v;
}

/* ---- Vec4 -------------------------------------------------------------- */

static inline Vec4 vec4(float x, float y, float z, float w) { return (Vec4){x, y, z, w}; }
static inline Vec4 vec4_from_vec3(Vec3 v, float w) { return (Vec4){v.x, v.y, v.z, w}; }

/* ---- Mat4 -------------------------------------------------------------- */

#define MAT4_AT(mat, row, col) ((mat).m[(col) * 4 + (row)])

static inline Mat4 mat4_identity(void) {
    Mat4 r = {{0}};
    r.m[0] = r.m[5] = r.m[10] = r.m[15] = 1.0f;
    return r;
}

/* Returns a * b (apply b first, then a). */
static inline Mat4 mat4_mul(Mat4 a, Mat4 b) {
    Mat4 r;
    for (int col = 0; col < 4; ++col) {
        for (int row = 0; row < 4; ++row) {
            float sum = 0.0f;
            for (int k = 0; k < 4; ++k) sum += MAT4_AT(a, row, k) * MAT4_AT(b, k, col);
            MAT4_AT(r, row, col) = sum;
        }
    }
    return r;
}

static inline Vec4 mat4_mul_vec4(Mat4 m, Vec4 v) {
    return (Vec4){
        MAT4_AT(m, 0, 0) * v.x + MAT4_AT(m, 0, 1) * v.y + MAT4_AT(m, 0, 2) * v.z + MAT4_AT(m, 0, 3) * v.w,
        MAT4_AT(m, 1, 0) * v.x + MAT4_AT(m, 1, 1) * v.y + MAT4_AT(m, 1, 2) * v.z + MAT4_AT(m, 1, 3) * v.w,
        MAT4_AT(m, 2, 0) * v.x + MAT4_AT(m, 2, 1) * v.y + MAT4_AT(m, 2, 2) * v.z + MAT4_AT(m, 2, 3) * v.w,
        MAT4_AT(m, 3, 0) * v.x + MAT4_AT(m, 3, 1) * v.y + MAT4_AT(m, 3, 2) * v.z + MAT4_AT(m, 3, 3) * v.w,
    };
}

static inline Mat4 mat4_translate(Vec3 t) {
    Mat4 r = mat4_identity();
    MAT4_AT(r, 0, 3) = t.x;
    MAT4_AT(r, 1, 3) = t.y;
    MAT4_AT(r, 2, 3) = t.z;
    return r;
}

static inline Mat4 mat4_scale(Vec3 s) {
    Mat4 r = mat4_identity();
    MAT4_AT(r, 0, 0) = s.x;
    MAT4_AT(r, 1, 1) = s.y;
    MAT4_AT(r, 2, 2) = s.z;
    return r;
}

/* Rotation of `angle` radians around `axis` (right-hand rule). */
static inline Mat4 mat4_rotate(Vec3 axis, float angle) {
    Vec3 a = vec3_normalize(axis);
    float c = cosf(angle), s = sinf(angle), t = 1.0f - c;
    Mat4 r = mat4_identity();
    MAT4_AT(r, 0, 0) = t * a.x * a.x + c;
    MAT4_AT(r, 0, 1) = t * a.x * a.y - s * a.z;
    MAT4_AT(r, 0, 2) = t * a.x * a.z + s * a.y;
    MAT4_AT(r, 1, 0) = t * a.x * a.y + s * a.z;
    MAT4_AT(r, 1, 1) = t * a.y * a.y + c;
    MAT4_AT(r, 1, 2) = t * a.y * a.z - s * a.x;
    MAT4_AT(r, 2, 0) = t * a.x * a.z - s * a.y;
    MAT4_AT(r, 2, 1) = t * a.y * a.z + s * a.x;
    MAT4_AT(r, 2, 2) = t * a.z * a.z + c;
    return r;
}

/* Perspective projection for Vulkan: right-handed view space, depth [0, 1],
 * Y flipped so that +Y in view space is up on screen. */
static inline Mat4 mat4_perspective(float fovy_radians, float aspect, float near_z, float far_z) {
    float f = 1.0f / tanf(fovy_radians * 0.5f);
    Mat4 r = {{0}};
    MAT4_AT(r, 0, 0) = f / aspect;
    MAT4_AT(r, 1, 1) = -f;
    MAT4_AT(r, 2, 2) = far_z / (near_z - far_z);
    MAT4_AT(r, 2, 3) = (near_z * far_z) / (near_z - far_z);
    MAT4_AT(r, 3, 2) = -1.0f;
    return r;
}

/* Orthographic projection of the view-space box [left, right] x [bottom, top]
 * x [-near_z, -far_z] (the camera looks down -Z) to Vulkan clip space, with Y
 * flipped like mat4_perspective so winding stays the same. */
static inline Mat4 mat4_ortho(float left, float right, float bottom, float top, float near_z, float far_z) {
    Mat4 r = mat4_identity();
    MAT4_AT(r, 0, 0) = 2.0f / (right - left);
    MAT4_AT(r, 0, 3) = -(right + left) / (right - left);
    MAT4_AT(r, 1, 1) = -2.0f / (top - bottom);
    MAT4_AT(r, 1, 3) = (top + bottom) / (top - bottom);
    MAT4_AT(r, 2, 2) = -1.0f / (far_z - near_z);
    MAT4_AT(r, 2, 3) = -near_z / (far_z - near_z);
    return r;
}

/* View matrix for a camera at `eye` looking at `target`. */
static inline Mat4 mat4_look_at(Vec3 eye, Vec3 target, Vec3 up) {
    Vec3 f = vec3_normalize(vec3_sub(target, eye));
    Vec3 s = vec3_normalize(vec3_cross(f, up));
    Vec3 u = vec3_cross(s, f);
    Mat4 r = mat4_identity();
    MAT4_AT(r, 0, 0) = s.x;  MAT4_AT(r, 0, 1) = s.y;  MAT4_AT(r, 0, 2) = s.z;
    MAT4_AT(r, 1, 0) = u.x;  MAT4_AT(r, 1, 1) = u.y;  MAT4_AT(r, 1, 2) = u.z;
    MAT4_AT(r, 2, 0) = -f.x; MAT4_AT(r, 2, 1) = -f.y; MAT4_AT(r, 2, 2) = -f.z;
    MAT4_AT(r, 0, 3) = -vec3_dot(s, eye);
    MAT4_AT(r, 1, 3) = -vec3_dot(u, eye);
    MAT4_AT(r, 2, 3) = vec3_dot(f, eye);
    return r;
}

/* General inverse (cofactors over the determinant); the identity if `m` has
 * none. The storage order doesn't matter: the inverse of the transpose is the
 * transpose of the inverse. For undoing a projection, e.g. from the screen
 * and a depth back to the world. */
static inline Mat4 mat4_inverse(Mat4 m) {
    const float* a = m.m;
    float inv[16];
    inv[0] = a[5] * a[10] * a[15] - a[5] * a[11] * a[14] - a[9] * a[6] * a[15] + a[9] * a[7] * a[14] +
             a[13] * a[6] * a[11] - a[13] * a[7] * a[10];
    inv[4] = -a[4] * a[10] * a[15] + a[4] * a[11] * a[14] + a[8] * a[6] * a[15] - a[8] * a[7] * a[14] -
             a[12] * a[6] * a[11] + a[12] * a[7] * a[10];
    inv[8] = a[4] * a[9] * a[15] - a[4] * a[11] * a[13] - a[8] * a[5] * a[15] + a[8] * a[7] * a[13] +
             a[12] * a[5] * a[11] - a[12] * a[7] * a[9];
    inv[12] = -a[4] * a[9] * a[14] + a[4] * a[10] * a[13] + a[8] * a[5] * a[14] - a[8] * a[6] * a[13] -
              a[12] * a[5] * a[10] + a[12] * a[6] * a[9];
    inv[1] = -a[1] * a[10] * a[15] + a[1] * a[11] * a[14] + a[9] * a[2] * a[15] - a[9] * a[3] * a[14] -
             a[13] * a[2] * a[11] + a[13] * a[3] * a[10];
    inv[5] = a[0] * a[10] * a[15] - a[0] * a[11] * a[14] - a[8] * a[2] * a[15] + a[8] * a[3] * a[14] +
             a[12] * a[2] * a[11] - a[12] * a[3] * a[10];
    inv[9] = -a[0] * a[9] * a[15] + a[0] * a[11] * a[13] + a[8] * a[1] * a[15] - a[8] * a[3] * a[13] -
             a[12] * a[1] * a[11] + a[12] * a[3] * a[9];
    inv[13] = a[0] * a[9] * a[14] - a[0] * a[10] * a[13] - a[8] * a[1] * a[14] + a[8] * a[2] * a[13] +
              a[12] * a[1] * a[10] - a[12] * a[2] * a[9];
    inv[2] = a[1] * a[6] * a[15] - a[1] * a[7] * a[14] - a[5] * a[2] * a[15] + a[5] * a[3] * a[14] +
             a[13] * a[2] * a[7] - a[13] * a[3] * a[6];
    inv[6] = -a[0] * a[6] * a[15] + a[0] * a[7] * a[14] + a[4] * a[2] * a[15] - a[4] * a[3] * a[14] -
             a[12] * a[2] * a[7] + a[12] * a[3] * a[6];
    inv[10] = a[0] * a[5] * a[15] - a[0] * a[7] * a[13] - a[4] * a[1] * a[15] + a[4] * a[3] * a[13] +
              a[12] * a[1] * a[7] - a[12] * a[3] * a[5];
    inv[14] = -a[0] * a[5] * a[14] + a[0] * a[6] * a[13] + a[4] * a[1] * a[14] - a[4] * a[2] * a[13] -
              a[12] * a[1] * a[6] + a[12] * a[2] * a[5];
    inv[3] = -a[1] * a[6] * a[11] + a[1] * a[7] * a[10] + a[5] * a[2] * a[11] - a[5] * a[3] * a[10] -
             a[9] * a[2] * a[7] + a[9] * a[3] * a[6];
    inv[7] = a[0] * a[6] * a[11] - a[0] * a[7] * a[10] - a[4] * a[2] * a[11] + a[4] * a[3] * a[10] +
             a[8] * a[2] * a[7] - a[8] * a[3] * a[6];
    inv[11] = -a[0] * a[5] * a[11] + a[0] * a[7] * a[9] + a[4] * a[1] * a[11] - a[4] * a[3] * a[9] -
              a[8] * a[1] * a[7] + a[8] * a[3] * a[5];
    inv[15] = a[0] * a[5] * a[10] - a[0] * a[6] * a[9] - a[4] * a[1] * a[10] + a[4] * a[2] * a[9] +
              a[8] * a[1] * a[6] - a[8] * a[2] * a[5];
    float det = a[0] * inv[0] + a[1] * inv[4] + a[2] * inv[8] + a[3] * inv[12];
    if (det == 0.0f) return mat4_identity();
    Mat4 r;
    for (int i = 0; i < 16; ++i) r.m[i] = inv[i] / det;
    return r;
}

/* The Halton sequence: point `index` (from 1) of a sequence in 0..1 that
 * fills the range evenly however many points are taken, by writing the
 * index in `base` and mirroring its digits after the point (base 2: 1 ->
 * 0.1 = 1/2, 2 -> 0.01 = 1/4, 3 -> 0.11 = 3/4...). Two bases (2 and 3) give
 * evenly spread 2D points. */
static inline float vm_halton(uint32_t index, uint32_t base) {
    float f = 1.0f, result = 0.0f;
    while (index > 0) {
        f /= (float)base;
        result += f * (float)(index % base);
        index /= base;
    }
    return result;
}

/* Matrix for transforming normals: inverse-transpose of the upper-left 3x3,
 * stored in a Mat4 (the 4th row/column are identity). Correct under
 * non-uniform scaling, unlike using the model matrix directly. */
static inline Mat4 mat4_normal_matrix(Mat4 m) {
    Vec3 r0 = {MAT4_AT(m, 0, 0), MAT4_AT(m, 0, 1), MAT4_AT(m, 0, 2)};
    Vec3 r1 = {MAT4_AT(m, 1, 0), MAT4_AT(m, 1, 1), MAT4_AT(m, 1, 2)};
    Vec3 r2 = {MAT4_AT(m, 2, 0), MAT4_AT(m, 2, 1), MAT4_AT(m, 2, 2)};
    /* The rows of the cofactor matrix are cross products of the other rows;
     * inverse-transpose = cofactor / determinant. */
    Vec3 c0 = vec3_cross(r1, r2);
    Vec3 c1 = vec3_cross(r2, r0);
    Vec3 c2 = vec3_cross(r0, r1);
    float det = vec3_dot(r0, c0);
    float inv_det = det != 0.0f ? 1.0f / det : 0.0f;
    Mat4 r = mat4_identity();
    MAT4_AT(r, 0, 0) = c0.x * inv_det; MAT4_AT(r, 0, 1) = c0.y * inv_det; MAT4_AT(r, 0, 2) = c0.z * inv_det;
    MAT4_AT(r, 1, 0) = c1.x * inv_det; MAT4_AT(r, 1, 1) = c1.y * inv_det; MAT4_AT(r, 1, 2) = c1.z * inv_det;
    MAT4_AT(r, 2, 0) = c2.x * inv_det; MAT4_AT(r, 2, 1) = c2.y * inv_det; MAT4_AT(r, 2, 2) = c2.z * inv_det;
    return r;
}

/* Axis-aligned box around a box transformed by `m`. */
static inline void aabb_transform(Mat4 m, Vec3 local_min, Vec3 local_max, Vec3* out_min, Vec3* out_max) {
    /* Transform the centre, and grow the half-extents by the absolute
     * values of the matrix (Arvo's method): exact for the box's corners. */
    Vec3 c = vec3_scale(vec3_add(local_min, local_max), 0.5f);
    Vec3 e = vec3_scale(vec3_sub(local_max, local_min), 0.5f);
    float in_c[3] = {c.x, c.y, c.z}, in_e[3] = {e.x, e.y, e.z};
    float out_c[3], out_e[3];
    for (int row = 0; row < 3; ++row) {
        out_c[row] = MAT4_AT(m, row, 3);
        out_e[row] = 0.0f;
        for (int col = 0; col < 3; ++col) {
            out_c[row] += MAT4_AT(m, row, col) * in_c[col];
            out_e[row] += fabsf(MAT4_AT(m, row, col)) * in_e[col];
        }
    }
    *out_min = vec3(out_c[0] - out_e[0], out_c[1] - out_e[1], out_c[2] - out_e[2]);
    *out_max = vec3(out_c[0] + out_e[0], out_c[1] + out_e[1], out_c[2] + out_e[2]);
}

/* ---------------------------------------------------------------------------
 * Quaternions, stored in a Vec4 as (x, y, z, w) like glTF: a rotation by
 * angle a around unit axis n is (n * sin(a/2), cos(a/2)).
 * ------------------------------------------------------------------------- */

static inline float vec4_dot(Vec4 a, Vec4 b) { return a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w; }

static inline Vec4 quat_normalize(Vec4 q) {
    float len = sqrtf(vec4_dot(q, q));
    if (len <= 0.0f) return (Vec4){0.0f, 0.0f, 0.0f, 1.0f};
    return (Vec4){q.x / len, q.y / len, q.z / len, q.w / len};
}

/* a * b: the rotation b, then a (as matrices: A * B). */
static inline Vec4 quat_mul(Vec4 a, Vec4 b) {
    return (Vec4){a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y, a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
                  a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w, a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z};
}

/* The opposite rotation, for a unit quaternion. */
static inline Vec4 quat_conjugate(Vec4 q) { return (Vec4){-q.x, -q.y, -q.z, q.w}; }

/* Spherical interpolation along the shorter arc (q and -q are the same
 * rotation). Falls back to normalized lerp when the two are nearly equal. */
static inline Vec4 quat_slerp(Vec4 a, Vec4 b, float t) {
    float d = vec4_dot(a, b);
    if (d < 0.0f) {
        b = (Vec4){-b.x, -b.y, -b.z, -b.w};
        d = -d;
    }
    float wa = 1.0f - t, wb = t;
    if (d < 0.9995f) {
        float angle = acosf(d);
        float s = sinf(angle);
        wa = sinf(wa * angle) / s;
        wb = sinf(wb * angle) / s;
    }
    return quat_normalize((Vec4){a.x * wa + b.x * wb, a.y * wa + b.y * wb, a.z * wa + b.z * wb, a.w * wa + b.w * wb});
}

/* translate * rotate * scale, the order glTF composes node transforms in. */
static inline Mat4 mat4_from_trs(Vec3 t, Vec4 q, Vec3 s) {
    float x = q.x, y = q.y, z = q.z, w = q.w;
    Mat4 m = mat4_identity();
    MAT4_AT(m, 0, 0) = (1.0f - 2.0f * (y * y + z * z)) * s.x;
    MAT4_AT(m, 1, 0) = (2.0f * (x * y + z * w)) * s.x;
    MAT4_AT(m, 2, 0) = (2.0f * (x * z - y * w)) * s.x;
    MAT4_AT(m, 0, 1) = (2.0f * (x * y - z * w)) * s.y;
    MAT4_AT(m, 1, 1) = (1.0f - 2.0f * (x * x + z * z)) * s.y;
    MAT4_AT(m, 2, 1) = (2.0f * (y * z + x * w)) * s.y;
    MAT4_AT(m, 0, 2) = (2.0f * (x * z + y * w)) * s.z;
    MAT4_AT(m, 1, 2) = (2.0f * (y * z - x * w)) * s.z;
    MAT4_AT(m, 2, 2) = (1.0f - 2.0f * (x * x + y * y)) * s.z;
    MAT4_AT(m, 0, 3) = t.x;
    MAT4_AT(m, 1, 3) = t.y;
    MAT4_AT(m, 2, 3) = t.z;
    return m;
}

/* The six planes of the frustum a view-projection matrix sees (Gribb &
 * Hartmann): a clip-space point is inside when -w <= x, y <= w and
 * 0 <= z <= w, and each of those inequalities is a plane in world space. */
static inline void frustum_planes(Mat4 vp, Vec4 out[6]) {
    Vec4 row[4];
    for (int i = 0; i < 4; ++i) {
        row[i] = vec4(MAT4_AT(vp, i, 0), MAT4_AT(vp, i, 1), MAT4_AT(vp, i, 2), MAT4_AT(vp, i, 3));
    }
    for (int i = 0; i < 2; ++i) { /* x, y: w + row >= 0 and w - row >= 0 */
        out[2 * i] = vec4(row[3].x + row[i].x, row[3].y + row[i].y, row[3].z + row[i].z, row[3].w + row[i].w);
        out[2 * i + 1] = vec4(row[3].x - row[i].x, row[3].y - row[i].y, row[3].z - row[i].z, row[3].w - row[i].w);
    }
    out[4] = row[2]; /* near: z >= 0 */
    out[5] = vec4(row[3].x - row[2].x, row[3].y - row[2].y, row[3].z - row[2].z, row[3].w - row[2].w); /* far */
}

/* False when the box is entirely outside one of the planes: test the
 * corner furthest along the plane's normal. Boxes that straddle a corner
 * of the frustum can pass while being outside; that only costs a draw. */
static inline bool box_visible(const Vec4 planes[6], Vec3 lo, Vec3 hi) {
    for (int i = 0; i < 6; ++i) {
        Vec4 p = planes[i];
        float x = p.x >= 0.0f ? hi.x : lo.x;
        float y = p.y >= 0.0f ? hi.y : lo.y;
        float z = p.z >= 0.0f ? hi.z : lo.z;
        if (p.x * x + p.y * y + p.z * z + p.w < 0.0f) return false;
    }
    return true;
}


#endif
