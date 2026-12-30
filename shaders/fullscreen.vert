#version 460
layout(location = 0) out vec2 outUv;
void main() {
    // One oversized triangle. The viewport is flipped, so +y in clip space is up.
    vec2 p = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2);
    outUv = vec2(p.x, 1 - p.y);
    gl_Position = vec4(p * 2 - 1, 0, 1);
}
