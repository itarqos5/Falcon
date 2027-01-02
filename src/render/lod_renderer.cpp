#include "falcon/render/lod_renderer.hpp"

#include "falcon/util/log.hpp"

#include <cstdio>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <functional>
#include <thread>
#include <unordered_set>

namespace falcon {
namespace {

// The shaders: a tile's vertices carry their place in the tile (x and z in cells, y in blocks), the picture of the face (a layer of the block texture array) and its tint, with the
// shade of the face already in it. The picture is laid on the face once a block (the coordinates are in blocks, and the array repeats), the way Distant Horizons and Voxy draw their
// distant blocks, and lit with the sky light of the world's own light map, so it follows the time of day. Fog is the world's, so LODs and chunks melt into the same haze.
// (The Vulkan twins are src/vulkan/shaders/lod.vert and lod.frag.)
constexpr char kVertexShader[] = R"(// vk: lod.vert
#version 330 core
layout(location = 0) in vec4 aPos;     // x and z in cells, y in blocks, inside the tile; w: the layer of the picture
layout(location = 1) in vec4 aColor;   // rgb: the tint with the shade of the face in it; a: the face (0 top, 1 north, 2 south, 3 west, 4 east), from bit 3 which corner of its quad this is (two bits), bit 5: the picture is read at its smallest size, bits 6-7: ambient occlusion
layout(location = 2) in vec4 aLight;   // sky light, block light (0..1: level / 15, as the chunks' vertices carry them)
uniform mat4 uViewProj;
uniform vec3 uOffset;                  // where the tile's corner is, relative to the camera
uniform float uCell;                   // the width of a cell, in blocks
uniform float uTileFade;               // tile alpha (the authoritative coverage path always supplies 1)
// Three outputs and no more: this shader is what a long view costs, and on many graphics cards each output a vertex hands on is paid for.
// The pixel shader works the rest out (the distance, the place in the picture) from where the pixel is.
out vec4 vColorSky;   // the colour, and the sky light
out vec4 vPosBlock;   // where it is, from the camera, and the block light
flat out vec3 vKind;  // the picture's layer, the flat bit and the face
void main() {
    vec3 block = vec3(aPos.x * uCell, aPos.y, aPos.z * uCell);  // in blocks from the tile's corner, which is a whole number of blocks: a picture lines up from tile to tile
    vec3 p = block + uOffset;
    float dist = length(p);
    int bits = int(aColor.a * 255.0 + 0.5);
    int face = bits & 7;
    // The sea (bit 5) at the height of the chunks' own water, 8/9 of its block. A whole block high, a row of pixels of the LOD stood clear
    // of the chunks' water at the far edge of the circle and drew a dark line round it.
    p.y -= float((bits >> 5) & 1) / 9.0;
    int corner = (bits >> 3) & 3;
    // Sub-pixel quad growth to seal T-junction cracks without inflating or deforming distant mountains:
    float grow = min(0.04, 0.005 + 0.00002 * dist);
    float alongX = corner >= 2 ? 1.0 : -1.0;                    // the corners run (low, low), (low, high), (high, high), (high, low) along the quad's two axes
    float alongZ = (corner == 1 || corner == 2) ? 1.0 : -1.0;
    float down = (corner == 0 || corner == 3) ? -1.0 : 0.0;     // a wall also grows down (never up, so it does not rise over the top it holds)
    vec3 grown = vec3(0.0);
    if (face == 0) grown = vec3(alongX, 0.0, alongZ) * grow;
    else if (face < 3) grown = vec3(alongX * grow, down * grow, 0.0);
    else grown = vec3(0.0, down * grow, alongX * grow);
    gl_Position = uViewProj * vec4(p + grown, 1.0);
    // The chunks' own smooth-lighting curve (mesher emitCube): a vertex with 0..3 full-block corners round it is shaded by (1 - 0.2 * occluders), 0.4..1.0. The face shade is already in aColor.rgb (palette of the face), so this is the only extra shade here.
    int aoBits = (bits >> 6) & 3;
    float ao = 0.4 + 0.2 * float(aoBits);
    vColorSky = vec4(aColor.rgb * ao, aLight.x);
    vPosBlock = vec4(p, aLight.y);
    vKind = vec3(aPos.w, float((bits >> 5) & 1), float(face));
}
)";

constexpr char kFragmentShader[] = R"(// vk: lod.frag
#version 330 core
in vec4 vColorSky;
in vec4 vPosBlock;
flat in vec3 vKind;
uniform vec2 uHoleOrigin;              // the corner of the chunk the player is in, relative to the camera
uniform float uHoleRadius2;            // the chunks drawn as chunks: those whose distance (in chunks) from that one is at most this, squared; -1: none
uniform sampler2DArray uTex;           // the block pictures, mip-mapped: far away a block is its average colour
uniform sampler2D uLightmap;           // the world's light map: sky light across, block light down
uniform vec3 uFogColor;
uniform vec2 uFogRange;                // the world's fog: start, end (distance from the camera)
uniform float uHaze;                   // the End's: how many blocks past the chunks the ground takes to fade most of the way into the dark (0: none)
uniform vec2 uEnvFog;                  // the fog of the medium the eyes are in (water); far away when there is none
uniform float uCell;                   // the width of a cell in blocks (the same value the vertex shader has): the grain below is one cell at a time
uniform vec3 uOffset;                  // the tile's corner relative to the camera (as in the vertex shader)
uniform vec2 uGrain;                   // the tile's corner in its own cells, in the world
uniform float uTileFade;               // 1: solid; below 1: a newly built tile dissolving in (Bayer-dithered discard, no blending)
out vec4 frag;
// 4 x 4 Bayer ordered dither, the same matrix as SeedGen Vulkanite's tile fade: pixels appear stippled as uTileFade rises from 0 to 1.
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
    vec3 block = vPos - uOffset;
    vec2 vUv = vKind.z < 0.5 ? block.xz : (vKind.z < 2.5 ? vec2(block.x, -block.y) : vec2(block.z, -block.y));
    // Above zero: that share of the pixels. Below zero: the rest of them, for the coarser tile that the first is replacing.
    if (uTileFade < 0.0 ? bayer4(gl_FragCoord.xy) < -uTileFade : (uTileFade < 0.999 && bayer4(gl_FragCoord.xy) >= uTileFade)) discard;
    // The chunks are drawn where the LODs are not (see LodRenderer::render): a cell inside the circle of chunks is not drawn, except the sea, which stays there as dark as the sea floor under
    // the chunks' own water: the chunks' water is see-through, and at the edge of the circle the eye looks through it past the last chunk, where nothing else would be behind it.
    vec2 inChunk = (vXZ - uHoleOrigin) * (1.0 / 16.0);
    vec2 chunk = floor(inChunk);
    bool underChunks = dot(chunk, chunk) <= uHoleRadius2;
    if (underChunks && vFlat < 0.5) {  // (the sea stays under the chunks anyway: a margin of its own drew a dark line round them)
        // Where the circle ends, a pixel or two of the LOD stays under the edge of the chunks: the LOD's cut and the chunks' edge are rasterized separately, and a pixel that neither had showed
        // as a dotted line (flickering as the camera moves). The chunks are drawn over it.
        vec2 edge = (inChunk - chunk) * 16.0;
        float margin = 1.5 * max(fwidth(vXZ.x), fwidth(vXZ.y));
        if ((edge.x < margin && dot(chunk - vec2(1.0, 0.0), chunk - vec2(1.0, 0.0)) > uHoleRadius2) || (edge.x > 16.0 - margin && dot(chunk + vec2(1.0, 0.0), chunk + vec2(1.0, 0.0)) > uHoleRadius2) ||
            (edge.y < margin && dot(chunk - vec2(0.0, 1.0), chunk - vec2(0.0, 1.0)) > uHoleRadius2) || (edge.y > 16.0 - margin && dot(chunk + vec2(0.0, 1.0), chunk + vec2(0.0, 1.0)) > uHoleRadius2)) {
            underChunks = false;
        }
    }
    if (underChunks && vFlat < 0.5) discard;
    vec4 t = texture(uTex, vec3(vUv, vLayer));  // (the mip the chunks would read: a sharper one made the far ground grainier than theirs)
    // A leaf picture's holes show the shade inside the crown: a far crown has no faces in it, so cutting them out showed the sky through forests.
    vec3 rgb = t.a < 0.1 ? textureLod(uTex, vec3(vUv, vLayer), 16.0).rgb * 0.55 : t.rgb;
    // The grain of the ground, once a cell is wider than a picture: a few per cent of light either way, cell by cell, from the place's own seed (v1.4.5's
    // noise pass, like Distant Horizons'): the mip maps of a far picture have averaged the grain away, and without this a field of 16-block cells is one
    // flat sheet of one colour.
    {
        vec2 cell = floor((vXZ - uOffset.xz) / max(1.0, uCell) + 0.01) + uGrain;  // (of the world's ground, not the camera's: it stays put as the player moves)
        float h = fract(sin(dot(cell, vec2(12.9898, 78.233))) * 43758.5453);
        float h2 = fract(sin(dot(cell + vec2(3.1, 7.7), vec2(39.3468, 11.135))) * 24634.6345);
        if (vFlat < 0.5) rgb *= 1.0 + ((h - 0.5) * 0.14 + (h2 - 0.5) * 0.07) * clamp((uCell - 1.0) / 3.0, 0.0, 1.0);  // (a block-sized cell is left as the chunks are)
    }
    vec3 light = texture(uLightmap, vec2(vColorSky.a, vPosBlock.w) * (15.0 / 16.0) + vec2(0.5 / 16.0)).rgb;  // the chunk's own light map formula, per vertex
    // Distant Horizons style haze: none at all through the near and the middle distance, where the cells are still sharp enough to be looked at, and then a smooth
    // fade over the last part of the range into the sky's own colour, so the horizon dissolves instead of the whole field wearing a milky veil.
    float d = max(0.0, vDist - uFogRange.x);
    float span = max(1.0, uFogRange.y - uFogRange.x);
    float fogNorm = clamp(d / span, 0.0, 1.0);
    float farOnly = clamp((fogNorm - 0.58) / 0.42, 0.0, 1.0);
    float fog = farOnly * farOnly;
    float env = clamp((vDist - uEnvFog.x) / max(1.0, uEnvFog.y - uEnvFog.x), 0.0, 1.0);
    fog = max(fog, env);
    // The End's islands stand against a black sky: at full brightness to the horizon the ring of outer islands read as a pale seam round the main one.
    if (uHaze > 0.0) fog = max(fog, 1.0 - exp(-d / uHaze));
    // The chunks are lit exactly this way: texture * biome tint * face shade * vertex AO * the light map. Face shade is
    // already in the vertex colour (buildVoxels), the vertex AO is the chunks' own curve, and the light map below is
    // sampled with the vertex's real sky/block light levels, exactly as the chunk fragment shader does.
    vec3 col = rgb * vColorSky.rgb;
    vec3 lit = col * light;
    if (underChunks) lit = vec3(0.065);
    frag = vec4(mix(lit, uFogColor, fog), 1.0);
}
)";

constexpr int kCells = LodRenderer::kCells;
constexpr int kSea = worldgen::LodSurface::kSeaLevel;
constexpr float kEndHazeBlocks = 1600.0f;

// A tile being made: its grid, filled a band of rows at a time by as many jobs as there are threads (LodRenderer::request). The last band to finish meshes it, so a
// tile of the finest cells - about a tenth of a second of noise and density - is made in a tenth of that time on eight cores, which is what makes the horizon fill in
// almost at once. The bands share nothing but the grid (each writes its own rows) and the counter, so there is no lock in the work.
struct TileBuild {
    bool smooth = true;  // the Smooth Lighting option
    int level = 0, tx = 0, tz = 0;
    int epoch = 0;
    int cell = 0;
    int originX = 0, originZ = 0;
    double size = 0.0, askedFrom = 0.0, centreX = 0.0, centreZ = 0.0;
    float priority = 0.0f;
    worldgen::LodGrid grid;
    // The hybrid real data: the chunk summaries the tile can touch (its own chunk span plus a one-cell ring) and the
    // versions they were when it was asked for.
    bool hybrid = false;
    bool fullReal = false;  // every chunk the tile can touch has a summary: the predicted sample is not needed at all
    int baseChunkX = 0, baseChunkZ = 0, realSide = 0;
    std::uint64_t realStamp = 0;
    std::uint64_t realVersion = 0;  // the version of the summary store when it was asked for (see LodRenderer::realVersion_)
    int realColumns = 0, totalColumns = 0;  // diagnostics: how much of the finished grid came from real summaries
    std::vector<worldgen::LodSummaryPtr> real;
};
// The most quads a tile can hold: a top for every cell and, on each of its four sides, a wall of as many bands as the ground has layers (see wallBands).
constexpr std::uint32_t kMaxQuads = kCells * kCells * LodRenderer::kMaxQuadsPerCell;

// The one index list every tile shares: quad n is vertices 4n..4n+3, drawn as two triangles.
std::vector<std::uint32_t> makeIndices() {
    std::vector<std::uint32_t> out;
    out.reserve(static_cast<std::size_t>(kMaxQuads) * 6);
    for (std::uint32_t q = 0; q < kMaxQuads; ++q) {
        for (const std::uint32_t i : {0u, 1u, 2u, 0u, 2u, 3u}) out.push_back(q * 4 + i);
    }
    return out;
}

using Colour = std::array<std::uint8_t, 3>;
constexpr Colour kWhite{255, 255, 255};

// A band of the side of a cliff: from y = low to y = high, one picture, one tint.
struct Band {
    int low, high;
    std::uint16_t layer;
    Colour tint;
};

// The picture of the top of a column: the leaves of its trees, the sea, or what the ground is made of. A real column
// carries the layer of the block that is really there (set by WorldRenderer from BlockModels), which wins.
std::uint16_t topLayer(const worldgen::LodColumn& c, const LodTextures& t) {
    using worldgen::LodGround;
    if (c.topLayer != 0) return c.topLayer;
    if (c.lava) return t.lava;
    if (c.water) return c.ice ? t.ice : t.water;
    if (c.tree > 0) return t.leaves[std::min<std::size_t>(c.tree, t.leaves.size() - 1)];
    switch (c.ground) {
        case LodGround::Grass: return t.grassTop;
        case LodGround::Sand: return t.sand;
        case LodGround::Terracotta: return t.terracotta;
        case LodGround::Snow: return t.snow;
        case LodGround::Stone: return t.stone;
        case LodGround::Mycelium: return t.mycelium;
        case LodGround::Gravel: return t.gravel;
        case LodGround::Netherrack: return t.netherrack;
        case LodGround::SoulSand: return t.soulSand;
        case LodGround::Basalt: return t.basalt;
        case LodGround::CrimsonNylium: return t.crimsonNylium;
        case LodGround::WarpedNylium: return t.warpedNylium;
        case LodGround::EndStone: return t.endStone;
        case LodGround::Water: return t.sand;
    }
    return t.stone;
}

// How high each square of a tile is solid: the lowest ground of its columns (under a crown there is air, so trees do not count), none where a column is empty.
LodRenderer::Solid solidOf(const worldgen::LodGrid& grid) {
    constexpr int kSide = LodRenderer::kOccluders, kStep = kCells / kSide;
    LodRenderer::Solid out;
    for (int b = 0; b < kSide; ++b) {
        for (int a = 0; a < kSide; ++a) {
            int lowest = 32767;
            for (int j = b * kStep; j < (b + 1) * kStep; ++j) {
                for (int i = a * kStep; i < (a + 1) * kStep; ++i) {
                    const worldgen::LodColumn& c = grid.at(i, j);
                    lowest = std::min(lowest, c.empty || c.structure ? static_cast<int>(LodRenderer::kNoSolid) : c.height - c.canopy);
                }
            }
            out[static_cast<std::size_t>(b * kSide + a)] = static_cast<std::int16_t>(lowest);
        }
    }
    return out;
}

// The bands of the wall of column `c` between `low` and `high` (a wall is made by the higher of two columns; `low` is the top of the lower one), the highest first, each with the
// picture of the block it is: the leaves of a tree on top (they stand over the ground), the topmost block of the ground, the earth under it, then stone, and deepslate under y 4
// (the game mixes the two between y 8 and 0). At most kMaxBands.
constexpr int kMaxBands = LodRenderer::kMaxBands;
int wallBands(const worldgen::LodColumn& c, int low, int high, const LodTextures& t, std::array<Band, kMaxBands>& out, bool useBands, bool hollow = false) {
    using worldgen::LodGround;
    int n = 0;
    const auto add = [&](int from, int to, std::uint16_t layer, const Colour& tint) {  // the part of [to, from] inside the wall
        const int hi = std::min(from, high), lo = std::max(to, low);
        if (hi <= lo || n >= kMaxBands) return;
        if (n > 0) {
            Band& last = out[static_cast<std::size_t>(n - 1)];
            if (last.layer == layer && last.tint == tint && last.low == hi) {  // the same block as the band above: one band
                last.low = lo;
                return;
            }
        }
        out[static_cast<std::size_t>(n++)] = {lo, hi, layer, tint};
    };
    // A real column carries its own material profile (worldgen/lod_real.hpp): the runs the chunk really has are the
    // wall the chunk would show, holes and all (a run with no picture is a gap of air, and no quad is made across it),
    // and only what lies below the sample falls back to stone and deepslate. A predicted column has no blocks to show
    // and keeps the family layering below.
    if (useBands && c.bandCount > 0) {
        // A tree column's air gap (between a leaf block and the ground) is filled with the leaves: the column is drawn as a solid
        // crown, as the predicted path draws one, instead of a see-through hole under the greenery. A floating block that is not
        // a crown keeps its real gap (testRealWallGap).
        const std::uint16_t leafLayer = c.real && c.sideLayer != 0 ? c.sideLayer
                                                                  : t.leaves[std::min<std::size_t>(static_cast<std::size_t>(c.tree), t.leaves.size() - 1)];
        const Colour leafTint{c.r, c.g, c.b};
        Colour previousTint = leafTint;  // (the band above a gap: the leaves, usually)
        // A tree's runs are read only down to its ground. The chunk's sample holds a few runs, and a jungle or dark oak crown uses them all before the
        // ground: what was left over was filled with stone, a pillar as high as the crown. Under the ground the column is layered like any other.
        const bool tree = c.canopy > 0 && !c.water;
        const int ground = c.height - c.canopy;
        const int bottom = tree ? std::max(low, ground) : low;
        bool onTrunk = false;  // (the last run was wood: a trunk whose end the sample did not reach goes on to the ground)
        std::uint16_t trunkLayer = 0;
        std::uint16_t previousLayer = leafLayer;
        int y = high;
        for (int i = 0; i < c.bandCount && y > bottom && n < kMaxBands; ++i) {
            const worldgen::LodBand& band = c.bands[static_cast<std::size_t>(i)];
            if (band.thickness == 0) continue;
            const int to = band.thickness >= 255 ? bottom : std::max(bottom, y - static_cast<int>(band.thickness));
            onTrunk = tree && band.layer != 0 && (band.layer == t.log || std::find(t.logs.begin(), t.logs.end(), band.layer) != t.logs.end());
            if (onTrunk) trunkLayer = band.layer;
            if (band.layer != 0) {
                previousTint = Colour{band.r, band.g, band.b};
                previousLayer = band.layer;
                add(y, to, band.layer, previousTint);
            } else if (c.structure) {
                // A gap with more of the building under it is a room; with nothing under it, the building ends here and the ground begins.
                bool more = false;
                for (int k = i + 1; k < c.bandCount; ++k) more = more || c.bands[static_cast<std::size_t>(k)].layer != 0;
                if (!more) break;
                add(y, to, previousLayer, previousTint);
            } else if (tree) {
                // Under a crown: air for the near cells (hollow), so a tree stands on its trunk; further away, leaves to the ground.
                if (!hollow && leafLayer != 0) add(y, to, leafLayer, previousTint);
            } else {
                // A cave mouth or an overhang. No faces are made inside it, so leaving it open showed the sky through the hill: it is
                // drawn as the material under it, in shadow.
                std::uint16_t layer = t.stone;
                Colour under = kWhite;
                for (int k = i + 1; k < c.bandCount; ++k) {
                    const worldgen::LodBand& next = c.bands[static_cast<std::size_t>(k)];
                    if (next.layer != 0 && next.thickness != 0) {
                        layer = next.layer;
                        under = Colour{next.r, next.g, next.b};
                        break;
                    }
                }
                for (std::uint8_t& v : under) v = static_cast<std::uint8_t>(v * 7 / 10);
                add(y, to, layer, under);
            }
            y = std::max(to, bottom);
        }
        if (tree) {
            if (y > bottom) {
                if (c.structure) {
                } else if (onTrunk) add(y, bottom, trunkLayer, kWhite);
                else if (!hollow && leafLayer != 0) add(y, bottom, leafLayer, previousTint);
            }
            const int base = c.structure ? std::max(y, ground) : ground;  // (where the ground layers begin)
            if (base > low) {
                worldgen::LodColumn under = c;
                under.height = static_cast<std::int16_t>(base);
                under.r = under.g = under.b = 255;
                under.canopy = 0;
                under.tree = 0;
                under.bandCount = 0;
                under.sideLayer = 0;
                std::array<Band, kMaxBands> rest;
                const int count = wallBands(under, low, std::min(base, high), t, rest, false);
                for (int k = 0; k < count; ++k) add(rest[static_cast<std::size_t>(k)].high, rest[static_cast<std::size_t>(k)].low, rest[static_cast<std::size_t>(k)].layer, rest[static_cast<std::size_t>(k)].tint);
            }
            return n;
        }
        if (y > low) {  // below the sample: stone, and deepslate under y 4 (the game mixes the two between y 8 and 0)
            if (y > 4) {
                add(y, 4, t.stone, kWhite);
                y = 4;
            }
            add(y, low, t.deepslate, kWhite);
        }
        return n;
    }
    const Colour top{c.r, c.g, c.b};
    if (c.water) {  // a sea has no layers to show
        add(high, low, c.real && c.sideLayer != 0 ? c.sideLayer : (c.lava ? t.lava : (c.ice ? t.ice : t.water)), top);
        return n;
    }
    const int ground = c.height - c.canopy;
    if (c.canopy > 0)
        add(c.height, ground, c.real && c.sideLayer != 0 ? c.sideLayer : t.leaves[std::min<std::size_t>(c.tree, t.leaves.size() - 1)], top);
    // The topmost block, and the layers under it (thickness in blocks): earth, sand over sandstone, and so on.
    struct Layer {
        int thickness;
        std::uint16_t layer;
    };
    std::uint16_t strip = t.stone;
    std::array<Layer, 2> layers{};
    int layerCount = 0;
    switch (c.ground) {
        case LodGround::Grass: strip = t.grassSide, layers[0] = {3, t.dirt}, layerCount = 1; break;
        case LodGround::Mycelium: strip = t.myceliumSide, layers[0] = {3, t.dirt}, layerCount = 1; break;
        case LodGround::Sand: strip = t.sand, layers[0] = {3, t.sand}, layers[1] = {6, t.sandstone}, layerCount = 2; break;
        case LodGround::Terracotta: strip = t.terracotta, layers[0] = {10, t.terracotta}, layerCount = 1; break;
        case LodGround::Snow: strip = c.bareSnow ? t.snow : t.snowSide, layers[0] = {3, c.bareSnow ? t.snow : t.dirt}, layerCount = 1; break;
        case LodGround::Gravel: strip = t.gravel, layers[0] = {4, t.gravel}, layerCount = 1; break;
        case LodGround::Stone: strip = t.stone; break;  // bare rock: stone all the way
        case LodGround::Netherrack: strip = t.netherrack; break;
        case LodGround::SoulSand: strip = t.soulSand, layers[0] = {3, t.netherrack}, layerCount = 1; break;
        case LodGround::Basalt: strip = t.basaltSide, layers[0] = {4, t.blackstone}, layerCount = 1; break;
        case LodGround::CrimsonNylium: strip = t.crimsonNyliumSide, layers[0] = {3, t.netherrack}, layerCount = 1; break;
        case LodGround::WarpedNylium: strip = t.warpedNyliumSide, layers[0] = {3, t.netherrack}, layerCount = 1; break;
        case LodGround::EndStone: strip = t.endStone; break;
        case LodGround::Water: strip = t.sand; break;
    }
    // A real column shows the side picture of the block that is really there (a grass block's side, not its top).
    if (c.real && c.sideLayer != 0) strip = c.sideLayer;
    int y = ground;
    // A grass side takes the column's grass colour on its fringe, as the chunks' does. (Rounded to 32 steps a channel: a blend of biomes does not make
    // a picture of every shade.)
    if (t.models != nullptr && strip == t.grassSide && c.ground == LodGround::Grass) {
        char name[32];
        std::snprintf(name, sizeof(name), "minecraft:grassside|%02x%02x%02x", (c.grassR & 0xf8) | 4, (c.grassG & 0xf8) | 4, (c.grassB & 0xf8) | 4);
        if (const std::uint16_t tinted = t.models->layerFor(name); tinted != 0) strip = tinted;
    }
    add(y, y - 1, strip, kWhite);
    y -= 1;
    for (int i = 0; i < layerCount; ++i) {
        add(y, y - layers[static_cast<std::size_t>(i)].thickness, layers[static_cast<std::size_t>(i)].layer, kWhite);
        y -= layers[static_cast<std::size_t>(i)].thickness;
    }
    if (y > 4) {
        add(y, 4, t.stone, kWhite);
        y = 4;
    }
    add(y, low, t.deepslate, kWhite);
    return n;
}

const worldgen::LodChunkSummary* snapshotAt(const worldgen::LodSummaryPtr* chunks, int side, int baseChunkX, int baseChunkZ, int chunkX, int chunkZ) {
    const int dx = chunkX - baseChunkX, dz = chunkZ - baseChunkZ;
    if (dx < 0 || dx >= side || dz < 0 || dz >= side) return nullptr;
    return chunks[static_cast<std::size_t>(dx + side * dz)].get();
}

// The block light on a column of the world: its chunk's own, and what comes over the edge from the four chunks beside it (a summary made
// without the light engine only knows the lamps of its own chunk, which would leave a square edge to their light).
int blockLightAt(const worldgen::LodSummaryPtr* chunks, int side, int baseChunkX, int baseChunkZ, int wx, int wz) {
    const int cx = wx >> 4, cz = wz >> 4, x = wx & 15, z = wz & 15;
    int best = 0;
    const auto take = [&](int chunkX, int chunkZ, int atX, int atZ, int away) {
        if (const worldgen::LodChunkSummary* s = snapshotAt(chunks, side, baseChunkX, baseChunkZ, chunkX, chunkZ)) best = std::max(best, s->at(atX, atZ).block - away);
    };
    take(cx, cz, x, z, 0);
    take(cx - 1, cz, 15, z, x + 1);
    take(cx + 1, cz, 0, z, 16 - x);
    take(cx, cz - 1, x, 15, z + 1);
    take(cx, cz + 1, x, 0, 16 - z);
    return best;
}

// A building's column set on the predicted ground under it: the chunk was never made, so its summary has the structure and nothing else.
// What the structure has below that ground (a mineshaft, a cellar) stays hidden in it.
void standOnGround(worldgen::LodColumn& slot, const worldgen::LodColumn& building) {
    const int ground = slot.height - slot.canopy;  // (over water: the surface, which a dock or a path stands on)
    if (building.height < ground - 1) return;
    const worldgen::LodColumn under = slot;
    slot = building;
    slot.structure = true;
    slot.ground = under.ground;
    slot.floor = static_cast<std::int16_t>(std::min<int>(ground, building.height));
    slot.canopy = static_cast<std::uint8_t>(std::clamp(building.height - ground, 0, 255));
}

// The hand-over from real to predicted columns: a column within two cells of the other kind moves its height part of
// the way to the nearest column of that kind, so the tile's edge is a short ramp instead of a step. Only the height is
// blended; a material or a colour that changes at the edge changes at a wall, where it is supposed to.
void blendHybridGrid(worldgen::LodGrid& grid) {
    constexpr int kBlend = 2;
    constexpr int kLow = -1, kHigh = kCells + 1;
    bool anyReal = false;
    for (const worldgen::LodColumn& c : grid.columns) {
        if (c.real) {
            anyReal = true;
            break;
        }
    }
    if (!anyReal) return;
    const auto mixByte = [](int a, int b, float w) { return static_cast<std::uint8_t>(std::lround(static_cast<float>(a) * (1.0f - w) + static_cast<float>(b) * w)); };
    const auto mixInt = [](int a, int b, float w) { return static_cast<int>(std::lround(static_cast<float>(a) * (1.0f - w) + static_cast<float>(b) * w)); };
    for (int j = kLow; j <= kHigh; ++j) {
        for (int i = kLow; i <= kHigh; ++i) {
            worldgen::LodColumn& c = grid.at(i, j);
            if (c.empty || c.structure) continue;  // (a building keeps its shape)
            int nearestReal = 1 << 30, nearestPredicted = 1 << 30;
            const worldgen::LodColumn* realColumn = nullptr;
            const worldgen::LodColumn* predictedColumn = nullptr;
            for (int dz = -kBlend; dz <= kBlend; ++dz) {
                for (int dx = -kBlend; dx <= kBlend; ++dx) {
                    const int ni = i + dx, nj = j + dz;
                    if (ni < kLow || ni > kHigh || nj < kLow || nj > kHigh) continue;
                    const worldgen::LodColumn& n = grid.at(ni, nj);
                    if (n.empty || n.structure) continue;
                    const int d = dx * dx + dz * dz;
                    if (n.real) {
                        if (d < nearestReal) nearestReal = d, realColumn = &n;
                    } else if (d < nearestPredicted) {
                        nearestPredicted = d, predictedColumn = &n;
                    }
                }
            }
            const int limit = kBlend * kBlend;
            const worldgen::LodColumn* other = nullptr;
            float w = 0.0f;
            if (c.real && nearestPredicted <= limit && predictedColumn != nullptr) {
                // A real column keeps most of its exact height; it gives only a little at the very edge, so the seam is
                // soft without the real surface drifting away from what the chunk says.
                const int distance = static_cast<int>(std::lround(std::sqrt(static_cast<double>(nearestPredicted))));
                w = 0.5f * static_cast<float>(kBlend - distance + 1) / static_cast<float>(kBlend + 1);
                other = predictedColumn;
            } else if (!c.real && nearestReal <= limit && realColumn != nullptr) {
                const int distance = static_cast<int>(std::lround(std::sqrt(static_cast<double>(nearestReal))));
                w = static_cast<float>(kBlend - distance + 1) / static_cast<float>(kBlend + 1);
                other = realColumn;
            }
            if (other == nullptr) continue;
            // (The ground is what eases into the other side's; a tree keeps its own size on it.)
            const int before = c.height - c.canopy;
            const int moved = mixInt(before, other->height - other->canopy, w);
            c.height = static_cast<std::int16_t>(moved + c.canopy);
            if (c.canopyLow != 0) c.canopyLow = static_cast<std::int16_t>(c.canopyLow + (moved - before));
            c.floor = static_cast<std::int16_t>(mixInt(c.floor, other->floor, w));
            c.r = mixByte(c.r, other->r, w);
            c.g = mixByte(c.g, other->g, w);
            c.b = mixByte(c.b, other->b, w);
            c.canopyCover = mixByte(c.canopyCover, other->canopyCover, w);
            if (c.floor > c.height) c.floor = c.height;
            if (c.canopy > c.height - c.floor) c.canopy = static_cast<std::uint8_t>(std::clamp(c.height - c.floor, 0, 255));
        }
    }
}

LodTextures resolveTextures(const BlockModels& models, int dimension) {
    const auto layer = [&](const char* name) { return models.layerFor(std::string("minecraft:block/") + name); };
    LodTextures t;
    t.models = &models;
    t.grassTop = layer("grass_block_top");
    t.grassSide = layer("grass_block_side");
    t.dirt = layer("dirt");
    t.stone = layer("stone");
    t.deepslate = layer("deepslate");
    t.sand = layer("sand");
    t.sandstone = layer("sandstone");
    t.snow = layer("snow");
    t.snowSide = layer("grass_block_snow");
    t.terracotta = layer("terracotta");
    t.mycelium = layer("mycelium_top");
    t.myceliumSide = layer("mycelium_side");
    t.gravel = layer("gravel");
    t.water = layer("water_still");
    t.ice = layer("ice");
    t.lava = layer("lava_still");
    t.log = layer("oak_log");
    t.logs = {layer("oak_log"), layer("oak_log"), layer("birch_log"), layer("spruce_log"), layer("acacia_log"), layer("jungle_log"), layer("cherry_log"), layer("dark_oak_log")};
    t.leaves = {layer("oak_leaves"), layer("oak_leaves"), layer("birch_leaves"), layer("spruce_leaves"), layer("acacia_leaves"), layer("jungle_leaves"), layer("cherry_leaves"), layer("dark_oak_leaves")};
    t.netherrack = layer("netherrack");
    t.soulSand = layer("soul_sand");
    t.basalt = layer("basalt_top");
    t.basaltSide = layer("basalt_side");
    t.blackstone = layer("blackstone");
    t.crimsonNylium = layer("crimson_nylium");
    t.crimsonNyliumSide = layer("crimson_nylium_side");
    t.warpedNylium = layer("warped_nylium");
    t.warpedNyliumSide = layer("warped_nylium_side");
    t.endStone = layer("end_stone");
    t.chorus = layer("chorus_plant");
    t.chorusFlower = layer("chorus_flower_dead");
    t.bamboo = layer("bamboo_stalk");
    if (dimension == 1) t.stone = t.deepslate = t.netherrack;  // (what lies below the sampled depth in the Nether)
    else if (dimension == 2) t.stone = t.deepslate = t.endStone;
    return t;
}

}  // namespace

LodRenderer::Detail LodRenderer::detailOf(int detail) {
    switch (detail) {
        // The five types of Distant Horizons: a cell of 1, 2, 4, 8 or 16 blocks (a block, two blocks, four blocks, half a chunk, a whole chunk), the finest next to the loaded chunks
        // and the next one for every doubling of the distance (a cell at most k times as far as it is wide). Past the fifth the cells keep doubling, only so that a far radius is
        // reachable. Low starts at 8 blocks (types 4 and 5).
        case kLodDetailLow: return {8, 1.0f / 40.0f};
        default: return {1, detail == kLodDetailFull ? 1.0f / 200.0f : 1.0f / 100.0f};
    }
}

worldgen::LodMode LodRenderer::modeFor(double distance, int level) const {
    // The near circle gets the exact surface (the density gallop from a guess), the middle a sparse
    // exact grid with the difference interpolated, and the far end the preliminary surface alone: about
    // 2-4 microseconds a column, so the horizon exists as soon as it is asked for.
    // An exact height costs a gallop through the density (about twenty microseconds a column, ten times the
    // interpolated kind), so it is only spent where a cell is so small that a block of error would show: the
    // tiles of the first few levels. Further out the cells are several blocks across and the corrected
    // surface is the same picture for a quarter of the cost.
    if (dimension_ == 0 && distance <= hotBlocks_ && cellOf(level) <= 2) return worldgen::LodMode::Direct;
    // The middle and the far end both read the real height on a sparse grid and spread the difference: the preliminary surface alone (no correction) smooths a mountain
    // into a ridge of mush, which is what "the far terrain looks wrong" was. (The far end reads a node every sixteenth cell, so it stays cheap.)
    return worldgen::LodMode::Residual;
}

std::pair<float, float> LodRenderer::fogRange(int radiusChunks, int nearChunks) {
    const float end = static_cast<float>(radiusChunks) * 16.0f;
    const float start = static_cast<float>(nearChunks) * 16.0f;
    return {start, end};
}

// The columns of a data pack's sky islands. A chunk's columns are what it and the eight round it put there, and each chunk's own features are run once.
struct LodRenderer::Islands {
    struct Span {
        std::int16_t top = -1, bottom = 0;  // (top -1: no island over this column)
    };
    using Blocks = std::vector<std::array<int, 3>>;
    using Spans = std::array<Span, 256>;
    IslandSource source;
    std::mutex mutex;
    std::unordered_map<std::uint64_t, std::shared_ptr<const Blocks>> made;
    std::unordered_map<std::uint64_t, std::shared_ptr<const Spans>> columns;

    static std::uint64_t key(int x, int z) { return (static_cast<std::uint64_t>(static_cast<std::uint32_t>(x)) << 32) | static_cast<std::uint32_t>(z); }

    std::shared_ptr<const Blocks> blocksOf(int cx, int cz) {
        {
            const std::lock_guard<std::mutex> lock(mutex);
            if (const auto it = made.find(key(cx, cz)); it != made.end()) return it->second;
        }
        auto blocks = std::make_shared<Blocks>();
        source(cx, cz, *blocks);  // (outside the lock: two threads may make the same one, which gives the same answer)
        const std::lock_guard<std::mutex> lock(mutex);
        return made.emplace(key(cx, cz), std::move(blocks)).first->second;
    }

    Span at(int x, int z) {
        const int cx = x >> 4, cz = z >> 4;
        std::shared_ptr<const Spans> spans;
        {
            const std::lock_guard<std::mutex> lock(mutex);
            if (const auto it = columns.find(key(cx, cz)); it != columns.end()) spans = it->second;
        }
        if (!spans) {
            auto fresh = std::make_shared<Spans>();
            for (int dz = -1; dz <= 1; ++dz) {
                for (int dx = -1; dx <= 1; ++dx) {
                    for (const auto& b : *blocksOf(cx + dx, cz + dz)) {
                        if ((b[0] >> 4) != cx || (b[2] >> 4) != cz) continue;
                        Span& span = (*fresh)[static_cast<std::size_t>((b[2] & 15) * 16 + (b[0] & 15))];
                        if (span.top < 0) span.top = span.bottom = static_cast<std::int16_t>(b[1]);
                        span.top = std::max<std::int16_t>(span.top, static_cast<std::int16_t>(b[1]));
                        span.bottom = std::min<std::int16_t>(span.bottom, static_cast<std::int16_t>(b[1]));
                    }
                }
            }
            const std::lock_guard<std::mutex> lock(mutex);
            spans = columns.emplace(key(cx, cz), std::move(fresh)).first->second;
        }
        return (*spans)[static_cast<std::size_t>((z & 15) * 16 + (x & 15))];
    }
};

void LodRenderer::setIslands(IslandSource source) {
    islands_ = std::make_shared<Islands>();
    islands_->source = std::move(source);
}

LodRenderer::LodRenderer(std::shared_ptr<const worldgen::OverworldGenerator> generator, std::vector<worldgen::LodTrees> trees, std::int64_t seed, PriorityPool& pool, BlockModels& models,
                         std::function<std::pair<std::uint16_t, std::uint16_t>(Block)> layers)
    : dimension_([&generator] {
          const std::string& n = generator->options().noiseSettings;
          return n.find("nether") != std::string::npos ? 1 : n.find("end") != std::string::npos ? 2 : 0;
      }()),
      surface_(std::make_shared<const worldgen::LodSurface>(
          std::move(generator), std::move(trees),
          worldgen::LodColourMaps{[&models](float t, float d) { return models.grassColor(t, d); }, [&models](float t, float d) { return models.foliageColor(t, d); }, std::move(layers)}, seed)),
      pool_(pool),
      shared_(std::make_shared<Shared>()),
      models_(models),
      textures_(resolveTextures(models, dimension_)),
      program_("lod", kVertexShader, kFragmentShader) {
    // The default settings (Medium) must set the finest cell here too: setSettings() only replaces detail_ when the
    // requested detail *changes*, and its default is already Medium, so without this detail_ stayed at its {2, ...}
    // member initializer and every "finest" cell was 2 blocks (snapshotReal needs 1, so the real-data path was dead).
    detail_ = detailOf(settings_.detail);
    uViewProj_ = program_.uniform("uViewProj");
    uOffset_ = program_.uniform("uOffset");
    uCell_ = program_.uniform("uCell");
    uFogColor_ = program_.uniform("uFogColor");
    uFogRange_ = program_.uniform("uFogRange");
    uHaze_ = program_.uniform("uHaze");
    uEnvFog_ = program_.uniform("uEnvFog");
    uHoleOrigin_ = program_.uniform("uHoleOrigin");
    uHoleRadius2_ = program_.uniform("uHoleRadius2");
    uTileFade_ = program_.uniform("uTileFade");
    uGrain_ = program_.uniform("uGrain");
    uTex_ = program_.uniform("uTex");
    uLightmap_ = program_.uniform("uLightmap");

    const std::vector<std::uint32_t> indices = makeIndices();
    gl::GenVertexArrays(1, &vao_);
    gl::BindVertexArray(vao_);
    gl::GenBuffers(1, &indexBuffer_);
    gl::BindBuffer(gl::ELEMENT_ARRAY_BUFFER, indexBuffer_);  // (part of the vertex array's state)
    gl::BufferData(gl::ELEMENT_ARRAY_BUFFER, static_cast<gl::GLsizeiptr>(indices.size() * sizeof(std::uint32_t)), indices.data(), gl::STATIC_DRAW);
    gl::EnableVertexAttribArray(0);
    gl::EnableVertexAttribArray(1);
    gl::EnableVertexAttribArray(2);
    gl::BindVertexArray(0);
}

LodRenderer::~LodRenderer() {
    shared_->epoch.fetch_add(1);  // jobs that are still queued make nothing
    for (Buffer& b : buffers_) {
        if (b.id != 0) gl::DeleteBuffers(1, &b.id);
    }
    if (indexBuffer_ != 0) gl::DeleteBuffers(1, &indexBuffer_);
    if (vao_ != 0) gl::DeleteVertexArrays(1, &vao_);
}

// The lists that were resolved against the tile store (the wanted tiles' entries and the draw list) hold pointers into it,
// so anything that inserts, drops or replaces an entry starts them again. Entries are nodes of a map: an insert keeps
// the pointers and only adds one nobody knows about yet, an erase is what makes them wrong.
void LodRenderer::invalidateLists() {
    ++storeVersion_;
    wantedTiles_.clear();
    wantedKeys_.clear();
    drawsValid_ = false;
    selectValid_ = false;  // (the leaves are chosen again: wanted_ was just cleared, or is about to be)
}

// A tile that came back or was rebuilt in place: the pointers the lists hold are still right (an entry that is already
// on the GPU keeps its place in the store), only what the view draws is not, so the draw list is made again while the
// wanted list is left alone (clearing it would send the frame through the whole quadtree pass again).
void LodRenderer::invalidateDraws() {
    ++storeVersion_;
    drawsValid_ = false;
}

void LodRenderer::releaseAll() {
    for (Buffer& b : buffers_) {
        b.free.clear();
        b.free[0] = kVerticesPerBuffer;
    }
    tiles_.clear();
    wanted_.clear();
    uploadedVertices_ = 0;
    uploadedTiles_ = 0;
    invalidateLists();
    std::lock_guard<std::mutex> lock(shared_->mutex);
    shared_->done.clear();
    shared_->jobMs.store(0.0);
    shared_->jobCount.store(0);
}

void LodRenderer::setSmoothLighting(bool on) {
    if (on == smooth_) return;
    smooth_ = on;
    shared_->epoch.fetch_add(1);  // (the light is in the vertices: every tile is made again)
    releaseAll();
}

void LodRenderer::setSettings(const LodSettings& requested) {
    LodSettings s = requested;
    s.radiusChunks = std::clamp(s.radiusChunks, kLodMinChunks, kLodMaxChunks);
    s.detail = std::clamp(s.detail, kLodDetailLow, kLodDetailFull);
    if (s == settings_) return;
    if (s.detail != settings_.detail) {
        shared_->epoch.fetch_add(1);  // the tiles of the old strength are not wanted any more, in the queue or on the way back
        releaseAll();
        detail_ = detailOf(s.detail);
    }
    settings_ = s;
    if (!settings_.enabled) releaseAll();  // off: give the memory back
    // The top level is the first whose cells are fine enough for the far end.
    const double far = static_cast<double>(settings_.radiusChunks) * 16.0;
    topLevel_ = 0;
    while (topLevel_ < kLodMaxLevels && static_cast<double>(cellOf(topLevel_)) * (1.0 / static_cast<double>(detail_.k)) < far) ++topLevel_;
}

// ---- which tiles --------------------------------------------------------------------------------------------------------------------------------------------------

double LodRenderer::buildPriority(double distance, double centreX, double centreZ, double camX, double camZ) const {
    // As SeedGen Vulkanite's zoompriority: what the view is looking at is asked for first, so the horizon fills from the centre of the view
    // outward instead of building the countryside behind the player first. While zoomed in the weight is strong (the narrow cone looked
    // through refines first); the normal view keeps a mild preference so a far tile behind the camera waits for the ones in front.
    const double weight = zoom_ > 1.2 ? 8.0 : 1.5;
    const double dx = centreX - camX, dz = centreZ - camZ;
    const double length = std::hypot(dx, dz);
    if (length < 1.0e-3) return distance;
    const double cosine = std::clamp((dx * lookX_ + dz * lookZ_) / length, -1.0, 1.0);
    const double angle = std::min(3.14159265358979, std::acos(cosine) * std::max(1.0, zoom_));  // (zoomed, a few degrees off the crosshair is already the edge of the screen)
    const double offAxis = (1.0 - std::cos(angle)) * 0.5;  // 0 on the view axis .. 1 at the edge of what can be seen and behind
    return distance * (1.0 + weight * offAxis);
}

void LodRenderer::split(const TileKey& key, double camX, double camZ, double nearBlocks, double maxBlocks) {
    const double size = tileSize(key.level);
    const double x0 = static_cast<double>(key.tx) * size, z0 = static_cast<double>(key.tz) * size;
    const double nx = std::clamp(camX, x0, x0 + size), nz = std::clamp(camZ, z0, z0 + size);
    const double near = std::hypot(camX - nx, camZ - nz);
    if (near >= maxBlocks) return;  // beyond the last LOD
    const double farX = std::max(std::abs(camX - x0), std::abs(camX - (x0 + size))), farZ = std::max(std::abs(camZ - z0), std::abs(camZ - (z0 + size)));
    if (std::hypot(farX, farZ) <= nearBlocks * 0.9) return;  // wholly inside the loaded chunks: they are drawn there
    // A cell is too coarse when it is more than k times as far as it is wide **on the screen**: a zoomed view magnifies every cell, so the quadtree
    // refines further out while the camera is zoomed in (SeedGen Vulkanite's screen-space error). Inside the loaded chunks nothing is drawn, so
    // nothing there asks for detail. Hysteresis: a parent that was split last frame keeps its children out to 1/0.8 further, so a camera near a
    // threshold does not flip tiles back and forth.
    const double distance = std::max(near, nearBlocks * 0.9);
    const double hysteresis = splitWas_.contains(key) ? 0.8 : 1.0;
    // A zoom magnifies only what is looked through, so only the tiles in the view are refined for it (with a margin for the turn before the next selection). Refining all
    // round asked for three times as many tiles as there is room for, and the ones past the limit below stayed huge flat slabs.
    double zoom = 1.0;
    if (splitZoom_ > 1.01) {
        const double mx = x0 + size * 0.5 - camX, mz = z0 + size * 0.5 - camZ;
        const double length = std::hypot(mx, mz), reach = size * 0.71;
        const double half = viewHalf_ + 0.06;  // (what the zoomed view shows, and a little over)
        if (length <= reach || std::acos(std::clamp((mx * lookX_ + mz * lookZ_) / length, -1.0, 1.0)) - std::asin(reach / length) < half) zoom = splitZoom_;
    }
    // Past 2048 chunks hills are under a pixel tall and the ground is seen nearly edge on, so the cells may grow faster than the distance does.
    const double farEase = std::max(1.0, std::sqrt(distance / 32768.0));
    if (key.level > 0 && static_cast<double>(cellOf(key.level)) * zoom > static_cast<double>(detail_.k) * splitScale_ * distance * hysteresis * farEase && wanted_.size() < 40000) {  // (the last: only a guard, select() keeps under its budget)
        splitNow_.insert(key);
        for (int b = 0; b < 2; ++b) {
            for (int a = 0; a < 2; ++a) split({key.level - 1, key.tx * 2 + a, key.tz * 2 + b}, camX, camZ, nearBlocks, maxBlocks);
        }
        return;
    }
    wanted_.push_back({key, near, buildPriority(near, x0 + size * 0.5, z0 + size * 0.5, camX, camZ)});
}

void LodRenderer::select(double camX, double camZ, double nearBlocks, double maxBlocks) {
    // (Under the number of tiles the store keeps, LodRenderer::evict: a deep zoom over a far radius refines a little less rather than leaving part of the view coarse.)
    constexpr std::size_t kWantedBudget = 11000;
    splitZoom_ = std::clamp(zoom_, 1.0, 16.0);
    splitScale_ = 1.0;
    const double size = tileSize(topLevel_);
    const auto first = [&](double v) { return static_cast<int>(std::floor((v - maxBlocks) / size)); };
    const auto last = [&](double v) { return static_cast<int>(std::floor((v + maxBlocks) / size)); };
    for (;;) {
        wanted_.clear();
        splitNow_.clear();
        for (int tz = first(camZ); tz <= last(camZ); ++tz) {
            for (int tx = first(camX); tx <= last(camX); ++tx) split({topLevel_, tx, tz}, camX, camZ, nearBlocks, maxBlocks);
        }
        // Too many for the store: less magnification first, then less detail everywhere. (Never by stopping part way through the scan: whatever
        // came last stayed unsplit, a slab hundreds of blocks wide standing in the middle of a zoomed view.)
        if (wanted_.size() <= kWantedBudget || splitScale_ > 8.0) break;
        if (splitZoom_ > 1.01) splitZoom_ = std::max(1.0, splitZoom_ * 0.7);
        else splitScale_ *= 1.25;
    }
    splitWas_.swap(splitNow_);
}

// ---- making tiles -------------------------------------------------------------------------------------------------------------------------------------------------

// A tile as columns: for every cell a flat top, and a wall wherever the next cell is lower (walls between the cells of a tile are made by the higher one, so none is made
// twice); a run of cells with the same top, picture and tint is one quad, so flat country (the sea above all) is a few quads. The edge of the tile also gets a wall that hangs a
// good way under it whatever its neighbour is, which hides the gaps where it meets a tile of another level (their cells do not line up).
std::vector<LodRenderer::Vertex> LodRenderer::buildColumns(const worldgen::LodGrid& grid, int cell, const LodTextures& textures, float& minY, float& maxY, bool smooth, bool floatingIslands) {
    std::vector<Vertex> out;
    out.reserve(2048);
    // Diagnostic: paint what each column was made from (real red, predicted blue) instead of its texture/tint, so a
    // single capture shows whether the hybrid path is active. Off unless FALCON_LOD_DEBUG_SOURCE is set.
    const bool debugSource = std::getenv("FALCON_LOD_DEBUG_SOURCE") != nullptr;
    // A/B switch: FALCON_LOD_NO_BANDS=1 draws every wall from the biome family's layering, as before the columns
    // carried their own runs, so one build can be compared with the other without changing the world.
    const bool useBands = std::getenv("FALCON_LOD_NO_BANDS") == nullptr;
    const Colour realColour{255, 32, 32}, predictedColour{32, 96, 255};
    int lowest = 100000, highest = -100000;
    const auto top = [&](int i, int j) {
        const worldgen::LodColumn& c = grid.at(i, j);
        // A predicted sea is the flat sea level; a real one is the water surface the chunk actually has.
        return static_cast<int>(c.water && !c.real ? kSea : c.height);
    };
    const auto isEmpty = [&](int i, int j) { return grid.at(i, j).empty; };
    // Biome tint blending (SeedGen Vulkanite blurs biome colours across neighbouring cells): a column's tint is averaged with the
    // columns around it of the same kind of ground, two parts its own to one part each neighbour, so the border between two biomes
    // of the same ground (grass beside grass, sea beside sea) eases over a cell instead of stepping. Neighbours of another kind of
    // ground (sea beside land, rock beside grass) are never mixed.
    constexpr int tintSide = kCells + 3;
    // On the stack: a tile is meshed on a worker thread many times a second, and a vector per tile was an allocation (and a lock) every time.
    std::array<Colour, (kCells + 3) * (kCells + 3)> tint{};
    {
        const auto sameKind = [](const worldgen::LodColumn& a, const worldgen::LodColumn& b) {
            return a.ground == b.ground && a.water == b.water && a.ice == b.ice && a.topLayer == b.topLayer && a.real == b.real;
        };
        static constexpr int kDi[4] = {-1, 1, 0, 0}, kDj[4] = {0, 0, -1, 1};
        for (int j = -1; j <= kCells; ++j) {
            for (int i = -1; i <= kCells; ++i) {
                const worldgen::LodColumn& c = grid.at(i, j);
                if (c.empty) continue;
                int r = static_cast<int>(c.r) * 2, g = static_cast<int>(c.g) * 2, b = static_cast<int>(c.b) * 2, weight = 2;
                for (int d = 0; d < 4; ++d) {
                    const int ni = i + kDi[d], nj = j + kDj[d];
                    if (ni < -1 || ni > kCells || nj < -1 || nj > kCells) continue;
                    const worldgen::LodColumn& n = grid.at(ni, nj);
                    if (n.empty || !sameKind(c, n)) continue;
                    r += n.r;
                    g += n.g;
                    b += n.b;
                    ++weight;
                }
                // Snap a blended tint to steps of 4: a biome gradient stays smooth to the eye while equal-tinted runs still merge into
                // one quad (every column a slightly different tint would split every top row into single-cell quads). A column whose
                // neighbours share its tint keeps it exactly.
                const auto snap = [](int v) { return static_cast<std::uint8_t>(std::min(252, (v + 2) & ~3)); };
                const int ar = (r + weight / 2) / weight, ag = (g + weight / 2) / weight, ab = (b + weight / 2) / weight;
                const bool same = ar == c.r && ag == c.g && ab == c.b;
                tint[static_cast<std::size_t>((j + 1) * tintSide + (i + 1))] =
                    same ? Colour{c.r, c.g, c.b} : Colour{snap(ar), snap(ag), snap(ab)};
            }
        }
    }
    // Water as the chunks show it is see-through: its own tint over whatever lies under it, lighter and sandier in the shallows, dark in the deep. The LOD has no
    // second pass for it, so that floor is mixed into the tint here. (0.72 is the water picture's opacity; its grey averages about 0.66, which the shader multiplies by.)
    for (int j = -1; j <= kCells; ++j) {
        for (int i = -1; i <= kCells; ++i) {
            const worldgen::LodColumn& c = grid.at(i, j);
            if (c.empty || !c.water || c.lava || c.ice) continue;
            static constexpr int kSteps[] = {1, 2, 3, 5, 8, 12, 18};  // (few depths, so that runs of cells still merge)
            int depth = kSteps[0];
            for (const int step : kSteps) {
                if (top(i, j) - c.floor >= step) depth = step;
            }
            const float shallow = std::exp(-static_cast<float>(depth - 1) / 5.0f);
            static constexpr float kDeepFloor[3] = {12.0f, 18.0f, 28.0f}, kShallowFloor[3] = {150.0f, 138.0f, 100.0f};
            Colour& t = tint[static_cast<std::size_t>((j + 1) * tintSide + (i + 1))];
            for (std::size_t k = 0; k < 3; ++k) {
                const float under = kDeepFloor[k] + (kShallowFloor[k] - kDeepFloor[k]) * shallow;
                t[k] = static_cast<std::uint8_t>(std::min(255.0f, 0.72f * static_cast<float>(t[k]) + 0.28f * under / 0.66f));
            }
        }
    }
    const auto tintOf = [&](int i, int j) -> Colour { return tint[static_cast<std::size_t>((j + 1) * tintSide + (i + 1))]; };
    const auto colourOf = [&](int i, int j) {
        const Colour c = tintOf(i, j);
        return (static_cast<std::uint32_t>(c[0]) << 16) | (static_cast<std::uint32_t>(c[1]) << 8) | c[2];
    };
    // Two columns whose walls look the same: the same tint on top, the same kind of ground under it, the same trees, the
    // ground at the same height, and (a real column) the same runs of material down it.
    const auto sameBands = [&](const worldgen::LodColumn& a, const worldgen::LodColumn& b) {
        if (a.bandCount != b.bandCount) return false;
        for (int k = 0; k < a.bandCount; ++k) {
            const worldgen::LodBand& x = a.bands[static_cast<std::size_t>(k)];
            const worldgen::LodBand& y = b.bands[static_cast<std::size_t>(k)];
            if (x.layer != y.layer || x.thickness != y.thickness || x.r != y.r || x.g != y.g || x.b != y.b) return false;
        }
        return true;
    };
    // Near trees are drawn as trees: a crown with air under it, standing on its trunk. Such a column is "floating": its solid parts
    // are the ground up to groundTop and, above it, crown and trunk. Only the near cells, where a block is big enough to see.
    const auto groundTopOf = [&](int i, int j) { return static_cast<int>(grid.at(i, j).height) - grid.at(i, j).canopy; };
    const auto floating = [&](int i, int j) {
        const worldgen::LodColumn& c = grid.at(i, j);
        if (cell > 2 || c.empty || c.water || c.structure || c.canopy == 0) return false;
        if (c.real) return useBands && c.bandCount > 0;
        return c.tree != 0 && c.canopyLow > groundTopOf(i, j) && c.canopyLow < c.height;
    };
    // The bands of a column's side between low and high (a floating column's have the air between them).
    const auto columnBands = [&](int i, int j, const worldgen::LodColumn& column, int low, int high, std::array<Band, kMaxBands>& bands) {
        if (!floating(i, j) || column.real) return wallBands(column, low, high, textures, bands, useBands, floating(i, j));
        const int ground = groundTopOf(i, j);
        worldgen::LodColumn under = column;
        under.height = static_cast<std::int16_t>(ground);
        under.canopy = 0;
        under.tree = 0;
        under.bandCount = 0;
        int n = 0;
        const Colour leaf{column.r, column.g, column.b};
        const int crownLow = std::max<int>(column.canopyLow, low);
        if (high > crownLow) bands[static_cast<std::size_t>(n++)] = {crownLow, high, textures.leaves[static_cast<std::size_t>(column.tree & 7)], leaf};
        const int trunkHigh = std::min<int>(column.canopyLow, high), trunkLow = std::max(ground, low);
        if (column.trunk && trunkHigh > trunkLow) {
            const std::uint16_t wood = textures.logs[static_cast<std::size_t>(column.tree & 7)];
            bands[static_cast<std::size_t>(n++)] = {trunkLow, trunkHigh, wood != 0 ? wood : textures.log, kWhite};
        }
        if (ground > low) {
            std::array<Band, kMaxBands> rest;
            const int count = wallBands(under, low, std::min(ground, high), textures, rest, false);
            for (int k = 0; k < count && n < kMaxBands; ++k) bands[static_cast<std::size_t>(n++)] = rest[static_cast<std::size_t>(k)];
        }
        return n;
    };
    const auto sameStyle = [&](int i, int j, int ni, int nj) {
        const worldgen::LodColumn& a = grid.at(i, j);
        const worldgen::LodColumn& b = grid.at(ni, nj);
        return colourOf(i, j) == colourOf(ni, nj) && a.ground == b.ground && a.bareSnow == b.bareSnow && a.water == b.water && a.ice == b.ice && a.tree == b.tree &&
               a.real == b.real && a.topLayer == b.topLayer && a.sideLayer == b.sideLayer && a.grassR == b.grassR && a.grassG == b.grassG && a.grassB == b.grassB && a.height - a.canopy == b.height - b.canopy && sameBands(a, b) &&
               a.sky == b.sky && a.block == b.block;
    };
    // How far a tile's edge wall hangs: the next tile is sampled at its own cells, and between spikes its ground can be far lower than the ring here says.
    // (The End's islands float over nothing: theirs end at the island's underside.)
    const bool islands = floatingIslands || textures.stone == textures.endStone;
    const int skirt = islands ? std::min(2 * cell + 4, 48) : std::min(2 * cell + 64, 320);
    // The shade of each way a face looks, as the game gives its blocks: up 1, north and south 0.8, east and west 0.6.
    const auto shaded = [](const Colour& rgb, float shade) {
        const auto channel = [&](std::uint8_t c) { return static_cast<std::uint8_t>(std::min(255.0f, std::floor(static_cast<float>(c) * shade + 0.5f))); };
        return Colour{channel(rgb[0]), channel(rgb[1]), channel(rgb[2])};
    };
    // The shade of the ground of a cell: the game's own lookup (up 1, north and south 0.8, east and west 0.6) and nothing else. A slope's light is the slope's own colours
    // (the grass of a hill that turns away is darker ground): a light from a fixed sun neither follows the sky's time nor the brightness option, and it painted the fine cells
    // near the chunks (which the real chunks show plainly) with dark speckles.
    // (The tops keep the colour the biome gives them, whichever way the ground leans. What a slope looks like is in the ground's own colours.)
    // The smooth light at a corner of the cell grid (SeedGen Vulkanite's per-corner light interpolation): the average sky and
    // block light of the up-to-four columns meeting there, so light eases from a real chunk's dark forest or lit cave mouth
    // into the open predicted field beside it instead of stepping cell by cell. Worked out once per corner for the tile.
    constexpr int cornerSide = kCells + 1;
    std::array<std::uint8_t, cornerSide * cornerSide> cornerSky{}, cornerBlock{};
    for (int z = 0; z <= kCells; ++z) {
        for (int x = 0; x <= kCells; ++x) {
            int sumSky = 0, sumBlock = 0, count = 0;
            for (int dz = -1; dz <= 0; ++dz) {
                for (int dx = -1; dx <= 0; ++dx) {
                    const int i = x + dx, j = z + dz;
                    if (i < -1 || i > kCells || j < -1 || j > kCells || isEmpty(i, j)) continue;
                    const worldgen::LodColumn& c = grid.at(i, j);
                    sumSky += std::clamp<int>(c.sky, 0, 15);
                    sumBlock += std::clamp<int>(c.block, 0, 15);
                    ++count;
                }
            }
            const auto at = static_cast<std::size_t>(z * cornerSide + x);
            cornerSky[at] = count == 0 ? 255 : static_cast<std::uint8_t>(std::lround(static_cast<double>(sumSky) / count * 17.0));
            cornerBlock[at] = count == 0 ? 0 : static_cast<std::uint8_t>(std::lround(static_cast<double>(sumBlock) / count * 17.0));
        }
    }
    const auto cornerLight = [&](int x, int z, std::uint8_t& sky, std::uint8_t& block) {
        const auto at = static_cast<std::size_t>(z * cornerSide + x);
        sky = cornerSky[at];
        block = cornerBlock[at];
    };
    const auto corner = [&](int x, int y, int z, std::uint16_t layer, const Colour& c, std::uint8_t face, std::uint8_t sky = 255, std::uint8_t block = 0,
                            std::uint8_t ao = 3) {
        // (A quad is always four corners in a row: the vertex shader grows each quad by its corner, see kVertexShader.)
        const auto which = static_cast<std::uint8_t>(out.size() & 3u);
        const std::uint8_t flat = layer == textures.water ? kFlatPictureBit : 0;
        // The same 0.4..1.0 ambient occlusion curve the chunks' mesher uses (the vertex shader turns the two bits into 0.4 + 0.2 * bits):
        // a corner with higher ground beside it is shaded. Tops get their own per-corner occlusion below; walls keep the open value.
        out.push_back({static_cast<std::int16_t>(x), static_cast<std::int16_t>(y), static_cast<std::int16_t>(z), layer, c[0], c[1], c[2],
                       static_cast<std::uint8_t>(face | (which << kCornerShift) | flat | ((ao & 3u) << kAoShift)), sky, block, 0, 0});
        lowest = std::min(lowest, y);
        highest = std::max(highest, y);
    };

    // The tops: along each row, runs of the same height, picture and tint.
    for (int j = 0; j < kCells; ++j) {
        for (int i = 0; i < kCells;) {
            if (isEmpty(i, j)) {
                ++i;
                continue;
            }
            const int h = top(i, j);
            const std::uint32_t colour = colourOf(i, j);
            const std::uint16_t layer = topLayer(grid.at(i, j), textures);
            // Lit as the chunks are under the Smooth Lighting option. On: each corner takes the light of the columns that meet there and is shaded by those that rise above the
            // top (the mesher's ambient occlusion). Off: the cell's own light all over it, and no shading.
            struct Lit {
                std::uint8_t sky, block, ao;
                bool operator==(const Lit&) const = default;
            };
            const auto litAt = [&](int x, int z) {
                Lit l{255, 0, 3};
                if (!smooth) {
                    l.sky = static_cast<std::uint8_t>(std::clamp<int>(grid.at(i, j).sky, 0, 15) * 17);
                    l.block = static_cast<std::uint8_t>(std::clamp<int>(grid.at(i, j).block, 0, 15) * 17);
                    return l;
                }
                cornerLight(x, z, l.sky, l.block);
                int occluders = 0;
                for (int dz = -1; dz <= 0; ++dz) {
                    for (int dx = -1; dx <= 0; ++dx) {
                        const int ci = x + dx, cj = z + dz;
                        if (ci < -1 || ci > kCells || cj < -1 || cj > kCells || isEmpty(ci, cj)) continue;
                        if (top(ci, cj) > h) ++occluders;
                    }
                }
                l.ao = static_cast<std::uint8_t>(std::clamp(3 - occluders, grid.at(i, j).water ? 3 : grid.at(i, j).canopy > 0 ? 2 : 0, 3));
                return l;
            };
            const Lit l0 = litAt(i, j), l1 = litAt(i, j + 1);
            Lit l2 = litAt(i + 1, j + 1), l3 = litAt(i + 1, j);
            // A run is one quad, its light interpolated between its ends: it goes on only while the light does not change along it.
            const bool even = l3 == l0 && l2 == l1;
            int e = i + 1;
            while (e < kCells && !isEmpty(e, j) && top(e, j) == h && colourOf(e, j) == colour && topLayer(grid.at(e, j), textures) == layer) {
                if (smooth) {
                    if (!even || !(litAt(e + 1, j) == l0) || !(litAt(e + 1, j + 1) == l1)) break;
                } else if (grid.at(e, j).sky != grid.at(i, j).sky || grid.at(e, j).block != grid.at(i, j).block) {
                    break;
                }
                ++e;
            }
            if (e > i + 1) {
                l2 = litAt(e, j + 1);
                l3 = litAt(e, j);
            }
            const Colour paint = debugSource ? (grid.at(i, j).real ? realColour : predictedColour) : tintOf(i, j);
            const std::size_t first = out.size();
            corner(i, h, j, layer, paint, kFaceTop, l0.sky, l0.block, l0.ao);
            corner(i, h, j + 1, layer, paint, kFaceTop, l1.sky, l1.block, l1.ao);
            corner(e, h, j + 1, layer, paint, kFaceTop, l2.sky, l2.block, l2.ao);
            corner(e, h, j, layer, paint, kFaceTop, l3.sky, l3.block, l3.ao);
            // (The quad is cut along its brighter pair of corners, as the chunks' are: see mesher.cpp. Each vertex keeps the corner it says it is.)
            if (l0.ao + l2.ao < l1.ao + l3.ao) std::rotate(out.begin() + static_cast<std::ptrdiff_t>(first), out.begin() + static_cast<std::ptrdiff_t>(first) + 1, out.end());
            i = e;
        }
    }

    // The walls. `facing` 0..3 is west, east, north, south: a west wall is the face of a cell at x = i that looks to -x, and so on.
    struct Wall {
        bool has;
        int low, high;
    };
    const auto wallOf = [&](int facing, int i, int j) -> Wall {
        static constexpr int kDi[4] = {-1, 1, 0, 0}, kDj[4] = {0, 0, -1, 1};
        if (isEmpty(i, j)) return {false, 0, 0};
        const int h = top(i, j);
        const int ni = i + kDi[facing], nj = j + kDj[facing];
        const bool onEdge = (facing == 0 && i == 0) || (facing == 1 && i == kCells - 1) || (facing == 2 && j == 0) || (facing == 3 && j == kCells - 1);
        if (isEmpty(ni, nj)) {  // (the End's void: an island's edge shows a short face, and the tile's edge a skirt)
            if (islands) return {true, std::min<int>(grid.at(i, j).bottom, h - 1), h};
            return {true, std::max(h - (onEdge ? skirt : 8), -64), h};
        }
        // (Beside a tree the solid wall of ground reaches only to the tree's own ground: what stands above it is cut out below.)
        const int neighbour = floating(ni, nj) ? groundTopOf(ni, nj) : top(ni, nj);
        // (Sea against sea needs no edge wall: one showed as a dark line along every tile.)
        if (onEdge && !(grid.at(i, j).water && grid.at(ni, nj).water)) {
            const int low = std::min(neighbour, h) - skirt;
            return {true, islands ? std::max<int>(low, grid.at(i, j).bottom) : low, h};
        }
        // (An island over lower ground, or over another island, has air under it: its own wall stops at its underside.)
        if (islands) return {neighbour < h, std::max<int>(neighbour, grid.at(i, j).bottom), h};
        return {neighbour < h, neighbour, h};
    };
    static constexpr std::uint8_t kFaceOfFacing[4] = {kFaceWest, kFaceEast, kFaceNorth, kFaceSouth};
    for (int facing = 0; facing < 4; ++facing) {
        const bool alongZ = facing < 2;  // west and east walls run along z (their cells are in a column), north and south ones along x
        const float shade = alongZ ? 0.6f : 0.8f;
        const std::uint8_t face = kFaceOfFacing[facing];
        for (int line = 0; line < kCells; ++line) {  // the column (west, east) or row (north, south) of cells the wall runs along
            for (int t = 0; t < kCells;) {
                const int i = alongZ ? line : t, j = alongZ ? t : line;
                const Wall w = wallOf(facing, i, j);
                if (!w.has) {
                    ++t;
                    continue;
                }
                static constexpr int kStepI[4] = {-1, 1, 0, 0}, kStepJ[4] = {0, 0, -1, 1};
                // A wall of or beside a tree is made cell by cell: its shape is that cell's own.
                const auto treeAt = [&](int ci, int cj) { return floating(ci, cj) || floating(ci + kStepI[facing], cj + kStepJ[facing]); };
                const bool treeWall = treeAt(i, j);
                int e = t + 1;
                while (!treeWall && e < kCells) {
                    const int ni = alongZ ? line : e, nj = alongZ ? e : line;
                    const Wall n = wallOf(facing, ni, nj);
                    if (!n.has || n.low != w.low || n.high != w.high || treeAt(ni, nj) || !sameStyle(i, j, ni, nj)) break;
                    ++e;
                }
                std::array<Band, kMaxBands> bands;
                worldgen::LodColumn wallColumn = grid.at(i, j);  // (with the blended biome tint, the same the top of the column is drawn with)
                const Colour wallTint = tintOf(i, j);
                wallColumn.r = wallTint[0];
                wallColumn.g = wallTint[1];
                wallColumn.b = wallTint[2];
                int bandCount = columnBands(i, j, wallColumn, w.low, w.high, bands);
                // Cut out what the neighbour's own crown and trunk hide.
                const int bi = i + kStepI[facing], bj = j + kStepJ[facing];
                if (floating(bi, bj)) {
                    std::array<Band, kMaxBands> other;
                    const int theirs = columnBands(bi, bj, grid.at(bi, bj), groundTopOf(bi, bj), top(bi, bj), other);
                    std::array<Band, kMaxBands> left = bands;
                    int count = bandCount;
                    for (int o = 0; o < theirs; ++o) {
                        const Band& hide = other[static_cast<std::size_t>(o)];
                        std::array<Band, kMaxBands> next;
                        int n = 0;
                        for (int k = 0; k < count; ++k) {
                            const Band& b = left[static_cast<std::size_t>(k)];
                            if (b.high > hide.high && n < kMaxBands) next[static_cast<std::size_t>(n++)] = {std::max(b.low, hide.high), b.high, b.layer, b.tint};
                            if (b.low < hide.low && n < kMaxBands) next[static_cast<std::size_t>(n++)] = {b.low, std::min(b.high, hide.low), b.layer, b.tint};
                        }
                        left = next;
                        count = n;
                    }
                    bands = left;
                    bandCount = count;
                }
                // A wall's light is the light of the air in front of it: the column on the side the face looks to (the chunk mesher's own
                // rule: a face reads the cell in front of it), or its own column on a tile edge or against the void. The run's two ends
                // carry their end columns' light, so the shader eases it along the wall. Predicted columns are full sky.
                const int nDx = facing == 0 ? -1 : facing == 1 ? 1 : 0;
                const int nDz = facing == 2 ? -1 : facing == 3 ? 1 : 0;
                const auto sideLight = [&](int ci, int cj, std::uint8_t& skyOut, std::uint8_t& blockOut) {
                    const int nci = ci + nDx, ncj = cj + nDz;
                    const bool front = nci >= -1 && nci <= kCells && ncj >= -1 && ncj <= kCells && !grid.at(nci, ncj).empty;
                    const worldgen::LodColumn& src = front ? grid.at(nci, ncj) : grid.at(ci, cj);
                    skyOut = static_cast<std::uint8_t>(std::clamp<int>(src.sky, 0, 15) * 17);
                    blockOut = static_cast<std::uint8_t>(std::clamp<int>(src.block, 0, 15) * 17);
                };
                std::uint8_t skyA = 255, blockA = 0, skyB = 255, blockB = 0;
                sideLight(alongZ ? line : t, alongZ ? t : line, skyA, blockA);
                if (smooth) {
                    sideLight(alongZ ? line : e - 1, alongZ ? e - 1 : line, skyB, blockB);
                } else {
                    skyB = skyA;
                    blockB = blockA;
                }
                for (int k = 0; k < bandCount; ++k) {
                    Band band = bands[static_cast<std::size_t>(k)];
                    const worldgen::LodColumn& column = grid.at(i, j);
                    const std::uint16_t leafLayer = column.real && column.sideLayer != 0 ? column.sideLayer
                                                                                          : textures.leaves[static_cast<std::size_t>(column.tree & 7)];
                    if (cell <= 2 && !floating(i, j) && !column.real && column.canopy > 0 && !column.water && band.layer == leafLayer) {
                        // The leaves of a tree stand on its trunk: the lower part of the crown's side is the trunk's own picture, so that the trees of a forest's edge
                        // read as crowns over trunks instead of leafy pillars down to the ground.
                        const int trunkTop = column.height - column.canopy + std::max(1, column.canopy / 3);
                        if (band.low < trunkTop) {
                            const std::uint16_t wood = textures.logs[static_cast<std::size_t>(column.tree & 7)];
                            const Band trunk{band.low, std::min(band.high, trunkTop), wood != 0 ? wood : textures.log, kWhite};
                            const auto tc = debugSource ? (column.real ? realColour : predictedColour) : shaded(trunk.tint, shade);
                            if (alongZ) {
                                const int x = facing == 0 ? line : line + 1;
                                corner(x, trunk.low, t, trunk.layer, tc, face, skyA, blockA);
                                corner(x, trunk.high, t, trunk.layer, tc, face, skyA, blockA);
                                corner(x, trunk.high, e, trunk.layer, tc, face, skyB, blockB);
                                corner(x, trunk.low, e, trunk.layer, tc, face, skyB, blockB);
                            } else {
                                const int z = facing == 2 ? line : line + 1;
                                corner(t, trunk.low, z, trunk.layer, tc, face, skyA, blockA);
                                corner(t, trunk.high, z, trunk.layer, tc, face, skyA, blockA);
                                corner(e, trunk.high, z, trunk.layer, tc, face, skyB, blockB);
                                corner(e, trunk.low, z, trunk.layer, tc, face, skyB, blockB);
                            }
                            band.low = trunk.high;
                        }
                    }
                    const auto c = debugSource ? (column.real ? realColour : predictedColour) : shaded(band.tint, shade);
                    // Smooth lighting: the foot of a wall is shaded by the ground it stands on, over its lowest block only, as on the chunks. (Where cells are wider than a block that
                    // strip is too thin to see; a wall on a tile's edge goes on below the ground, so where its foot is is not known.)
                    const bool onEdge = (facing == 0 && i == 0) || (facing == 1 && i == kCells - 1) || (facing == 2 && j == 0) || (facing == 3 && j == kCells - 1);
                    std::uint8_t foot = 3;
                    if (smooth && cell == 1 && !onEdge && !column.water && !floating(i, j) && band.low == w.low) {
                        if (band.high - band.low > 1) {  // the lowest block is its own quad, the rest of the wall is open
                            const int mid = band.low + 1;
                            if (alongZ) {
                                const int x = facing == 0 ? line : line + 1;
                                corner(x, band.low, t, band.layer, c, face, skyA, blockA, 1);
                                corner(x, mid, t, band.layer, c, face, skyA, blockA);
                                corner(x, mid, e, band.layer, c, face, skyB, blockB);
                                corner(x, band.low, e, band.layer, c, face, skyB, blockB, 1);
                            } else {
                                const int z = facing == 2 ? line : line + 1;
                                corner(t, band.low, z, band.layer, c, face, skyA, blockA, 1);
                                corner(t, mid, z, band.layer, c, face, skyA, blockA);
                                corner(e, mid, z, band.layer, c, face, skyB, blockB);
                                corner(e, band.low, z, band.layer, c, face, skyB, blockB, 1);
                            }
                            band.low = mid;
                        } else {
                            foot = 1;
                        }
                    }
                    if (alongZ) {
                        const int x = facing == 0 ? line : line + 1;
                        corner(x, band.low, t, band.layer, c, face, skyA, blockA, foot);
                        corner(x, band.high, t, band.layer, c, face, skyA, blockA);
                        corner(x, band.high, e, band.layer, c, face, skyB, blockB);
                        corner(x, band.low, e, band.layer, c, face, skyB, blockB, foot);
                    } else {
                        const int z = facing == 2 ? line : line + 1;
                        corner(t, band.low, z, band.layer, c, face, skyA, blockA, foot);
                        corner(t, band.high, z, band.layer, c, face, skyA, blockA);
                        corner(e, band.high, z, band.layer, c, face, skyB, blockB);
                        corner(e, band.low, z, band.layer, c, face, skyB, blockB);
                    }
                }
                t = e;
            }
        }
    }
    // The underside of every island of the End: flat runs at each column's bottom, and the steps between them where a neighbour's underside is higher.
    if (islands) {
        const Colour under{150, 150, 150};
        const Colour side{170, 170, 170};
        const std::uint16_t stone = textures.stone;
        for (int j = 0; j < kCells; ++j) {
            for (int i = 0; i < kCells;) {
                if (isEmpty(i, j)) {
                    ++i;
                    continue;
                }
                const int y = grid.at(i, j).bottom;
                int e = i + 1;
                while (e < kCells && !isEmpty(e, j) && grid.at(e, j).bottom == y) ++e;
                corner(i, y, j, stone, under, kFaceTop);
                corner(i, y, j + 1, stone, under, kFaceTop);
                corner(e, y, j + 1, stone, under, kFaceTop);
                corner(e, y, j, stone, under, kFaceTop);
                i = e;
            }
        }
        for (int j = 0; j < kCells; ++j) {
            for (int i = 0; i < kCells; ++i) {
                if (isEmpty(i, j)) continue;
                const int low = grid.at(i, j).bottom;
                const auto step = [&](int ni, int nj, int x0, int z0, int x1, int z1, std::uint8_t face) {
                    if (isEmpty(ni, nj)) return;  // (the wall above goes down to the underside already)
                    const int high = std::min<int>(grid.at(ni, nj).bottom, top(i, j));
                    if (high <= low) return;
                    corner(x0, low, z0, stone, side, face);
                    corner(x0, high, z0, stone, side, face);
                    corner(x1, high, z1, stone, side, face);
                    corner(x1, low, z1, stone, side, face);
                };
                step(i - 1, j, i, j, i, j + 1, kFaceWest);
                step(i + 1, j, i + 1, j, i + 1, j + 1, kFaceEast);
                step(i, j - 1, i, j, i + 1, j, kFaceNorth);
                step(i, j + 1, i, j + 1, i + 1, j + 1, kFaceSouth);
            }
        }
    }
    // The underside of every crown, and the ground below it.
    for (int j = 0; j < kCells; ++j) {
        for (int i = 0; i < kCells; ++i) {
            if (!floating(i, j)) continue;
            const worldgen::LodColumn& c = grid.at(i, j);
            const int ground = groundTopOf(i, j);
            std::array<Band, kMaxBands> bands;
            const int count = columnBands(i, j, c, ground, top(i, j), bands);
            if (count == 0) continue;
            const Band& crown = bands[0];
            const auto sky = static_cast<std::uint8_t>(std::clamp<int>(c.sky, 0, 15) * 17);
            const auto block = static_cast<std::uint8_t>(std::clamp<int>(c.block, 0, 15) * 17);
            const auto flat = [&](int y, std::uint16_t layer, const Colour& colour, std::uint8_t ao) {
                corner(i, y, j, layer, colour, kFaceTop, sky, block, ao);
                corner(i, y, j + 1, layer, colour, kFaceTop, sky, block, ao);
                corner(i + 1, y, j + 1, layer, colour, kFaceTop, sky, block, ao);
                corner(i + 1, y, j, layer, colour, kFaceTop, sky, block, ao);
            };
            if (crown.low <= ground) continue;  // (leaves all the way down: nothing to see under them)
            flat(crown.low, crown.layer, shaded(crown.tint, 0.5f), 3);
            worldgen::LodColumn under = c;
            under.canopy = 0;
            under.tree = 0;
            if (under.real) {
                under.r = 100, under.g = 160, under.b = 70;  // (the column's tint is its leaves'; the ground takes a neighbour's below)
                for (int d = 0; d < 4; ++d) {
                    const int ni = i + (d == 0 ? -1 : d == 1 ? 1 : 0), nj = j + (d == 2 ? -1 : d == 3 ? 1 : 0);
                    const worldgen::LodColumn& n = grid.at(ni, nj);
                    if (!n.empty && n.canopy == 0 && !n.water) {
                        under.r = n.r, under.g = n.g, under.b = n.b, under.ground = n.ground, under.topLayer = n.topLayer;
                        break;
                    }
                }
                if (under.topLayer == c.topLayer) under.topLayer = 0;
            } else {
                under.r = 100, under.g = 160, under.b = 70;
            }
            if (under.ground != worldgen::LodGround::Grass && under.ground != worldgen::LodGround::Mycelium) under.r = under.g = under.b = 255;
            // (a neighbour with nothing tinted on it, a flower or bare earth, is no colour for grass: the biome's own)
            if (under.ground == worldgen::LodGround::Grass && under.r == 255 && under.g == 255 && under.b == 255) under.r = c.grassR, under.g = c.grassG, under.b = c.grassB, under.topLayer = 0;
            flat(ground, topLayer(under, textures), Colour{under.r, under.g, under.b}, 2);
        }
    }
    minY = static_cast<float>(lowest);
    maxY = static_cast<float>(highest);
    return out;
}


std::vector<LodRenderer::Vertex> LodRenderer::buildVoxels(const worldgen::LodGrid& grid, int cell, const LodTextures& textures, float& minY, float& maxY) {
    std::vector<Vertex> out;
    minY = maxY = 0.0f;
    if (cell <= 0) return out;
    struct Voxel {
        std::uint16_t layerSide = 0, layerTop = 0;
        std::uint8_t r = 0, g = 0, b = 0, tr = 0, tg = 0, tb = 0, kind = 0, pad = 0, light = 0x0F;  // kind: 0 air, 1 solid, 2 water; pad: signed offset of the top face (water stays at its real level); light: sky | block << 4
    };
    const auto floorDiv = [](int a, int b) {
        int q = a / b;
        const int r = a % b;
        if (r < 0) --q;
        return q;
    };
    const auto ceilDiv = [&](int a, int b) { return -floorDiv(-a, b); };
    const int skirt = std::min(2 * cell + 4, 48);
    int lowest = 100000, highest = -100000;
    bool any = false;
    for (int j = 0; j < kCells; ++j) {
        for (int i = 0; i < kCells; ++i) {
            const worldgen::LodColumn& c = grid.at(i, j);
            if (c.empty) continue;
            any = true;
            lowest = std::min(lowest, std::min(static_cast<int>(c.floor), static_cast<int>(c.height)));
            highest = std::max(highest, static_cast<int>(c.height));
        }
    }
    if (!any) return out;
    lowest = std::clamp(lowest, -64, 319);
    highest = std::clamp(highest, -64, 319);
    const int vc = cell <= 2 ? 1 : (cell <= 8 ? 2 : (cell <= 32 ? 4 : (cell <= 128 ? 8 : 16)));
    const int bottomY = floorDiv(lowest - skirt, vc) * vc;
    const int topBoundary = ceilDiv(highest + 1, vc) * vc;
    const int ny = std::max(1, (topBoundary - bottomY) / vc);
    // The volume carries one ring of neighbouring columns round the tile: faces on the tile's edge are culled
    // against the real neighbour instead of being emitted as a dark wall along every tile boundary.
    const int nx = kCells + 2, nz = kCells + 2;
    std::vector<Voxel> vol(static_cast<std::size_t>(nx) * static_cast<std::size_t>(ny) * static_cast<std::size_t>(nz));
    const auto atIndex = [&](int x, int ky, int z) -> std::size_t {
        return (static_cast<std::size_t>(ky) * static_cast<std::size_t>(nz) + static_cast<std::size_t>(z)) * static_cast<std::size_t>(nx) + static_cast<std::size_t>(x);
    };
    const auto scaleByte = [](std::uint8_t v, int light) {
        return static_cast<std::uint8_t>((static_cast<unsigned>(v) * static_cast<unsigned>(light) + 127u) / 255u);
    };
    static constexpr int kDi[4] = {-1, 1, 0, 0}, kDj[4] = {0, 0, -1, 1};
    for (int vj = 0; vj < nz; ++vj) {
        const int j = vj - 1;
        for (int vi = 0; vi < nx; ++vi) {
            const int i = vi - 1;
            const worldgen::LodColumn& c = grid.at(i, j);
            if (c.empty) continue;
            const bool main = i >= 0 && i < kCells && j >= 0 && j < kCells;
            // The chunk light levels (4 bits each) travel with every voxel to the vertex, so the fragment shader samples
            // the same light map the chunks do (day/night, brightness, block light hue and all). Predicted columns are open sky.
            const int light = 255;
            const std::uint8_t colLight = static_cast<std::uint8_t>(((std::clamp<int>(c.block, 0, 15) & 15) << 4) | (std::clamp<int>(c.sky, 0, 15) & 15));
            int layers = std::max(1, static_cast<int>(std::lround(static_cast<double>(c.height - bottomY) / static_cast<double>(vc))));
            layers = std::min(layers, ny);
            bool nearEmpty = false, onEdge = false;
            if (main) {
                for (int d = 0; d < 4; ++d) {
                    const int ni = i + kDi[d], nj = j + kDj[d];
                    if ((d == 0 && i == 0) || (d == 1 && i == kCells - 1) || (d == 2 && j == 0) || (d == 3 && j == kCells - 1)) onEdge = true;
                    if (grid.at(ni, nj).empty) nearEmpty = true;
                }
            }
            int firstLayer = 0;
            if (nearEmpty) {
                const int keep = onEdge ? skirt : 8;
                const int colBottom = std::max(static_cast<int>(c.height) - keep, -64);
                if (colBottom > bottomY) firstLayer = std::max(0, (colBottom - bottomY) / vc);
            }
            if (c.water) {
                const std::uint16_t layer = topLayer(c, textures);
                if (layer == 0) continue;
                const bool liquid = !c.ice && !c.lava;
                Voxel v;
                v.light = colLight;
                v.kind = liquid ? 2 : 1;
                v.layerSide = c.real && c.sideLayer != 0 ? c.sideLayer : layer;
                v.layerTop = layer;
                v.r = scaleByte(c.r, light);
                v.g = scaleByte(c.g, light);
                v.b = scaleByte(c.b, light);
                v.tr = v.r;
                v.tg = v.g;
                v.tb = v.b;
                // The voxel layers are multiples of vc, but the sea's surface must stay at its real height across
                // every detail level: the topmost water voxel carries a small signed correction.
                const int topDelta = static_cast<int>(c.height) - (bottomY + layers * vc);
                const std::uint8_t packedDelta = static_cast<std::uint8_t>(static_cast<std::int8_t>(std::clamp(topDelta, -120, 120)));
                for (int ky = firstLayer; ky < layers; ++ky) {
                    Voxel waterVoxel = v;
                    if (ky == layers - 1) waterVoxel.pad = packedDelta;
                    vol[atIndex(vi, ky, vj)] = waterVoxel;
                }
                continue;
            }
            const bool predictedBamboo = !c.real && c.bamboo > 0 && c.tree == 0;
            if (predictedBamboo) {
                // A bamboo stalk: solid ground to the surface, then the bamboo picture up to its height.
                worldgen::LodColumn gc = c;
                gc.height = c.floor;
                gc.canopy = 0;
                gc.canopyLow = 0;
                gc.trunk = false;
                gc.tree = 0;
                gc.bamboo = 0;
                std::array<Band, kMaxBands> bands{};
                const int bandCount = wallBands(gc, bottomY, gc.height, textures, bands, true);
                const std::uint16_t topGround = topLayer(gc, textures);
                int groundLayers = std::max(1, static_cast<int>(std::lround(static_cast<double>(c.floor - bottomY) / static_cast<double>(vc))));
                groundLayers = std::clamp(groundLayers, 1, layers);
                for (int ky = firstLayer; ky < groundLayers; ++ky) {
                    const int yTop = bottomY + (ky + 1) * vc;
                    int sampleY = std::min(yTop - 1, static_cast<int>(gc.height) - 1);
                    if (sampleY < bottomY) sampleY = bottomY;
                    const Band* chosen = nullptr;
                    for (int b = 0; b < bandCount; ++b) {
                        if (sampleY >= bands[static_cast<std::size_t>(b)].low && sampleY < bands[static_cast<std::size_t>(b)].high) {
                            chosen = &bands[static_cast<std::size_t>(b)];
                            break;
                        }
                    }
                    if (chosen == nullptr || chosen->layer == 0) continue;
                    Voxel v;
                    v.light = colLight;
                    v.kind = 1;
                    v.layerSide = chosen->layer;
                    v.r = scaleByte(chosen->tint[0], light);
                    v.g = scaleByte(chosen->tint[1], light);
                    v.b = scaleByte(chosen->tint[2], light);
                    if (ky == groundLayers - 1 && topGround != 0) {
                        v.layerTop = topGround;
                        v.tr = scaleByte(c.r, light);
                        v.tg = scaleByte(c.g, light);
                        v.tb = scaleByte(c.b, light);
                    } else {
                        v.layerTop = v.layerSide;
                        v.tr = v.r;
                        v.tg = v.g;
                        v.tb = v.b;
                    }
                    vol[atIndex(vi, ky, vj)] = v;
                }
                if (textures.bamboo != 0) {
                    Voxel v;
                    v.light = colLight;
                    v.kind = 1;
                    v.layerSide = v.layerTop = textures.bamboo;
                    v.r = v.tr = scaleByte(255, light);
                    v.g = v.tg = scaleByte(255, light);
                    v.b = v.tb = scaleByte(255, light);
                    for (int ky = std::max(firstLayer, groundLayers); ky < layers; ++ky) vol[atIndex(vi, ky, vj)] = v;
                }
                continue;
            }
            const bool predictedTree = !c.real && c.tree != 0 && c.canopy > 0 && c.canopyLow > 0;
            if (predictedTree) {
                // Seed-math trees as real 3D crowns: solid ground up to its surface, the log trunk, air gaps, and
                // the leaf layers from canopyLow to the top (instead of a solid pillar of leaves down to the ground).
                worldgen::LodColumn gc = c;
                gc.height = c.floor;
                gc.canopy = 0;
                gc.canopyLow = 0;
                gc.trunk = false;
                gc.tree = 0;
                std::array<Band, kMaxBands> bands{};
                const int bandCount = wallBands(gc, bottomY, gc.height, textures, bands, true);
                const std::uint16_t topGround = topLayer(gc, textures);
                int groundLayers = std::max(1, static_cast<int>(std::lround(static_cast<double>(c.floor - bottomY) / static_cast<double>(vc))));
                groundLayers = std::clamp(groundLayers, 1, layers);
                for (int ky = firstLayer; ky < groundLayers; ++ky) {
                    const int yTop = bottomY + (ky + 1) * vc;
                    int sampleY = std::min(yTop - 1, static_cast<int>(gc.height) - 1);
                    if (sampleY < bottomY) sampleY = bottomY;
                    const Band* chosen = nullptr;
                    for (int b = 0; b < bandCount; ++b) {
                        if (sampleY >= bands[static_cast<std::size_t>(b)].low && sampleY < bands[static_cast<std::size_t>(b)].high) {
                            chosen = &bands[static_cast<std::size_t>(b)];
                            break;
                        }
                    }
                    if (chosen == nullptr || chosen->layer == 0) continue;
                    Voxel v;
                    v.light = colLight;
                    v.kind = 1;
                    v.layerSide = chosen->layer;
                    v.r = scaleByte(chosen->tint[0], light);
                    v.g = scaleByte(chosen->tint[1], light);
                    v.b = scaleByte(chosen->tint[2], light);
                    if (ky == groundLayers - 1 && topGround != 0) {
                        v.layerTop = topGround;
                        v.tr = scaleByte(c.r, light);
                        v.tg = scaleByte(c.g, light);
                        v.tb = scaleByte(c.b, light);
                    } else {
                        v.layerTop = v.layerSide;
                        v.tr = v.r;
                        v.tg = v.g;
                        v.tb = v.b;
                    }
                    vol[atIndex(vi, ky, vj)] = v;
                }
                const int leafStart = std::clamp((c.canopyLow - bottomY) / vc, groundLayers, std::max(groundLayers, layers - 1));
                if (c.trunk) {
                    const std::uint8_t wr = scaleByte(255, light), wg = wr, wb = wr;
                    for (int ky = std::max(firstLayer, groundLayers); ky < leafStart; ++ky) {
                        Voxel v;
                        v.light = colLight;
                        v.kind = 1;
                        v.layerSide = v.layerTop = textures.log;
                        v.r = v.tr = wr;
                        v.g = v.tg = wg;
                        v.b = v.tb = wb;
                        vol[atIndex(vi, ky, vj)] = v;
                    }
                }
                const std::uint16_t leafLayer = textures.leaves[std::min<std::size_t>(static_cast<std::size_t>(c.tree), textures.leaves.size() - 1)];
                for (int ky = leafStart; ky < layers; ++ky) {
                    if (ky < firstLayer) continue;
                    Voxel v;
                    v.light = colLight;
                    v.kind = 1;
                    v.layerSide = v.layerTop = leafLayer;
                    v.r = v.tr = scaleByte(c.r, light);
                    v.g = v.tg = scaleByte(c.g, light);
                    v.b = v.tb = scaleByte(c.b, light);
                    vol[atIndex(vi, ky, vj)] = v;
                }
                continue;
            }
            std::array<Band, kMaxBands> bands{};
            const int bandCount = wallBands(c, bottomY, c.height, textures, bands, true);
            const std::uint16_t topL = topLayer(c, textures);
            for (int ky = firstLayer; ky < layers; ++ky) {
                const int yTop = bottomY + (ky + 1) * vc;
                int sampleY = std::min(yTop - 1, static_cast<int>(c.height) - 1);
                if (sampleY < bottomY) sampleY = bottomY;
                const Band* chosen = nullptr;
                for (int b = 0; b < bandCount; ++b) {
                    if (sampleY >= bands[static_cast<std::size_t>(b)].low && sampleY < bands[static_cast<std::size_t>(b)].high) {
                        chosen = &bands[static_cast<std::size_t>(b)];
                        break;
                    }
                }
                if (chosen == nullptr || chosen->layer == 0) continue;
                Voxel v;
                v.light = colLight;
                v.kind = 1;
                v.layerSide = chosen->layer;
                v.r = scaleByte(chosen->tint[0], light);
                v.g = scaleByte(chosen->tint[1], light);
                v.b = scaleByte(chosen->tint[2], light);
                if (ky == layers - 1 && topL != 0) {
                    v.layerTop = topL;
                    v.tr = scaleByte(c.r, light);
                    v.tg = scaleByte(c.g, light);
                    v.tb = scaleByte(c.b, light);
                } else {
                    v.layerTop = v.layerSide;
                    v.tr = v.r;
                    v.tg = v.g;
                    v.tb = v.b;
                }
                vol[atIndex(vi, ky, vj)] = v;
            }
        }
    }

    const Voxel emptyVoxel{};
    const auto get = [&](int x, int ky, int z) -> const Voxel& {
        if (x < 0 || x >= nx || ky < 0 || ky >= ny || z < 0 || z >= nz) return emptyVoxel;
        return vol[atIndex(x, ky, z)];
    };
    const auto solidAt = [&](int x, int ky, int z) -> int { return get(x, ky, z).kind != 0 ? 1 : 0; };
    const auto aoLevel = [](int side1, int side2, int corner) -> std::uint8_t {
        if (side1 != 0 && side2 != 0) return 0;
        return static_cast<std::uint8_t>(3 - (side1 + side2 + corner));
    };
    const auto pack = [](std::uint16_t layer, std::uint8_t r, std::uint8_t g, std::uint8_t b, std::uint8_t kind, std::uint8_t pad = 0, std::uint8_t light = 0x0F) {
        return static_cast<std::uint64_t>(layer) | (static_cast<std::uint64_t>(r) << 16) | (static_cast<std::uint64_t>(g) << 24) |
               (static_cast<std::uint64_t>(b) << 32) | (static_cast<std::uint64_t>(kind) << 40) | (static_cast<std::uint64_t>(pad) << 48) |
               (static_cast<std::uint64_t>(light) << 56);
    };
    int lowestVertex = 100000, highestVertex = -100000;
    std::uint8_t faceLight = 0x0F;  // the sky | block << 4 of the quad the greedy mesher is emitting
    const auto put = [&](int x, int y, int z, std::uint16_t layer, std::uint8_t r, std::uint8_t g, std::uint8_t b, std::uint8_t face, std::uint8_t ao = 3) {
        const auto which = static_cast<std::uint8_t>(out.size() & 3u);
        const std::uint8_t flat = layer == textures.water ? kFlatPictureBit : 0;
        out.push_back({static_cast<std::int16_t>(x), static_cast<std::int16_t>(y), static_cast<std::int16_t>(z), layer, r, g, b,
                       static_cast<std::uint8_t>(face | (which << kCornerShift) | flat | static_cast<std::uint8_t>((ao & 3u) << 6)),
                       static_cast<std::uint8_t>((faceLight & 0x0Fu) * 17u), static_cast<std::uint8_t>(((faceLight >> 4) & 0x0Fu) * 17u), 0, 0});
        lowestVertex = std::min(lowestVertex, y);
        highestVertex = std::max(highestVertex, y);
    };
    const auto shadedByte = [](std::uint8_t c, float shade) {
        return static_cast<std::uint8_t>(std::min(255.0f, std::floor(static_cast<float>(c) * shade + 0.5f)));
    };
    std::vector<std::uint64_t> mask;
    const auto greedy = [&](int w, int h, auto&& keyAt, auto&& emit) {
        mask.assign(static_cast<std::size_t>(w) * static_cast<std::size_t>(h), 0);
        for (int b = 0; b < h; ++b) {
            for (int a = 0; a < w; ++a) mask[static_cast<std::size_t>(b) * static_cast<std::size_t>(w) + static_cast<std::size_t>(a)] = keyAt(a, b);
        }
        for (int b = 0; b < h; ++b) {
            for (int a = 0; a < w;) {
                const std::uint64_t key = mask[static_cast<std::size_t>(b) * static_cast<std::size_t>(w) + static_cast<std::size_t>(a)];
                if (key == 0) {
                    ++a;
                    continue;
                }
                int a2 = a + 1;
                while (a2 < w && mask[static_cast<std::size_t>(b) * static_cast<std::size_t>(w) + static_cast<std::size_t>(a2)] == key) ++a2;
                int b2 = b + 1;
                for (; b2 < h; ++b2) {
                    bool same = true;
                    for (int aa = a; aa < a2; ++aa) {
                        if (mask[static_cast<std::size_t>(b2) * static_cast<std::size_t>(w) + static_cast<std::size_t>(aa)] != key) {
                            same = false;
                            break;
                        }
                    }
                    if (!same) break;
                }
                for (int bb = b; bb < b2; ++bb) {
                    for (int aa = a; aa < a2; ++aa) mask[static_cast<std::size_t>(bb) * static_cast<std::size_t>(w) + static_cast<std::size_t>(aa)] = 0;
                }
                emit(a, a2, b, b2, key);
                a = a2;
            }
        }
    };
    const auto decode = [](std::uint64_t key, std::uint16_t& layer, std::uint8_t& r, std::uint8_t& g, std::uint8_t& b, std::uint8_t& pad, std::uint8_t& light) {
        layer = static_cast<std::uint16_t>(key & 0xFFFFu);
        r = static_cast<std::uint8_t>((key >> 16) & 0xFFu);
        g = static_cast<std::uint8_t>((key >> 24) & 0xFFu);
        b = static_cast<std::uint8_t>((key >> 32) & 0xFFu);
        pad = static_cast<std::uint8_t>((key >> 48) & 0xFFu);
        light = static_cast<std::uint8_t>((key >> 56) & 0xFFu);
    };
    // Tops and bottoms (interior cells only; x and z in the mask are world cell coordinates 0 .. kCells-1,
    // their volume coordinates are +1 because of the ring).
    for (int ky = 0; ky < ny; ++ky) {
        greedy(kCells, kCells,
               [&](int x, int z) -> std::uint64_t {
                   const Voxel& v = get(x + 1, ky, z + 1);
                   if (v.kind == 0 || v.layerTop == 0 || get(x + 1, ky + 1, z + 1).kind != 0) return 0;
                   return pack(v.layerTop, v.tr, v.tg, v.tb, v.kind, v.pad, v.light);
               },
               [&](int x0, int x1, int z0, int z1, std::uint64_t key) {
                   std::uint16_t layer;
                   std::uint8_t r, g, b, pad, light;
                   decode(key, layer, r, g, b, pad, light);
                   faceLight = light;
                   const int y = bottomY + (ky + 1) * vc + static_cast<int>(static_cast<std::int8_t>(pad));
                   const int ly = ky + 1;
                   const auto topAo = [&](int cx, int dx, int cz, int dz) {
                       return aoLevel(solidAt(cx + dx, ly, cz), solidAt(cx, ly, cz + dz), solidAt(cx + dx, ly, cz + dz));
                   };
                   put(x0, y, z0, layer, r, g, b, kFaceTop, topAo(x0 + 1, -1, z0 + 1, -1));
                   put(x0, y, z1, layer, r, g, b, kFaceTop, topAo(x0 + 1, -1, z1, 1));
                   put(x1, y, z1, layer, r, g, b, kFaceTop, topAo(x1, 1, z1, 1));
                   put(x1, y, z0, layer, r, g, b, kFaceTop, topAo(x1, 1, z0 + 1, -1));
               });
        greedy(kCells, kCells,
               [&](int x, int z) -> std::uint64_t {
                   const Voxel& v = get(x + 1, ky, z + 1);
                   if (v.kind == 0 || v.layerSide == 0 || get(x + 1, ky - 1, z + 1).kind != 0) return 0;
                   return pack(v.layerSide, v.r, v.g, v.b, v.kind, v.pad, v.light);
               },
               [&](int x0, int x1, int z0, int z1, std::uint64_t key) {
                   std::uint16_t layer;
                   std::uint8_t r, g, b, pad, light;
                   decode(key, layer, r, g, b, pad, light);
                   faceLight = light;
                   r = shadedByte(r, 0.5f);
                   g = shadedByte(g, 0.5f);
                   b = shadedByte(b, 0.5f);
                   const int y = bottomY + ky * vc;
                   const int ly = ky - 1;
                   const auto bottomAo = [&](int cx, int dx, int cz, int dz) {
                       return aoLevel(solidAt(cx + dx, ly, cz), solidAt(cx, ly, cz + dz), solidAt(cx + dx, ly, cz + dz));
                   };
                   put(x0, y, z0, layer, r, g, b, kFaceTop, bottomAo(x0 + 1, -1, z0 + 1, -1));
                   put(x0, y, z1, layer, r, g, b, kFaceTop, bottomAo(x0 + 1, -1, z1, 1));
                   put(x1, y, z1, layer, r, g, b, kFaceTop, bottomAo(x1, 1, z1, 1));
                   put(x1, y, z0, layer, r, g, b, kFaceTop, bottomAo(x1, 1, z0 + 1, -1));
               });
    }
    // East and west walls.
    for (int ix = 0; ix < kCells; ++ix) {
        const int ex = ix + 1;
        for (int dir = 0; dir < 2; ++dir) {
            const int dx = dir == 0 ? -1 : 1;
            const std::uint8_t face = dir == 0 ? kFaceWest : kFaceEast;
            const int x = dir == 0 ? ix : ix + 1;
            const int nex = ex + dx;
            greedy(kCells, ny,
                   [&](int z, int ky) -> std::uint64_t {
                       const Voxel& v = get(ex, ky, z + 1);
                       if (v.kind == 0 || v.layerSide == 0 || get(nex, ky, z + 1).kind != 0) return 0;
                       return pack(v.layerSide, v.r, v.g, v.b, v.kind, v.pad, v.light);
                   },
                   [&](int z0, int z1, int ky0, int ky1, std::uint64_t key) {
                       std::uint16_t layer;
                       std::uint8_t r, g, b, pad, light;
                       decode(key, layer, r, g, b, pad, light);
                       faceLight = light;
                       r = shadedByte(r, 0.6f);
                       g = shadedByte(g, 0.6f);
                       b = shadedByte(b, 0.6f);
                       const int yLow = bottomY + ky0 * vc;
                       const int yHigh = bottomY + (ky1 + 1) * vc + static_cast<int>(static_cast<std::int8_t>(pad));
                       const auto wallAo = [&](int cz, int dz, int kyBase, int dy) {
                           const int ly = kyBase + dy;
                           return aoLevel(solidAt(nex, ly, cz), solidAt(nex, kyBase, cz + dz), solidAt(nex, ly, cz + dz));
                       };
                       put(x, yLow, z0, layer, r, g, b, face, wallAo(z0 + 1, -1, ky0, -1));
                       put(x, yHigh, z0, layer, r, g, b, face, wallAo(z0 + 1, -1, ky1, 1));
                       put(x, yHigh, z1, layer, r, g, b, face, wallAo(z1, 1, ky1, 1));
                       put(x, yLow, z1, layer, r, g, b, face, wallAo(z1, 1, ky0, -1));
                   });
        }
    }
    // North and south walls.
    for (int iz = 0; iz < kCells; ++iz) {
        const int ez = iz + 1;
        for (int dir = 0; dir < 2; ++dir) {
            const int dz = dir == 0 ? -1 : 1;
            const std::uint8_t face = dir == 0 ? kFaceNorth : kFaceSouth;
            const int z = dir == 0 ? iz : iz + 1;
            const int nez = ez + dz;
            greedy(kCells, ny,
                   [&](int x, int ky) -> std::uint64_t {
                       const Voxel& v = get(x + 1, ky, ez);
                       if (v.kind == 0 || v.layerSide == 0 || get(x + 1, ky, nez).kind != 0) return 0;
                       return pack(v.layerSide, v.r, v.g, v.b, v.kind, v.pad, v.light);
                   },
                   [&](int x0, int x1, int ky0, int ky1, std::uint64_t key) {
                       std::uint16_t layer;
                       std::uint8_t r, g, b, pad, light;
                       decode(key, layer, r, g, b, pad, light);
                       faceLight = light;
                       r = shadedByte(r, 0.8f);
                       g = shadedByte(g, 0.8f);
                       b = shadedByte(b, 0.8f);
                       const int yLow = bottomY + ky0 * vc;
                       const int yHigh = bottomY + (ky1 + 1) * vc + static_cast<int>(static_cast<std::int8_t>(pad));
                       const auto wallAo = [&](int cx, int dx, int kyBase, int dy) {
                           const int ly = kyBase + dy;
                           return aoLevel(solidAt(cx, ly, nez), solidAt(cx + dx, kyBase, nez), solidAt(cx + dx, ly, nez));
                       };
                       put(x0, yLow, z, layer, r, g, b, face, wallAo(x0 + 1, -1, ky0, -1));
                       put(x0, yHigh, z, layer, r, g, b, face, wallAo(x0 + 1, -1, ky1, 1));
                       put(x1, yHigh, z, layer, r, g, b, face, wallAo(x1, 1, ky1, 1));
                       put(x1, yLow, z, layer, r, g, b, face, wallAo(x1, 1, ky0, -1));
                   });
        }
    }
    if (!out.empty()) {
        minY = static_cast<float>(lowestVertex);
        maxY = static_cast<float>(highestVertex);
    }
    return out;
}

std::array<std::uint32_t, 5> LodRenderer::groupByFace(std::vector<Vertex>& vertices) {
    std::array<std::uint32_t, 5> counts{};
    for (std::size_t q = 0; q + 3 < vertices.size(); q += 4) counts[static_cast<std::size_t>(vertices[q].face & kFaceMask)] += 4;
    std::array<std::size_t, 5> at{};
    for (std::size_t f = 1; f < 5; ++f) at[f] = at[f - 1] + counts[f - 1];
    std::vector<Vertex> sorted(vertices.size());
    for (std::size_t q = 0; q + 3 < vertices.size(); q += 4) {
        std::size_t& to = at[static_cast<std::size_t>(vertices[q].face & kFaceMask)];
        std::copy_n(vertices.begin() + static_cast<std::ptrdiff_t>(q), 4, sorted.begin() + static_cast<std::ptrdiff_t>(to));
        to += 4;
    }
    vertices = std::move(sorted);
    return counts;
}

void LodRenderer::blendHybrid(worldgen::LodGrid& grid) { blendHybridGrid(grid); }

LodRenderer::Tile* LodRenderer::request(const TileKey& key, double priority, worldgen::LodMode mode, bool replace) {
    Tile* entry = nullptr;
    const auto found = tiles_.find(key);
    if (found != tiles_.end()) {
        Tile& existing = found->second;
        entry = &existing;
        touch(existing);
        // A newer copy is on its way (or this is not a rebuild): leave it alone. A rebuild keeps the old vertices
        // drawn until the new ones arrive, so a real/predicted change does not open a hole in the terrain.
        if (!replace || existing.building) return entry;
        existing.building = true;
    } else {
        Tile tile;
        touch(tile);
        tile.building = true;
        tile.zoomOnly = zoom_ > 1.2;  // (split by the zoom: kept longer after zooming out, as SeedGen Vulkanite's zoomkeep)
        entry = &tiles_.emplace(key, tile).first->second;
        ++storeVersion_;  // (a new entry: the resolved lists are still right for everything else, so not invalidateLists)
    }
    shared_->building.fetch_add(1);
    const int cell = cellOf(key.level);
    const double size = tileSize(key.level);
    const int originX = static_cast<int>(std::llround(static_cast<double>(key.tx) * size));
    const int originZ = static_cast<int>(std::llround(static_cast<double>(key.tz) * size));
    auto build = std::make_shared<TileBuild>();
    build->level = key.level;
    build->tx = key.tx;
    build->tz = key.tz;
    build->epoch = shared_->epoch.load();
    build->cell = cell;
    build->smooth = smooth_;
    build->originX = originX;
    build->originZ = originZ;
    build->size = size;
    build->centreX = static_cast<double>(originX) + size * 0.5;
    build->centreZ = static_cast<double>(originZ) + size * 0.5;
    build->askedFrom = std::hypot(build->centreX - shared_->camX.load(), build->centreZ - shared_->camZ.load());
    build->priority = static_cast<float>(priority);
    const int side = kCells + 3;
    build->grid.side = side;
    build->grid.columns.resize(static_cast<std::size_t>(side) * static_cast<std::size_t>(side));
    // The real chunks under this tile (none for anything but the finest cells: a coarse cell spans many chunks, and the
    // predicted surface is what it is for).
    build->hybrid = snapshotReal(key, build->real, build->baseChunkX, build->baseChunkZ, build->realSide, build->fullReal);
    build->realVersion = realVersion_;
    // The stamp of what the tile is made from, hashed from the summaries just gathered (the same hash realStampFor()
    // makes, in the same order): asking the store for it again would be a second lock and a second walk of the same
    // chunks. realStampFor() only stamps the two finest levels (a coarser tile's list is up to 18 x 18 chunks), so a
    // coarser tile keeps the 0 it always had and is made again from markTilesForChunk's exact hint instead — the two
    // sides of upload()'s comparison must agree or a tile would be dropped for ever.
    if (build->hybrid && cellOf(key.level) <= 2) {
        std::uint64_t hash = 0xcbf29ce484222325ull;
        for (const worldgen::LodSummaryPtr& summary : build->real) hash = (hash ^ (summary ? summary->version : 0)) * 0x100000001b3ull;
        build->realStamp = hash;
    }
    // One job for the whole tile. Splitting it into bands of rows made every band read again the sample rows its neighbour had read (the sparse grid of exact heights, the
    // preliminary surface, the grid points of the density), which cost about as much again as the tile itself; with many tiles waiting, every thread has one of its own anyway.
    {
        pool_.submit(static_cast<float>(priority), [surface = surface_, islands = islands_, shared = shared_, textures = textures_, build, mode, first = 0, last = side] {
            const bool live = shared->epoch.load() == build->epoch;
            if (live) {
                const auto started = std::chrono::steady_clock::now();
                // A tile wholly covered by real chunks needs no predicted columns at all: the real surface fills every
                // column (and that skips the Direct/Residual probe work, which is the expensive part of a near tile).
                if (!build->fullReal) surface->gridRows(build->originX, build->originZ, build->cell, kCells, mode, build->grid, first, last - first);
                if (!build->fullReal && textures.stone == textures.endStone) {
                    surface->addChorus(build->grid, build->originX, build->originZ, build->cell, kCells, textures.chorus, textures.chorusFlower);
                }
                // A column whose chunk really exists is replaced by its real surface (height, block, water, tree,
                // light). A missing summary leaves the predicted column in place, so nothing is ever a hole.
                if (build->hybrid) {
                    const int gridSide = kCells + 3;
                    for (int gj = first; gj < last; ++gj) {
                        for (int gi = 0; gi < gridSide; ++gi) {
                            const int wx = build->originX + (gi - 1) * build->cell + build->cell / 2;
                            const int wz = build->originZ + (gj - 1) * build->cell + build->cell / 2;
                            const worldgen::LodChunkSummary* summary = snapshotAt(build->real.data(), build->realSide, build->baseChunkX, build->baseChunkZ, wx >> 4, wz >> 4);
                            if (summary == nullptr) continue;
                            worldgen::LodColumn real;
                            worldgen::LodColumn& slot = build->grid.columns[static_cast<std::size_t>(gj) * static_cast<std::size_t>(gridSide) + static_cast<std::size_t>(gi)];
                            if (!surface->realColumn(*summary, wx, wz, real)) {
                                // All air. In the End that is the void: nothing is there, and a tile made only from real chunks has no predicted column under it.
                                if (textures.stone == textures.endStone && !worldgen::structureOnly(*summary)) slot = worldgen::LodColumn{}, slot.empty = true;
                                continue;
                            }
                            if (textures.stone != textures.endStone && worldgen::structureOnly(*summary)) standOnGround(slot, real);
                            else slot = real;
                            if (textures.stone == textures.endStone) {
                                int bottom = 0;
                                // (A small island or a building over the void, or above the terrain, is not held by the terrain under it: its own runs say how deep it goes.)
                                const int ground = surface->endHeight(wx, wz, &bottom);
                                int depth = 0;
                                for (int b = 0; b < slot.bandCount; ++b) {
                                    const worldgen::LodBand& band = slot.bands[static_cast<std::size_t>(b)];
                                    if (band.layer == 0 || band.thickness == 255) break;
                                    depth += band.thickness;
                                }
                                if (ground <= 0) bottom = slot.height - std::max(depth, 1);
                                else if (slot.canopy == 0 && depth > 0 && slot.height - depth > ground + 2) bottom = slot.height - depth;
                                slot.bottom = static_cast<std::int16_t>(std::clamp(bottom, 0, std::max(0, slot.height - 1)));
                            }
                        }
                    }
                    // Lamps and lava at night. A wide cell takes the mean of 4 x 4 places in it: one place alone would hit or miss a torch by chance.
                    const int samples = build->cell >= 4 ? 4 : 1, step = build->cell / samples;
                    for (int gj = first; gj < last; ++gj) {
                        for (int gi = 0; gi < gridSide; ++gi) {
                            int sum = 0;
                            for (int b = 0; b < samples; ++b) {
                                for (int a = 0; a < samples; ++a) {
                                    const int wx = build->originX + (gi - 1) * build->cell + a * step + step / 2;
                                    const int wz = build->originZ + (gj - 1) * build->cell + b * step + step / 2;
                                    sum += blockLightAt(build->real.data(), build->realSide, build->baseChunkX, build->baseChunkZ, wx, wz);
                                }
                            }
                            if (sum == 0) continue;
                            worldgen::LodColumn& slot = build->grid.columns[static_cast<std::size_t>(gj) * static_cast<std::size_t>(gridSide) + static_cast<std::size_t>(gi)];
                            slot.block = static_cast<std::uint8_t>((sum + samples * samples / 2) / (samples * samples));
                        }
                    }
                }
                shared->jobMs.fetch_add(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count());
                shared->jobCount.fetch_add(1);
            }
            if (build->hybrid && !build->fullReal) blendHybridGrid(build->grid);  // smooth the real/predicted edge
            Result r;
            r.key = TileKey{build->level, build->tx, build->tz};
            r.epoch = build->epoch;
            r.priority = build->priority;
            r.realStamp = build->realStamp;
            r.realVersion = build->realVersion;
            // The queue holds tiles that were wanted when the player was somewhere else (flying fast, or turning): one that is now a good way further off than it was is left out, so the tiles
            // that are wanted now do not wait behind it. It is asked for again if the player comes back.
            if (live && std::hypot(build->centreX - shared->camX.load(), build->centreZ - shared->camZ.load()) > build->askedFrom + 160.0 + build->size) {
                r.dropped = true;
            } else if (live) {
                // What the finished tile is made of, for the diagnostics (F3/--bench, FALCON_LOD_DEBUG_TILES).
                int realColumns = 0;
                for (const worldgen::LodColumn& column : build->grid.columns) {
                    if (column.real) ++realColumns;
                }
                build->realColumns = realColumns;
                build->totalColumns = static_cast<int>(build->grid.columns.size());
                r.hybrid = build->hybrid;
                r.fullReal = build->fullReal && realColumns == build->totalColumns;
                r.realColumns = build->realColumns;
                r.totalColumns = build->totalColumns;
                try {
                    // The visible path uses the column surface mesher: it preserves the sampled block
                    // bands and produces one top/wall surface per cell without inventing a filled voxel
                    // volume between sparse LOD samples.
                    // A data pack's sky islands are a second layer over the first, meshed as the End's are, with their undersides. A column read from real
                    // chunks holds the island in one piece with whatever is below it (it would be drawn as a cliff down to the sea), so it moves up to
                    // that layer and the ground under it is predicted.
                    worldgen::LodGrid sky;
                    bool any = false;
                    if (islands && build->cell <= 16) {
                        sky = build->grid;
                        for (std::size_t n = 0; n < sky.columns.size(); ++n) {
                            const int gi = static_cast<int>(n % static_cast<std::size_t>(sky.side)), gj = static_cast<int>(n / static_cast<std::size_t>(sky.side));
                            const int wx = build->originX + (gi - 1) * build->cell + build->cell / 2;
                            const int wz = build->originZ + (gj - 1) * build->cell + build->cell / 2;
                            const worldgen::LodColumn held = sky.columns[n];
                            sky.columns[n] = worldgen::LodColumn{};
                            sky.columns[n].empty = true;
                            const Islands::Span span = islands->at(wx, wz);
                            if (held.real) {
                                // Part of an island: inside its span, or (what hangs off its rim, which the island feature alone does not make) far
                                // above any ground the noise has there.
                                const bool inSpan = span.top >= 0 && held.height > span.bottom;
                                if (!inSpan && held.height < 150) continue;
                                const worldgen::LodColumn ground = surface->column(wx, wz, worldgen::LodPredictor::Density);
                                if (!inSpan && held.height < ground.height + 40) continue;
                                sky.columns[n] = held;
                                sky.columns[n].bottom = static_cast<std::int16_t>(inSpan ? span.bottom : held.height - 4);
                                build->grid.columns[n] = ground;
                            } else {
                                if (span.top < 0) continue;
                                sky.columns[n] = surface->islandColumn(wx, wz, span.top, span.bottom);
                            }
                            any = true;
                        }
                    }
                    r.vertices = buildColumns(build->grid, build->cell, textures, r.minY, r.maxY, build->smooth);
                    r.solid = solidOf(build->grid);
                    if (any) {
                        float low = 0.0f, high = 0.0f;
                        const std::vector<Vertex> more = buildColumns(sky, build->cell, textures, low, high, build->smooth, true);
                        if (!more.empty()) {
                            r.minY = r.vertices.empty() ? low : std::min(r.minY, low);
                            r.maxY = r.vertices.empty() ? high : std::max(r.maxY, high);
                            r.vertices.insert(r.vertices.end(), more.begin(), more.end());
                        }
                    }
                    r.faces = groupByFace(r.vertices);
                } catch (const std::exception&) {
                    r.vertices.clear();
                    r.dropped = true;  // (never terminate a worker on an allocation failure; the tile is asked for again)
                }
            }
            std::lock_guard<std::mutex> lock(shared->mutex);
            shared->done.push_back(std::move(r));
            shared->building.fetch_sub(1);
        });
    }
    return entry;
}

// ---- real chunk summaries -----------------------------------------------------------------------------------------------------------------------------------------

bool LodRenderer::snapshotReal(const TileKey& key, std::vector<worldgen::LodSummaryPtr>& out, int& baseChunkX, int& baseChunkZ, int& side, bool& full) const {
    full = false;
    // Real columns are read by every tile whose cells are not wider than a chunk (a cell is sampled in its middle, so
    // one column of one chunk stands for it, exactly as the predicted path samples the same column): Medium and Full
    // detail, levels whose cell is at most kMaxRealCell blocks. The list of summaries the tile can touch is its own
    // chunk span plus a one-cell ring, so it is gathered here rather than kept at a fixed size.
    if (cellOf(0) != 1 || cellOf(key.level) > kMaxRealCell) return false;
    const int cell = cellOf(key.level);
    const int originX = key.tx * kCells * cell, originZ = key.tz * kCells * cell;
    baseChunkX = (originX >> 4) - 1;
    baseChunkZ = (originZ >> 4) - 1;
    side = kCells * cell / 16 + 2;  // the chunks the cells are in, plus the ring
    if (side > kMaxRealSnapshotSide) return false;
    out.assign(static_cast<std::size_t>(side) * static_cast<std::size_t>(side), nullptr);
    std::lock_guard<std::mutex> lock(realMutex_);
    bool any = false;
    bool all = true;
    for (int dz = 0; dz < side; ++dz) {
        for (int dx = 0; dx < side; ++dx) {
            const auto it = realChunks_.find(ChunkPos{baseChunkX + dx, baseChunkZ + dz});
            if (it == realChunks_.end()) {
                all = false;
                continue;
            }
            out[static_cast<std::size_t>(dx + side * dz)] = it->second;
            any = true;
        }
    }
    full = any && all;
    // (A building alone needs the predicted ground under it.)
    if (full && dimension_ != 2) full = std::none_of(out.begin(), out.end(), [](const worldgen::LodSummaryPtr& s) { return s && worldgen::structureOnly(*s); });
    return any;
}

std::uint64_t LodRenderer::realStampFor(const TileKey& key) const {
    // Only the tiles whose summary list is small are stamped every frame (the check in update()); a tile with a wider
    // span is made again from LodRenderer::markTilesForChunk's hint instead, which costs nothing per frame.
    if (cellOf(0) != 1 || cellOf(key.level) > 2) return 0;
    const int cell = cellOf(key.level);
    const int originX = key.tx * kCells * cell, originZ = key.tz * kCells * cell;
    const int baseChunkX = (originX >> 4) - 1, baseChunkZ = (originZ >> 4) - 1;
    const int side = kCells * cell / 16 + 2;
    std::lock_guard<std::mutex> lock(realMutex_);
    std::uint64_t hash = 0xcbf29ce484222325ull;
    bool any = false;
    for (int dz = 0; dz < side; ++dz) {
        for (int dx = 0; dx < side; ++dx) {
            const auto it = realChunks_.find(ChunkPos{baseChunkX + dx, baseChunkZ + dz});
            any = any || it != realChunks_.end();
            const std::uint64_t version = it == realChunks_.end() ? 0 : it->second->version;
            hash = (hash ^ version) * 0x100000001b3ull;
        }
    }
    return any ? hash : 0;
}

// Which tiles read a chunk of the world: a tile's grid covers its own span plus a one-cell ring, so a chunk one chunk
// past a tile's corner still stands in it. That places the tile exactly (at most four per level), which matters because
// this is called once for every summary that arrives: the fill makes thousands of them a second, and walking the whole
// store for each one (#tiles a time) was most of what the fill's drain cost.
void LodRenderer::markTilesForChunk(ChunkPos pos) {
    if (cellOf(0) != 1) return;  // (no tile reads real columns: the store is not consulted at all)
    for (int level = 0; level < kLodMaxLevels; ++level) {
        const int cell = cellOf(level);
        if (cell > kMaxRealCell) break;
        // The same limit snapshotReal has: a tile whose chunk list would be wider than kMaxRealSnapshotSide reads no real
        // columns, and marking it would only make it again for nothing.
        if (kCells * cell / 16 + 2 > kMaxRealSnapshotSide) continue;
        const int tileChunks = kCells * cell / 16;  // a tile spans this many chunks a side (level 0: two)
        // The tile indices whose [t0 - 1, t0 + tileChunks) holds this chunk: at most two, and floor() is what negative
        // tile indices need.
        const auto floorDiv = [](int a, int b) { return a >= 0 ? a / b : -((-a + b - 1) / b); };
        const int first = floorDiv(pos.x + 1 - tileChunks, tileChunks), last = floorDiv(pos.x + 1, tileChunks);
        const int firstZ = floorDiv(pos.z + 1 - tileChunks, tileChunks), lastZ = floorDiv(pos.z + 1, tileChunks);
        for (int tz = firstZ; tz <= lastZ; ++tz) {
            for (int tx = first; tx <= last; ++tx) {
                const auto it = tiles_.find(TileKey{level, tx, tz});
                if (it != tiles_.end()) it->second.staleReal = true;
            }
        }
    }
}

void LodRenderer::trimRealChunks(double camX, double camZ) {
    std::lock_guard<std::mutex> lock(realMutex_);
    if (realChunks_.size() <= kKeepRealSummaries) return;
    std::vector<std::pair<double, ChunkPos>> byDistance;
    byDistance.reserve(realChunks_.size());
    for (const auto& [pos, summary] : realChunks_) {
        const double dx = static_cast<double>(pos.x) * 16.0 + 8.0 - camX;
        const double dz = static_cast<double>(pos.z) * 16.0 + 8.0 - camZ;
        byDistance.emplace_back(dx * dx + dz * dz, pos);
    }
    // The furthest first; the tiles being made hold their own copies of the summaries they gathered, so one let go here
    // only means the tile made next at that place falls back to the predicted surface.
    std::sort(byDistance.begin(), byDistance.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    for (const auto& [distance, pos] : byDistance) {
        if (realChunks_.size() <= kKeepRealSummaries) break;
        if (realChunks_.erase(pos) > 0) ++realVersion_;
    }
}

void LodRenderer::submitRealChunk(ChunkPos pos, worldgen::LodSummaryPtr summary) {
    if (!summary) return;
    {
        std::lock_guard<std::mutex> lock(realMutex_);
        const auto it = realChunks_.find(pos);
        if (it != realChunks_.end() && it->second->version >= summary->version) return;  // an older job came back late
        realChunks_[pos] = std::move(summary);
    }
    ++realVersion_;
    markTilesForChunk(pos);
}

bool LodRenderer::hasRealChunk(ChunkPos pos) const {
    std::lock_guard<std::mutex> lock(realMutex_);
    return realChunks_.find(pos) != realChunks_.end();
}

void LodRenderer::removeRealChunk(ChunkPos pos) {
    {
        std::lock_guard<std::mutex> lock(realMutex_);
        if (realChunks_.erase(pos) == 0) return;
    }
    ++realVersion_;
    markTilesForChunk(pos);
}

void LodRenderer::clearRealChunks() {
    {
        std::lock_guard<std::mutex> lock(realMutex_);
        realChunks_.clear();
    }
    ++realVersion_;
    for (auto& [key, tile] : tiles_) {
        if (cellOf(key.level) <= kMaxRealCell) tile.staleReal = true;
    }
}

// ---- measuring ----------------------------------------------------------------------------------------------------------------------------------------------------

LodRenderer::Bench LodRenderer::bench(double camX, double camZ, int nearChunks, int radiusChunks, int detail, int threads) {
    LodSettings s;
    s.enabled = true;
    s.radiusChunks = std::clamp(radiusChunks, kLodMinChunks, kLodMaxChunks);
    s.detail = std::clamp(detail, kLodDetailLow, kLodDetailFull);
    settings_ = s;
    detail_ = detailOf(s.detail);
    const double far = static_cast<double>(s.radiusChunks) * 16.0;
    topLevel_ = 0;
    while (topLevel_ < kLodMaxLevels && static_cast<double>(cellOf(topLevel_)) * (1.0 / static_cast<double>(detail_.k)) < far) ++topLevel_;
    const double nearBlocks = static_cast<double>(nearChunks) * 16.0;
    const double zoneSpan = std::max(1.0, far - nearBlocks);
    hotBlocks_ = nearBlocks + std::clamp(zoneSpan * 0.12, 128.0, 768.0);
    mediumBlocks_ = nearBlocks + zoneSpan * 0.45;
    select(camX, camZ, nearBlocks, far);

    Bench out;
    out.tiles = static_cast<long>(wanted_.size());
    const int side = kCells + 3;
    std::vector<std::unique_ptr<TileBuild>> builds;
    builds.reserve(wanted_.size());
    for (const Wanted& w : wanted_) {
        auto build = std::make_unique<TileBuild>();
        build->level = w.key.level;
        build->tx = w.key.tx;
        build->tz = w.key.tz;
        build->cell = cellOf(w.key.level);
        const double size = tileSize(w.key.level);
        build->originX = static_cast<int>(std::llround(static_cast<double>(w.key.tx) * size));
        build->originZ = static_cast<int>(std::llround(static_cast<double>(w.key.tz) * size));
        build->grid.side = side;
        build->grid.columns.assign(static_cast<std::size_t>(side) * static_cast<std::size_t>(side), worldgen::LodColumn{});
        builds.push_back(std::move(build));
    }
    out.columns = static_cast<long>(builds.size()) * side * side;

    const int workerCount = std::clamp(threads, 1, 64);
    const auto started = std::chrono::steady_clock::now();
    // Every thread takes the next tile, as the game's own jobs do.
    std::atomic<std::size_t> nextTile{0};
    std::atomic<double> modeSeconds[3] = {};
    std::atomic<long> modeColumns[3] = {};
    const auto readRows = [&] {
        for (;;) {
            const std::size_t t = nextTile.fetch_add(1);
            if (t >= builds.size()) return;
            TileBuild& build = *builds[t];
            const int first = 0, last = side;
            const worldgen::LodMode mode = modeFor(wanted_[t].distance, wanted_[t].key.level);
            const auto bandStarted = std::chrono::steady_clock::now();
            surface_->gridRows(build.originX, build.originZ, build.cell, kCells, mode, build.grid, first, last - first);
            const double bandSeconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - bandStarted).count();
            const int slot = mode == worldgen::LodMode::Direct ? 0 : (mode == worldgen::LodMode::Residual ? 1 : 2);
            modeSeconds[slot] = modeSeconds[slot].load() + bandSeconds;
            modeColumns[slot] = modeColumns[slot].load() + static_cast<long>(last - first) * side;
        }
    };
    std::vector<std::thread> workers;
    workers.reserve(static_cast<std::size_t>(workerCount - 1));
    for (int i = 1; i < workerCount; ++i) workers.emplace_back(readRows);
    readRows();
    for (std::thread& w : workers) w.join();
    out.readSeconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
    // Then the quads of every tile.
    nextTile = 0;
    std::atomic<long> vertices{0};
    const auto makeQuads = [&] {
        for (;;) {
            const std::size_t t = nextTile.fetch_add(1);
            if (t >= builds.size()) return;
            float minY = 0.0f, maxY = 0.0f;
            const std::vector<Vertex> quads = buildColumns(builds[t]->grid, builds[t]->cell, textures_, minY, maxY, smooth_);
            vertices.fetch_add(static_cast<long>(quads.size()));
        }
    };
    const auto meshStarted = std::chrono::steady_clock::now();
    workers.clear();
    for (int i = 1; i < workerCount; ++i) workers.emplace_back(makeQuads);
    makeQuads();
    for (std::thread& w : workers) w.join();
    out.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
    out.meshSeconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - meshStarted).count();
    out.vertices = vertices.load();
    for (int i = 0; i < 3; ++i) {
        out.byMode[i] = modeSeconds[i].load();
        out.columnsByMode[i] = modeColumns[i].load();
    }
    wanted_.clear();
    invalidateLists();  // (the bench chose leaves and settings of its own: the next frame starts again)
    return out;
}

// ---- the GPU's side -----------------------------------------------------------------------------------------------------------------------------------------------

bool LodRenderer::allocate(std::uint32_t count, int& buffer, std::uint32_t& first) {
    if (count == 0 || count > kVerticesPerBuffer) return false;
    for (std::size_t i = 0; i < buffers_.size(); ++i) {
        for (auto it = buffers_[i].free.begin(); it != buffers_[i].free.end(); ++it) {
            if (it->second < count) continue;
            buffer = static_cast<int>(i);
            first = it->first;
            const std::uint32_t left = it->second - count;
            const std::uint32_t at = it->first + count;
            buffers_[i].free.erase(it);
            if (left > 0) buffers_[i].free[at] = left;
            return true;
        }
    }
    Buffer b;
    gl::GenBuffers(1, &b.id);
    gl::BindBuffer(gl::ARRAY_BUFFER, b.id);
    gl::BufferData(gl::ARRAY_BUFFER, static_cast<gl::GLsizeiptr>(static_cast<std::size_t>(kVerticesPerBuffer) * sizeof(Vertex)), nullptr, gl::STATIC_DRAW);  // (written once a tile, read every frame: it belongs in the graphics card's own memory, not fetched across the bus)
    b.free[count] = kVerticesPerBuffer - count;
    if (kVerticesPerBuffer == count) b.free.clear();
    buffers_.push_back(std::move(b));
    buffer = static_cast<int>(buffers_.size()) - 1;
    first = 0;
    return true;
}

void LodRenderer::release(int buffer, std::uint32_t first, std::uint32_t count) {
    auto& free = buffers_[static_cast<std::size_t>(buffer)].free;
    auto it = free.emplace(first, count).first;
    const auto next = std::next(it);
    if (next != free.end() && it->first + it->second == next->first) {  // joins the range after it
        it->second += next->second;
        free.erase(next);
    }
    if (it != free.begin()) {
        const auto before = std::prev(it);
        if (before->first + before->second == it->first) {  // and the one before
            before->second += it->second;
            free.erase(it);
        }
    }
}

void LodRenderer::upload(Result&& result) {
    const auto it = tiles_.find(result.key);
    if (it == tiles_.end()) return;  // let go of while it was being made
    Tile& tile = it->second;
    // A real summary under this tile changed while it was made (or a first one arrived): this surface is older than
    // the data now on record, so drop it. The tile keeps its old vertices (if it had any) and is asked for again —
    // the hint is set again here, so a rebuild that was dropped is not forgotten (the frame's own pass only looks for
    // the hint, since the store's version tells it whether any summary changed at all).
    // (realVersion_ has not changed since it was asked for: nothing under this tile can have moved, so the stamp needs
    // no second walk of the tile's chunks.)
    if (result.realVersion != realVersion_ && result.realStamp != realStampFor(result.key)) {
        tile.building = false;
        tile.staleReal = true;
        if (tile.state != State::Uploaded) {
            tiles_.erase(it);
            invalidateLists();
        }
        return;
    }
    if (result.dropped) {
        tile.building = false;
        // Something under it did change while it was being made: it is made again, or the tile would keep the surface it
        // had before the summary arrived. (A tile that was dropped because the camera had gone is not asked for again
        // from here: it would only be dropped for the same reason a second time, and asking for it never would.)
        if (result.realVersion != realVersion_) tile.staleReal = true;
        if (tile.state != State::Uploaded) {
            tiles_.erase(it);
            invalidateLists();
        }
        return;
    }
    const bool wasUploaded = tile.state == State::Uploaded;
    const std::uint32_t oldCount = wasUploaded ? tile.count : 0;
    const auto count = static_cast<std::uint32_t>(result.vertices.size());
    int buffer = -1;
    std::uint32_t first = 0;
    // (A tile with nothing to draw, open void in the End, is finished like any other. Let go of, it was asked for again on the next frame, and thousands of
    // them held every job there is while the islands behind them waited.)
    if (count > 0 && !allocate(count, buffer, first)) {
        tile.building = false;
        if (!wasUploaded) {  // too big for a buffer, which a tile cannot be
            tiles_.erase(it);
            invalidateLists();
        }
        return;
    }
    if (count > 0) {
        gl::BindBuffer(gl::ARRAY_BUFFER, buffers_[static_cast<std::size_t>(buffer)].id);
        gl::BufferSubData(gl::ARRAY_BUFFER, static_cast<gl::GLintptr>(static_cast<std::size_t>(first) * sizeof(Vertex)), static_cast<gl::GLsizeiptr>(count * sizeof(Vertex)),
                          result.vertices.data());
    }
    // The new vertices are in the buffer: the old range can go now, and a rebuild replaces the tile in place without
    // ever leaving a gap in the terrain.
    if (wasUploaded && oldCount > 0) release(tile.buffer, tile.first, oldCount);
    tile.buffer = buffer;
    tile.first = first;
    tile.count = count;
    tile.faces = result.faces;
    tile.solid = result.solid;
    tile.minY = result.minY;
    tile.maxY = result.maxY;
    tile.state = State::Uploaded;
    tile.building = false;
    tile.realStamp = result.realStamp;
    tile.hybrid = result.hybrid;
    tile.fullReal = result.fullReal;
    tile.realColumns = result.realColumns;
    tile.totalColumns = result.totalColumns;
    // A newly built tile dissolves in over its coarser parent (SeedGen Vulkanite's dither fade); a tile rebuilt in place (a real summary arrived) swaps solid.
    tile.fadeStartSec = wasUploaded ? -1.0 : nowSec_;
    if (std::getenv("FALCON_LOD_DEBUG_TILES") != nullptr) {
        falcon::log::line("lod tile level %d (%d,%d): %s, %d/%d real columns, stamp %llu\n", result.key.level, result.key.tx, result.key.tz,
                          result.hybrid ? (result.fullReal ? "full-real" : "partial") : "predicted", result.realColumns, result.totalColumns,
                          static_cast<unsigned long long>(result.realStamp));
    }
    uploadedVertices_ += count;
    if (wasUploaded) uploadedVertices_ -= oldCount;
    else {
        ++uploadedTiles_;
        invalidateDraws();  // (it is on the GPU now: what the view draws is no longer what it was)
    }
}

void LodRenderer::evict() {
    // Tiles are kept while they may be wanted again, within a budget of vertices (and of tiles, for the book-keeping); the ones not wanted for the longest go first.
    constexpr std::size_t kKeepTiles = 12000;
    constexpr std::size_t kKeepVertices = 12u * 1000u * 1000u;  // 144 MB
    if (tiles_.size() <= kKeepTiles && uploadedVertices_ <= kKeepVertices) return;
    // Ten seconds, not a hundred and twenty frames: a tile the player walked away from a moment ago is still there when
    // they walk back (a hundred and twenty frames is two seconds at 60 a second and twelve at ten, so the same walk
    // would keep a tile on one PC and rebuild it on another). Tiles split by a zoom are kept 15 seconds (SeedGen Vulkanite's zoomkeep).
    constexpr double kKeepSeconds = 10.0, kKeepZoomSeconds = 15.0;
    std::vector<std::pair<double, TileKey>> old;
    for (const auto& [key, tile] : tiles_) {
        const double keep = tile.zoomOnly ? kKeepZoomSeconds : kKeepSeconds;
        if (tile.state == State::Uploaded && nowSec_ - tile.lastUsedSec > keep) old.emplace_back(tile.lastUsedSec, key);
    }
    std::sort(old.begin(), old.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    if (!old.empty()) invalidateLists();
    for (const auto& [used, key] : old) {
        if (tiles_.size() <= kKeepTiles && uploadedVertices_ <= kKeepVertices) break;
        const Tile& tile = tiles_.at(key);
        if (tile.count > 0) release(tile.buffer, tile.first, tile.count);
        uploadedVertices_ -= tile.count;
        --uploadedTiles_;
        tiles_.erase(key);
    }
}

void LodRenderer::update(double camX, double camZ, int nearChunks, double uploadBudgetMs, double zoom, double lookX, double lookZ, double viewHalfDegrees) {
    viewHalf_ = std::clamp(viewHalfDegrees, 3.0, 80.0) * 3.14159265358979 / 180.0;
    const auto updateStarted = std::chrono::steady_clock::now();
    ++frame_;
    nowSec_ = std::chrono::duration<double>(std::chrono::steady_clock::now() - clockStart_).count();
    zoom_ = std::clamp(zoom, 1.0, 16.0);
    const double lookLength = std::hypot(lookX, lookZ);
    if (lookLength > 1.0e-4) {
        lookX_ = lookX / lookLength;
        lookZ_ = lookZ / lookLength;
    }
    // The most tiles being made at once: past this the queue is longer than the camera can use, and the nearest are made first anyway.
    constexpr int kMaxBuilding = 1500;
    stats_.tilesBuilding = shared_->building.load();
    stats_.detailCellMin = detail_.cellMin;
    {
        std::lock_guard<std::mutex> lock(realMutex_);
        stats_.realSummaries = static_cast<int>(realChunks_.size());
    }
    if (!settings_.enabled) {
        stats_.updateMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - updateStarted).count();
        return;
    }
    const double nearBlocks = static_cast<double>(nearChunks) * 16.0;
    const double maxBlocks = static_cast<double>(settings_.radiusChunks) * 16.0;
    // Three circles: the exact near one (a little past the real chunks), the corrected middle one
    // (to 45% of the radius) and the rest, which is preliminary and therefore almost free.
    const double zoneSpan = std::max(1.0, maxBlocks - nearBlocks);
    hotBlocks_ = nearBlocks + std::clamp(zoneSpan * 0.12, 128.0, 768.0);
    mediumBlocks_ = nearBlocks + zoneSpan * 0.45;
    shared_->camX = camX;
    shared_->camZ = camZ;
    // Which tiles the quadtree wants is a function of the camera's place and the settings and of nothing else, so a
    // camera that has not moved (a menu, an inventory, a player who is looking rather than walking) is not walked again:
    // the leaves are the ones it picked last frame. (Comparing the inputs exactly, not how far the camera went: the
    // split tests are continuous in the camera's place, so there is no distance below which the answer cannot change.)
    const bool sameInputs = selectValid_ && camX == selectCamX_ && camZ == selectCamZ_ && nearChunks == selectNear_ && settings_.radiusChunks == selectRadius_ && topLevel_ == selectTop_ &&
                            zoom_ == selectZoom_ && (zoom_ <= 1.2 || lookX_ * selectLookX_ + lookZ_ * selectLookZ_ > 0.996);  // (zoomed, the tiles wanted turn with the view)
    if (!sameInputs) {
        select(camX, camZ, nearBlocks, maxBlocks);
        // Nearest first (and, zoomed in, the cone looked through first). The tiles come out of the quadtree in the order of its rows, and with a limit on how many are
        // being made (below) the ones that came last, which may be the nearest, were asked for last: some tiles next to the player waited for hundreds of far ones.
        std::stable_sort(wanted_.begin(), wanted_.end(), [](const Wanted& a, const Wanted& b) { return a.priority < b.priority; });
        selectValid_ = true;
        selectCamX_ = camX;
        selectCamZ_ = camZ;
        selectNear_ = nearChunks;
        selectRadius_ = settings_.radiusChunks;
        selectTop_ = topLevel_;
        selectZoom_ = zoom_;
        selectLookX_ = lookX_;
        selectLookZ_ = lookZ_;
    } else {
        // The same leaves, but the view has turned: reorder what is still to be asked for around the new direction of view (a few degrees of turn is enough).
        const double cosTurn = lookX_ * selectLookX_ + lookZ_ * selectLookZ_;
        if (cosTurn < (zoom_ > 1.2 ? 0.995 : 0.99)) {
            for (Wanted& w : wanted_) {
                const double tile = tileSize(w.key.level);
                w.priority = buildPriority(w.distance, static_cast<double>(w.key.tx) * tile + tile * 0.5, static_cast<double>(w.key.tz) * tile + tile * 0.5, camX, camZ);
            }
            std::stable_sort(wanted_.begin(), wanted_.end(), [](const Wanted& a, const Wanted& b) { return a.priority < b.priority; });
            selectLookX_ = lookX_;
            selectLookZ_ = lookZ_;
        }
    }

    // Nothing has moved: the same leaves of the same quadtree, every one of them resolved, and no summary changed since
    // the last pass. Then there is nothing to ask for and the resolved list only has to be kept alive (that is what keeps
    // tiles from being let go while the camera stands still). A frame that is still while the horizon is full is then no
    // work at all, not a walk of every wanted tile through a hash map.
    const bool keysSame = wanted_.size() == wantedKeys_.size() && std::equal(wanted_.begin(), wanted_.end(), wantedKeys_.begin(), [](const Wanted& w, const TileKey& key) { return w.key == key; });
    const bool sameWanted = keysSame && wantedTiles_.size() == wanted_.size() && loopComplete_ && loopRealVersion_ == realVersion_;
    if (sameWanted) {
        for (Tile* tile : wantedTiles_) {
            if (tile != nullptr) touch(*tile);
        }
    } else {
        // Ask for what is missing: first a coarse stand-in a few levels up (cheap, and it fills the view quickly), then the tile itself.
        if (!keysSame) drawsValid_ = false;  // (other leaves: which tile stands in for which may have changed too)
        wantedTiles_.clear();
        wantedTiles_.reserve(wanted_.size());
        wantedKeys_.clear();
        wantedKeys_.reserve(wanted_.size());
        loopComplete_ = true;
        loopRealVersion_ = realVersion_;
        for (const Wanted& w : wanted_) {
            wantedKeys_.push_back(w.key);
            auto it = tiles_.find(w.key);
            if (it != tiles_.end()) {
                wantedTiles_.push_back(&it->second);
                touch(it->second);
                // A real chunk under this tile arrived, changed or went: make it again. The old vertices stay drawn until
                // the new ones are on the GPU (request() with replace), so this is a swap, not a hole. (`staleReal` is put
                // exactly by markTilesForChunk when a summary arrives, and again by upload() when a rebuild had to be
                // dropped, so the hint alone is enough: the versions were compared every frame for every tile to catch
                // the dropped one, which was a lock and a walk of the tile's chunks a tile a frame.)
                if (it->second.staleReal && !it->second.building && it->second.state == State::Uploaded) {
                    const int zone = zoneOf(w.distance);
                    const double zoneBase = zone == 0 ? 0.0 : (zone == 1 ? 2.0e7 : 4.0e7);
                    it->second.staleReal = false;
                    request(w.key, zoneBase + 2.0e6 + w.priority, modeFor(w.distance, w.key.level), true);
                }
                continue;
            }
            if (shared_->building.load() >= kMaxBuilding) {
                loopComplete_ = false;  // (the rest is asked for on the next frame)
                wantedTiles_.push_back(nullptr);
                continue;
            }
            // Request the selected leaf itself. Coverage changes atomically when this exact tile
            // uploads; a coarse stand-in would overlap finer children and produce z-fighting.
            const int zone = zoneOf(w.distance);
            const double zoneBase = zone == 0 ? 0.0 : (zone == 1 ? 2.0e7 : 4.0e7);
            wantedTiles_.push_back(request(w.key, zoneBase + 2.0e6 + w.priority, modeFor(w.distance, w.key.level)));
        }
    }

    // Where the camera will be in two seconds (at most six chunks on): the tiles that place will want that are not there yet are asked for too, after everything the camera wants now.
    {
        const auto now = std::chrono::steady_clock::now();
        const double dt = std::chrono::duration<double>(now - lastCamTime_).count();
        if (haveLastCam_ && dt > 1.0e-3 && dt < 0.5) {
            const double blend = std::min(1.0, dt * 4.0);  // (about a quarter of a second to follow a change)
            velocityX_ += ((camX - lastCamX_) / dt - velocityX_) * blend;
            velocityZ_ += ((camZ - lastCamZ_) / dt - velocityZ_) * blend;
        } else if (!haveLastCam_ || dt >= 0.5) {
            velocityX_ = velocityZ_ = 0.0;
        }
        haveLastCam_ = true;
        lastCamX_ = camX;
        lastCamZ_ = camZ;
        lastCamTime_ = now;
        double aheadX = velocityX_ * 2.0, aheadZ = velocityZ_ * 2.0;
        const double length = std::hypot(aheadX, aheadZ);
        if (length > 96.0) aheadX *= 96.0 / length, aheadZ *= 96.0 / length;
        if (length > 6.0) {
            std::vector<Wanted> current = std::move(wanted_);
            select(camX + aheadX, camZ + aheadZ, nearBlocks, maxBlocks);
            std::vector<Wanted> ahead = std::move(wanted_);
            wanted_ = std::move(current);
            for (const Wanted& w : ahead) {
                if (shared_->building.load() >= kMaxBuilding) break;
                if (tiles_.count(w.key) == 0) request(w.key, 9.0e7 + w.priority, modeFor(w.distance, w.key.level));
            }
        }
    }

    // Finished tiles onto the GPU, for no longer than the budget.
    const auto started = std::chrono::steady_clock::now();
    for (;;) {
        Result r;
        {
            std::lock_guard<std::mutex> lock(shared_->mutex);
            if (shared_->done.empty()) break;
            // The nearest tile first, not whichever band happened to finish last: the budget is small
            // and the near circle is what must be on the GPU.
            std::size_t best = 0;
            for (std::size_t i = 1; i < shared_->done.size(); ++i) {
                if (shared_->done[i].priority < shared_->done[best].priority) best = i;
            }
            r = std::move(shared_->done[best]);
            if (best + 1 != shared_->done.size()) shared_->done[best] = std::move(shared_->done.back());
            shared_->done.pop_back();
        }
        if (r.epoch == shared_->epoch.load()) upload(std::move(r));
        if (std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count() > uploadBudgetMs) break;
    }
    if ((frame_ & 31) == 0) {
        evict();
        trimRealChunks(camX, camZ);
    }
    stats_.tilesBuilding = shared_->building.load();
    stats_.updateMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - updateStarted).count();
    stats_.jobCount = shared_->jobCount.load();
    stats_.jobMs = stats_.jobCount > 0 ? shared_->jobMs.load() / static_cast<double>(stats_.jobCount) : 0.0;
    stats_.workers = static_cast<int>(pool_.activeCount());
}

// ---- drawing ------------------------------------------------------------------------------------------------------------------------------------------------------

void LodRenderer::render(const Matrix4f& view, float fovDegrees, float aspect, double camX, double camY, double camZ, int nearChunks, const std::array<float, 3>& fogColor,
                         const std::array<float, 2>& envFog, gl::GLuint lightmapTexture, int fogNearChunks, int holeChunkX, int holeChunkZ, int holeRadius2) {
    const auto drawStarted = std::chrono::steady_clock::now();
    stats_.tilesDrawn = 0;
    stats_.trianglesDrawn = 0;
    stats_.levels = 0;
    stats_.realTilesDrawn = 0;
    stats_.fullRealTilesDrawn = 0;
    stats_.partialRealTilesDrawn = 0;
    stats_.predictedTilesDrawn = 0;
    stats_.realColumnsDrawn = 0;
    stats_.totalColumnsDrawn = 0;
    stats_.realVerticesDrawn = 0;
    stats_.predictedVerticesDrawn = 0;
    stats_.tilesLoaded = uploadedTiles_;
    stats_.megabytes = static_cast<double>(uploadedVertices_) * sizeof(Vertex) / 1048576.0;
    if (!settings_.enabled || wanted_.empty()) {
        stats_.drawMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - drawStarted).count();
        return;
    }

    const double nearBlocks = static_cast<double>(nearChunks) * 16.0;
    const double maxBlocks = static_cast<double>(settings_.radiusChunks) * 16.0;
    // Its own depth range: the nearest LOD is about where the chunks end, so the near plane can be far from the eyes, and the ratio stays small.
    const float nearPlane = std::max(2.0f, static_cast<float>(nearBlocks * 0.4));
    const float farPlane = static_cast<float>(maxBlocks * 1.5 + 4096.0);
    const Matrix4f viewProj = pack_ != nullptr ? *pack_->viewProj : perspective(fovDegrees, aspect, nearPlane, farPlane) * view;
    const Frustum frustum = extractFrustum(viewProj);

    std::vector<Draw>& draws = draws_;  // (kept between frames: the draw list is filled without allocating)
    // SeedGen Vulkanite's tile fade: a tile dissolves in over 400 ms through a 4 x 4 Bayer dither in the fragment shader (a pixel is kept or discarded, no blending).
    constexpr double kTileFadeSeconds = 0.4;
    const auto fadeOf = [&](const Tile& tile) -> float {
        if (tile.fadeStartSec < 0.0) return 1.0f;
        return static_cast<float>(std::clamp((nowSec_ - tile.fadeStartSec) / kTileFadeSeconds, 0.0, 1.0));
    };
    // Which tiles stand in for which lives in the store, not in the camera: while the wanted leaves and the store are the
    // same as when the list was made, the list is still right — only the frustum test and the uniforms are per frame
    // (a frame that rebuilt it walked every wanted tile through the map again, 0.2 ms of a 3.5 ms frame).
    if (!drawsValid_ || drawsVersion_ != storeVersion_) {
        draws.clear();
        const std::uint64_t previous = listId_++;
        const auto uploaded = [&](const TileKey& key) -> Tile* {
            const auto it = tiles_.find(key);
            return it != tiles_.end() && it->second.state == State::Uploaded ? &it->second : nullptr;
        };
        // Every part of the ground is drawn by exactly one tile. Where a wanted tile is not ready, the nearest coarser one that is stays for the whole of its square, until
        // everything wanted inside it has arrived: the picture that was there holds, then changes at once, never one laid over the other.
        std::unordered_set<TileKey, TileKeyHash> covers;
        const auto coveredAbove = [&](TileKey key) {
            while (key.level < topLevel_) {
                ++key.level;
                key.tx >>= 1;
                key.tz >>= 1;
                if (covers.contains(key)) return true;
            }
            return false;
        };
        const auto draw = [&](Tile& tile, const TileKey& key) {
            if (tile.listId == listId_) return;
            tile.listId = listId_;
            touch(tile);
            draws.push_back({&tile, key, nullptr});
        };
        std::vector<TileKey> bare;  // wanted, not ready, and nothing coarser to show
        for (const Wanted& w : wanted_) {
            if (uploaded(w.key) != nullptr) continue;
            TileKey up = w.key;
            bool found = false;
            while (!found && up.level < topLevel_) {
                ++up.level;
                up.tx >>= 1;
                up.tz >>= 1;
                found = uploaded(up) != nullptr;
            }
            if (found) covers.insert(up);
            else bare.push_back(w.key);
        }
        // (The tiles under `key` that are on the GPU, down to `depth` levels finer: what a coarser tile being made has to show meanwhile.)
        const auto addFinerTiles = [&](const TileKey& key, int depth, const auto& self) -> void {
            if (key.level == 0 || depth == 0) return;
            for (int b = 0; b < 2; ++b) {
                for (int a = 0; a < 2; ++a) {
                    const TileKey child{key.level - 1, key.tx * 2 + a, key.tz * 2 + b};
                    if (Tile* tile = uploaded(child)) {
                        if (!coveredAbove(child)) draw(*tile, child);
                    } else {
                        self(child, depth - 1, self);
                    }
                }
            }
        };
        for (const TileKey& key : bare) {
            if (!coveredAbove(key)) addFinerTiles(key, 3, addFinerTiles);
        }
        for (const TileKey& key : covers) {
            if (!coveredAbove(key)) draw(*uploaded(key), key);
        }
        for (const Wanted& w : wanted_) {
            Tile* tile = uploaded(w.key);
            if (tile == nullptr || coveredAbove(w.key)) continue;
            const bool fresh = tile->listId != previous && tile->listId != listId_;
            draw(*tile, w.key);
            if (fresh) {
                // It takes over from a coarser tile that was on the screen: all that do start now, together.
                TileKey up = w.key;
                tile->replacing = false;
                while (up.level < topLevel_) {
                    ++up.level;
                    up.tx >>= 1;
                    up.tz >>= 1;
                    Tile* coarse = uploaded(up);
                    if (coarse != nullptr && coarse->listId == previous) {
                        tile->replacing = true;
                        tile->fadeFrom = up;
                        tile->fadeStartSec = nowSec_;
                        break;
                    }
                }
            }
        }
        // The coarser tiles still dissolving out (each once: `drawnFrame`).
        const std::size_t solid = draws.size();
        for (std::size_t i = 0; i < solid; ++i) {
            Tile* tile = draws[i].tile;
            if (!tile->replacing) continue;
            Tile* coarse = fadeOf(*tile) < 1.0f ? uploaded(tile->fadeFrom) : nullptr;
            if (coarse == nullptr || coarse->listId == listId_) {
                tile->replacing = false;
                continue;
            }
            if (coarse->drawnFrame == frame_) continue;
            coarse->drawnFrame = frame_;
            coarse->listId = listId_;  // (still on the screen: a list made during the fade finds it)
            touch(*coarse);
            draws.push_back({coarse, tile->fadeFrom, tile});
        }
        std::sort(draws.begin(), draws.end(), [](const Draw& a, const Draw& b) { return a.tile->buffer < b.tile->buffer; });
        drawsValid_ = true;
        hiddenValid_ = false;
        drawsVersion_ = storeVersion_;
    }

    // Ground that is nearer hides what is behind it, and a tile that cannot be seen is not drawn (Voxy culls these too). Overworld only: the End's islands float, and
    // the Nether has a roof. A square counts as cover once it is solid on the screen: not while it dissolves in, and not where the chunks are drawn instead of the LOD.
    static const bool cullOff = std::getenv("FALCON_LOD_NO_HIDDEN") != nullptr;  // (to compare)
    // It depends on where the camera is and not on where it looks, so it is worked out again only after a step: with that step as a margin (the camera taken a
    // step higher, the tiles asked about a step wider, the cover a step narrower), which holds for any camera within a step of that place.
    constexpr float kStep = 1.0f;
    const double movedX = camX - hiddenX_, movedY = camY - hiddenY_, movedZ = camZ - hiddenZ_;
    if (!cullOff && dimension_ == 0 && (!hiddenValid_ || movedX * movedX + movedY * movedY + movedZ * movedZ > kStep * kStep)) {
        hiddenValid_ = true;
        hiddenX_ = camX;
        hiddenY_ = camY;
        hiddenZ_ = camZ;
        for (Draw& d : draws) d.hidden = false;
        horizon_.clear();
        const float holeReach = holeRadius2 >= 0 ? static_cast<float>(std::sqrt(static_cast<double>(holeRadius2)) * 16.0 + 40.0) : 0.0f;
        const auto corner = [&](const TileKey& key) {
            const double size = tileSize(key.level);
            return std::array<float, 3>{static_cast<float>(key.tx * size - camX), static_cast<float>(key.tz * size - camZ), static_cast<float>(size)};
        };
        const auto length = [](float x, float z) { return std::sqrt(x * x + z * z); };
        const auto nearest = [&](float x0, float z0, float size) { return length(std::clamp(0.0f, x0, x0 + size), std::clamp(0.0f, z0, z0 + size)); };
        nearOrder_.clear();
        for (std::uint32_t i = 0; i < draws.size(); ++i) {
            const auto [x, z, size] = corner(draws[i].key);
            nearOrder_.emplace_back(nearest(x, z, size), i);
        }
        std::sort(nearOrder_.begin(), nearOrder_.end());
        occluderQueue_.clear();  // squares waiting until the tiles asked about lie wholly beyond them: (farthest point, draw * 16 + square), nearest first
        const auto farther = [](const auto& a, const auto& b) { return a.first > b.first; };
        constexpr int kSide = kOccluders;
        const auto square = [&](std::uint32_t code) {
            const auto [x, z, size] = corner(draws[code / (kSide * kSide)].key);
            const int k = static_cast<int>(code % (kSide * kSide));
            const float step = size / kSide;
            return std::array<float, 3>{x + static_cast<float>(k % kSide) * step, z + static_cast<float>(k / kSide) * step, step};
        };
        constexpr std::size_t kCoverTiles = 900;  // (the near ground is what hides; asking the far tiles to cover too cost more than it saved)
        std::size_t order = 0;
        for (const auto& [distance, index] : nearOrder_) {
            while (!occluderQueue_.empty() && occluderQueue_.front().first <= distance) {
                std::pop_heap(occluderQueue_.begin(), occluderQueue_.end(), farther);
                const std::uint32_t code = occluderQueue_.back().second;
                occluderQueue_.pop_back();
                const auto [x, z, size] = square(code);
                const std::int16_t solidTo = draws[code / (kSide * kSide)].tile->solid[code % (kSide * kSide)];
                if (size > 2.0f * kStep) horizon_.add(x + kStep, z + kStep, size - 2.0f * kStep, static_cast<float>(solidTo - camY) - kStep);
            }
            Draw& d = draws[index];
            const auto [x, z, size] = corner(d.key);
            d.hidden = d.tile->count != 0 && horizon_.hidden(x - kStep, z - kStep, size + 2.0f * kStep, static_cast<float>(d.tile->maxY - camY) + kStep);
            if (order++ >= kCoverTiles || d.partner != nullptr || fadeOf(*d.tile) < 1.0f) continue;
            for (std::uint32_t k = 0; k < kSide * kSide; ++k) {
                if (d.tile->solid[k] == kNoSolid) continue;
                const std::uint32_t code = index * (kSide * kSide) + k;
                const auto [sx, sz, step] = square(code);
                if (nearest(sx, sz, step) < holeReach) continue;
                const float far = length(std::max(std::abs(sx), std::abs(sx + step)), std::max(std::abs(sz), std::abs(sz + step)));
                occluderQueue_.emplace_back(far, code);
                std::push_heap(occluderQueue_.begin(), occluderQueue_.end(), farther);
            }
        }
    }

    int bound = -1;
    if (pack_ != nullptr) {
        gl::Enable(gl::DEPTH_TEST);
        gl::DepthFunc(gl::LEQUAL);
        gl::DepthMask(1);
        gl::Disable(gl::CULL_FACE);
        gl::BindVertexArray(vao_);
    } else {
    program_.use();
    models_.bindTextures(0);  // the block pictures on unit 0, the light map on unit 2 (as the chunks' shader has them)
    gl::Uniform1i(uTex_, 0);
    gl::ActiveTexture(gl::TEXTURE0 + 2);
    gl::BindTexture(gl::TEXTURE_2D, lightmapTexture);
    gl::ActiveTexture(gl::TEXTURE0);
    gl::Uniform1i(uLightmap_, 2);
    gl::UniformMatrix4fv(uViewProj_, 1, 0, viewProj.m.data());
    const auto [fogStart, fogEnd] = fogRange(settings_.radiusChunks, fogNearChunks >= 0 ? fogNearChunks : nearChunks);  // (a zoom's chunks reach further: the haze starts where they end)
    // The End's far ground goes into the dark of its sky, not into the terrain fog's colour: night vision brightens that to a pink white, and the far
    // islands stood out pale all round the main one. (Component-wise, so blindness and darkness still take it to black.)
    std::array<float, 3> farColor = fogColor;
    if (dimension_ == 2) farColor = {std::min(farColor[0], 24.0f / 255.0f), std::min(farColor[1], 19.0f / 255.0f), std::min(farColor[2], 24.0f / 255.0f)};
    gl::Uniform3f(uFogColor_, farColor[0], farColor[1], farColor[2]);
    gl::Uniform2f(uFogRange_, fogStart, fogEnd);
    gl::Uniform1f(uHaze_, dimension_ == 2 ? kEndHazeBlocks : 0.0f);
    gl::Uniform2f(uEnvFog_, envFog[0], envFog[1]);
    gl::Uniform2f(uHoleOrigin_, static_cast<float>(holeChunkX * 16 - camX), static_cast<float>(holeChunkZ * 16 - camZ));
    gl::Uniform1f(uHoleRadius2_, holeRadius2 >= 0 ? static_cast<float>(holeRadius2) : -1.0f);
    gl::Enable(gl::DEPTH_TEST);
    gl::DepthFunc(gl::LEQUAL);
    gl::DepthMask(1);
    gl::Disable(gl::CULL_FACE);  // (the edge walls and the far sides of valleys are seen from either side)
    gl::Disable(gl::BLEND);
    gl::BindVertexArray(vao_);
    gl::Uniform1f(uTileFade_, 1.0f);
    }
    int levelsSeen = 0;
    float currentFade = 1.0f;
    const auto drawOne = [&](const Draw& d, float fade) {
        // (Also the finer tiles that stand in for a leaf this frame, which are not in the wanted list: they are on the
        // screen, so they must not be let go while the list is only rebuilt when something changes.)
        touch(*d.tile);
        if (d.tile->count == 0) return;  // (open void)
        const float size = static_cast<float>(tileSize(d.key.level));
        const double ox = static_cast<double>(d.key.tx) * static_cast<double>(size), oz = static_cast<double>(d.key.tz) * static_cast<double>(size);
        const float rx = static_cast<float>(ox - camX), rz = static_cast<float>(oz - camZ);
        const float ry = static_cast<float>(-camY);
        if (!frustum.mayContain({rx, d.tile->minY + ry, rz}, {rx + size, d.tile->maxY + ry, rz + size})) return;
        if (d.hidden) return;
        if (d.tile->buffer != bound) {
            bound = d.tile->buffer;
            gl::BindBuffer(gl::ARRAY_BUFFER, buffers_[static_cast<std::size_t>(bound)].id);
            gl::VertexAttribPointer(0, 4, gl::SHORT, 0, sizeof(Vertex), nullptr);
            gl::VertexAttribPointer(1, 4, gl::UNSIGNED_BYTE, 1, sizeof(Vertex), reinterpret_cast<const void*>(8));
            gl::VertexAttribPointer(2, 4, gl::UNSIGNED_BYTE, 1, sizeof(Vertex), reinterpret_cast<const void*>(12));
        }
        if (pack_ != nullptr) {
            pack_->tile(rx, ry, rz, static_cast<float>(cellOf(d.key.level)));
        } else {
        gl::Uniform3f(uOffset_, rx, ry, rz);
        gl::Uniform1f(uCell_, static_cast<float>(cellOf(d.key.level)));
        const auto grain = [](int t) { return static_cast<float>((static_cast<std::int64_t>(t) * 32) & 4095); };  // (32 cells a tile)
        gl::Uniform2f(uGrain_, grain(d.key.tx), grain(d.key.tz));
        if (fade != currentFade) {
            currentFade = fade;
            gl::Uniform1f(uTileFade_, fade);
        }
        }
        // A wall is seen only from the side it looks to: a north wall from further north (-z) than it stands, and every wall of this tile stands between its edges.
        // So a tile wholly to one side of the camera needs one of the two ways along that axis, not both. (kFaceTop, North, South, West, East.)
        const bool seen[5] = {true, rz + size > -1.0f, rz < 1.0f, rx + size > -1.0f, rx < 1.0f};
        // (An island of the End is seen through from its edges and from below: with only the walls turned to the camera its cliffs showed slits of sky, so
        // every wall of it is drawn. There is little enough of it that the saving is not missed.)
        static const bool allFaces = std::getenv("FALCON_LOD_ALL_FACES") != nullptr;  // (to compare: draw every wall)
        std::uint32_t quads = 0;
        const auto drawRange = [&](std::uint32_t firstVertex, std::uint32_t vertexCount) {
            const std::uint32_t n = vertexCount / 4;
            quads += n;
            if (gl::DrawElementsBaseVertex != nullptr) {
                gl::DrawElementsBaseVertex(gl::TRIANGLES, static_cast<gl::GLsizei>(n * 6), gl::UNSIGNED_INT, nullptr, static_cast<gl::GLint>(firstVertex));
            } else {
                // OpenGL 3.1 has no base-vertex draw: point the attributes at where the vertices start instead (the buffer is bound above).
                const auto at = [&](std::size_t offset) { return reinterpret_cast<const void*>(static_cast<std::uintptr_t>(firstVertex) * sizeof(Vertex) + offset); };
                gl::VertexAttribPointer(0, 4, gl::SHORT, 0, sizeof(Vertex), at(0));
                gl::VertexAttribPointer(1, 4, gl::UNSIGNED_BYTE, 1, sizeof(Vertex), at(8));
                gl::VertexAttribPointer(2, 4, gl::UNSIGNED_BYTE, 1, sizeof(Vertex), at(12));
                gl::DrawElements(gl::TRIANGLES, static_cast<gl::GLsizei>(n * 6), gl::UNSIGNED_INT, nullptr);
            }
        };
        std::uint32_t start = d.tile->first, run = 0, next = d.tile->first;
        for (std::size_t f = 0; f < 5; ++f) {
            const std::uint32_t n = d.tile->faces[f];
            if (n != 0 && (seen[f] || (allFaces || dimension_ == 2))) {
                if (run == 0) start = next;
                run += n;
            } else if (n != 0 && run != 0) {
                drawRange(start, run);
                run = 0;
            }
            next += n;
        }
        if (run != 0) drawRange(start, run);
        ++stats_.tilesDrawn;
        stats_.trianglesDrawn += static_cast<long>(quads) * 2;
        if (d.tile->realColumns > 0) {
            ++stats_.realTilesDrawn;
            if (d.tile->fullReal) ++stats_.fullRealTilesDrawn;
            else ++stats_.partialRealTilesDrawn;
            stats_.realColumnsDrawn += d.tile->realColumns;
            stats_.totalColumnsDrawn += d.tile->totalColumns;
            stats_.realVerticesDrawn += d.tile->count;
        } else {
            ++stats_.predictedTilesDrawn;
            stats_.predictedVerticesDrawn += d.tile->count;
        }
        levelsSeen |= 1 << d.key.level;
    };
    for (const Draw& d : draws) {
        if (d.partner == nullptr) {
            drawOne(d, fadeOf(*d.tile));
        } else if (const float in = fadeOf(*d.partner); in < 1.0f && pack_ == nullptr) {  // (a pack's programs have no dissolve: the new tile is there at once)
            drawOne(d, -std::max(in, 0.001f));
        }
    }
    if (currentFade != 1.0f) gl::Uniform1f(uTileFade_, 1.0f);
    for (int l = 0; l < 31; ++l) stats_.levels += (levelsSeen >> l) & 1;
    gl::BindVertexArray(0);
    stats_.drawMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - drawStarted).count();
}

}  // namespace falcon
