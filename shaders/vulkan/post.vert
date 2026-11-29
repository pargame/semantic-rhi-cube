#version 450

layout(location = 0) out vec2 outUV;

void main() {
    vec2 p = vec2((gl_VertexIndex == 1) ? 3.0 : -1.0, (gl_VertexIndex == 2) ? 3.0 : -1.0);
    gl_Position = vec4(p, 0.0, 1.0);
    outUV = vec2(p.x * 0.5 + 0.5, 0.5 - p.y * 0.5);
}
