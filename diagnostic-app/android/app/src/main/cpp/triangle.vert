#version 450
layout(location = 0) out vec3 color;
vec2 p[3] = vec2[](vec2(-0.95, -0.7), vec2(-0.05, -0.7), vec2(-0.5, 0.8));
vec3 c[3] = vec3[](vec3(1, 0, 0), vec3(0, 1, 0), vec3(0, 0, 1));
void main() { gl_Position = vec4(p[gl_VertexIndex], 0, 1); color = c[gl_VertexIndex]; }
