#version 460
layout(input_attachment_index=1, set=6, binding=0) uniform subpassInput depthInput;
layout(location=0) out vec4 outColor;
void main() { float d = subpassLoad(depthInput).r; outColor = vec4(d,0,0,1); }
