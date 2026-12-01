#version 450
layout(set=3,binding=0,std430) buffer Output { uint data[]; } b;
layout(location=0) out vec4 color;
void main() {
    uint idx = uint(gl_FragCoord.y) * 8 + uint(gl_FragCoord.x);
    uint previous = atomicAdd(b.data[idx], 1);
    color = previous == 0 ? vec4(1,0,0,1) : vec4(0,1,0,1);
}
