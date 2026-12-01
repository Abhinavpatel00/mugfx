#version 450
layout(set=3,binding=0,std430) readonly buffer Audio { vec4 tint; } audio;
layout(location=0) out vec4 color;
void main(){ color=audio.tint; }
