// The warm ocean's coral: CoralTreeFeature and CoralClawFeature of 26.3. Both build their shape out of one placed
// feature (a coral block with its fans, corals and sea pickles), asked for block by block; the third shape, the
// mushroom, is the data's own `minecraft:cuboid` placement and needs no code here.

#include "feature_kinds_internal.hpp"

#include <array>
#include <utility>

namespace falcon {
namespace features {
namespace {

// Util.shuffle over Direction indices into kHorizontalDirs (North, East, South, West).
template <std::size_t N>
void shuffleDirections(std::array<int, N>& list, DecorationRandom& random) {
    for (std::size_t i = N; i > 1; --i) {
        std::swap(list[i - 1], list[static_cast<std::size_t>(random.nextInt(static_cast<std::int32_t>(i)))]);
    }
}

}  // namespace

bool placeCoralTree(Context& context, const nlohmann::json& config, int x, int y, int z) {
    const auto part = config.find("feature");
    if (part == config.end()) return false;
    const int trunk = context.random.nextInt(3) + 1;
    int top = y;
    for (int i = 0; i < trunk; ++i) {
        if (!placeInline(context, *part, x, top, z)) return true;
        ++top;
    }
    const int branches = context.random.nextInt(3) + 2;
    std::array<int, 4> directions = {0, 1, 2, 3};
    shuffleDirections(directions, context.random);
    for (int b = 0; b < branches; ++b) {
        const int dx = kHorizontalDirs[directions[static_cast<std::size_t>(b)]][0];
        const int dz = kHorizontalDirs[directions[static_cast<std::size_t>(b)]][2];
        int px = x + dx, py = top, pz = z + dz;
        const int length = context.random.nextInt(5) + 2;
        int straight = 0;
        for (int j = 0; j < length; ++j) {
            if (!placeInline(context, *part, px, py, pz)) break;
            ++straight;
            ++py;
            if (j == 0 || (straight >= 2 && context.random.nextFloat() < 0.25f)) {
                px += dx;
                pz += dz;
                straight = 0;
            }
        }
    }
    return true;
}

bool placeCoralClaw(Context& context, const nlohmann::json& config, int x, int y, int z) {
    const auto part = config.find("feature");
    if (part == config.end()) return false;
    if (!placeInline(context, *part, x, y, z)) return false;
    const int claw = context.random.nextInt(4);
    const int count = context.random.nextInt(2) + 2;
    std::array<int, 3> branches = {claw, (claw + 1) & 3, (claw + 3) & 3};  // the claw, clockwise, counter-clockwise
    shuffleDirections(branches, context.random);
    const auto moved = [](std::array<int, 3>& pos, int direction) {  // 0..3 horizontal, 4 up
        if (direction == 4) {
            ++pos[1];
        } else {
            pos[0] += kHorizontalDirs[direction][0];
            pos[2] += kHorizontalDirs[direction][2];
        }
    };
    for (int b = 0; b < count; ++b) {
        const int branch = branches[static_cast<std::size_t>(b)];
        std::array<int, 3> pos = {x, y, z};
        const int side = context.random.nextInt(2) + 1;
        moved(pos, branch);
        int segment = claw;
        int inward = 0;
        if (branch == claw) {
            inward = context.random.nextInt(3) + 2;
        } else {
            moved(pos, 4);
            segment = context.random.nextInt(2) == 0 ? branch : 4;
            inward = context.random.nextInt(3) + 3;
        }
        for (int i = 0; i < side; ++i) {
            if (!placeInline(context, *part, pos[0], pos[1], pos[2])) break;
            moved(pos, segment);
        }
        if (segment == 4) {
            --pos[1];
        } else {
            moved(pos, (segment + 2) & 3);
        }
        moved(pos, 4);
        for (int i = 0; i < inward; ++i) {
            moved(pos, claw);
            if (!placeInline(context, *part, pos[0], pos[1], pos[2])) break;
            if (context.random.nextFloat() < 0.25f) moved(pos, 4);
        }
    }
    return true;
}

}  // namespace features
}  // namespace falcon
