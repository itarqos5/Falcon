#version 450
// The Vulkan twin of kVertexShader in src/render/lod_renderer.cpp (the levels of detail beyond the loaded chunks). Every uniform of the program is in the block; the fragment shader
// declares the same.
layout(location = 0) in vec4 aPos;     // x and z in cells, y in blocks, inside the tile; w: the layer of the picture
layout(location = 1) in vec4 aColor;   // rgb: the tint with the shade of the face in it; a: the face (0 top, 1 north, 2 south, 3 west, 4 east), corner, flat bit and AO
layout(location = 2) in vec4 aLight;   // sky light, block light (0..1: level / 15)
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
// Three outputs and no more: this shader is what a long view costs, and on many graphics cards each output a vertex hands on is paid for.
// The pixel shader works the rest out (the distance, the place in the picture) from where the pixel is.
layout(location = 0) out vec4 vColorSky;   // the colour, and the sky light
layout(location = 1) out vec4 vPosBlock;   // where it is, from the camera, and the block light
layout(location = 2) flat out vec3 vKind;  // the picture's layer, the flat bit and the face
void main() {
    vec3 block = vec3(aPos.x * u.uCell, aPos.y, aPos.z * u.uCell);
    vec3 p = block + u.uOffset;
    float dist = length(p);
    int bits = int(aColor.a * 255.0 + 0.5);
    int face = bits & 7;
    // The sea (bit 5) at the height of the chunks' own water, 8/9 of its block. A whole block high, a row of pixels of the LOD stood clear
    // of the chunks' water at the far edge of the circle and drew a dark line round it.
    p.y -= float((bits >> 5) & 1) / 9.0;
    int corner = (bits >> 3) & 3;
    float grow = min(0.04, 0.005 + 0.00002 * dist);
    float alongX = corner >= 2 ? 1.0 : -1.0;
    float alongZ = (corner == 1 || corner == 2) ? 1.0 : -1.0;
    float down = (corner == 0 || corner == 3) ? -1.0 : 0.0;
    vec3 grown = vec3(0.0);
    if (face == 0) grown = vec3(alongX, 0.0, alongZ) * grow;
    else if (face < 3) grown = vec3(alongX * grow, down * grow, 0.0);
    else grown = vec3(0.0, down * grow, alongX * grow);
    gl_Position = u.uViewProj * vec4(p + grown, 1.0);
    gl_Position.z = (gl_Position.z + gl_Position.w) * 0.5;
    int aoBits = (bits >> 6) & 3;
    float ao = 0.4 + 0.2 * float(aoBits);
    vColorSky = vec4(aColor.rgb * ao, aLight.x);
    vPosBlock = vec4(p, aLight.y);
    vKind = vec3(aPos.w, float((bits >> 5) & 1), float(face));
}
