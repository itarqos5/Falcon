#include "falcon/world/wither_summon.hpp"

#include "falcon/world/block_registry.hpp"

#include <string_view>

namespace falcon {

bool findWitherPattern(const Level& level, int x, int y, int z, WitherPattern& out) {
    const BlockRegistry& registry = blockRegistry();
    const auto name = [&](int bx, int by, int bz) { return std::string_view(registry.type(level.block(bx, by, bz)).name); };
    const auto skull = [&](int bx, int by, int bz) {
        const std::string_view n = name(bx, by, bz);
        return n == "wither_skeleton_skull" || n == "wither_skeleton_wall_skull";
    };
    const auto soul = [&](int bx, int by, int bz) {
        const std::string_view n = name(bx, by, bz);
        return n == "soul_sand" || n == "soul_soil";
    };
    for (int axis = 0; axis < 2; ++axis) {
        const int ax = axis == 0 ? 1 : 0, az = axis == 0 ? 0 : 1;
        for (int shift = -1; shift <= 1; ++shift) {  // (the skull just placed may be any of the three)
            const int cx = x + ax * shift, cz = z + az * shift;
            bool whole = true;
            for (int i = -1; i <= 1 && whole; ++i) whole = skull(cx + ax * i, y, cz + az * i) && soul(cx + ax * i, y - 1, cz + az * i);
            if (!whole || !soul(cx, y - 2, cz)) continue;
            if (!registry.isAir(level.block(cx - ax, y - 2, cz - az)) || !registry.isAir(level.block(cx + ax, y - 2, cz + az))) continue;
            std::size_t n = 0;
            for (int i = -1; i <= 1; ++i) {
                out.cells[n++] = {cx + ax * i, y, cz + az * i};
                out.cells[n++] = {cx + ax * i, y - 1, cz + az * i};
            }
            out.cells[n] = {cx, y - 2, cz};
            out.x = cx + 0.5;
            out.y = y - 2 + 0.05;
            out.z = cz + 0.5;
            out.yaw = axis == 0 ? 0.0f : 90.0f;
            return true;
        }
    }
    return false;
}

bool witherBaseAt(const Level& level, int x, int y, int z) {
    const BlockRegistry& registry = blockRegistry();
    const auto soul = [&](int bx, int by, int bz) {
        const std::string_view n = registry.type(level.block(bx, by, bz)).name;
        return n == "soul_sand" || n == "soul_soil";
    };
    for (int axis = 0; axis < 2; ++axis) {
        const int ax = axis == 0 ? 1 : 0, az = axis == 0 ? 0 : 1;
        for (int shift = -1; shift <= 1; ++shift) {  // (the head may be any of the three cells of the top row)
            const int cx = x + ax * shift, cz = z + az * shift;
            bool whole = true;
            for (int i = -1; i <= 1 && whole; ++i) whole = soul(cx + ax * i, y - 1, cz + az * i);
            if (!whole || !soul(cx, y - 2, cz)) continue;
            if (!registry.isAir(level.block(cx - ax, y - 2, cz - az)) || !registry.isAir(level.block(cx + ax, y - 2, cz + az))) continue;
            return true;
        }
    }
    return false;
}

// BlockTags.COPPER (copper.json): the weathering stage of a copper block, waxed or not; -1 for any other block.
static int copperStageOf(std::string_view name) {
    if (name.starts_with("waxed_")) name.remove_prefix(6);
    if (name == "copper_block") return 0;
    if (name == "exposed_copper") return 1;
    if (name == "weathered_copper") return 2;
    if (name == "oxidized_copper") return 3;
    return -1;
}

bool findGolemPattern(const Level& level, int x, int y, int z, GolemPattern& out) {
    const BlockRegistry& registry = blockRegistry();
    const auto is = [&](int bx, int by, int bz, std::string_view name) { return std::string_view(registry.type(level.block(bx, by, bz)).name) == name; };
    const auto air = [&](int bx, int by, int bz) { return registry.isAir(level.block(bx, by, bz)); };
    out.x = x + 0.5;
    out.y = y - 2 + 0.05;
    out.z = z + 0.5;
    if (is(x, y - 1, z, "snow_block") && is(x, y - 2, z, "snow_block")) {
        out.species = "snow_golem";
        out.cells = {{{x, y, z}, {x, y - 1, z}, {x, y - 2, z}}};
        out.count = 3;
        return true;
    }
    // CarvedPumpkinBlock.getOrCreateCopperGolemFull: a pumpkin over a copper block (the copper tag, waxed or not). Its copper becomes a copper chest.
    if (const int stage = copperStageOf(registry.type(level.block(x, y - 1, z)).name); stage >= 0) {
        out.species = "copper_golem";
        out.cells = {{{x, y, z}, {x, y - 1, z}}};
        out.count = 2;
        out.copperStage = stage;
        return true;
    }
    if (!is(x, y - 1, z, "iron_block") || !is(x, y - 2, z, "iron_block")) return false;
    for (int axis = 0; axis < 2; ++axis) {
        const int ax = axis == 0 ? 1 : 0, az = axis == 0 ? 0 : 1;
        if (!is(x - ax, y - 1, z - az, "iron_block") || !is(x + ax, y - 1, z + az, "iron_block")) continue;
        if (!air(x - ax, y, z - az) || !air(x + ax, y, z + az) || !air(x - ax, y - 2, z - az) || !air(x + ax, y - 2, z + az)) continue;
        out.species = "iron_golem";
        out.cells = {{{x, y, z}, {x, y - 1, z}, {x, y - 2, z}, {x - ax, y - 1, z - az}, {x + ax, y - 1, z + az}}};
        out.count = 5;
        return true;
    }
    return false;
}

}  // namespace falcon
