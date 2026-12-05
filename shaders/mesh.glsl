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
// (KHR_materials_ior). See Layers below.

#include "scene.glsl"

#include "surface.glsl"

#ifdef PROBE
#include "probe_faces.glsl"
layout(location = 5) flat in uint v_probe_face; // see probe.vert
#endif

const float PI = 3.14159265359;

#ifdef OIT
// Both targets add up their colour channels and multiply their alpha by
// 1 - the alpha written (see oit.h).
layout(location = 0) out vec4 out_accum;   // rgb: colour * alpha * weight; a: alpha (revealage *= 1 - alpha)
layout(location = 1) out float out_weight; // alpha * weight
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
    if (layer < 0) return 1.0;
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
    vec3 lit = direct_light(s, l);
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

// Light arriving at `world_pos` on a surface facing `n`, from the probe grid
// (see probes.h): the same quantity as the irradiance map holds, the
// cosine-weighted average of the light from every direction. `ng` is the
// geometric normal.
//
// Each probe stores four texels in probe_grid: (a, validity), then per colour
// channel a vector b, so that a surface facing n gets a + dot(b, n) (see
// probe_sh.comp). The eight probes around the point are blended, weighted
// by how close each is (as hardware trilinear filtering would), and also:
// - by whether the probe is in front of the surface: one behind it, maybe
//   on the far side of a wall, saw different light;
// - by its validity: a probe inside a wall or a column saw its inside, so
//   it is left out.
vec3 probe_irradiance(vec3 world_pos, vec3 n, vec3 ng) {
    vec3 cell = scene.probe_cell.xyz;
    ivec3 dims = ivec3(scene.probe_dims.xyz);
    int rows = int(scene.probe_dims.w);
    // Looked up a little off the surface, on its side: points on a floor
    // then blend the probes above it more than those level with it.
    vec3 p = world_pos + ng * (0.25 * min(cell.x, min(cell.y, cell.z)));
    vec3 g = (p - scene.probe_origin.xyz) / cell;
    ivec3 base = clamp(ivec3(floor(g)), ivec3(0), dims - 2);
    vec3 f = clamp(g - vec3(base), 0.0, 1.0);
    vec3 sum = vec3(0.0), sum_any = vec3(0.0);
    float total = 0.0, total_any = 0.0;
    for (int i = 0; i < 8; ++i) {
        ivec3 corner = ivec3(i & 1, (i >> 1) & 1, i >> 2);
        ivec3 c = base + corner;
        vec3 t = mix(1.0 - f, f, vec3(corner));
        float w = t.x * t.y * t.z;
        vec3 to_probe = scene.probe_origin.xyz + vec3(c) * cell - world_pos;
        float facing = 0.5 * (dot(to_probe, ng) * inversesqrt(max(dot(to_probe, to_probe), 1e-8)) + 1.0);
        w *= facing * facing + 0.05; // never quite 0: some probe must count

        ivec2 texel = ivec2(c.x * 4, c.y + c.z * rows);
        vec4 a = texelFetch(probe_grid, texel, 0);
        vec3 r = texelFetch(probe_grid, texel + ivec2(1, 0), 0).xyz;
        vec3 gr = texelFetch(probe_grid, texel + ivec2(2, 0), 0).xyz;
        vec3 b = texelFetch(probe_grid, texel + ivec2(3, 0), 0).xyz;
        // First-order harmonics can dip below zero opposite a bright spot.
        vec3 e = max(a.rgb + vec3(dot(r, n), dot(gr, n), dot(b, n)), 0.0);
        sum += e * (w * a.a);
        total += w * a.a;
        sum_any += e * w;
        total_any += w;
    }
    // If every probe around is inside something, they're all there is.
    return total > 1e-4 ? sum / total : sum_any / total_any;
}

#ifdef OIT
// --- Weighted blended OIT -----------------------------------------------------

// Adds this fragment to the OIT targets (see oit.h).
void write_oit(vec3 color, float alpha) {
    // The weight favours fragments near the camera, which are more likely to
    // be in front (McGuire and Bavoil's equation 9). Distance is measured in
    // units of how far the scene reaches from the camera (scene.oit.x is one
    // over that), so it works at any scale: up to 3000 close by, down to 0.01
    // at the far end.
    float z = (1.0 / gl_FragCoord.w) * scene.oit.x; // 1 / w is the view depth
    float z2 = z * z;
    float weight = alpha * clamp(0.03 / (1e-5 + z2 * z2), 1e-2, 3e3);
    // Squeeze HDR colour into 0..1 before summing, so a bright surface times a
    // large weight can't overflow the 16-bit floats (65504); the composite
    // undoes it. For a single layer this is exact; for several it leans a
    // little towards the darker ones.
    color /= 1.0 + max(color.r, max(color.g, color.b));
    out_accum = vec4(color * alpha * weight, alpha);
    out_weight = alpha * weight;
}
#endif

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
    vec4 base = texture(base_color_texture, material_uv(SLOT_BASE_COLOR, v_uv)) * material.base_color_factor * v_color;
    if (base.a < material.alpha_cutoff) discard;
#ifdef PROBE
    // The back of a one-sided surface: the probe is inside something. Alpha 0
    // tells probe_sh.comp so.
    if ((v_probe_face & 1u) != 0u && !gl_FrontFacing) {
        out_color = vec4(0.0);
        return;
    }
#endif

    vec3 n = shading_normal();
    // Light the back of double-sided surfaces as if it were the front.
    if (!gl_FrontFacing) n = -n;
    vec3 ng = normalize(v_normal) * (gl_FrontFacing ? 1.0 : -1.0);

    vec4 mr = texture(metallic_roughness_texture, material_uv(SLOT_METALLIC_ROUGHNESS, v_uv));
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
    Layers m = Layers((material.flags & MATERIAL_FLAG_CLEARCOAT) != 0u, 0.0, ng, 1.0, 1.0, 0.0,
                      (material.flags & MATERIAL_FLAG_SHEEN) != 0u, vec3(0.0), 1.0, 1.0, vec3(0.0), 1.0);
    float transmission = 0.0, thickness = 0.0, clearcoat_roughness = 0.0, sheen_roughness = 0.0;
    if ((material.flags & (MATERIAL_FLAG_CLEARCOAT | MATERIAL_FLAG_TRANSMISSION)) != 0u) {
        vec4 layers = texture(layers_texture, material_uv(SLOT_LAYERS, v_uv));
        m.clearcoat = material.clearcoat.x * layers.r;
        clearcoat_roughness = clamp(material.clearcoat.y * layers.g, 0.04, 1.0);
        transmission = material.transmission.x * layers.b;
        thickness = material.transmission.y * layers.a;
    }
    if (m.clearcoat_on) {
        if ((material.flags & MATERIAL_FLAG_CLEARCOAT_NORMAL_MAP) != 0u) m.clearcoat_n = n;
        m.clearcoat_n_dot_v = clamp(abs(dot(m.clearcoat_n, v)), 1e-4, 1.0);
        float a = clearcoat_roughness * clearcoat_roughness;
        m.clearcoat_alpha2 = a * a;
        m.clearcoat_fresnel = 0.04 + 0.96 * pow(1.0 - m.clearcoat_n_dot_v, 5.0);
    }
    if (m.sheen_on) {
        vec4 sheen = texture(sheen_texture, material_uv(SLOT_SHEEN, v_uv));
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
    uint light_count = uint(scene.light_info.x);
    for (uint i = 0u; i < light_count; ++i) color += punctual_light(s, m, i, v_world_position, ng);
#endif

    float occlusion = 1.0 + material.pbr.w * (texture(occlusion_texture, material_uv(SLOT_OCCLUSION, v_uv)).r - 1.0);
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
    vec3 reflected = reflect(-v, n);
    vec3 prefiltered = textureLod(prefiltered_map, reflected, roughness * scene.environment.y).rgb;
    vec2 brdf = texture(brdf_lut, vec2(n_dot_v, roughness)).rg;
    vec3 ambient = diffuse_color * irradiance + prefiltered * (f0 * brdf.x + brdf.y);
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
    if (scene.probe_origin.w != 0.0) {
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
        vec3 specular = prefiltered * (f0 * brdf.x + brdf.y) * scene.environment.x * specular_occlusion;
        base_ambient = (diffuse_color * probe + specular) * occlusion;
        reflections *= specular_occlusion;
    } else {
        base_ambient = ambient * occlusion * scene.environment.x;
    }
#ifdef TRANSMISSION
    // What a dielectric doesn't reflect it lets through, tinted by its colour.
    vec3 reflectance = f0 * brdf.x + brdf.y;
    base_ambient += (1.0 - reflectance) * base.rgb * ((1.0 - metallic) * transmission) *
                    transmitted_light(n, v, roughness, thickness);
#endif
    // The layers take their share of the environment's light too: the sheen
    // reflects the environment blurred by its roughness, scaled by its
    // albedo; the coat reflects it like any smooth dielectric.
    if (m.sheen_on) {
        vec3 sheen_env = textureLod(prefiltered_map, reflected, sheen_roughness * scene.environment.y).rgb;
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
    vec3 emission = texture(emissive_texture, material_uv(SLOT_EMISSIVE, v_uv)).rgb * material.emissive_factor.rgb;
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
    out_color = vec4(color, 1.0); // alpha 1: a surface's front (probe_sh.comp)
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
