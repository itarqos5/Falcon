#include "falcon/game/intro_screen.hpp"

#include "falcon/audio/sound_system.hpp"
#include "falcon/game/game_options.hpp"
#include "falcon/gfx/gl.hpp"
#include "falcon/gfx/gui_renderer.hpp"
#include "falcon/render/camera.hpp"
#include "falcon/ui/gui_graphics.hpp"

#include <algorithm>
#include <cmath>
#include <random>
#include <string>

namespace falcon {
namespace {

// The timeline, in seconds.
constexpr float kPull = 3.0f;       // the camera starts back
constexpr float kBreak = 4.5f;      // the wall gives way and the name leaves it
constexpr float kArrive = 7.4f;     // the camera has come to rest
constexpr float kFadeOut = 9.0f;
constexpr float kEnd = 9.8f;

constexpr float kFov = 50.0f;
constexpr float kEndDistance = 66.0f;

// The cave's cells: x, y, z from the low corner. The wall of the name stands in the layer z = -1.
constexpr int kMinX = -38, kMinY = -22, kMinZ = -50;
constexpr int kSizeX = 76, kSizeY = 46, kSizeZ = 132;
constexpr int kWallX = 24, kWallY = 12;  // half the wall's width and height

// The atlas: 8 by 8 pictures of 16 by 16.
enum Tile : std::uint8_t { White, Stone, Deepslate, Tuff, Coal, Iron, Gold, Redstone, Diamond, Emerald, Lava, Glowstone, Moss, Dirt, Gravel, Andesite, Amethyst, TileCount };
constexpr const char* kTileNames[TileCount] = {nullptr,      "stone",     "deepslate",   "tuff",      "coal_ore", "iron_ore",   "gold_ore", "redstone_ore", "diamond_ore",
                                               "emerald_ore", "lava_still", "glowstone", "moss_block", "dirt",     "gravel",   "andesite",   "amethyst_block"};

constexpr int kAir = 0;

float saturate(float v) { return std::clamp(v, 0.0f, 1.0f); }
float smooth(float v) {
    v = saturate(v);
    return v * v * (3.0f - 2.0f * v);
}

float hashOf(int x, int y, int z) {
    std::uint32_t h = static_cast<std::uint32_t>(x) * 374761393u + static_cast<std::uint32_t>(y) * 668265263u + static_cast<std::uint32_t>(z) * 2147483647u;
    h = (h ^ (h >> 13)) * 1274126177u;
    return static_cast<float>((h ^ (h >> 16)) & 0xFFFFFFu) / 16777216.0f;
}

// Smooth noise over whole-numbered corners, -1..1.
float noise(float x, float y, float z) {
    const int ix = static_cast<int>(std::floor(x)), iy = static_cast<int>(std::floor(y)), iz = static_cast<int>(std::floor(z));
    const float fx = smooth(x - static_cast<float>(ix)), fy = smooth(y - static_cast<float>(iy)), fz = smooth(z - static_cast<float>(iz));
    const auto mix = [](float a, float b, float t) { return a + (b - a) * t; };
    const float low = mix(mix(hashOf(ix, iy, iz), hashOf(ix + 1, iy, iz), fx), mix(hashOf(ix, iy + 1, iz), hashOf(ix + 1, iy + 1, iz), fx), fy);
    const float high = mix(mix(hashOf(ix, iy, iz + 1), hashOf(ix + 1, iy, iz + 1), fx), mix(hashOf(ix, iy + 1, iz + 1), hashOf(ix + 1, iy + 1, iz + 1), fx), fy);
    return mix(low, high, fz) * 2.0f - 1.0f;
}

int cellIndex(int x, int y, int z) { return ((z - kMinZ) * kSizeY + (y - kMinY)) * kSizeX + (x - kMinX); }
bool inCave(int x, int y, int z) { return x >= kMinX && x < kMinX + kSizeX && y >= kMinY && y < kMinY + kSizeY && z >= kMinZ && z < kMinZ + kSizeZ; }

// The corners of each side of a unit block, seen from outside: top left, top right, bottom right, bottom left. Sides: +x -x +y -y +z -z.
constexpr int kSides[6][3] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
constexpr float kCorners[6][4][3] = {
    {{1, 1, 1}, {1, 1, 0}, {1, 0, 0}, {1, 0, 1}}, {{0, 1, 0}, {0, 1, 1}, {0, 0, 1}, {0, 0, 0}}, {{0, 1, 0}, {1, 1, 0}, {1, 1, 1}, {0, 1, 1}},
    {{0, 0, 1}, {1, 0, 1}, {1, 0, 0}, {0, 0, 0}}, {{0, 1, 1}, {1, 1, 1}, {1, 0, 1}, {0, 0, 1}}, {{1, 1, 0}, {0, 1, 0}, {0, 0, 0}, {1, 0, 0}}};
constexpr float kShade[6] = {0.6f, 0.6f, 1.0f, 0.5f, 0.82f, 0.82f};

// A tile's corners on the atlas, a hair inside so that a neighbour never bleeds in.
std::array<float, 4> tileUv(int tile) {
    const float u = static_cast<float>(tile % 8) / 8.0f, v = static_cast<float>(tile / 8) / 8.0f;
    constexpr float kInset = 0.05f / 128.0f;
    return {u + kInset, v + kInset, u + 0.125f - kInset, v + 0.125f - kInset};
}

constexpr const char* kGlyphs[6][7] = {
    {"11111", "10000", "10000", "11110", "10000", "10000", "10000"},  // F
    {"01110", "10001", "10001", "11111", "10001", "10001", "10001"},  // A
    {"10000", "10000", "10000", "10000", "10000", "10000", "11111"},  // L
    {"01111", "10000", "10000", "10000", "10000", "10000", "01111"},  // C
    {"01110", "10001", "10001", "10001", "10001", "10001", "01110"},  // O
    {"10001", "11001", "11001", "10101", "10011", "10011", "10001"},  // N
};
constexpr float kLetterCube = 0.5f;
constexpr float kLetterStagger = 0.16f, kFlight = 1.15f;

}  // namespace

IntroScreen::IntroScreen(ScreenNavigator& navigator, ScreenServices& services, const ResourceManager& resources) : Screen(navigator), services_(services) {
    sprites_.init();
    buildAtlas(resources);
    buildCave();
}

void IntroScreen::buildAtlas(const ResourceManager& resources) {
    Image atlas;
    atlas.width = atlas.height = 128;
    atlas.rgba.assign(128 * 128 * 4, 255);
    const auto put = [&atlas](int tile, const Image& from, int frame) {
        for (int y = 0; y < 16; ++y) {
            for (int x = 0; x < 16; ++x) {
                const std::size_t s = static_cast<std::size_t>(((frame * 16 + y) * from.width + x) * 4);
                const std::size_t d = static_cast<std::size_t>((((tile / 8) * 16 + y) * 128 + (tile % 8) * 16 + x) * 4);
                for (int c = 0; c < 4; ++c) atlas.rgba[d + static_cast<std::size_t>(c)] = from.rgba[s + static_cast<std::size_t>(c)];
            }
        }
    };
    for (int tile = 1; tile < TileCount; ++tile) {
        std::optional<Image> image;
        if (const auto bytes = resources.readBytes(ResourceLocation::parse(std::string("textures/block/") + kTileNames[tile] + ".png"))) image = decodePng(*bytes);
        if (!image || image->width != 16 || image->height < 16) {  // (a pack's larger pictures, or none: a plain grey stands in)
            Image grey;
            grey.width = grey.height = 16;
            grey.rgba.assign(16 * 16 * 4, 255);
            for (std::size_t i = 0; i < grey.rgba.size(); i += 4) grey.rgba[i] = grey.rgba[i + 1] = grey.rgba[i + 2] = 120;
            put(tile, grey, 0);
            continue;
        }
        put(tile, *image, 0);
        if (tile == Lava) {
            for (int frame = 0; frame < image->height / 16; ++frame) {
                Image one;
                one.width = one.height = 16;
                one.rgba.assign(image->rgba.begin() + static_cast<std::ptrdiff_t>(frame) * 16 * 16 * 4, image->rgba.begin() + static_cast<std::ptrdiff_t>(frame + 1) * 16 * 16 * 4);
                lavaFrames_.push_back(std::move(one));
            }
        }
    }
    atlas_ = Texture2D(atlas, FilterMode::Nearest);
}

void IntroScreen::buildCave() {
    std::vector<std::uint8_t> cells(static_cast<std::size_t>(kSizeX * kSizeY * kSizeZ), kAir);
    const auto at = [&cells](int x, int y, int z) -> std::uint8_t& { return cells[static_cast<std::size_t>(cellIndex(x, y, z))]; };

    // The rock: a wide gallery in front of the wall (where the camera backs away) and a deep cavern behind it.
    for (int z = kMinZ; z < kMinZ + kSizeZ; ++z) {
        for (int y = kMinY; y < kMinY + kSizeY; ++y) {
            for (int x = kMinX; x < kMinX + kSizeX; ++x) {
                const float fx = static_cast<float>(x) + 0.5f, fy = static_cast<float>(y) + 0.5f, fz = static_cast<float>(z) + 0.5f;
                const float rough = 0.55f * noise(fx / 7.0f, fy / 7.0f, fz / 7.0f) + 0.25f * noise(fx / 3.0f, fy / 3.0f, fz / 3.0f);
                bool hollow = false;
                if (z >= -1) {
                    const float gx = std::fabs(fx) / 27.0f, gy = std::fabs(fy - 0.5f) / 14.5f;
                    hollow = gx * gx * gx * gx + gy * gy * gy * gy < 1.0f + rough;
                }
                const float cx = fx / 31.0f, cy = (fy + 2.0f) / 19.0f, cz = (fz + 22.0f) / 25.0f;
                if (z < -1 && cx * cx + cy * cy + cz * cz < 1.0f + rough) hollow = true;
                // (the outermost cells stay rock: past them there is nothing to see)
                if (x <= kMinX + 1 || x >= kMinX + kSizeX - 2 || y <= kMinY + 1 || y >= kMinY + kSizeY - 2 || z <= kMinZ + 1) hollow = false;
                if (hollow) continue;
                const float patch = noise(fx / 6.0f + 31.0f, fy / 6.0f, fz / 6.0f);
                std::uint8_t tile = fy < -5.0f + 3.0f * patch ? Deepslate : Stone;
                if (patch > 0.38f) tile = Tuff;
                if (patch < -0.42f) tile = Andesite;
                const float ore = hashOf(x, y, z), vein = hashOf(x / 2 + 91, y / 2, z / 2);  // (ores come in little clumps)
                if (ore < 0.6f) {
                    if (vein < 0.035f) tile = Coal;
                    else if (vein < 0.058f) tile = Iron;
                    else if (vein < 0.068f) tile = Gold;
                    else if (vein < 0.078f) tile = Redstone;
                    else if (vein < 0.084f) tile = Diamond;
                    else if (vein < 0.087f) tile = Emerald;
                }
                at(x, y, z) = tile;
            }
        }
    }
    // Lava: a lake in the bottom of the cavern, falls down its sides and one in the gallery.
    for (int z = kMinZ; z < -1; ++z) {
        for (int y = kMinY; y <= -15; ++y) {
            for (int x = kMinX; x < kMinX + kSizeX; ++x) {
                if (at(x, y, z) == kAir) at(x, y, z) = Lava;
            }
        }
    }
    constexpr int kFalls[4][3] = {{-14, -30, 4}, {14, -26, 3}, {-24, 22, 2}, {22, 40, 2}};
    for (const auto& fall : kFalls) {
        for (int w = 0; w < fall[2]; ++w) {
            for (int y = kMinY + 1; y < kMinY + kSizeY; ++y) {
                if (at(fall[0] + w, y, fall[1]) == kAir) at(fall[0] + w, y, fall[1]) = Lava;
            }
        }
    }
    // The floor: moss, dirt, gravel and small lava pools; lights set into the rock.
    for (int z = kMinZ + 1; z < kMinZ + kSizeZ - 1; ++z) {
        for (int y = kMinY + 1; y < kMinY + kSizeY - 1; ++y) {
            for (int x = kMinX + 1; x < kMinX + kSizeX - 1; ++x) {
                std::uint8_t& cell = at(x, y, z);
                if (cell == kAir || cell == Lava) continue;
                const bool floor = at(x, y + 1, z) == kAir;
                bool exposed = floor;
                for (const auto& side : kSides) exposed = exposed || at(x + side[0], y + side[1], z + side[2]) == kAir;
                if (!exposed) continue;
                if (floor && y < -6 && z >= 0) {
                    const float ground = noise(static_cast<float>(x) / 5.0f, 7.5f, static_cast<float>(z) / 5.0f);
                    if (ground > 0.42f) cell = Lava;
                    else if (ground < -0.25f) cell = Moss;
                    else if (ground < -0.1f) cell = Dirt;
                    else if (ground < 0.02f) cell = Gravel;
                }
                const float light = hashOf(x + 7, y * 3, z - 5);
                if (cell != Lava && light < 0.0045f) cell = Glowstone;
                else if (cell != Lava && light > 0.9975f) cell = Amethyst;
            }
        }
    }

    std::mt19937 sparks(7u);
    for (int z = kMinZ; z < kMinZ + kSizeZ; ++z) {
        for (int y = kMinY; y < kMinY + kSizeY - 1; ++y) {
            for (int x = kMinX; x < kMinX + kSizeX; ++x) {
                if (at(x, y, z) == Lava && at(x, y + 1, z) == kAir && sparks() % 9u == 0u) embers_.push_back({static_cast<float>(x) + 0.5f, static_cast<float>(y) + 1.0f, static_cast<float>(z) + 0.5f});
            }
        }
    }

    // Light, as the game spreads it: one less for every block of air from where it shines.
    const auto spread = [&cells](std::vector<std::uint8_t>& light, std::vector<int>& queue) {
        for (std::size_t head = 0; head < queue.size(); ++head) {
            const int from = queue[head];
            const int x = from % kSizeX + kMinX, y = (from / kSizeX) % kSizeY + kMinY, z = from / (kSizeX * kSizeY) + kMinZ;
            const std::uint8_t level = light[static_cast<std::size_t>(from)];
            if (level <= 1) continue;
            for (const auto& side : kSides) {
                if (!inCave(x + side[0], y + side[1], z + side[2])) continue;
                const int to = cellIndex(x + side[0], y + side[1], z + side[2]);
                if (cells[static_cast<std::size_t>(to)] != kAir || light[static_cast<std::size_t>(to)] >= level - 1) continue;
                light[static_cast<std::size_t>(to)] = static_cast<std::uint8_t>(level - 1);
                queue.push_back(to);
            }
        }
    };
    std::array<std::vector<std::uint8_t>, 3> lights;  // warm (lava, glowstone), cool (amethyst), the wall's red
    std::array<std::vector<int>, 3> queues;
    for (auto& light : lights) light.assign(cells.size(), 0);
    const auto seed = [&](int channel, int x, int y, int z, int level) {
        if (!inCave(x, y, z) || at(x, y, z) != kAir) return;
        const int i = cellIndex(x, y, z);
        if (lights[static_cast<std::size_t>(channel)][static_cast<std::size_t>(i)] >= level) return;
        lights[static_cast<std::size_t>(channel)][static_cast<std::size_t>(i)] = static_cast<std::uint8_t>(level);
        queues[static_cast<std::size_t>(channel)].push_back(i);
    };
    for (int z = kMinZ; z < kMinZ + kSizeZ; ++z) {
        for (int y = kMinY; y < kMinY + kSizeY; ++y) {
            for (int x = kMinX; x < kMinX + kSizeX; ++x) {
                const std::uint8_t cell = at(x, y, z);
                if (cell != Lava && cell != Glowstone && cell != Amethyst) continue;
                for (const auto& side : kSides) seed(cell == Amethyst ? 1 : 0, x + side[0], y + side[1], z + side[2], cell == Amethyst ? 11 : 15);
            }
        }
    }
    for (int y = -kWallY; y < kWallY; ++y) {
        for (int x = -kWallX; x < kWallX; ++x) seed(2, x, y, 0, 13);
    }
    for (std::size_t channel = 0; channel < 3; ++channel) spread(lights[channel], queues[channel]);

    for (int z = kMinZ; z < kMinZ + kSizeZ; ++z) {
        for (int y = kMinY; y < kMinY + kSizeY; ++y) {
            for (int x = kMinX; x < kMinX + kSizeX; ++x) {
                const std::uint8_t cell = at(x, y, z);
                if (cell == kAir) continue;
                for (int side = 0; side < 6; ++side) {
                    const int nx = x + kSides[side][0], ny = y + kSides[side][1], nz = z + kSides[side][2];
                    if (!inCave(nx, ny, nz) || at(nx, ny, nz) != kAir) continue;
                    const std::size_t n = static_cast<std::size_t>(cellIndex(nx, ny, nz));
                    faces_.push_back({static_cast<std::int16_t>(x), static_cast<std::int16_t>(y), static_cast<std::int16_t>(z), static_cast<std::uint8_t>(side), cell, lights[0][n],
                                      lights[1][n], lights[2][n]});
                }
            }
        }
    }
}

void IntroScreen::buildPieces(float startDistance) {
    std::mt19937 random(20261113u);  // (the same flight every time)
    const auto roll = [&random](float low, float high) { return low + (high - low) * static_cast<float>(random() & 0xFFFFFFu) / 16777216.0f; };
    const float reach = startDistance * std::tan(kFov * 0.5f * 0.017453292f);
    for (int letter = 0; letter < 6; ++letter) {
        for (int row = 0; row < 7; ++row) {
            for (int column = 0; column < 5; ++column) {
                if (kGlyphs[letter][row][column] != '1') continue;
                Piece p;
                p.home = {(static_cast<float>(letter * 6 + column) - 17.0f) * kLetterCube, (3.0f - static_cast<float>(row)) * kLetterCube, 0.8f};
                p.from = {p.home[0] * 0.4f + roll(-1.4f, 1.4f) * reach, roll(-1.2f, 1.2f) * reach, roll(2.0f, startDistance * 0.75f)};
                p.axis = {roll(-1.0f, 1.0f), roll(-1.0f, 1.0f), roll(0.2f, 1.0f)};
                p.spin = roll(3.0f, 8.0f) * (roll(0.0f, 1.0f) < 0.5f ? -1.0f : 1.0f);
                p.delay = 0.15f + static_cast<float>(letter) * kLetterStagger + roll(0.0f, 0.22f);
                letters_.push_back(p);
            }
        }
    }
    for (int y = -kWallY; y < kWallY; ++y) {
        for (int x = -kWallX; x < kWallX; ++x) {
            Piece p;
            p.home = {static_cast<float>(x) + 0.5f, static_cast<float>(y) + 0.5f, -0.5f};
            p.from = {p.home[0] * 0.22f + roll(-2.0f, 2.0f), roll(1.0f, 7.0f), roll(-15.0f, -4.0f)};  // (how it is thrown)
            p.axis = {roll(-1.0f, 1.0f), roll(-1.0f, 1.0f), roll(-1.0f, 1.0f)};
            p.spin = roll(1.5f, 6.0f);
            p.delay = std::hypot(p.home[0], p.home[1] * 1.6f) * 0.028f + roll(0.0f, 0.2f);
            p.shade = roll(0.86f, 1.06f);
            wall_.push_back(p);
        }
    }
}

// A cube anywhere, turned by `angle` about `axis`.
void IntroScreen::drawCube(const std::array<float, 3>& centre, float size, const std::array<float, 3>& axis, float angle, int tile, const std::array<float, 3>& tint) {
    const float length = std::sqrt(axis[0] * axis[0] + axis[1] * axis[1] + axis[2] * axis[2]);
    const std::array<float, 3> k = length > 0.001f ? std::array<float, 3>{axis[0] / length, axis[1] / length, axis[2] / length} : std::array<float, 3>{0.0f, 0.0f, 1.0f};
    const float s = std::sin(angle), c = std::cos(angle);
    const auto turn = [&](const std::array<float, 3>& v) {  // (Rodrigues)
        const float dot = (k[0] * v[0] + k[1] * v[1] + k[2] * v[2]) * (1.0f - c);
        return std::array<float, 3>{v[0] * c + (k[1] * v[2] - k[2] * v[1]) * s + k[0] * dot, v[1] * c + (k[2] * v[0] - k[0] * v[2]) * s + k[1] * dot,
                                    v[2] * c + (k[0] * v[1] - k[1] * v[0]) * s + k[2] * dot};
    };
    constexpr float kCubeShade[6] = {0.72f, 0.72f, 0.92f, 0.6f, 1.0f, 0.8f};
    const auto uv = tileUv(tile);
    for (int side = 0; side < 6; ++side) {
        std::array<std::array<float, 3>, 4> corner{};
        for (std::size_t i = 0; i < 4; ++i) {
            const auto v = turn({(kCorners[side][i][0] - 0.5f) * size, (kCorners[side][i][1] - 0.5f) * size, (kCorners[side][i][2] - 0.5f) * size});
            corner[i] = {centre[0] + v[0] - camera_[0], centre[1] + v[1] - camera_[1], centre[2] + v[2] - camera_[2]};
        }
        const float shade = kCubeShade[side];
        sprites_.quad(corner[0], corner[1], corner[2], corner[3], uv[0], uv[1], uv[2], uv[3], {tint[0] * shade, tint[1] * shade, tint[2] * shade}, 1.0f);
    }
}

void IntroScreen::drawScene(float aspect) {
    const float t = elapsed_;
    const float back = smooth((t - kPull) / (kArrive - kPull));
    const float drift = saturate((t - kArrive) / (kEnd - kArrive));
    camera_ = {std::sin(back * 3.14159f) * 2.5f, back * 1.0f, startDistance_ + (kEndDistance - startDistance_) * back + 2.0f * drift};

    gl::DepthMask(1);
    gl::Clear(gl::DEPTH_BUFFER_BIT);
    gl::Enable(gl::DEPTH_TEST);
    gl::DepthFunc(gl::LEQUAL);
    const Matrix4f view = perspective(kFov, aspect, 0.2f, 400.0f) * viewRotation(Look{180.0f, 0.0f});  // (north: down -z)

    // The cave, fading into the dark.
    sprites_.begin(view, {0.012f, 0.008f, 0.02f}, {startDistance_ + 22.0f, 150.0f}, atlas_, nullptr, 0, true);
    const float glow = 1.0f - smooth((t - kBreak) / 1.4f);  // (the wall's red light goes with the wall)
    std::array<std::array<float, 3>, 16> warm{}, cool{}, red{};
    for (std::size_t level = 0; level < 16; ++level) {
        const float l = std::pow(static_cast<float>(level) / 15.0f, 1.6f), hot = std::pow(static_cast<float>(level) / 15.0f, 1.15f);
        warm[level] = {1.55f * hot, 0.88f * hot, 0.4f * hot};
        cool[level] = {0.5f * l, 0.5f * l, 1.15f * l};
        red[level] = {0.95f * l * glow, 0.06f * l * glow, 0.1f * l * glow};
    }
    const float flicker = 0.96f + 0.04f * std::sin(t * 9.0f);
    for (const Face& face : faces_) {
        const int* n = kSides[face.side];
        // Only what is turned to the camera and in front of it.
        const float cx = static_cast<float>(face.x) + 0.5f + 0.5f * static_cast<float>(n[0]) - camera_[0];
        const float cy = static_cast<float>(face.y) + 0.5f + 0.5f * static_cast<float>(n[1]) - camera_[1];
        const float cz = static_cast<float>(face.z) + 0.5f + 0.5f * static_cast<float>(n[2]) - camera_[2];
        if (cz > -0.2f || cx * static_cast<float>(n[0]) + cy * static_cast<float>(n[1]) + cz * static_cast<float>(n[2]) >= 0.0f) continue;
        std::array<float, 3> tint{1.0f, 1.0f, 1.0f};
        if (face.tile != Lava && face.tile != Glowstone && face.tile != Amethyst) {
            const float shade = kShade[face.side];
            for (std::size_t i = 0; i < 3; ++i) {
                const float ambient = i == 2 ? 0.17f : 0.12f;
                tint[i] = std::min(1.0f, (ambient + warm[face.warm][i] * flicker + cool[face.cool][i] + red[face.red][i]) * shade);
            }
        }
        std::array<std::array<float, 3>, 4> corner{};
        for (std::size_t i = 0; i < 4; ++i) {
            corner[i] = {static_cast<float>(face.x) + kCorners[face.side][i][0] - camera_[0], static_cast<float>(face.y) + kCorners[face.side][i][1] - camera_[1],
                         static_cast<float>(face.z) + kCorners[face.side][i][2] - camera_[2]};
        }
        const auto uv = tileUv(face.tile);
        sprites_.quad(corner[0], corner[1], corner[2], corner[3], uv[0], uv[1], uv[2], uv[3], tint, 1.0f);
    }
    sprites_.end(true);

    // Sparks off the lava: each climbs a few blocks, swaying, and starts again.
    sprites_.begin(view, {0.012f, 0.008f, 0.02f}, {startDistance_ + 30.0f, 170.0f}, atlas_, nullptr, 0, true);
    for (std::size_t i = 0; i < embers_.size(); ++i) {
        const float phase = hashOf(static_cast<int>(i), 3, 11), climb = std::fmod(t * (0.9f + 1.4f * phase) + phase * 7.0f, 7.0f);
        const std::array<float, 3> centre{embers_[i][0] + std::sin(t * 1.7f + phase * 20.0f) * 0.5f, embers_[i][1] + climb, embers_[i][2]};
        if (centre[2] < camera_[2] - 1.0f) drawCube(centre, 0.34f * (1.0f - climb / 7.0f), {1.0f, 1.0f, 0.0f}, t * 3.0f + phase * 9.0f, White, {1.0f, 0.55f + 0.3f * phase, 0.12f});
    }
    sprites_.end(true);

    // The wall and the name, which no dark takes. ("Monochrome Logo" makes the wall black, as it does the game's own screen.)
    sprites_.begin(view, {0.0f, 0.0f, 0.0f}, {900.0f, 1000.0f}, atlas_, nullptr, 0, true);
    const std::array<float, 3> brand = services_.options.darkMojangStudiosBackground ? std::array<float, 3>{0.0f, 0.0f, 0.0f} : std::array<float, 3>{0.89f, 0.067f, 0.122f};
    const float blocks = smooth((t - kPull) / 1.0f);  // (one flat colour until the camera moves: then each block shows)
    const auto white = tileUv(White);
    for (const Piece& p : wall_) {
        const float since = t - kBreak - p.delay;
        const float shade = 1.0f + (p.shade - 1.0f) * blocks;
        const std::array<float, 3> tint{std::min(1.0f, brand[0] * shade), brand[1] * shade, brand[2] * shade};
        if (since <= 0.0f) {
            const float x = p.home[0] - 0.5f - camera_[0], y = p.home[1] - 0.5f - camera_[1], z = -camera_[2];
            sprites_.quad({x, y + 1.0f, z}, {x + 1.0f, y + 1.0f, z}, {x + 1.0f, y, z}, {x, y, z}, white[0], white[1], white[2], white[3], tint, 1.0f);
            continue;
        }
        const std::array<float, 3> centre{p.home[0] + p.from[0] * since, p.home[1] + p.from[1] * since - 11.0f * since * since, p.home[2] + p.from[2] * since};
        if (centre[1] > -26.0f) drawCube(centre, 1.0f, p.axis, p.spin * since, White, tint);
    }
    // The name: it flies together on the wall, then comes off it and stays before the camera, larger, as the title.
    const float rise = smooth((t - kBreak) / 2.1f);
    for (const Piece& p : letters_) {
        const float u = saturate((t - p.delay) / kFlight);
        if (u <= 0.0f) continue;
        const float past = u - 1.0f;
        const float landed = 1.0f + 2.2f * past * past * past + 1.2f * past * past;  // (ease out, a little past and back)
        std::array<float, 3> at{};
        for (std::size_t i = 0; i < 3; ++i) at[i] = p.from[i] + (p.home[i] - p.from[i]) * landed;
        const float bob = std::sin(t * 2.0f + p.home[0] * 0.35f) * 0.12f * rise;
        const std::array<float, 3> title{camera_[0] + p.home[0] * 1.55f, camera_[1] + 5.6f + p.home[1] * 1.55f + bob, camera_[2] - 30.0f};
        for (std::size_t i = 0; i < 3; ++i) at[i] += (title[i] - at[i]) * rise;
        const float size = kLetterCube * (1.0f + 0.55f * rise), spin = p.spin * (1.0f - u) * (1.0f - u);
        drawCube(at, size, p.axis, spin, White, {1.0f, 0.98f, 0.97f});
        if (u >= 1.0f) drawCube({at[0] + size * 0.28f, at[1] - size * 0.3f, at[2] - size * 0.75f}, size, p.axis, spin, White, {0.42f, 0.36f, 0.4f});  // (the letters' depth)
    }
    sprites_.end(true);
}

// The game's font, its letters set well apart.
void IntroScreen::drawSpaced(GuiGraphics& graphics, const char* text, float centreY, float scale, float alpha) {
    if (alpha <= 0.02f) return;
    const std::string line(text);
    constexpr int kGap = 4;
    int width = 0;
    for (const char c : line) width += graphics.textWidth(std::string(1, c)) + kGap;
    width -= kGap;
    graphics.pushPose();
    graphics.pose().translate(static_cast<float>(width_) / 2.0f, centreY).scale(scale);
    float x = -static_cast<float>(width) / 2.0f;
    const std::uint32_t color = (static_cast<std::uint32_t>(saturate(alpha) * 255.0f) << 24) | 0xFFFFFFu;
    for (const char c : line) {
        const std::string one(1, c);
        graphics.text(one, x, -4.0f, color);
        x += static_cast<float>(graphics.textWidth(one) + kGap);
    }
    graphics.popPose();
}

void IntroScreen::playSounds(float before, float now) {
    const auto at = [&](float when) { return before < when && now >= when; };
    SoundSystem& sounds = services_.sounds;
    for (int letter = 0; letter < 6; ++letter) {
        if (at(0.15f + static_cast<float>(letter) * kLetterStagger + kFlight)) sounds.play("block.deepslate.place", SoundSource::Master, 0.9f, 0.8f + 0.09f * static_cast<float>(letter));
    }
    if (at(2.25f)) sounds.play("block.amethyst_block.chime", SoundSource::Master, 1.0f, 0.8f);
    if (at(kPull)) sounds.play("ambient.cave", SoundSource::Master, 0.6f, 1.0f);
    if (at(kBreak)) {
        sounds.play("block.glass.break", SoundSource::Master, 0.8f, 0.6f);
        sounds.play("entity.generic.explode", SoundSource::Master, 0.35f, 0.7f);
    }
    if (at(kBreak + 2.1f)) sounds.play("block.beacon.activate", SoundSource::Master, 0.5f, 1.1f);
}

void IntroScreen::render(GuiGraphics& graphics, int /*mouseX*/, int /*mouseY*/, const FrameTime& time) {
    const float aspect = static_cast<float>(graphics.framebufferWidth()) / static_cast<float>(std::max(1, graphics.framebufferHeight()));
    if (startDistance_ <= 0.0f) {
        // Far enough that the name (17.5 blocks) takes at most seven tenths of the window's width.
        startDistance_ = std::max(19.0f, 17.5f / (0.7f * 2.0f * std::tan(kFov * 0.5f * 0.017453292f) * aspect));
        buildPieces(startDistance_);
    }
    const float before = elapsed_;
    elapsed_ += std::clamp(time.deltaTicks * 0.05f, 0.0f, 0.1f);  // (a slow first frame does not skip the start)
    playSounds(before, elapsed_);

    if (!lavaFrames_.empty()) {
        const int frame = static_cast<int>(elapsed_ * 10.0f) % static_cast<int>(lavaFrames_.size());
        if (frame != lavaFrame_) {
            lavaFrame_ = frame;
            atlas_.upload((Lava % 8) * 16, (Lava / 8) * 16, lavaFrames_[static_cast<std::size_t>(frame)]);
        }
    }

    graphics.renderer().flush();
    drawScene(aspect);
    gl::Disable(gl::DEPTH_TEST);
    graphics.renderer().restoreState();

    const float h = static_cast<float>(height_);
    const float scale = std::max(1.0f, h / 240.0f);
    drawSpaced(graphics, "C++ EDITION", h * 0.65f, scale, smooth((elapsed_ - 2.1f) / 0.5f) * (1.0f - smooth((elapsed_ - kPull) / 0.5f)));
    drawSpaced(graphics, "C++ EDITION", h * 0.43f, scale, smooth((elapsed_ - kBreak - 2.1f) / 0.6f));

    const float dark = std::max(1.0f - saturate(elapsed_ / 0.35f), saturate((elapsed_ - kFadeOut) / (kEnd - kFadeOut)));
    if (dark > 0.0f) graphics.fill(0, 0, width_, height_, static_cast<std::uint32_t>(dark * 255.0f) << 24);
    if (elapsed_ >= kEnd) finish();
}

void IntroScreen::finish() {
    if (finished_) return;
    finished_ = true;
    navigator_.pop();
}

bool IntroScreen::mouseClicked(double /*x*/, double /*y*/, int /*button*/) {
    finish();
    return true;
}

bool IntroScreen::keyPressed(int /*key*/, int /*mods*/) {
    finish();
    return true;
}

}  // namespace falcon
