#version 450

layout(location = 0) out vec3 out_color;

void main() {
    const vec2 pos[3] = vec2[](
        vec2( 0.0, -0.65),
        vec2( 0.65,  0.65),
        vec2(-0.65,  0.65)
    );
    const vec3 col[3] = vec3[](
        vec3(1.0, 0.25, 0.25),
        vec3(0.25, 1.0, 0.35),
        vec3(0.25, 0.55, 1.0)
    );
    gl_Position = vec4(pos[gl_VertexIndex], 0.0, 1.0);
    out_color = col[gl_VertexIndex];
}
