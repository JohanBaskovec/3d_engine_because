// Per-frame data shared by the mesh and skybox shaders (descriptor set 0).

layout(set = 0, binding = 0) uniform SceneData {
    mat4 view;
    mat4 proj;
    mat4 view_proj;
    vec4 camera_position; // xyz; w unused
    vec4 sun_direction;   // xyz, towards the sun
    vec4 sun_color;       // rgb * intensity (black = no sun)
    vec4 environment;     // x: environment intensity, y: max LOD of prefiltered_map
    // Sun shadows: cascaded shadow maps (see shadows.c).
    mat4 cascade_view_proj[4]; // world -> each cascade's shadow map
    vec4 cascade_splits;       // view-space distance at which each cascade ends
    vec4 cascade_texel_size;   // world-space size of one shadow map texel, per cascade
    vec4 shadow;               // x: cascades in use (0 = off), y: 1 / map size, z: cascade blend band, w: 1 = tint cascades
    vec4 ao;                   // x: radius (world units), y: power, z: 1 = on; w: mip bias of material textures (surface.glsl)
    vec4 light_info;           // x: number of lights in light_buffer (shaders find theirs through the clusters)
    vec4 pre_rotation;         // xy: cos, sin of the screen rotation (phones; see below)
    // Spot and point light shadows (see shadows.h): layers of local_shadow_map.
    mat4 local_shadow_view_proj[16]; // world -> each layer
    vec4 local_shadow;               // x: 1 / layer size
    vec4 oit;                        // x: 1 / how far the scene reaches from the camera (see mesh.glsl's write_oit)
    vec4 fog;                        // x: density (per unit of distance), y: anisotropy, z: march distance, w: steps (fog.comp)
    vec4 fog_shape;                  // x: height where it starts thinning, y: 1 / falloff height (0 = even),
                                     // z: noise amount (0 = none), w: 1 / noise texture size in world units
    vec4 fog_wind;                   // xyz: how far the noise has drifted (noise texture units)
    // Light probes (see probes.h and mesh.glsl's probe_irradiance).
    vec4 probe_origin;               // xyz: the first probe's position; w: 1 = shade with the probes
    vec4 probe_cell;                 // xyz: spacing between probes
    vec4 probe_dims;                 // xyz: probes along each axis; w: rows per z slice of probe_grid
    // Clustered lights (see light_cluster below): xy: 1 / the render size in pixels; zw: view
    // depth to slice, log(depth) * z + w.
    vec4 clusters;
} scene;

// Image-based lighting, baked from the environment (see environment.c).
layout(set = 0, binding = 1) uniform samplerCube irradiance_map;  // diffuse light per normal direction
layout(set = 0, binding = 2) uniform samplerCube prefiltered_map; // reflections, blurrier at higher mips
layout(set = 0, binding = 3) uniform sampler2D brdf_lut;          // split-sum BRDF: (NdotV, roughness) -> scale, bias
layout(set = 0, binding = 4) uniform samplerCube skybox_map;      // the environment itself
layout(set = 0, binding = 5) uniform sampler2DArrayShadow shadow_map; // one layer per cascade, depth compare
layout(set = 0, binding = 6) uniform sampler2D ao_map;               // screen-space ambient occlusion (1 = open)
layout(set = 0, binding = 8) uniform sampler2DArrayShadow local_shadow_map; // spot and point light shadows, depth compare
layout(set = 0, binding = 9) uniform sampler2D probe_grid; // light probes: irradiance texels, then visibility (probe_grid.glsl), bilinear
layout(set = 0, binding = 10) uniform sampler2D transmission_map; // the picture behind transmissive surfaces, with mips

// Lights besides the sun (see light.h), visible this frame.
const uint LIGHT_DIRECTIONAL = 0u, LIGHT_POINT = 1u, LIGHT_SPOT = 2u;
struct Light {
    vec4 position_range; // xyz: position; w: range (light is zero there)
    vec4 direction_type; // xyz: unit direction the light travels; w: type
    vec4 color;          // rgb * intensity
    vec4 spot;           // x, y: cone scale and offset, cos(angle to axis) * x + y -> 0..1
    vec4 shadow;         // x: first layer of local_shadow_map (-1 = no shadow), y: texel size per unit of distance,
                         // z: 1 = six layers, one per cube face (point lights, very wide spots)
};
// Clustered light culling (see light_clusters.h): the view is cut into
// CLUSTER_X x CLUSTER_Y tiles across the image, and each into CLUSTER_Z slices
// of depth, thicker further away. `clusters` holds a word per cluster (where
// its list of lights starts, and how many: CLUSTER_OFFSET_BITS and the rest),
// then the lists, each the numbers of the lights that can reach that part of
// the view, in increasing order.
const uint CLUSTER_X = 16u, CLUSTER_Y = 9u, CLUSTER_Z = 24u;
const uint CLUSTER_COUNT = CLUSTER_X * CLUSTER_Y * CLUSTER_Z;
const uint CLUSTER_OFFSET_BITS = 20u;
const int MAX_LIGHTS = 1024;
layout(set = 0, binding = 7) readonly buffer LightBuffer {
    Light lights[MAX_LIGHTS];
    uint clusters[];
} light_buffer;

// The word of the cluster at `uv` on the image (0..1), `depth` from the
// camera along its view direction.
uint light_cluster(vec2 uv, float depth) {
    vec2 tile = clamp(uv * vec2(CLUSTER_X, CLUSTER_Y), vec2(0.0), vec2(CLUSTER_X - 1u, CLUSTER_Y - 1u));
    float slice = clamp(log(max(depth, 1e-6)) * scene.clusters.z + scene.clusters.w, 0.0, float(CLUSTER_Z - 1u));
    return light_buffer.clusters[(uint(slice) * CLUSTER_Y + uint(tile.y)) * CLUSTER_X + uint(tile.x)];
}
// A cluster's list: where it starts among the lists, and how long it is.
uint cluster_first(uint cluster) { return CLUSTER_COUNT + (cluster & ((1u << CLUSTER_OFFSET_BITS) - 1u)); }
uint cluster_count(uint cluster) { return cluster >> CLUSTER_OFFSET_BITS; }

// Pre-rotation: on a phone held sideways, the image is drawn rotated to match
// the screen's natural orientation (see swapchain.c). view_proj includes that
// rotation, scene.proj doesn't. These convert between positions on the image
// (normalised device coordinates, -1..1) and the camera's own, unrotated ones.
// On desktops the rotation is 0 and they change nothing.
vec2 image_to_camera_ndc(vec2 ndc) {
    vec2 cs = scene.pre_rotation.xy;
    return vec2(cs.x * ndc.x + cs.y * ndc.y, cs.x * ndc.y - cs.y * ndc.x);
}
vec2 camera_to_image_ndc(vec2 ndc) {
    vec2 cs = scene.pre_rotation.xy;
    return vec2(cs.x * ndc.x - cs.y * ndc.y, cs.y * ndc.x + cs.x * ndc.y);
}

// View-space position of the pixel at `uv` (0..1) whose depth buffer value is
// `depth`, by undoing scene.proj (see mat4_perspective).
vec3 view_position_from_depth(vec2 uv, float depth) {
    float z = -scene.proj[3][2] / (depth + scene.proj[2][2]);
    vec2 ndc = image_to_camera_ndc(uv * 2.0 - 1.0);
    return vec3(ndc * -z / vec2(scene.proj[0][0], scene.proj[1][1]), z);
}
