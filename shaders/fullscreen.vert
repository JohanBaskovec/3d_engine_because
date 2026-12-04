#version 450

// One triangle covering the screen: vertices (-1,-1), (3,-1), (-1,3).

void main() {
    vec2 pos = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2) * 2.0 - 1.0;
    gl_Position = vec4(pos, 0.0, 1.0);
}
