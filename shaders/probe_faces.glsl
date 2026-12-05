// One batch of light probes being baked (see probes.h): the cube faces each
// is drawn into. Set 2 of probe.vert, probe.frag and probe_sh.comp.

const uint PROBE_FACE_SIZE = 16u; // texels per side of a face (probes.h)

layout(set = 2, binding = 0) uniform ProbeFaces {
    mat4 view_proj[16 * 6]; // per probe, per face (+X, -X, +Y, -Y, +Z, -Z)
    vec4 eye[16];           // xyz: the probe's position; w: its index in the grid
    // Each face's camera axes: a texel at (x, y) in -1..1 across the face
    // looks along forward + right * x - up * y (the projection flips y).
    vec4 face_right[6];
    vec4 face_up[6];
    vec4 face_forward[6];
    vec4 batch; // x: probes in this batch
} faces;
