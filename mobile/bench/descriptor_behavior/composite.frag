#version 450
layout(set=0,binding=0) uniform texture2D source_image;
layout(set=1,binding=0) uniform sampler source_sampler;
layout(set=3,binding=0,std430) readonly buffer Audio { vec4 tint; } audio;
layout(location=0) out vec4 color;
void main(){ color=texture(sampler2D(source_image,source_sampler),vec2(0.5))*audio.tint; }
