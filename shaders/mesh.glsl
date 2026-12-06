// The body of mesh.frag and mesh_oit.frag, which include it: the second
// defines OIT and writes into weighted blended OIT's targets (see oit.h)
// instead of the HDR target.
//
// Physically based shading following the glTF 2.0 metallic-roughness model
// (glTF spec, Appendix B): a Lambert diffuse lobe plus a GGX / Smith /
// Schlick-Fresnel specular lobe, lit by an optional directional "sun" (with
// shadows), by any number of point, spot and directional lights (glTF
// KHR_lights_punctual, no shadows) and by image-based lighting from the
// environment (with ambient occlusion) or by light probes. Writes linear HDR
// colour; tonemap.frag maps it for display.
//
// probe.frag defines PROBE: it draws what a light probe sees while baking
// (see probes.h), lit by the sun and the previous round of probes only.
// mesh_transmission.frag defines TRANSMISSION: it draws surfaces that let
// light through, over a copy of what's behind them (see transmission.h).
//
// The glTF material extensions add layers: a clear coat (KHR_materials_
// clearcoat), a sheen (KHR_materials_sheen), transmission and a volume
// (KHR_materials_transmission, _volume) and the index of refraction
// (KHR_materials_ior), and change the base's reflection: a thin film's
// colours (KHR_materials_iridescence) and highlights stretched along a
// direction (KHR_materials_anisotropy). See Layers below.

#include "scene.glsl"

#include "surface.glsl"

#ifdef PROBE
#include "probe_faces.glsl"
layout(location = 5) flat in uint v_probe_face; // see probe.vert
#endif

const float PI = 3.14159265359;

// What this pipeline variant can do, besides MATERIAL_EXTENSIONS (see
// material.glsl): read light probes, and look up point and spot lights'
// shadows. The renderer picks the variant each frame (mesh_pipeline in
// renderer.c), with these off when the frame has no probes or no light
// shadows, so their code isn't compiled into the shader that runs.
layout(constant_id = 1) const bool LIGHT_PROBES = true;
layout(constant_id = 2) const bool LIGHT_SHADOWS = true;

#ifdef OIT
#include "oit.glsl"
#else
layout(location = 0) out vec4 out_color; // linear HDR; tone mapped later (tonemap.frag)
#endif

// --- Sun shadows -------------------------------------------------------------

// Fraction of cascade `c`'s shadow map that sees `world_pos` lit. Each tap is
// a hardware 2x2 depth comparison with bilinear weights; 3x3 taps one texel
// apart make a smooth 4x4-texel filter.
float sample_cascade(int c, vec3 world_pos) {
    vec4 p = scene.cascade_view_proj[c] * vec4(world_pos, 1.0); // orthographic: w = 1
    vec2 uv = p.xy * 0.5 + 0.5;
    float depth = min(p.z, 1.0);
    float texel = scene.shadow.y;
    float lit = 0.0;
    for (int y = -1; y <= 1; ++y) {
        for (int x = -1; x <= 1; ++x) {
            lit += texture(shadow_map, vec4(uv + vec2(x, y) * texel, float(c), depth));
        }
    }
    return lit / 9.0;
}

// How much sunlight reaches `world_pos` (1 = all). `ng` is the geometric
// normal: looking the shadow up slightly off the surface, by about a texel,
// avoids "shadow acne" from the surface shadowing itself.
float sun_shadow(vec3 world_pos, vec3 ng, out int cascade) {
    cascade = -1;
    int count = int(scene.shadow.x); // cascades in use: fewer on low quality
    if (count == 0) return 1.0;
    float view_depth = -(scene.view * vec4(world_pos, 1.0)).z;
    int c = 0;
    while (c < count && view_depth > scene.cascade_splits[c]) ++c;
    if (c == count) return 1.0; // beyond the shadow distance
    cascade = c;

    const float normal_offset = 1.5; // in texels
    float lit = sample_cascade(c, world_pos + ng * scene.cascade_texel_size[c] * normal_offset);

    // Near the far end of a cascade, fade into the next one (or, for the
    // last, into no shadow) so the change in resolution doesn't show as a seam.
    float begin = c == 0 ? 0.0 : scene.cascade_splits[c - 1];
    float t = (view_depth - begin) / (scene.cascade_splits[c] - begin);
    float band_start = 1.0 - scene.shadow.z;
    if (t > band_start) {
        float next = c + 1 < count ? sample_cascade(c + 1, world_pos + ng * scene.cascade_texel_size[c + 1] * normal_offset)
                           : 1.0;
        lit = mix(lit, next, smoothstep(band_start, 1.0, t));
    }
    return lit;
}

// --- Spot and point light shadows ----------------------------------------------

// Fraction of a spot or point light's light that reaches `world_pos` (see
// shadows.h). A spot light has one layer; a point light six, one per cube
// face, in the order +X, -X, +Y, -Y, +Z, -Z: the face is the axis the
// direction from the light leans along most.
float local_shadow(Light light, vec3 world_pos, vec3 ng) {
    int layer = int(light.shadow.x);
    if (!LIGHT_SHADOWS || layer < 0) return 1.0;
    vec3 from_light = world_pos - light.position_range.xyz;
    // Off the surface by about a texel, against shadow acne. Texels grow
    // with distance from the light.
    float texel = length(from_light) * light.shadow.y;
    vec3 p = world_pos + ng * texel * 1.5;
    if (light.shadow.z != 0.0) {
        vec3 d = p - light.position_range.xyz;
        vec3 a = abs(d);
        int face = a.x >= a.y && a.x >= a.z ? (d.x > 0.0 ? 0 : 1) : a.y >= a.z ? (d.y > 0.0 ? 2 : 3) : (d.z > 0.0 ? 4 : 5);
        layer += face;
    }
    vec4 clip = scene.local_shadow_view_proj[layer] * vec4(p, 1.0);
    vec3 ndc = clip.xyz / clip.w; // perspective: divide by w
    vec2 uv = ndc.xy * 0.5 + 0.5;
    // Four taps half a texel from the point, each a hardware 2x2 depth
    // comparison: a 3x3-texel soft edge.
    float t = 0.5 * scene.local_shadow.x;
    float lit = 0.0;
    lit += texture(local_shadow_map, vec4(uv + vec2(-t, -t), float(layer), ndc.z));
    lit += texture(local_shadow_map, vec4(uv + vec2(t, -t), float(layer), ndc.z));
    lit += texture(local_shadow_map, vec4(uv + vec2(-t, t), float(layer), ndc.z));
    lit += texture(local_shadow_map, vec4(uv + vec2(t, t), float(layer), ndc.z));
    return lit * 0.25;
}

// --- Direct light -------------------------------------------------------------

struct SurfacePoint {
    vec3 n;             // shading normal
    vec3 v;             // towards the eye
    float n_dot_v;
    vec3 diffuse_color;
    vec3 f0;            // reflectance at normal incidence
    float alpha2;       // (roughness^2)^2
};

// The material extensions' layers over the base surface (each off unless its
// flag is set): a clear coat on top, and a sheen between it and the base.
struct Layers {
    bool clearcoat_on;
    float clearcoat;          // how much of the coat there is, 0..1
    vec3 clearcoat_n;         // the coat's normal: the geometry's, or the base's normal-mapped one
    float clearcoat_n_dot_v;
    float clearcoat_alpha2;
    float clearcoat_fresnel;  // the share of light the coat reflects towards the eye
    bool sheen_on;
    vec3 sheen_color;
    float sheen_alpha;        // sheen roughness^2
    float sheen_albedo;       // the share of light the sheen takes from the layers below
    // Transmission (only used by mesh_transmission.frag):
    vec3 transmission_color;  // base colour * how much gets through
    float transmission_alpha2; // the roughness light passing through sees
    // Iridescence: a thin film over the base (see thin_film_fresnel).
    bool iridescence_on;
    float iridescence;         // how much of the surface has the film, 0..1
    vec3 iridescence_fresnel;  // what the film and the base below reflect, per channel, seen from v
    // Anisotropy: highlights stretched along anisotropy_t (see ggx_anisotropic_*).
    bool anisotropy_on;
    vec3 anisotropy_t, anisotropy_b; // along the stretch, and across it (both in the surface)
    float anisotropy_at, anisotropy_ab; // GGX alpha along and across
};

// Microfacet specular, the two parts besides Fresnel. Normal distribution
// (GGX / Trowbridge-Reitz): how many microfacets face h.
float ggx_distribution(float n_dot_h, float a2) {
    float dd = n_dot_h * n_dot_h * (a2 - 1.0) + 1.0;
    return a2 / (PI * dd * dd);
}

// Visibility (height-correlated Smith-GGX, with the 1 / (4 NdotL NdotV) folded in).
float ggx_visibility(float n_dot_l, float n_dot_v, float a2) {
    float vis_denom = n_dot_l * sqrt(n_dot_v * n_dot_v * (1.0 - a2) + a2) +
                      n_dot_v * sqrt(n_dot_l * n_dot_l * (1.0 - a2) + a2);
    return vis_denom > 0.0 ? 0.5 / vis_denom : 0.0;
}

// Light reflected towards the eye from light arriving along `l` (towards the
// light) with unit irradiance at normal incidence: BRDF * cos(theta).
vec3 direct_light(SurfacePoint s, vec3 l) {
    float n_dot_l = clamp(dot(s.n, l), 0.0, 1.0);
    if (n_dot_l <= 0.0) return vec3(0.0);
    vec3 h = normalize(l + s.v);
    float n_dot_h = clamp(dot(s.n, h), 0.0, 1.0);
    float v_dot_h = clamp(dot(s.v, h), 0.0, 1.0);
    // Fresnel (Schlick): reflection gets stronger at grazing angles.
    vec3 F = s.f0 + (1.0 - s.f0) * pow(1.0 - v_dot_h, 5.0);
    vec3 diffuse = (1.0 - F) * s.diffuse_color / PI;
    vec3 specular = F * ggx_distribution(n_dot_h, s.alpha2) * ggx_visibility(n_dot_l, s.n_dot_v, s.alpha2);
    return (diffuse + specular) * n_dot_l;
}

// --- Iridescence ---------------------------------------------------------------
//
// A film a few hundred nanometres thick on the surface (soap bubbles, oil on
// water, the coating of a camera lens) reflects light twice: off its top and
// off the surface below it. The two reflections meet again having travelled
// different distances, and add up or cancel out depending on how many
// wavelengths that difference is: a different amount for each colour, which
// shifts with the angle of view and the film's thickness. This is Belcour and
// Barla's model ("A Practical Extension to Microfacet Theory for the Modeling
// of Varying Iridescence", 2017), as the glTF extension specifies it: the
// Fresnel reflectances of both interfaces, and the interference of the light
// bouncing between them summed in terms of its spectrum, which a few Gaussians
// fitted to the eye's colour matching functions turn into XYZ, then sRGB.
//
// Worked out once per pixel, from the view angle, and used in place of the
// Fresnel term for every light (as the glTF sample viewer does). Every value
// here must stay 32-bit: the phases are of the order of 1e-6 radians times
// 1e6 per nanometre, far beyond 16 bits' precision.

float schlick(float f0, float cos_theta) { return f0 + (1.0 - f0) * pow(1.0 - cos_theta, 5.0); }
vec3 schlick(vec3 f0, float cos_theta) { return f0 + (1.0 - f0) * pow(1.0 - cos_theta, 5.0); }

// Reflectance at normal incidence between media of these indices, and back.
float ior_to_f0(float n_t, float n_i) { float r = (n_t - n_i) / (n_t + n_i); return r * r; }
vec3 ior_to_f0(vec3 n_t, float n_i) { vec3 r = (n_t - n_i) / (n_t + n_i); return r * r; }
vec3 f0_to_ior(vec3 f0) { vec3 s = sqrt(f0); return (1.0 + s) / (1.0 - s); }

// The interference of light that travelled `opd` nanometres further, with a
// phase shift, integrated against the eye's sensitivity: sRGB.
vec3 interference(float opd, vec3 shift) {
    float phase = 2.0 * PI * opd * 1.0e-9;
    const vec3 val = vec3(5.4856e-13, 4.4201e-13, 5.2481e-13);
    const vec3 pos = vec3(1.6810e+06, 1.7953e+06, 2.2084e+06);
    const vec3 var = vec3(4.3278e+09, 9.3046e+09, 6.6121e+09);
    vec3 xyz = val * sqrt(2.0 * PI * var) * cos(pos * phase + shift) * exp(-phase * phase * var);
    xyz.x += 9.7470e-14 * sqrt(2.0 * PI * 4.5282e+09) * cos(2.2399e+06 * phase + shift.x) *
             exp(-4.5282e+09 * phase * phase);
    xyz /= 1.0685e-7;
    // XYZ to linear sRGB (columns).
    const mat3 xyz_to_srgb = mat3(3.2404542, -0.9692660, 0.0556434, -1.5371385, 1.8760108, -0.2040259, -0.4985314,
                                  0.0415560, 1.0572252);
    return xyz_to_srgb * xyz;
}

// What a film of index `film_ior` and `thickness` nanometres over a base of
// reflectance `base_f0` reflects, seen at cos_theta from the normal, from a
// medium of index `outside_ior`.
vec3 thin_film_fresnel(float outside_ior, float film_ior, float cos_theta, float thickness, vec3 base_f0) {
    // A film thinning to nothing fades into the medium around it.
    film_ior = mix(outside_ior, film_ior, smoothstep(0.0, 0.03, thickness));
    // The angle inside the film (Snell's law); past the critical angle,
    // everything is reflected.
    float sin2_film = (outside_ior / film_ior) * (outside_ior / film_ior) * (1.0 - cos_theta * cos_theta);
    float cos2_film = 1.0 - sin2_film;
    if (cos2_film < 0.0) return vec3(1.0);
    float cos_film = sqrt(cos2_film);

    // First interface, outside -> film. Reflecting off a denser medium flips
    // the wave (a phase of pi).
    float r12 = schlick(ior_to_f0(film_ior, outside_ior), cos_theta);
    float t121 = 1.0 - r12;
    float phi12 = film_ior < outside_ior ? PI : 0.0;
    float phi21 = PI - phi12;
    // Second interface, film -> base, per channel (a metal's colour is in its f0).
    vec3 base_ior = f0_to_ior(clamp(base_f0, 0.0, 0.9999));
    vec3 r23 = schlick(ior_to_f0(base_ior, film_ior), cos_film);
    vec3 phi23 = PI * vec3(lessThan(base_ior, vec3(film_ior)));

    // The light that went down and back up the film travelled this much
    // further (the optical path difference, in nm).
    float opd = 2.0 * film_ior * thickness * cos_film;
    vec3 phi = phi21 + phi23;
    // Light bouncing up and down inside: each round trip keeps r12 * r23 of
    // it. The first term is what adds up without interfering; the next two
    // (one and two round trips) carry the interference, which is enough.
    vec3 r123 = clamp(r12 * r23, 1e-5, 0.9999);
    vec3 rs = t121 * t121 * r23 / (1.0 - r123);
    vec3 reflected = r12 + rs;
    vec3 cm = rs - t121;
    cm *= sqrt(r123);
    reflected += cm * 2.0 * interference(opd, phi);
    cm *= sqrt(r123);
    reflected += cm * 2.0 * interference(2.0 * opd, 2.0 * phi);
    return max(reflected, vec3(0.0)); // colours outside sRGB come out negative
}

// --- Anisotropy -------------------------------------------------------------------
//
// Brushed metal, hair and satin have grooves or fibres running one way: their
// microfacets are tilted much more across the grooves than along them, so a
// highlight stretches into a streak across the grooves. GGX handles this with
// two roughnesses, alpha_t along the stretch direction t and alpha_b across it
// (KHR_materials_anisotropy: alpha_t = mix(alpha, 1, strength^2), alpha_b =
// alpha), measured along the surface's two axes t and b.

float ggx_anisotropic_distribution(float n_dot_h, float t_dot_h, float b_dot_h, float at, float ab) {
    float a2 = at * ab;
    vec3 f = vec3(ab * t_dot_h, at * b_dot_h, a2 * n_dot_h);
    float w2 = a2 / dot(f, f);
    return a2 * w2 * w2 / PI;
}

float ggx_anisotropic_visibility(float n_dot_l, float n_dot_v, vec3 tbv, vec3 tbl, float at, float ab) {
    // tbv, tbl: v and l in the (t, b, n) frame.
    float ggx_v = n_dot_l * length(vec3(at * tbv.x, ab * tbv.y, n_dot_v));
    float ggx_l = n_dot_v * length(vec3(at * tbl.x, ab * tbl.y, n_dot_l));
    return clamp(0.5 / (ggx_v + ggx_l), 0.0, 1.0);
}

// direct_light for a base with a thin film or anisotropy.
vec3 extended_direct_light(SurfacePoint s, Layers m, vec3 l) {
    float n_dot_l = clamp(dot(s.n, l), 0.0, 1.0);
    if (n_dot_l <= 0.0) return vec3(0.0);
    vec3 h = normalize(l + s.v);
    float n_dot_h = clamp(dot(s.n, h), 0.0, 1.0);
    float v_dot_h = clamp(dot(s.v, h), 0.0, 1.0);
    vec3 F = s.f0 + (1.0 - s.f0) * pow(1.0 - v_dot_h, 5.0);
    if (m.iridescence_on) F = mix(F, m.iridescence_fresnel, m.iridescence);
    float dv;
    if (m.anisotropy_on) {
        vec3 tbv = vec3(dot(m.anisotropy_t, s.v), dot(m.anisotropy_b, s.v), s.n_dot_v);
        vec3 tbl = vec3(dot(m.anisotropy_t, l), dot(m.anisotropy_b, l), n_dot_l);
        dv = ggx_anisotropic_distribution(n_dot_h, dot(m.anisotropy_t, h), dot(m.anisotropy_b, h), m.anisotropy_at,
                                          m.anisotropy_ab) *
             ggx_anisotropic_visibility(n_dot_l, s.n_dot_v, tbv, tbl, m.anisotropy_at, m.anisotropy_ab);
    } else {
        dv = ggx_distribution(n_dot_h, s.alpha2) * ggx_visibility(n_dot_l, s.n_dot_v, s.alpha2);
    }
    vec3 diffuse = (1.0 - F) * s.diffuse_color / PI;
    return (diffuse + F * dv) * n_dot_l;
}

// Sheen (KHR_materials_sheen): the soft glow of velvet and other cloth at
// grazing angles, where fibres standing up from the surface catch the light.
// Its microfacets are those fibres, whose distribution (Estevez and Kulla's
// "Charlie") favours facets seen edge-on, unlike GGX; the visibility term is
// Neubelt and Pettineo's, cheap and close enough.
float sheen_specular(float n_dot_l, float n_dot_v, float n_dot_h, float alpha) {
    float inv = 1.0 / alpha;
    float sin2 = max(1.0 - n_dot_h * n_dot_h, 0.0078125); // keeps pow away from 0^big
    float D = (2.0 + inv) * pow(sin2, inv * 0.5) / (2.0 * PI);
    float V = clamp(1.0 / (4.0 * (n_dot_l + n_dot_v - n_dot_l * n_dot_v)), 0.0, 1.0);
    return D * V;
}

// direct_light with the material's layers on top. Each layer takes its share
// of the light first (what it reflects never reaches the ones below):
//   base * (1 - sheen albedo) + sheen, all * (1 - coat fresnel) + coat.
vec3 layered_light(SurfacePoint s, Layers m, vec3 l) {
    if (!MATERIAL_EXTENSIONS) return direct_light(s, l);
    vec3 lit = m.iridescence_on || m.anisotropy_on ? extended_direct_light(s, m, l) : direct_light(s, l);
    if (m.sheen_on) {
        float n_dot_l = clamp(dot(s.n, l), 0.0, 1.0);
        float n_dot_h = clamp(dot(s.n, normalize(l + s.v)), 0.0, 1.0);
        lit = lit * m.sheen_albedo + m.sheen_color * (sheen_specular(n_dot_l, s.n_dot_v, n_dot_h, m.sheen_alpha) * n_dot_l);
    }
    if (m.clearcoat_on) {
        // A clear dielectric (IOR 1.5, so F0 = 0.04) with its own roughness.
        float n_dot_l = clamp(dot(m.clearcoat_n, l), 0.0, 1.0);
        vec3 h = normalize(l + s.v);
        float n_dot_h = clamp(dot(m.clearcoat_n, h), 0.0, 1.0);
        float F = 0.04 + 0.96 * pow(1.0 - clamp(dot(s.v, h), 0.0, 1.0), 5.0);
        float a2 = m.clearcoat_alpha2;
        float coat = F * ggx_distribution(n_dot_h, a2) * ggx_visibility(n_dot_l, m.clearcoat_n_dot_v, a2) * n_dot_l;
        lit = lit * (1.0 - m.clearcoat * m.clearcoat_fresnel) + vec3(m.clearcoat * coat);
    }
    return lit;
}

// Light from behind a transmissive surface, coming through it towards the
// eye (KHR_materials_transmission's BTDF), with unit irradiance. The same
// microfacets that reflect light refract it: mirroring `l` through the
// surface turns this into the reflection case, with what Fresnel doesn't
// reflect getting through. For smooth glass this is a small sharp image of
// the light; frosted glass spreads it into a glow.
vec3 transmitted_direct_light(SurfacePoint s, Layers m, vec3 l) {
    float n_dot_l = dot(s.n, l);
    if (n_dot_l >= 0.0 || m.transmission_color == vec3(0.0)) return vec3(0.0); // the light is in front
    vec3 l_mirror = l - 2.0 * n_dot_l * s.n;
    vec3 h = normalize(l_mirror + s.v);
    float n_dot_h = clamp(dot(s.n, h), 0.0, 1.0);
    float v_dot_h = clamp(dot(s.v, h), 0.0, 1.0);
    vec3 F = s.f0 + (1.0 - s.f0) * pow(1.0 - v_dot_h, 5.0);
    float a2 = m.transmission_alpha2;
    float through = ggx_distribution(n_dot_h, a2) * ggx_visibility(-n_dot_l, s.n_dot_v, a2) * -n_dot_l;
    return (1.0 - F) * m.transmission_color * through;
}

// Light from light_buffer.lights[i] (glTF KHR_lights_punctual falloff).
// `ng` is the geometric normal, for the shadow lookup.
vec3 punctual_light(SurfacePoint s, Layers m, uint i, vec3 world_pos, vec3 ng) {
    Light light = light_buffer.lights[i];
    uint type = uint(light.direction_type.w);
    vec3 dir = light.direction_type.xyz; // the way the light travels
#ifdef TRANSMISSION
    if (type == LIGHT_DIRECTIONAL) {
        return (layered_light(s, m, -dir) + transmitted_direct_light(s, m, -dir)) * light.color.rgb;
    }
#else
    if (type == LIGHT_DIRECTIONAL) return layered_light(s, m, -dir) * light.color.rgb;
#endif

    vec3 to_light = light.position_range.xyz - world_pos;
    float d2 = max(dot(to_light, to_light), 1e-4);
    float range = light.position_range.w;
    // Inverse square, windowed to reach exactly zero at the range.
    float window = clamp(1.0 - pow(d2 / (range * range), 2.0), 0.0, 1.0);
    if (window <= 0.0) return vec3(0.0);
    vec3 l = to_light * inversesqrt(d2);
    // Spot cone (for point lights the scale is 0 and the offset 1: no cone).
    float cone = clamp(dot(dir, -l) * light.spot.x + light.spot.y, 0.0, 1.0);
    if (cone <= 0.0) return vec3(0.0);
    vec3 lit = layered_light(s, m, l);
#ifdef TRANSMISSION
    // Light coming through from behind, its shadow looked up on that side.
    vec3 through = transmitted_direct_light(s, m, l);
    vec3 radiance = light.color.rgb * (window / d2 * cone * cone);
    if (lit != vec3(0.0)) lit *= local_shadow(light, world_pos, ng);
    if (through != vec3(0.0)) lit += through * local_shadow(light, world_pos, -ng);
    return lit * radiance;
#else
    if (lit == vec3(0.0)) return lit; // facing away: no need for the shadow
    return lit * light.color.rgb * (window / d2 * cone * cone) * local_shadow(light, world_pos, ng);
#endif
}

// --- Light probes --------------------------------------------------------------

#include "probe_grid.glsl"

#ifdef TRANSMISSION
// --- Transmission ---------------------------------------------------------------

// The light that comes through a transmissive surface (KHR_materials_
// transmission) from behind it: read from transmission_map, a copy of the
// picture drawn so far (see transmission.h). Rays bend as they enter
// (refraction, by the index of refraction) and, through a volume of
// `thickness` (KHR_materials_volume), come out a little further along: the
// copy is read where that exit point lands on screen. A rough surface
// scatters them, so it reads a blurrier mip, more so the more it bends light.
// Inside the volume, light is absorbed exponentially with distance (Beer and
// Lambert's law): after `attenuation distance` it has become the attenuation
// colour.
vec3 transmitted_light(vec3 n, vec3 v, float roughness, float thickness) {
    vec3 dir = refract(-v, n, 1.0 / material.ior);
    vec3 exit = v_world_position + dir * thickness; // thin-walled (0): straight behind
    vec4 clip = scene.view_proj * vec4(exit, 1.0);
    vec2 uv = clip.xy / clip.w * 0.5 + 0.5;
    float lod = float(textureQueryLevels(transmission_map) - 1) * roughness * clamp(material.ior * 2.0 - 2.0, 0.0, 1.0);
    vec3 behind = textureLod(transmission_map, uv, lod).rgb;
    if (material.transmission.z > 0.0) behind *= pow(material.attenuation.rgb, vec3(thickness * material.transmission.z));
    return behind;
}
#endif

void main() {
    vec4 base = material_texture(base_color_texture, SLOT_BASE_COLOR) * material.base_color_factor * v_color;
    if (base.a < material.alpha_cutoff) discard;
#ifdef PROBE
    // Alpha keeps the distance from the probe, in units of the grid's spacing,
    // for the visibility test (probe_sh.comp): positive for a front face,
    // -1 - it for the back of a one-sided surface, which means the probe is
    // inside something.
    float probe_distance = distance(v_world_position, faces.eye[(v_probe_face >> 1) / 6u].xyz) / probe_distance_unit();
    if ((v_probe_face & 1u) != 0u && !gl_FrontFacing) {
        out_color = vec4(0.0, 0.0, 0.0, -1.0 - min(probe_distance, 100.0));
        return;
    }
#endif

    vec3 n = shading_normal();
    // Light the back of double-sided surfaces as if it were the front.
    if (!gl_FrontFacing) n = -n;
    vec3 ng = normalize(v_normal) * (gl_FrontFacing ? 1.0 : -1.0);

    vec4 mr = material_texture(metallic_roughness_texture, SLOT_METALLIC_ROUGHNESS);
    float metallic = clamp(material.pbr.x * mr.b, 0.0, 1.0);
    // Very low roughness makes the sun's highlight a sub-pixel point; clamp a little.
    float roughness = clamp(material.pbr.y * mr.g, 0.04, 1.0);
    float alpha = roughness * roughness;
    float alpha2 = alpha * alpha;

#ifdef PROBE
    vec3 eye = faces.eye[(v_probe_face >> 1) / 6u].xyz;
#else
    vec3 eye = scene.camera_position.xyz;
#endif
    vec3 v = normalize(eye - v_world_position);
    float n_dot_v = clamp(abs(dot(n, v)), 1e-4, 1.0);

    // --- Material extensions ------------------------------------------------
    Layers m = Layers(MATERIAL_EXTENSIONS && (material.flags & MATERIAL_FLAG_CLEARCOAT) != 0u, 0.0, ng, 1.0, 1.0, 0.0,
                      MATERIAL_EXTENSIONS && (material.flags & MATERIAL_FLAG_SHEEN) != 0u, vec3(0.0), 1.0, 1.0,
                      vec3(0.0), 1.0, MATERIAL_EXTENSIONS && (material.flags & MATERIAL_FLAG_IRIDESCENCE) != 0u, 0.0,
                      vec3(0.0), MATERIAL_EXTENSIONS && (material.flags & MATERIAL_FLAG_ANISOTROPY) != 0u, vec3(0.0),
                      vec3(0.0), 1.0, 1.0);
    float transmission = 0.0, thickness = 0.0, clearcoat_roughness = 0.0, sheen_roughness = 0.0;
    vec2 iridescence_maps = vec2(1.0); // how much film, and where in its thickness range
    if (MATERIAL_EXTENSIONS &&
        (material.flags & (MATERIAL_FLAG_CLEARCOAT | MATERIAL_FLAG_TRANSMISSION | MATERIAL_FLAG_IRIDESCENCE_MAPS_RG |
                           MATERIAL_FLAG_IRIDESCENCE_MAPS_BA)) != 0u) {
        vec4 layers = material_texture(layers_texture, SLOT_LAYERS);
        m.clearcoat = material.clearcoat.x * layers.r;
        clearcoat_roughness = clamp(material.clearcoat.y * layers.g, 0.04, 1.0);
        transmission = material.transmission.x * layers.b;
        thickness = material.transmission.y * layers.a;
        if ((material.flags & MATERIAL_FLAG_IRIDESCENCE_MAPS_RG) != 0u) iridescence_maps = layers.rg;
        if ((material.flags & MATERIAL_FLAG_IRIDESCENCE_MAPS_BA) != 0u) iridescence_maps = layers.ba;
    }
    if (m.clearcoat_on) {
        if ((material.flags & MATERIAL_FLAG_CLEARCOAT_NORMAL_MAP) != 0u) m.clearcoat_n = n;
        m.clearcoat_n_dot_v = clamp(abs(dot(m.clearcoat_n, v)), 1e-4, 1.0);
        float a = clearcoat_roughness * clearcoat_roughness;
        m.clearcoat_alpha2 = a * a;
        m.clearcoat_fresnel = 0.04 + 0.96 * pow(1.0 - m.clearcoat_n_dot_v, 5.0);
    }
    if (m.sheen_on) {
        vec4 sheen = material_texture(sheen_texture, SLOT_SHEEN);
        m.sheen_color = material.sheen.rgb * sheen.rgb;
        sheen_roughness = clamp(material.sheen.a * sheen.a, 0.07, 1.0);
        m.sheen_alpha = sheen_roughness * sheen_roughness;
        // What the sheen reflects, over every direction (brdf_lut's blue
        // channel), is light the layers below don't get.
        float e = texture(brdf_lut, vec2(n_dot_v, sheen_roughness)).b;
        m.sheen_albedo = 1.0 - max(m.sheen_color.r, max(m.sheen_color.g, m.sheen_color.b)) * e;
    }

    // Metals have no diffuse colour; their base colour tints the reflection
    // instead. Dielectrics reflect a few percent of light at normal incidence
    // (4% for the usual IOR of 1.5). Light a dielectric lets through
    // (transmission) isn't scattered back out as diffuse light.
    vec3 diffuse_color = base.rgb * (1.0 - metallic) * (1.0 - transmission);
    vec3 f0 = mix(vec3(material.f0), base.rgb, metallic);
    SurfacePoint s = SurfacePoint(n, v, n_dot_v, diffuse_color, f0, alpha2);
    // The reflectance the environment's light sees, and the direction it is
    // read from: the base's, unless a film or anisotropy changes them.
    vec3 env_f0 = f0;
    vec3 reflected = reflect(-v, n);
    if (m.iridescence_on) {
        m.iridescence = material.iridescence.x * iridescence_maps.x;
        float film = mix(material.iridescence.z, material.iridescence.w, iridescence_maps.y); // nm
        m.iridescence_fresnel = thin_film_fresnel(1.0, material.iridescence.y, n_dot_v, film, f0);
        env_f0 = mix(f0, m.iridescence_fresnel, m.iridescence);
    }
    if (m.anisotropy_on) {
        // The surface's axes: the tangent, made perpendicular to the shading
        // normal, and the bitangent.
        vec3 t = v_tangent.xyz - n * dot(n, v_tangent.xyz);
        t = dot(t, t) > 1e-12 ? normalize(t) : normalize(cross(n, abs(n.y) < 0.9 ? vec3(0, 1, 0) : vec3(1, 0, 0)));
        vec3 b = cross(n, t) * (v_tangent.w < 0.0 ? -1.0 : 1.0);
        // The stretch direction in those axes: the rotation's (cos, sin),
        // turned further by the map's own direction (its rg, from 0..1 to
        // -1..1); its blue scales the strength.
        vec2 direction = material.anisotropy.yz;
        float strength = material.anisotropy.x;
        if ((material.flags & MATERIAL_FLAG_ANISOTROPY_MAP) != 0u) {
            vec3 map = material_texture(sheen_texture, SLOT_SHEEN).rgb;
            vec2 d = map.rg * 2.0 - 1.0;
            d = dot(d, d) > 1e-8 ? normalize(d) : vec2(1.0, 0.0);
            direction = mat2(direction.x, direction.y, -direction.y, direction.x) * d;
            strength *= map.b;
        }
        m.anisotropy_t = normalize(t * direction.x + b * direction.y);
        m.anisotropy_b = cross(n, m.anisotropy_t);
        m.anisotropy_at = mix(alpha, 1.0, strength * strength);
        m.anisotropy_ab = alpha;
        // The environment can't be blurred more one way than the other in a
        // single lookup; instead the reflection is read along a normal bent
        // towards the stretch, which drags the reflection along it (as the
        // glTF sample viewer does). Smooth or barely anisotropic surfaces
        // keep their normal.
        vec3 across = cross(m.anisotropy_b, v);
        vec3 bent = cross(across, m.anisotropy_b);
        float bend = 1.0 - strength * (1.0 - roughness);
        bend *= bend;
        reflected = reflect(-v, normalize(mix(bent, n, bend * bend)));
    }

    // --- Direct light from the sun, with shadows ---------------------------
    vec3 l = normalize(scene.sun_direction.xyz);
    float n_dot_l = clamp(dot(n, l), 0.0, 1.0);
    int cascade = -1;
    float shadow = n_dot_l > 0.0 ? sun_shadow(v_world_position, ng, cascade) : 1.0;
    vec3 color = layered_light(s, m, l) * scene.sun_color.rgb * shadow;
#ifdef TRANSMISSION
    // Light passing through bends like the reflection of a rougher surface,
    // the more so the more it is refracted (as the glTF sample viewer does).
    float alpha_through = alpha * clamp(material.ior * 2.0 - 2.0, 0.0, 1.0);
    m.transmission_color = base.rgb * ((1.0 - metallic) * transmission);
    m.transmission_alpha2 = max(alpha_through * alpha_through, 1e-7);
    if (n_dot_l <= 0.0) {
        int unused;
        color += transmitted_direct_light(s, m, l) * scene.sun_color.rgb * sun_shadow(v_world_position, -ng, unused);
    }
#endif

#ifndef PROBE
    // --- Other lights ------------------------------------------------------
    // Only those that can reach this fragment's cluster (see scene.glsl).
    uint cluster = light_cluster(gl_FragCoord.xy * scene.clusters.xy, -(scene.view * vec4(v_world_position, 1.0)).z);
    uint first = cluster_first(cluster), count = cluster_count(cluster);
    for (uint k = 0u; k < count; ++k) {
        color += punctual_light(s, m, light_buffer.clusters[first + k], v_world_position, ng);
    }
#endif

    float occlusion = 1.0 + material.pbr.w * (material_texture(occlusion_texture, SLOT_OCCLUSION).r - 1.0);
#ifdef PROBE
    // --- Light from the previous round of probes (none in the first) -------
    // Only diffuse: reflections hardly change what reaches a probe.
    if (scene.probe_origin.w != 0.0) color += diffuse_color * probe_irradiance(v_world_position, n, ng) * occlusion;
#else
    // --- Image-based lighting from the environment ------------------------
    // Diffuse: the irradiance map holds, per normal direction, the cosine-
    // weighted average of all incoming light.
    vec3 irradiance = texture(irradiance_map, n).rgb;
    // Specular ("split sum"): incoming light pre-blurred for this roughness,
    // times the BRDF integrated over the hemisphere (a scale and bias on F0).
    vec3 prefiltered = textureLod(prefiltered_map, reflected, roughness * scene.environment.y).rgb;
    vec2 brdf = texture(brdf_lut, vec2(n_dot_v, roughness)).rg;
    vec3 ambient = diffuse_color * irradiance + prefiltered * (env_f0 * brdf.x + brdf.y);
    // Occlusion only darkens environment light (the sun has real shadows):
    // the material's baked occlusion map times screen-space ambient occlusion.
    // Blended surfaces aren't in the depth prepass the SSAO was computed from.
    if (scene.ao.z != 0.0 && (material.flags & MATERIAL_FLAG_BLEND) == 0u) {
        occlusion *= pow(texelFetch(ao_map, ivec2(gl_FragCoord.xy), 0).r, scene.ao.y);
    }
    // How much of the environment's reflections get through (light probes dim
    // them where the sky is hidden; see below), times its intensity.
    float reflections = scene.environment.x;
    vec3 base_ambient;
    if (LIGHT_PROBES && scene.probe_origin.w != 0.0) {
        // With light probes, they give the diffuse light instead: the sky they
        // could see, and light bounced off the scene. Their light already
        // includes the environment's intensity.
        vec3 probe = probe_irradiance(v_world_position, n, ng);
        // Reflections still come from the environment map, which can't know
        // what hides the sky. Where the probes saw less light than the open
        // environment would give, the sky is probably hidden: dim them as
        // much ("specular occlusion").
        const vec3 luma = vec3(0.2126, 0.7152, 0.0722);
        float open = dot(irradiance, luma) * scene.environment.x;
        float specular_occlusion = clamp(dot(probe, luma) / max(open, 1e-6), 0.0, 1.0);
        vec3 specular = prefiltered * (env_f0 * brdf.x + brdf.y) * scene.environment.x * specular_occlusion;
        base_ambient = (diffuse_color * probe + specular) * occlusion;
        reflections *= specular_occlusion;
    } else {
        base_ambient = ambient * occlusion * scene.environment.x;
    }
#ifdef TRANSMISSION
    // What a dielectric doesn't reflect it lets through, tinted by its colour.
    vec3 reflectance = env_f0 * brdf.x + brdf.y;
    base_ambient += (1.0 - reflectance) * base.rgb * ((1.0 - metallic) * transmission) *
                    transmitted_light(n, v, roughness, thickness);
#endif
    // The layers take their share of the environment's light too: the sheen
    // reflects the environment blurred by its roughness, scaled by its
    // albedo; the coat reflects it like any smooth dielectric.
    if (m.sheen_on) {
        vec3 sheen_env = textureLod(prefiltered_map, reflect(-v, n), sheen_roughness * scene.environment.y).rgb;
        float e = texture(brdf_lut, vec2(n_dot_v, sheen_roughness)).b;
        base_ambient = base_ambient * m.sheen_albedo + m.sheen_color * sheen_env * (e * reflections * occlusion);
    }
    if (m.clearcoat_on) {
        vec3 coat_dir = reflect(-v, m.clearcoat_n);
        vec3 coat_env = textureLod(prefiltered_map, coat_dir, clearcoat_roughness * scene.environment.y).rgb;
        vec2 coat_brdf = texture(brdf_lut, vec2(m.clearcoat_n_dot_v, clearcoat_roughness)).rg;
        base_ambient = base_ambient * (1.0 - m.clearcoat * m.clearcoat_fresnel) +
                       coat_env * ((0.04 * coat_brdf.x + coat_brdf.y) * m.clearcoat * reflections * occlusion);
    }
    color += base_ambient;
#endif

    // --- Emission ----------------------------------------------------------
    // (Seen through the coat, which reflects part of it back in.)
    vec3 emission = material_texture(emissive_texture, SLOT_EMISSIVE).rgb * material.emissive_factor.rgb;
    if (m.clearcoat_on) emission *= 1.0 - m.clearcoat * m.clearcoat_fresnel;
    color += emission;

    // Debug view: tint each cascade (red, green, blue, yellow).
    if (scene.shadow.w != 0.0 && n_dot_l > 0.0 && cascade >= 0) {
        // Worked out rather than looked up in a constant array: indexed by a
        // variable, such an array can cost every pixel a copy into memory on
        // some mobile compilers, debug view or not.
        color *= vec3(cascade == 0 || cascade == 3 ? 1.0 : 0.4, cascade == 1 || cascade == 3 ? 1.0 : 0.4,
                      cascade == 2 ? 1.0 : 0.4);
    }
#if defined(PROBE)
    out_color = vec4(color, min(probe_distance, 100.0)); // a surface's front (see above)
#elif defined(OIT)
    write_oit(color, base.a);
#elif defined(TRANSMISSION)
    // The picture behind is already in the colour: blend only what alpha
    // (blend mode) asks for.
    out_color = vec4(color, (material.flags & MATERIAL_FLAG_BLEND) != 0u ? base.a : 1.0);
#else
    out_color = vec4(color, base.a);
#endif
}
