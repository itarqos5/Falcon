#version 450 compatibility
in vec2 uv;
uniform int number;
layout(location = 0) out vec4 irisFragData[8];
void main() {
    irisFragData[0] = vec4(uv, uv);
    irisFragData[1] = vec4(2.5, -1.0, uv.y, 8.0);
    irisFragData[2] = vec4(gl_FragCoord.xy / 64.0, float(number) / 10.0, 1.0);
}
