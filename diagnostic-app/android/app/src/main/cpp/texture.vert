#version 450
layout(location = 0) out vec2 uv;
vec2 p[3] = vec2[](vec2(0.05, -0.7), vec2(0.95, -0.7), vec2(0.5, 0.8));
vec2 t[3] = vec2[](vec2(0, 0), vec2(1, 0), vec2(0.5, 1));
void main() { gl_Position = vec4(p[gl_VertexIndex], 0, 1); uv = t[gl_VertexIndex]; }
