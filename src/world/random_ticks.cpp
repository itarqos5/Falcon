// What the random ticks do to the blocks that grow, spread and rot: grass spreading and dying, leaves that decay once their tree is gone, crops that ripen, sugar cane and cactus that
// grow, farmland that dries, saplings that become trees (the rules of the game's randomTick methods, with the numbers they use).
#include "falcon/world/block_physics.hpp"

#include <algorithm>
#include <cmath>

namespace falcon {
namespace {

bool endsWith(const std::string& s, const char* suffix) {
    const std::size_t n = std::char_traits<char>::length(suffix);
    return s.size() >= n && s.compare(s.size() - n, n, suffix) == 0;
}

}  // namespace

// The largest value of a block's integer property (age 0..7 is 7); 0 when it has none.
static int maxOfProperty(const BlockType& type, const char* property) {
    for (const BlockProperty& p : type.properties) {
        if (p.name == property) return static_cast<int>(p.values.size()) - 1;
    }
    return 0;
}

void BlockPhysics::growthRandomTick(int x, int y, int z, Block b) {
    const StateInfo& st = registry_.state(b);
    // A block a mod registered does the one growable thing it declared (it has no class of its own to ask).
    if (const ModBlockBehaviour* mod = behaviours_->modBlock(static_cast<int>(st.block)); mod != nullptr && mod->randomTick != ModGrowKind::None) {
        modGrowthRandomTick(x, y, z, b, *mod);
        return;
    }
    const BlockType& type = registry_.type(static_cast<int>(st.block));
    const std::string& name = type.name;
    const auto sky = [&](int px, int py, int pz) {
        int s = 0, bl = 0;
        if (host_.light) host_.light(px, py, pz, s, bl);
        else s = 15;
        return std::max(s, bl);
    };
    const auto opaque = [&](Block at) {
        const StateInfo& info = registry_.state(at);
        return info.dampening >= 15 || info.has(kStateOpaqueCube);
    };
    const auto put = [&](int px, int py, int pz, Block block) {
        if (host_.setBlock) host_.setBlock(px, py, pz, block);
    };
    const auto number = [&](Block at, const char* property) {
        const std::string_view v = registry_.get(at, property);
        return v.empty() ? 0 : std::atoi(std::string(v).c_str());
    };

    if (plantRandomTick(x, y, z, b) || ageingRandomTick(x, y, z, b)) return;
    // EyeblossomBlock.randomTick (and the potted one): open by night, shut by day.
    if (name.ends_with("_eyeblossom") && host_.nightTime) {
        const bool open = name.ends_with("open_eyeblossom");
        const bool night = host_.nightTime();
        if (open == night) return;
        std::string other = name;
        const std::string_view from = open ? "open_eyeblossom" : "closed_eyeblossom";
        other.replace(other.size() - from.size(), from.size(), night ? "open_eyeblossom" : "closed_eyeblossom");
        if (const auto turned = registry_.find(other)) {
            put(x, y, z, *turned);
            if (host_.sound) host_.sound(night ? "block.eyeblossom.open_long" : "block.eyeblossom.close_long", 1.0f, 1.0f, x + 0.5, y + 0.5, z + 0.5);
            if (host_.eyeblossomTurned) host_.eyeblossomTurned(x, y, z, night);  // (tryChangingState: the transform's mote, after the block is set)
        }
        return;
    }
    // SpreadingSnowyBlock.canStayAlive: a single snow layer over the block is fine; a full fluid or a block that dims the light is not.
    const auto canStayAlive = [&](int ax, int ay, int az) {
        const Block over = block(ax, ay, az);
        if (registry_.type(static_cast<int>(registry_.state(over).block)).name == "snow" && registry_.get(over, "layers") == "1") return true;
        const StateInfo& info = registry_.state(over);
        if ((info.has(kStateWater) || info.has(kStateLava)) && info.fluidLevel == 0) return false;
        return !opaque(over);
    };
    if (name == "grass_block" || name == "mycelium") {  // SpreadingSnowyDirtBlock: under a roof it turns to dirt; in the light it spreads to the dirt round it
        if (!canStayAlive(x, y + 1, z)) {
            if (const auto dirt = registry_.find("dirt")) put(x, y, z, *dirt);
            return;
        }
        // SpreadingSnowyBlock.randomTick: Level.getMaxLocalRawBrightness above it, the block light or the sky light less the night's darkening.
        int skyLight = 0, blockLight = 0;
        if (host_.light) host_.light(x, y + 1, z, skyLight, blockLight);
        else skyLight = 15;
        const int darkening = host_.skyDarken ? host_.skyDarken() : 0;
        if (std::max(blockLight, skyLight - darkening) < 9) return;
        for (int i = 0; i < 4; ++i) {
            const int bx = x + nextInt(3) - 1, by = y + nextInt(5) - 3, bz = z + nextInt(3) - 1;
            const Block target = block(bx, by, bz);
            if (registry_.type(static_cast<int>(registry_.state(target).block)).name != "dirt") continue;
            const Block over = block(bx, by + 1, bz);
            // (canPropagate: the dirt can stay alive under its own top, and no water flows over it)
            if (!canStayAlive(bx, by + 1, bz) || registry_.state(over).has(kStateWater)) continue;
            // SpreadingSnowyBlock.randomTick: the new block is snowy when the block above the target is in the snow tag (isSnowySetting).
            const std::string& snowOver = registry_.type(static_cast<int>(registry_.state(over).block)).name;
            const bool snowy = snowOver == "snow" || snowOver == "snow_block" || snowOver == "powder_snow";
            put(bx, by, bz, registry_.with(registry_.defaultState(static_cast<int>(st.block)), "snowy", snowy ? "true" : "false"));
        }
        return;
    }
    if (endsWith(name, "_leaves")) {  // LeavesBlock.randomTick: no log within six blocks (through the leaves) and it rots away
        decayLeaves(x, y, z, b);
        return;
    }
    if (name.size() >= 12 && endsWith(name, "redstone_ore")) {  // RedStoneOreBlock.randomTick: a glowing ore goes dark
        if (registry_.get(b, "lit") == "true") put(x, y, z, registry_.with(b, "lit", "false"));
        return;
    }
    if (name == "snow") {  // SnowLayerBlock.randomTick: snow under a block light above 11 is removed outright, the whole block at once
        int skyLight = 0, blockLight = 0;
        if (host_.light) host_.light(x, y, z, skyLight, blockLight);
        else blockLight = 0;
        if (!weather::snowMeltsInLight(blockLight)) return;
        // SnowLayerBlock.randomTick calls dropResources before it removes the snow: the snow's loot (snowballs, one to a layer) comes out.
        if (host_.drops) {
            for (const ItemStack& stack : host_.drops(b, 0.0f)) items_.spawn(stack, x + 0.5, y + 0.5, z + 0.5, 0.0, 0.1, 0.0, 10, nextFloat() * 6.2831855f);
        }
        put(x, y, z, Block::Air);
        return;
    }
    if (name == "wheat" || name == "carrots" || name == "potatoes" || name == "beetroots" || name == "nether_wart") {  // CropBlock.randomTick
        // (the light is read in the crop's own cell: getRawBrightness(pos, 0), not the one above it)
        const int maxAge = maxOfProperty(type, "age");
        const int age = number(b, "age");
        if (age >= maxAge) return;
        const bool wart = name == "nether_wart";
        if (!wart && sky(x, y, z) < 9) return;
        const float speed = wart ? 1.0f : cropGrowthSpeed(x, y, z, st.block);
        if (nextInt(wart ? 10 : static_cast<int>(25.0f / speed) + 1) == 0) put(x, y, z, registry_.with(b, "age", std::to_string(age + 1)));
        return;
    }
    if (name == "sugar_cane" || name == "cactus") {  // grows a block at the top, up to three high, when it has ripened
        if (!registry_.isAir(block(x, y + 1, z))) return;
        int height = 1;
        while (height < 3 && registry_.type(static_cast<int>(registry_.state(block(x, y - height, z)).block)).name == name) ++height;
        if (height >= 3 && name == "sugar_cane") return;
        const int age = number(b, "age");
        // CactusBlock.randomTick: at age 8 the cactus may flower (a flower that can stand above it, with a 1 in 4 chance when it is three
        // high and 1 in 10 when it is not); a cactus three high that is ripe stays as it is.
        // CactusBlock.canSurvive of the cell above: no solid block or lava beside it, and no liquid over it. A flower needs that cell too.
        const auto cactusFits = [&](int cx, int cy, int cz) {
            static constexpr int kSide[4][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}};
            for (const auto& s : kSide) {
                const StateInfo& beside = registry_.state(block(cx + s[0], cy, cz + s[1]));
                if (beside.has(kStateOpaqueCube) || beside.has(kStateFullCollision) || beside.has(kStateLava)) return false;
            }
            return !registry_.state(block(cx, cy + 1, cz)).has(kStateLiquid);
        };
        if (name == "cactus" && age == 8 && cactusFits(x, y + 1, z) && nextFloat() < (height >= 3 ? 0.25f : 0.1f)) {
            if (const auto flower = registry_.find("cactus_flower")) put(x, y + 1, z, *flower);
        }
        if (name == "cactus" && age == 15 && height >= 3) return;
        if (age >= 15) {
            if (height < 3) put(x, y + 1, z, registry_.defaultState(static_cast<int>(st.block)));
            put(x, y, z, registry_.with(b, "age", "0"));
        } else {
            put(x, y, z, registry_.with(b, "age", std::to_string(age + 1)));
        }
        return;
    }
    if (name == "farmland") {  // FarmBlock.randomTick: it drinks from water within four blocks, and dries out into dirt without
        bool water = false;
        for (int dx = -4; dx <= 4 && !water; ++dx) {
            for (int dz = -4; dz <= 4 && !water; ++dz) {
                for (int dy = 0; dy <= 1 && !water; ++dy) water = registry_.state(block(x + dx, y + dy, z + dz)).has(kStateWater);
            }
        }
        // The rain waters it too (FarmBlock.randomTick's isRainingAt of the block above): a field with no water near it stays wet while
        // it rains.
        if (!water && host_.rainsAt) water = host_.rainsAt(x, y + 1, z);
        const int moisture = number(b, "moisture");
        if (water) {
            if (moisture < 7) put(x, y, z, registry_.with(b, "moisture", "7"));
        } else if (moisture > 0) {
            put(x, y, z, registry_.with(b, "moisture", std::to_string(moisture - 1)));
        } else {
            const std::string& above = registry_.type(static_cast<int>(registry_.state(block(x, y + 1, z)).block)).name;
            if (above != "wheat" && above != "carrots" && above != "potatoes" && above != "beetroots" && above != "pumpkin_stem" && above != "melon_stem")
                if (const auto dirt = registry_.find("dirt")) put(x, y, z, *dirt);
        }
        return;
    }
    if (endsWith(name, "_sapling")) {  // SaplingBlock.randomTick: in the light, one tick in seven moves the stage on, and the second stage is a tree
        if (sky(x, y + 1, z) < 9 || nextInt(7) != 0) return;
        if (number(b, "stage") == 0) {
            put(x, y, z, registry_.with(b, "stage", "1"));
            return;
        }
        growSaplingTree(x, y, z, b);
        return;
    }
}

// SaplingBlock.growTree (through its TreeGrower): four to six logs with a cap of leaves, if the room is free. Shared by the
// random tick above and by bone meal (boneMeal), which grows the tree a sapling holds at once. A mod block that grows a tree names
// the species it grows instead of having it in its name.
void BlockPhysics::growSaplingTree(int x, int y, int z, Block b) {
    const std::string& name = registry_.type(static_cast<int>(registry_.state(b).block)).name;
    growTree(x, y, z, name.substr(0, name.size() - 8));  // ("oak_sapling" -> "oak")
}

void BlockPhysics::growTree(int x, int y, int z, const std::string& species) {
    const auto put = [this](int px, int py, int pz, Block block) {
        if (host_.setBlock) host_.setBlock(px, py, pz, block);
    };
    if (species.empty()) return;
    const auto log = registry_.find(species + "_log"), leaves = registry_.find(species + "_leaves");
    if (!log || !leaves) return;
    const int height = 4 + nextInt(3);
    for (int k = 1; k <= height + 1; ++k) {
        if (!registry_.isAir(block(x, y + k, z)) && !endsWith(registry_.type(static_cast<int>(registry_.state(block(x, y + k, z)).block)).name, "_leaves")) return;
    }
    const Block leafBlock = registry_.with(*leaves, "persistent", "false");
    for (int dy = height - 2; dy <= height + 1; ++dy) {
        const int r = dy > height - 1 ? 1 : 2;
        for (int dx = -r; dx <= r; ++dx) {
            for (int dz = -r; dz <= r; ++dz) {
                if (std::abs(dx) == r && std::abs(dz) == r && (dy > height - 1 || nextInt(2) == 0)) continue;
                if (registry_.isAir(block(x + dx, y + dy, z + dz))) put(x + dx, y + dy, z + dz, leafBlock);
            }
        }
    }
    for (int k = 0; k < height; ++k) put(x, y + k, z, *log);
}

// LeavesBlock.randomTick: no log within six blocks, reached through the leaves around it, and it rots away, giving what the world's drop hook says.
void BlockPhysics::decayLeaves(int x, int y, int z, Block b) {
    if (registry_.get(b, "persistent") == "true") return;
    std::vector<std::array<int, 4>> open{{x, y, z, 0}};
    std::set<std::array<int, 3>> seen{{x, y, z}};
    for (std::size_t i = 0; i < open.size() && i < 2400; ++i) {
        const auto [cx, cy, cz, d] = std::array<int, 4>(open[i]);
        static constexpr int kDir[6][3] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
        for (const auto& dir : kDir) {
            const int nx = cx + dir[0], ny = cy + dir[1], nz = cz + dir[2];
            if (!seen.insert({nx, ny, nz}).second) continue;
            const Block n = block(nx, ny, nz);
            const std::string& nn = registry_.type(static_cast<int>(registry_.state(n).block)).name;
            if (endsWith(nn, "_log") || endsWith(nn, "_wood") || endsWith(nn, "_stem") || endsWith(nn, "_hyphae")) return;  // (a trunk is near: it stays)
            if (endsWith(nn, "_leaves") && d + 1 < 6) open.push_back({nx, ny, nz, d + 1});
        }
    }
    if (host_.drops) {
        for (const ItemStack& stack : host_.drops(b, 0.0f)) items_.spawn(stack, x + 0.5, y + 0.5, z + 0.5, 0.0, 0.1, 0.0, 10, nextFloat() * 6.2831855f);
    }
    if (host_.setBlock) host_.setBlock(x, y, z, Block::Air);
}

// BoneMealItem: the blocks a piece of bone meal works on. A crop (CropBlock) and nether wart grow a stage or more; a sapling
// becomes its tree, if the light is right (SaplingBlock.isBonemealSuccess wants a bright cell above it). A stem ripens, and bamboo, kelp and the
// hanging vines grow longer. The rest (grass, moss and so on) is block_growth.cpp's; for anything else a dispenser throws the bone meal out instead.
bool BlockPhysics::canBoneMeal(int x, int y, int z) const {
    const Block b = block(x, y, z);
    const BlockType& type = registry_.type(static_cast<int>(registry_.state(b).block));
    const std::string& name = type.name;
    const auto age = [&](const char* property) {
        const std::string_view v = registry_.get(b, property);
        return v.empty() ? 0 : std::atoi(std::string(v).c_str());
    };
    if (name == "wheat" || name == "carrots" || name == "potatoes" || name == "beetroots" || name == "nether_wart") return age("age") < maxOfProperty(type, "age");
    if (name == "melon_stem" || name == "pumpkin_stem") return age("age") < 7;
    if (name == "bamboo_sapling") return registry_.isAir(block(x, y + 1, z));
    if (name == "bamboo") {  // BambooStalkBlock.isValidBonemealTarget: the tip has not stopped and the stalk is under sixteen
        int height = 1, top = 0;
        const auto is = [&](int py) { return registry_.state(block(x, py, z)).block == registry_.state(b).block; };
        while (is(y + top + 1)) ++top;
        for (int k = 1; k < 16 && is(y - k); ++k) ++height;
        return height + top < 16 && registry_.get(block(x, y + top, z), "stage") == "0" && registry_.isAir(block(x, y + top + 1, z));
    }
    if (name == "kelp" || name == "twisting_vines") return age("age") < 25 && (name == "kelp" ? registry_.type(static_cast<int>(registry_.state(block(x, y + 1, z)).block)).name == "water" : registry_.isAir(block(x, y + 1, z)));
    if (name == "weeping_vines") return age("age") < 25 && registry_.isAir(block(x, y - 1, z));
    if (endsWith(name, "_sapling")) {
        int skyLight = 15, blockLight = 0;
        if (host_.light) host_.light(x, y + 1, z, skyLight, blockLight);
        return std::max(skyLight, blockLight) >= 9;
    }
    return canBoneMealOther(x, y, z);
}

// BoneMealItem.applyBonemeal: one piece of bone meal goes on the block at (x, y, z). A crop takes two to five more of its
// stages (CropBlock.getBonemealAgeIncrease is Mth.nextInt(random, 2, 5)); nether wart one (NetherWartBlock.performBonemeal);
// a sapling becomes its tree at once. True when something grew, so the caller uses the bone meal up.
bool BlockPhysics::boneMeal(int x, int y, int z) {
    if (!canBoneMeal(x, y, z)) return false;
    const Block b = block(x, y, z);
    const BlockType& type = registry_.type(static_cast<int>(registry_.state(b).block));
    const std::string& name = type.name;
    const auto number = [&](const char* property) {
        const std::string_view v = registry_.get(b, property);
        return v.empty() ? 0 : std::atoi(std::string(v).c_str());
    };
    if (name == "bamboo_sapling") {
        growBambooShoot(x, y, z);
        return true;
    }
    if (name == "bamboo") {  // performBonemeal: one or two joints on the tip
        const auto is = [&](int py) { return registry_.state(block(x, py, z)).block == registry_.state(b).block; };
        int top = y, height = 1;
        while (is(top + 1)) ++top;
        while (height < 16 && is(top - height)) ++height;
        for (int i = 1 + nextInt(2); i > 0 && height < 16; --i, ++top, ++height) {
            const Block tip = block(x, top, z);
            if (registry_.get(tip, "stage") != "0" || !registry_.isAir(block(x, top + 1, z))) break;
            growBamboo(x, top, z, tip, height);
        }
        return true;
    }
    if (name == "kelp" || name == "twisting_vines" || name == "weeping_vines") {  // one block of kelp, several of the Nether's vines
        int more = 1;
        while (name != "kelp" && more < 25 && nextInt(1000) < 826) ++more;  // NetherVines.getBlocksToGrowWhenBonemealed
        const int dy = name == "weeping_vines" ? -1 : 1;
        for (int i = 0, at = y; i < more && growClimber(x, at, z, block(x, at, z)); ++i) at += dy;
        return true;
    }
    if (endsWith(name, "_sapling")) {
        growSaplingTree(x, y, z, b);
        return true;
    }
    if (boneMealOther(x, y, z)) return true;
    const int maxAge = maxOfProperty(type, "age");
    const int age = number("age");
    const int grown = name == "nether_wart" ? age + 1 : std::min(maxAge, age + 2 + nextInt(4));
    if (host_.setBlock) host_.setBlock(x, y, z, registry_.with(b, "age", std::to_string(std::min(maxAge, grown))));
    return true;
}

// A random tick of a block a mod registered: the one growable kind it declared, done by the game's own rules for that kind. A mod block has a single state
// today (no age to ripen), so a crop and farmland are not among them.
void BlockPhysics::modGrowthRandomTick(int x, int y, int z, Block b, const ModBlockBehaviour& mod) {
    const auto put = [this](int px, int py, int pz, Block block) {
        if (host_.setBlock) host_.setBlock(px, py, pz, block);
    };
    const auto light = [this](int px, int py, int pz) {
        int sky = 0, block = 0;
        if (host_.light) host_.light(px, py, pz, sky, block);
        else sky = 15;
        return std::max(sky, block);
    };
    const int index = registry_.state(b).block;
    const Block self = registry_.defaultState(index);
    switch (mod.randomTick) {
        case ModGrowKind::Cane: {  // SugarCaneBlock.randomTick: one of itself above, up to three high, when its turn comes round (no age to ripen with)
            if (!registry_.isAir(block(x, y + 1, z))) return;
            int height = 1;
            while (height < 3 && registry_.state(block(x, y - height, z)).block == index) ++height;
            if (height >= 3 || nextInt(16) != 0) return;
            put(x, y + 1, z, self);
            return;
        }
        case ModGrowKind::Spread: {  // SpreadingSnowyDirtBlock: in the light, the blocks round it that are `spreadTo` become it
            const auto target = registry_.findBlock(mod.spreadTo);
            if (!target || *target == index) return;
            if (light(x, y + 1, z) < 9) return;
            for (int i = 0; i < 4; ++i) {
                const int bx = x + nextInt(3) - 1, by = y + nextInt(5) - 3, bz = z + nextInt(3) - 1;
                if (registry_.state(block(bx, by, bz)).block != *target) continue;
                if (light(bx, by + 1, bz) < 4) continue;
                put(bx, by, bz, self);
            }
            return;
        }
        case ModGrowKind::Tree: {  // SaplingBlock.randomTick: in the light, one tick in seven it becomes the tree of its species
            if (light(x, y + 1, z) < 9 || nextInt(7) != 0) return;
            growTree(x, y, z, mod.treeSpecies);
            return;
        }
        case ModGrowKind::Leaves:  // LeavesBlock.randomTick: a leaf with no trunk near it rots away
            decayLeaves(x, y, z, b);
            return;
        case ModGrowKind::None: return;
    }
}

}  // namespace falcon
