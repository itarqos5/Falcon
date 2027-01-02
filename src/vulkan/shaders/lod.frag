#version 450
// The Vulkan twin of kFragmentShader in src/render/lod_renderer.cpp.
layout(location = 0) in vec4 vColorSky;
layout(location = 1) in vec4 vPosBlock;
layout(location = 2) flat in vec3 vKind;
layout(std140, set = 0, binding = 0) uniform Block {
    mat4 uViewProj;
    vec3 uOffset;
    float uCell;
    vec3 uFogColor;
    vec2 uFogRange;
    vec2 uEnvFog;
    vec2 uHoleOrigin;
    float uHoleRadius2;
    float uTileFade;
    vec2 uGrain;
    float uHaze;
} u;
layout(set = 1, binding = 0) uniform sampler2DArray uTex;
layout(set = 1, binding = 2) uniform sampler2D uLightmap;
layout(location = 0) out vec4 frag;
// 4 x 4 Bayer ordered dither (the same matrix as SeedGen Vulkanite's tile fade): pixels appear stippled as uTileFade rises from 0 to 1.
float bayer4(vec2 fragCoord) {
    float x = mod(floor(fragCoord.x), 4.0);
    float y = mod(floor(fragCoord.y), 4.0);
    float xl = mod(x, 2.0), xh = floor(x * 0.5);
    float yl = mod(y, 2.0), yh = floor(y * 0.5);
    float lo = 2.0 * abs(xl - yl) + yl;
    float hi = 2.0 * abs(xh - yh) + yh;
    return (hi * 4.0 + lo + 0.5) / 16.0;
}
void main() {
    vec3 vPos = vPosBlock.xyz;
    vec2 vXZ = vPos.xz;
    float vDist = length(vPos);
    float vLayer = vKind.x, vFlat = vKind.y;
    // A top is laid out along x and z; the sides of north and south along x and up, those of west and east along z and up (v runs down the picture).
    vec3 block = vPos - u.uOffset;
    vec2 vUv = vKind.z < 0.5 ? block.xz : (vKind.z < 2.5 ? vec2(block.x, -block.y) : vec2(block.z, -block.y));
    if (u.uTileFade < 0.0 ? bayer4(gl_FragCoord.xy) < -u.uTileFade : (u.uTileFade < 0.999 && bayer4(gl_FragCoord.xy) >= u.uTileFade)) discard;
    vec2 inChunk = (vXZ - u.uHoleOrigin) * (1.0 / 16.0);
    vec2 chunk = floor(inChunk);
    bool underChunks = dot(chunk, chunk) <= u.uHoleRadius2;
    if (underChunks && vFlat < 0.5) {  // (the sea stays under the chunks anyway: a margin of its own drew a dark line round them)
        vec2 edge = (inChunk - chunk) * 16.0;
        float margin = 1.5 * max(fwidth(vXZ.x), fwidth(vXZ.y));
        if ((edge.x < margin && dot(chunk - vec2(1.0, 0.0), chunk - vec2(1.0, 0.0)) > u.uHoleRadius2) || (edge.x > 16.0 - margin && dot(chunk + vec2(1.0, 0.0), chunk + vec2(1.0, 0.0)) > u.uHoleRadius2) ||
            (edge.y < margin && dot(chunk - vec2(0.0, 1.0), chunk - vec2(0.0, 1.0)) > u.uHoleRadius2) || (edge.y > 16.0 - margin && dot(chunk + vec2(0.0, 1.0), chunk + vec2(0.0, 1.0)) > u.uHoleRadius2)) {
            underChunks = false;
        }
    }
    if (underChunks && vFlat < 0.5) discard;
    vec4 t = texture(uTex, vec3(vUv, vLayer));  // (the mip the chunks would read: a sharper one made the far ground grainier than theirs)
    // A leaf picture's holes show the shade inside the crown: a far crown has no faces in it, so cutting them out showed the sky through forests.
    vec3 rgb = t.a < 0.1 ? textureLod(uTex, vec3(vUv, vLayer), 16.0).rgb * 0.55 : t.rgb;
    {
        vec2 cell = floor((vXZ - u.uOffset.xz) / max(1.0, u.uCell) + 0.01) + u.uGrain;
        float h = fract(sin(dot(cell, vec2(12.9898, 78.233))) * 43758.5453);
        float h2 = fract(sin(dot(cell + vec2(3.1, 7.7), vec2(39.3468, 11.135))) * 24634.6345);
        if (vFlat < 0.5) rgb *= 1.0 + ((h - 0.5) * 0.14 + (h2 - 0.5) * 0.07) * clamp((u.uCell - 1.0) / 3.0, 0.0, 1.0);
    }
    vec3 light = texture(uLightmap, vec2(vColorSky.a, vPosBlock.w) * (15.0 / 16.0) + vec2(0.5 / 16.0)).rgb;
    float d = max(0.0, vDist - u.uFogRange.x);
    float span = max(1.0, u.uFogRange.y - u.uFogRange.x);
    float fogNorm = clamp(d / span, 0.0, 1.0);
    float farOnly = clamp((fogNorm - 0.58) / 0.42, 0.0, 1.0);
    float fog = farOnly * farOnly;
    float env = clamp((vDist - u.uEnvFog.x) / max(1.0, u.uEnvFog.y - u.uEnvFog.x), 0.0, 1.0);
    fog = max(fog, env);
    if (u.uHaze > 0.0) fog = max(fog, 1.0 - exp(-d / u.uHaze));
    vec3 col = rgb * vColorSky.rgb;
    vec3 lit = col * light;
    if (underChunks) lit = vec3(0.065);
    frag = vec4(mix(lit, u.uFogColor, fog), 1.0);
}
