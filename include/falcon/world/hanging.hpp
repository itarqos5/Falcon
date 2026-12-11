#pragma once

// Paintings and item frames: the little that decides where one hangs. The game's `HangingEntity` keeps the block it was put down
// against and the direction it looks; the entity itself sits in the middle of what it covers, a 32nd of a block in front of the
// wall, which is where the renderers draw the picture or the frame around. This is the geometry on its own, so a test can check it
// without a world or a graphics card (src/game/game_session_hanging.cpp is the part that places, hits and draws them).

#include <array>
#include <string>
#include <vector>

namespace falcon {

// One of the game's paintings (data/minecraft/painting_variant/<name>.json): the name of its picture and the blocks it covers.
struct PaintingVariant {
    std::string asset = "kebab";  // the picture is textures/painting/<asset>.png; the game writes it as "minecraft:kebab"
    int width = 1;                // in blocks
    int height = 1;
};

// The way a picture on a wall looks, as the 2D data value of the game's Direction: 0 south, 1 west, 2 north, 3 east.
inline constexpr int kHangingFacings = 4;

// The way each facing looks (the direction out of the wall), and the right hand of someone standing in front of it looking at the
// painting: the picture grows that way from the corner it was hung at.
inline constexpr int kFacingStep[kHangingFacings][2] = {{0, 1}, {-1, 0}, {0, -1}, {1, 0}};
inline constexpr int kFacingRight[kHangingFacings][2] = {{1, 0}, {0, 1}, {-1, 0}, {0, -1}};

// Where a picture of `width` x `height` blocks hangs when it is put on the wall in front of the block (x, y, z): the cells it covers
// (its own bottom left corner first, then up and to the right of whoever looks at it) and the middle of them, which is where the game
// puts the entity -- a 32nd of a block out of the wall, so that the picture's back is against the wall and its face stands off it.
struct PaintingPlacement {
    std::vector<std::array<int, 3>> cells;
    std::array<double, 3> middle{};
};

[[nodiscard]] inline PaintingPlacement placePainting(int x, int y, int z, int facing, int width, int height) {
    const int f = ((facing % kHangingFacings) + kHangingFacings) % kHangingFacings;
    const int rx = kFacingRight[f][0], rz = kFacingRight[f][1];
    const int dx = kFacingStep[f][0], dz = kFacingStep[f][1];
    const int w = width < 1 ? 1 : width, h = height < 1 ? 1 : height;
    PaintingPlacement out;
    out.cells.reserve(static_cast<std::size_t>(w) * static_cast<std::size_t>(h));
    for (int j = 0; j < h; ++j) {
        for (int i = 0; i < w; ++i) out.cells.push_back({x + rx * i, y + j, z + rz * i});
    }
    // 0.46875 is 15/16: the wall face is half a block behind the cell's middle.
    out.middle = {static_cast<double>(x) + 0.5 + rx * (w - 1) / 2.0 - dx * 0.46875,
                  static_cast<double>(y) + h / 2.0,
                  static_cast<double>(z) + 0.5 + rz * (w - 1) / 2.0 - dz * 0.46875};
    return out;
}

}  // namespace falcon
