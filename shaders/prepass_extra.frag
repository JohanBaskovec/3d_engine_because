#version 450
#extension GL_GOOGLE_include_directive : require

// The depth prepass with TAA or screen-space reflections on: depth and
// normals (see prepass.glsl), plus each pixel's motion since the last frame
// (for TAA's resolve, taa.comp) and how much of the environment its surface
// reflects (for ssr.comp). Uses mesh_velocity.vert.

#include "prepass.glsl"
#include "probe_grid.glsl"

layout(location = 5) in vec4 v_clip;          // this frame's clip-space position (jittered)
layout(location = 6) in vec4 v_previous_clip; // last frame's, with this frame's jitter

layout(location = 1) out vec2 out_velocity; // image uv now minus image uv last frame
// rgb: the share of the environment's light the surface reflects towards the
// camera (f0 * scale + bias from brdf_lut, as mesh.glsl works it out, times
// the material's occlusion); a: its roughness.
layout(location = 2) out vec4 out_surface;
// rgb: the environment's light the lighting pass reflects here, before the
// reflectance and the ambient occlusion: what SSR replaces. a: the cosine
// of the angle the normal map tilts the normal by.
layout(location = 3) out vec4 out_environment;

void main() {
    write_prepass();
    // Both positions carry the same jitter, which cancels out: what's left
    // is how the surface moved on the image. Divided by w here, per pixel:
    // interpolating clip-space positions and then dividing is exact, where
    // interpolating the divided ones wouldn't be. Something that was behind
    // the camera last frame has no sensible place there: it gets none.
    vec2 now = v_clip.xy / v_clip.w;
    vec2 velocity = vec2(0.0);
    if (v_previous_clip.w > 1e-5) velocity = (now - v_previous_clip.xy / v_previous_clip.w) * 0.5;
    out_velocity = velocity;

    // The same material inputs as mesh.glsl's main (the base layer only:
    // clearcoat and sheen are left out).
    vec4 base = texture(base_color_texture, material_uv(SLOT_BASE_COLOR, v_uv)) * material.base_color_factor * v_color;
    vec3 n = shading_normal();
    if (!gl_FrontFacing) n = -n;
    vec4 mr = texture(metallic_roughness_texture, material_uv(SLOT_METALLIC_ROUGHNESS, v_uv));
    float metallic = clamp(material.pbr.x * mr.b, 0.0, 1.0);
    float roughness = clamp(material.pbr.y * mr.g, 0.04, 1.0);
    vec3 v = normalize(scene.camera_position.xyz - v_world_position);
    float n_dot_v = clamp(abs(dot(n, v)), 1e-4, 1.0);
    vec3 f0 = mix(vec3(material.f0), base.rgb, metallic);
    vec2 brdf = texture(brdf_lut, vec2(n_dot_v, roughness)).rg;
    float occlusion = 1.0 + material.pbr.w * (texture(occlusion_texture, material_uv(SLOT_OCCLUSION, v_uv)).r - 1.0);
    out_surface = vec4((f0 * brdf.x + brdf.y) * occlusion, roughness);

    // The environment map in the reflected direction, with the normal map's
    // normal (ssr.comp has only the geometric one, which on a bumpy surface
    // points elsewhere), dimmed where the light probes saw the sky hidden,
    // as mesh.glsl does it.
    vec3 environment = textureLod(prefiltered_map, reflect(-v, n), roughness * scene.environment.y).rgb *
                       scene.environment.x;
    vec3 ng = normalize(v_normal) * (gl_FrontFacing ? 1.0 : -1.0);
    if (scene.probe_origin.w != 0.0) {
        const vec3 luma = vec3(0.2126, 0.7152, 0.0722);
        float open = dot(texture(irradiance_map, n).rgb, luma) * scene.environment.x;
        environment *= clamp(dot(probe_irradiance(v_world_position, n, ng), luma) / max(open, 1e-6), 0.0, 1.0);
    }
    out_environment = vec4(environment, dot(n, ng));
}
