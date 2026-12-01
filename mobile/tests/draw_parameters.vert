#version 450
#extension GL_ARB_shader_draw_parameters : require
layout(location=0) flat out ivec3 draw_params;
void main() {
    const vec2 positions[3] = vec2[3](vec2(-1,-1), vec2(3,-1), vec2(-1,3));
    vec2 p = positions[gl_VertexIndex - gl_BaseVertexARB];
    p.x = p.x * 0.5 + (gl_DrawIDARB == 0 ? -0.5 : 0.5);
    gl_Position = vec4(p, 0, 1);
    draw_params = ivec3(gl_DrawIDARB, gl_BaseVertexARB, gl_BaseInstanceARB);
}
