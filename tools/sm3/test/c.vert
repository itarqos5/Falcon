#version 450 compatibility
layout(location = 0) in vec2 falconCorner;
uniform mat4 projection;
out vec2 uv;
void main() { uv = falconCorner; gl_Position = projection * vec4(falconCorner, 0.0, 1.0); }
