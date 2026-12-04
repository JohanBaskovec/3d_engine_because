// Helpers for the environment-baking compute shaders.

const float PI = 3.14159265359;

// Direction through texel `uv` (0..1, v down) of cube face `face`, following
// the Vulkan cube map convention (faces +X, -X, +Y, -Y, +Z, -Z).
vec3 cube_direction(uint face, vec2 uv) {
    vec2 st = uv * 2.0 - 1.0;
    float s = st.x, t = st.y;
    vec3 d;
    switch (face) {
        case 0u: d = vec3(1.0, -t, -s); break;
        case 1u: d = vec3(-1.0, -t, s); break;
        case 2u: d = vec3(s, 1.0, t); break;
        case 3u: d = vec3(s, -1.0, -t); break;
        case 4u: d = vec3(s, -t, 1.0); break;
        default: d = vec3(-s, -t, -1.0); break;
    }
    return normalize(d);
}

// Low-discrepancy 2D point set: evenly spread samples with no random noise.
float radical_inverse_vdc(uint bits) {
    bits = (bits << 16u) | (bits >> 16u);
    bits = ((bits & 0x55555555u) << 1u) | ((bits & 0xAAAAAAAAu) >> 1u);
    bits = ((bits & 0x33333333u) << 2u) | ((bits & 0xCCCCCCCCu) >> 2u);
    bits = ((bits & 0x0F0F0F0Fu) << 4u) | ((bits & 0xF0F0F0F0u) >> 4u);
    bits = ((bits & 0x00FF00FFu) << 8u) | ((bits & 0xFF00FF00u) >> 8u);
    return float(bits) * 2.3283064365386963e-10;
}

vec2 hammersley(uint i, uint n) { return vec2(float(i) / float(n), radical_inverse_vdc(i)); }

// Rotates a vector from a frame where +Z is the normal into world space.
vec3 tangent_to_world(vec3 v, vec3 n) {
    vec3 up = abs(n.z) < 0.999 ? vec3(0.0, 0.0, 1.0) : vec3(1.0, 0.0, 0.0);
    vec3 t = normalize(cross(up, n));
    vec3 b = cross(n, t);
    return t * v.x + b * v.y + n * v.z;
}

// Picks a microfacet normal with probability proportional to GGX D(h) * NdotH.
vec3 importance_sample_ggx(vec2 xi, vec3 n, float alpha) {
    float phi = 2.0 * PI * xi.x;
    float cos_theta = sqrt((1.0 - xi.y) / (1.0 + (alpha * alpha - 1.0) * xi.y));
    float sin_theta = sqrt(1.0 - cos_theta * cos_theta);
    return tangent_to_world(vec3(cos(phi) * sin_theta, sin(phi) * sin_theta, cos_theta), n);
}

float d_ggx(float n_dot_h, float alpha) {
    float a2 = alpha * alpha;
    float d = n_dot_h * n_dot_h * (a2 - 1.0) + 1.0;
    return a2 / (PI * d * d);
}

// Height-correlated Smith-GGX visibility, including the 1 / (4 NdotL NdotV).
float v_smith_ggx(float n_dot_l, float n_dot_v, float alpha) {
    float a2 = alpha * alpha;
    float denom = n_dot_l * sqrt(n_dot_v * n_dot_v * (1.0 - a2) + a2) + n_dot_v * sqrt(n_dot_l * n_dot_l * (1.0 - a2) + a2);
    return denom > 0.0 ? 0.5 / denom : 0.0;
}

// Which mip of a cube map of `size` to read so that one sample covers the
// solid angle `sample_solid_angle` ("filtered importance sampling", GPU
// Gems 3 ch. 20). Averaging a blurrier mip with few samples gives the same
// result as many samples of the sharp one, without bright speckles.
float lod_for_solid_angle(float sample_solid_angle, float size) {
    float texel_solid_angle = 4.0 * PI / (6.0 * size * size);
    return max(0.5 * log2(sample_solid_angle / texel_solid_angle) + 1.0, 0.0);
}
