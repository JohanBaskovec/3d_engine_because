// Light scattered by a small volume of air or smoke at a point, from the sun,
// the lights and the sky, each dimmed by its shadow map. Shared by the fog's
// march (fog.comp: once per step) and the particles (particles.comp: once
// per particle). Needs scene.glsl.
//
// How much of a light heading one way is scattered towards the camera
// depends on the angle between them: the Henyey-Greenstein phase function
// with anisotropy g (> 0 scatters mostly forwards, so looking towards the sun
// the haze glows; 0 scatters evenly every way).

const float PI = 3.14159265359;

// Whether the point and spot lights' shadow maps are looked up (a
// specialization constant, so off compiles that code out): the fog's march
// leaves them out on the medium preset, where one lookup per light per step
// costs too much.
layout(constant_id = 0) const bool VOLUME_LIGHT_SHADOWS = true;
// Air the sun can't reach is often under something (a roof, an arcade) that
// hides most of the sky too; we can't tell how much, so in the sun's shadow the
// sky's share drops to a third.
const float SHADED_SKY = 0.33;

// Fraction of light travelling along one direction that is scattered into
// a direction at angle theta from it, per unit solid angle.
float henyey_greenstein(float cos_theta, float g) {
    float g2 = g * g;
    float denom = 1.0 + g2 - 2.0 * g * cos_theta;
    return (1.0 - g2) / (4.0 * PI * denom * sqrt(denom));
}

// How much sunlight reaches `p`, at `view_depth` from the camera: one
// hardware 2x2 comparison in the cascade covering it. No filtering beyond
// that: the steps' offsets and the upsample's average soften the edges.
float sun_visibility(vec3 p, float view_depth) {
    int count = int(scene.shadow.x);
    int c = 0;
    while (c < count && view_depth > scene.cascade_splits[c]) ++c;
    if (c == count) return 1.0; // no shadow map here (or none at all)
    vec4 s = scene.cascade_view_proj[c] * vec4(p, 1.0);
    return texture(shadow_map, vec4(s.xy * 0.5 + 0.5, float(c), min(s.z, 1.0)));
}

// The same for a spot or point light (see local_shadow in mesh.glsl).
float light_visibility(Light light, vec3 p) {
    int layer = int(light.shadow.x);
    if (!VOLUME_LIGHT_SHADOWS || layer < 0) return 1.0;
    if (light.shadow.z != 0.0) {
        vec3 d = p - light.position_range.xyz;
        vec3 a = abs(d);
        layer += a.x >= a.y && a.x >= a.z ? (d.x > 0.0 ? 0 : 1) : a.y >= a.z ? (d.y > 0.0 ? 2 : 3) : (d.z > 0.0 ? 4 : 5);
    }
    vec4 clip = scene.local_shadow_view_proj[layer] * vec4(p, 1.0);
    vec3 ndc = clip.xyz / clip.w;
    return texture(local_shadow_map, vec4(ndc.xy * 0.5 + 0.5, float(layer), ndc.z));
}

// Light from light_buffer.lights[i] scattered at `p` towards the camera
// (the ray goes along `dir`, away from the camera).
// `nearest` is how close a step may count as being to the light (see main).
vec3 light_in_scattering(uint i, vec3 p, vec3 dir, float g, float nearest) {
    Light light = light_buffer.lights[i];
    uint type = uint(light.direction_type.w);
    if (type == LIGHT_DIRECTIONAL) {
        return light.color.rgb * henyey_greenstein(dot(-light.direction_type.xyz, dir), g);
    }
    vec3 to_light = light.position_range.xyz - p;
    float d2 = max(dot(to_light, to_light), 1e-8);
    float range = light.position_range.w;
    float window = clamp(1.0 - pow(d2 / (range * range), 2.0), 0.0, 1.0);
    if (window <= 0.0) return vec3(0.0);
    vec3 l = to_light * inversesqrt(d2);
    d2 = max(d2, nearest * nearest);
    float cone = clamp(dot(light.direction_type.xyz, -l) * light.spot.x + light.spot.y, 0.0, 1.0);
    if (cone <= 0.0) return vec3(0.0);
    // Light heading along -l, scattered back along -dir: the angle between them.
    return light.color.rgb * (window / d2 * cone * cone) * henyey_greenstein(dot(l, dir), g) *
           light_visibility(light, p);
}

// The sky's light at a point in the air, the same from every direction
// (roughly: the irradiance map's cosine-weighted averages above and below).
vec3 sky_in_scattering() {
    return 0.5 * (textureLod(irradiance_map, vec3(0.0, 1.0, 0.0), 0.0).rgb +
                  textureLod(irradiance_map, vec3(0.0, -1.0, 0.0), 0.0).rgb) * scene.environment.x;
}
