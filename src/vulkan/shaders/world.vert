#version 450
// The Vulkan twin of kWorldVertexBody in src/render/world_renderer.cpp (the terrain). Every uniform of the program is in the block; the fragment shader declares the same.
layout(location = 0) in vec4 aPos;    // x, y, z inside the section (1/1024 block), and the texture layer
layout(location = 1) in vec2 aUv;     // 1/1024 of a texture repeat
layout(location = 2) in vec4 aColor;  // tint colour, and the shade of the face's direction
layout(location = 3) in vec4 aLight;  // sky light, block light, the face's direction (1 + the Face number; 0: not known)
layout(location = 4) in vec4 aSectionOffset;  // when drawing many sections in one call: the section's corner (one per command) and its fade
layout(location = 5) in float aSectionAlphaCut;  // ... and its alpha-test threshold (one per command)
layout(std140, set = 0, binding = 0) uniform Block {
    mat4 uViewProj;
    vec3 uOffset;
    float uInstanced;
    vec3 uFogColor;
    vec2 uFogRange;
    vec2 uEnvFog;
    float uAlphaCut;
    float uGamma;
    float uFade;
    vec3 uHeldOrigin;
    float uHeldOn;
    float uEndTime;
    float uEndPortalLayer;
    float uEndGatewayLayer;
} u;
// Packed into as few locations as they fit (world.frag reads them the same way): each location is one more thing to pass on per vertex, and AMD's Vulkan
// compiler does not pack them itself as its OpenGL one does. That made the terrain's vertex work take almost twice as long as under OpenGL.
layout(location = 0) out vec4 vUvLight;       // uv, light
layout(location = 1) flat out vec3 vFlat;     // layer, face, alpha cut
layout(location = 2) out vec4 vTintFade;      // tint, fade
layout(location = 3) out vec4 vPosDist;       // position, distance
layout(location = 4) out vec4 vTexProj;
layout(constant_id = 3) const bool END_PORTAL = false;  // (as in world.frag: nothing is passed on for a starfield no pixel reads)
void main() {
    vec3 p = aPos.xyz * (1.0 / 1024.0) + (u.uInstanced > 0.5 ? aSectionOffset.xyz : u.uOffset);
    gl_Position = u.uViewProj * vec4(p, 1.0);
    gl_Position.z = (gl_Position.z + gl_Position.w) * 0.5;
    if (END_PORTAL) {
        vec4 projection = gl_Position * 0.5;
        projection.xy = vec2(projection.x + projection.w, projection.y + projection.w);
        projection.zw = gl_Position.zw;
        vTexProj = projection;
    }
    vUvLight = vec4(aUv * (1.0 / 1024.0), aLight.xy);
    vFlat = vec3(aPos.w, floor(aLight.z * 255.0 + 0.5), u.uInstanced > 0.5 ? aSectionAlphaCut : u.uAlphaCut);
    vTintFade = vec4(aColor.rgb * aColor.a, u.uInstanced > 0.5 ? aSectionOffset.w : u.uFade);
    vPosDist = vec4(p, length(p));
}
