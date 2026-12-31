#version 450 compatibility
layout(location = 0) in vec2 falconCorner;
uniform mat4 projection;
uniform sampler2D hdr;
out vec2 uv;
flat out vec4 fromVertex;
void main() { uv = falconCorner; fromVertex = texelFetch(hdr, ivec2(10, 20), 0); gl_Position = projection * vec4(falconCorner, 0.0, 1.0); }
