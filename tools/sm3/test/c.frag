#version 450 compatibility
in vec2 uv;
uniform sampler2D first;
layout(location = 0) out vec4 irisFragData[8];
void main() { irisFragData[0] = vec4(texture(first, uv).rg, gl_FragCoord.y / 1024.0, 1.0); }
