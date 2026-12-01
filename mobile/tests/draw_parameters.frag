#version 450
layout(location=0) flat in ivec3 draw_params;
layout(location=0) out vec4 color;
void main() { color = vec4(draw_params.x == 0 ? 1 : 0, draw_params.x == 1 ? 1 : 0,
                           draw_params.y == 1 && draw_params.z == 1 ? 1 : 0, 1); }
