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

#endif
