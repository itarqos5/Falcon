#version 450 compatibility
in vec2 uv;
flat in vec4 fromVertex;
struct Fog { vec4 color; float density; };
uniform sampler2D hdr;
uniform sampler2D low;
uniform Fog fog;
uniform mat4 matrix;
uniform ivec2 pair;
layout(location = 0) out vec4 irisFragData[8];
void main() {
    irisFragData[0] = texture(hdr, uv) + texelFetch(low, ivec2(3, 5), 0);
    irisFragData[1] = matrix * vec4(1.0, 2.0, 3.0, 4.0);
    irisFragData[2] = vec4(fog.color.rg, fog.density, float(pair.y));
    irisFragData[3] = fromVertex;
}
