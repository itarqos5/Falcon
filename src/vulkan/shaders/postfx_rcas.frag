#version 450
// The Vulkan twin of kRcasFragment in src/gfx/post_process.cpp.
layout(std140, set = 0, binding = 0) uniform Block {
    vec2 uTargetSize;
    float uSharpness;
} u;
layout(set = 1, binding = 0) uniform sampler2D uSource;
layout(location = 0) in vec2 vUv;
layout(location = 0) out vec4 fragColor;
void main() {
    vec2 px = 1.0 / max(u.uTargetSize, vec2(1.0));
    vec3 c = texture(uSource, vUv).rgb;
    vec3 n = texture(uSource, vUv + vec2(0.0, -px.y)).rgb;
    vec3 s = texture(uSource, vUv + vec2(0.0, px.y)).rgb;
    vec3 w = texture(uSource, vUv + vec2(-px.x, 0.0)).rgb;
    vec3 e = texture(uSource, vUv + vec2(px.x, 0.0)).rgb;
    vec3 nw = texture(uSource, vUv + vec2(-px.x, -px.y)).rgb;
    vec3 ne = texture(uSource, vUv + vec2(px.x, -px.y)).rgb;
    vec3 sw = texture(uSource, vUv + vec2(-px.x, px.y)).rgb;
    vec3 se = texture(uSource, vUv + vec2(px.x, px.y)).rgb;
    vec3 mn = min(min(min(nw, n), min(ne, w)), min(min(c, e), min(sw, s)));
    mn = min(mn, se);
    vec3 mx = max(max(max(nw, n), max(ne, w)), max(max(c, e), max(sw, s)));
    mx = max(mx, se);
    vec3 blur = (n + s + w + e) * 0.25;
    vec3 detail = c - blur;
    float range = max(max(mx.r, mx.g), mx.b) - min(min(mn.r, mn.g), mn.b);
    float contrast = smoothstep(0.02, 0.25, range) * (1.0 - 0.35 * smoothstep(0.45, 1.0, range));
    float amount = u.uSharpness * (0.75 + 0.5 * contrast);
    vec3 sharpened = c + detail * amount;
    fragColor = vec4(clamp(sharpened, mn, mx), 1.0);
}
