#version 450
void main() {
    const vec2 vertices[3] = vec2[](vec2(3,4),vec2(29,8),vec2(9,27));
    gl_Position = vec4(vertices[gl_VertexIndex] / 16.0 - 1.0, 0, 1);
}
