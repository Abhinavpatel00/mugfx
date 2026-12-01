#version 450
layout(input_attachment_index=0,set=5,binding=0) uniform subpassInput input_color;
layout(location=1) out vec4 color;
void main(){color=subpassLoad(input_color);}
