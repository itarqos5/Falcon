// What the random ticks slowly do to blocks that are not plants: copper turns green, ice melts, coral dies out of water, amethyst and dripstone grow.
// Each rule is the game's own method (26.3), named where it stands.
#include "falcon/world/block_physics.hpp"
#include "falcon/world/cauldron.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <string>

namespace falcon {
namespace {

// WeatheringCopper.WeatherState of a block by its name: 0 bright to 3 oxidized, -1 for one that does not weather (waxed, or not copper).
// (A copper golem statue does weather: WeatheringCopperGolemStatueBlock.randomTick is changeOverTime, like the plain blocks. So does a copper chest:
// WeatheringCopperChestBlock.randomTick, checked in weatherCopper.)
int copperStage(const std::string& name) {
    if (name.starts_with("waxed_")) return -1;
    if (name.find("copper") == std::string::npos && !name.ends_with("lightning_rod")) return -1;
    if (name.starts_with("oxidized_")) return 3;
    if (name.starts_with("weathered_")) return 2;
    if (name.starts_with("exposed_")) return 1;
    return 0;
}

// A living coral of any of the five kinds: block, plant, fan or wall fan.
bool livingCoral(const std::string& name) {
    static constexpr const char* kKinds[] = {"tube_coral", "brain_coral", "bubble_coral", "fire_coral", "horn_coral"};
    return std::any_of(std::begin(kKinds), std::end(kKinds), [&](const char* kind) { return name.starts_with(kind); });
}

std::string nextCopper(const std::string& name) {
    if (name == "copper_block") return "exposed_copper";
    if (name == "exposed_copper") return "weathered_copper";
    if (name == "weathered_copper") return "oxidized_copper";
    if (name.starts_with("exposed_")) return "weathered_" + name.substr(8);
    if (name.starts_with("weathered_")) return "oxidized_" + name.substr(10);
    return "exposed_" + name;
}

// WeatheringCopper.getPrevious: one stage cleaner than a block of the given stage.
std::string previousCopper(const std::string& name) {
    if (name == "exposed_copper") return "copper_block";
    if (name == "weathered_copper") return "exposed_copper";
    if (name == "oxidized_copper") return "weathered_copper";
    if (name.starts_with("exposed_")) return name.substr(8);
    if (name.starts_with("weathered_")) return "exposed_" + name.substr(10);
    return "weathered_" + name.substr(9);
}

}  // namespace

// ChangeOverTimeBlock.changeOverTime: now and then a stage greener, never ahead of a less weathered one within four blocks, and sooner among greener ones.
bool BlockPhysics::weatherCopper(int x, int y, int z, Block b) {
    const std::string& name = registry_.type(b).name;
    const int stage = copperStage(name);
    if (stage < 0) return false;
    // WeatheringCopperChestBlock.randomTick: only the left half of a double chest (or a single chest) ages, and not while someone has it open.
    if (name.ends_with("copper_chest") && (registry_.get(b, "type") == "right" || (host_.chestOpen && host_.chestOpen(x, y, z)))) return true;
    if (stage == 3 || registry_.get(b, "half") == "upper" || nextFloat() >= 0.05688889f) return true;
    const auto next = registry_.find(nextCopper(name));
    if (!next) return true;  // (copper ore and raw copper have no greener kind)
    int same = 0, greener = 0;
    for (int dx = -4; dx <= 4; ++dx) {
        for (int dy = -4; dy <= 4; ++dy) {
            for (int dz = -4; dz <= 4; ++dz) {
                const int far = std::abs(dx) + std::abs(dy) + std::abs(dz);
                if (far == 0 || far > 4) continue;
                const std::string& other = registry_.type(block(x + dx, y + dy, z + dz)).name;
                const int theirs = copperStage(other);
                if (theirs < 0 || (theirs < 3 && !registry_.find(nextCopper(other)))) continue;
                if (theirs < stage) return true;
                if (theirs > stage) ++greener;
                else ++same;
            }
        }
    }
    const float ratio = static_cast<float>(greener + 1) / static_cast<float>(greener + same + 1);
    if (nextFloat() >= ratio * ratio * (stage == 0 ? 0.75f : 1.0f)) return true;
    Block turned = *next;
    for (const BlockProperty& property : registry_.type(b).properties) turned = registry_.with(turned, property.name, registry_.get(b, property.name));
    if (host_.setBlock) host_.setBlock(x, y, z, turned);
    return true;
}

/// LightningBolt.clearCopperOnLightningStrike: the copper a bolt hits (under the rod, if it hit one) is cleaned bright, and a few short walks
// from there each take a stage off the copper they pass.
void BlockPhysics::lightningCleansCopper(int x, int y, int z) {
    if (!host_.setBlock) return;
    const auto scrape = [this](int bx, int by, int bz) {
        const Block b = block(bx, by, bz);
        const std::string& name = registry_.type(b).name;
        if (copperStage(name) <= 0) return false;  // (bright already, waxed or no copper)
        const auto cleaner = registry_.find(previousCopper(name));
        if (!cleaner) return false;
        Block turned = *cleaner;
        for (const BlockProperty& property : registry_.type(b).properties) turned = registry_.with(turned, property.name, registry_.get(b, property.name));
        return host_.setBlock(bx, by, bz, turned);
    };
    const Block hit = block(x, y, z);
    if (registry_.type(hit).name.ends_with("lightning_rod")) {
        const std::string_view facing = registry_.get(hit, "facing");
        x -= facing == "east" ? 1 : facing == "west" ? -1 : 0;
        y -= facing == "up" ? 1 : facing == "down" ? -1 : 0;
        z -= facing == "south" ? 1 : facing == "north" ? -1 : 0;
    }
    if (copperStage(registry_.type(block(x, y, z)).name) < 0) return;
    while (scrape(x, y, z)) {
    }
    for (int walk = 3 + nextInt(3); walk > 0; --walk) {
        int px = x, py = y, pz = z;
        for (int step = 1 + nextInt(8); step > 0; --step) {
            bool moved = false;
            for (int tries = 0; tries < 10 && !moved; ++tries) {
                const int bx = px + nextInt(3) - 1, by = py + nextInt(3) - 1, bz = pz + nextInt(3) - 1;
                if (copperStage(registry_.type(block(bx, by, bz)).name) < 0) continue;
                scrape(bx, by, bz);
                px = bx;
                py = by;
                pz = bz;
                moved = true;
            }
            if (!moved) break;
        }
    }
}

// IceBlock.melt: ice turns back to water, or where water evaporates (the Nether) it is simply gone.
void BlockPhysics::meltIce(int x, int y, int z) {
    if (host_.waterEvaporates && host_.waterEvaporates(x, y, z)) {
        if (host_.setBlock) host_.setBlock(x, y, z, Block::Air);
        return;
    }
    if (const auto water = registry_.find("water"); water && host_.setBlock) host_.setBlock(x, y, z, *water);
}

// FrostedIceBlock.tick: the frost walker's ice cracks a stage at a time in the light, sooner where little ice is left round it, and then melts.
void BlockPhysics::frostedIceTick(int x, int y, int z, Block b) {
    static constexpr int kDir[6][3] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
    int beside = 0;
    for (const auto& d : kDir) beside += registry_.state(block(x + d[0], y + d[1], z + d[2])).block == registry_.state(b).block ? 1 : 0;
    const int age = std::atoi(std::string(registry_.get(b, "age")).c_str());
    if ((nextInt(3) == 0 || beside < 4) && brightness(x, y + 1, z) > 11 - age - registry_.state(b).dampening) {
        if (age >= 3) {
            meltIce(x, y, z);
            return;
        }
        if (host_.setBlock) host_.setBlock(x, y, z, registry_.with(b, "age", std::to_string(age + 1)));  // (which schedules it again)
        return;
    }
    schedule(x, y, z, 20 + nextInt(21));
}

// CoralBlock.scanForWater for a block of it; the plants and fans hold their own water or have none.
bool BlockPhysics::wetAround(int x, int y, int z, Block b, const Reader& at) const {
    if (registry_.get(b, "waterlogged") == "true") return true;
    if (!registry_.type(b).name.ends_with("_block")) return false;
    static constexpr int kDir[6][3] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
    return std::any_of(std::begin(kDir), std::end(kDir), [&](const int(&d)[3]) { return registry_.state(at(x + d[0], y + d[1], z + d[2])).has(kStateWater); });
}

void BlockPhysics::scheduleSpecial(int x, int y, int z, Block b, const Reader& at) {
    const std::string& name = registry_.type(b).name;
    if (name == "frosted_ice") schedule(x, y, z, 60 + nextInt(61));
    else if (name == "sponge") schedule(x, y, z, 1);
    else if (name == "big_dripleaf" && registry_.get(b, "tilt") != "none") schedule(x, y, z, registry_.get(b, "tilt") == "full" ? 100 : 10);
    else if (name == "composter" && registry_.get(b, "level") == "7") schedule(x, y, z, 20);
    else if (name == "soul_sand" || name == "magma_block") schedule(x, y, z, 20);  // (the water over it becomes bubbles)
    else if (name == "bubble_column") schedule(x, y, z, 5);
    else if (name == "sculk_shrieker" && registry_.get(b, "shrieking") == "true") schedule(x, y, z, 90);
    else if (name == "scaffolding") schedule(x, y, z, 1);
    // FrogspawnBlock.onPlace: a tick in 3600 to 12000 ticks (random.nextInt(min, max)) to hatch.
    else if (name == "frogspawn") schedule(x, y, z, 3600 + nextInt(8400));
    // DriedGhastBlock.randomTick: a block that is waterlogged or has some hydration asks for a tick in 5000 ticks (the game does it
    // at a random tick; here it is asked when the block changes, and the tick asks again while it still drinks).
    else if (name == "dried_ghast" && (registry_.get(b, "waterlogged") == "true" || std::atoi(std::string(registry_.get(b, "hydration")).c_str()) > 0)) {
        schedule(x, y, z, 5000);
    }
    else if (name == "sniffer_egg") {  // SnifferEggBlock.onPlace: a third of a day to the next crack, half that on moss
        const bool boosted = registry_.type(at(x, y - 1, z)).name == "moss_block";
        schedule(x, y, z, (boosted ? 12000 : 24000) / 3 + nextInt(300));
    }
    else if (livingCoral(name) && !wetAround(x, y, z, b, at)) schedule(x, y, z, 60 + nextInt(40));
}

void BlockPhysics::specialTick(int x, int y, int z, Block b) {
    const std::string& name = registry_.type(b).name;
    if (name == "frosted_ice") {
        frostedIceTick(x, y, z, b);
        return;
    }
    if (name == "composter" && registry_.get(b, "level") == "7") {  // ComposterBlock.tick: a second after the seventh layer it is ready
        if (host_.setBlock) host_.setBlock(x, y, z, registry_.with(b, "level", "8"));
        if (host_.sound) host_.sound("block.composter.ready", 1.0f, 1.0f, x + 0.5, y + 0.5, z + 0.5);
        return;
    }
    if (name == "big_dripleaf") {  // BigDripleafBlock.tick: unstable, then half down, then all the way, then up again
        const std::string_view tilt = registry_.get(b, "tilt");
        if (tilt == "none") return;
        const char* next = tilt == "unstable" ? "partial" : tilt == "partial" ? "full" : "none";
        if (host_.setBlock) host_.setBlock(x, y, z, registry_.with(b, "tilt", next));
        if (host_.sound) host_.sound(tilt == "full" ? "block.big_dripleaf.tilt_up" : "block.big_dripleaf.tilt_down", 1.0f, 0.8f + nextFloat() * 0.4f, x + 0.5, y + 0.5, z + 0.5);
        return;
    }
    if (name == "soul_sand" || name == "magma_block" || name == "bubble_column") {
        updateBubbleColumn(x, name == "bubble_column" ? y : y + 1, z);
        return;
    }
    if (name == "frogspawn") {  // FrogspawnBlock.tick: without water under it (or with fluid above) the eggs are destroyed; with it they hatch
        // (hatchFrogspawn): the block goes, the hatch sound plays, and two to five tadpoles come out under it (nextInt(2, 6)).
        if (!host_.setBlock) return;
        const bool waterBelow = registry_.state(block(x, y - 1, z)).has(kStateWater);
        const bool fluidAbove = registry_.state(block(x, y + 1, z)).has(kStateLiquid);
        host_.setBlock(x, y, z, Block::Air);  // (level.destroyBlock, no drops)
        if (!waterBelow || fluidAbove) return;
        if (host_.sound) host_.sound("block.frogspawn.hatch", 1.0f, 1.0f, x + 0.5, y + 0.5, z + 0.5);
        const int tadpoles = 2 + nextInt(4);
        for (int i = 0; i < tadpoles; ++i) {
            // FrogspawnBlock.getRandomTadpolePositionOffset: a uniform draw clamped to 0.2 to 0.8 of the block, on both axes.
            const auto offset = [this] { return std::clamp(static_cast<double>(nextFloat()), 0.2, 0.8); };
            const double dx = offset(), dz = offset();
            if (host_.spawnMob) host_.spawnMob("tadpole", x + dx, y - 0.5, z + dz);
        }
        return;
    }
    if (name == "dried_ghast") {  // DriedGhastBlock.tick: waterlogged, it drinks to hydration 3 and then a happy ghastling (a baby) comes out;
        // dry, it gives back one level of hydration
        if (!host_.setBlock) return;
        const int hydration = std::atoi(std::string(registry_.get(b, "hydration")).c_str());
        if (registry_.get(b, "waterlogged") == "true") {
            if (hydration < 3) {  // tickWaterlogged: the transition sound, one level more
                if (host_.sound) host_.sound("block.dried_ghast.transition", 1.0f, 1.0f, x + 0.5, y + 0.5, z + 0.5);
                host_.setBlock(x, y, z, registry_.with(b, "hydration", std::to_string(hydration + 1)));
                schedule(x, y, z, 5000);
            } else {  // spawnGhastling: the block goes, and a baby happy ghast is set down where it stood
                host_.setBlock(x, y, z, Block::Air);
                if (host_.hatchBaby) host_.hatchBaby("happy_ghast", x + 0.5, y, z + 0.5);
                if (host_.sound) host_.sound("entity.ghastling.spawn", 1.0f, 1.0f, x + 0.5, y + 0.5, z + 0.5);
            }
        } else if (hydration > 0) {
            host_.setBlock(x, y, z, registry_.with(b, "hydration", std::to_string(hydration - 1)));
            if (hydration - 1 > 0) schedule(x, y, z, 5000);
        }
        return;
    }
    if (name == "sniffer_egg") {  // SnifferEggBlock.tick: two cracks, then out comes a snifflet
        const std::string_view hatch = registry_.get(b, "hatch");
        const float pitch = 0.9f + nextFloat() * 0.2f;
        if (!host_.setBlock) return;
        if (hatch != "2") {
            if (host_.sound) host_.sound("block.sniffer_egg.crack", 0.7f, pitch, x + 0.5, y + 0.5, z + 0.5);
        if (host_.levelEvent) host_.levelEvent(3009, x, y, z);  // SnifferEggBlock.crack: LevelEvent.PARTICLES_EGG_CRACK
            host_.setBlock(x, y, z, registry_.with(b, "hatch", hatch == "0" ? "1" : "2"));
            return;
        }
        if (host_.sound) host_.sound("block.sniffer_egg.hatch", 0.7f, pitch, x + 0.5, y + 0.5, z + 0.5);
        host_.setBlock(x, y, z, Block::Air);
        if (host_.hatchBaby) host_.hatchBaby("sniffer", x + 0.5, y + 0.5, z + 0.5);
        return;
    }
    if (name == "scaffolding") {
        updateScaffolding(x, y, z);
        return;
    }
    if (name == "sculk_shrieker") {  // SculkShriekerBlock.tick: the shriek is over
        if (host_.setBlock && registry_.get(b, "shrieking") == "true") host_.setBlock(x, y, z, registry_.with(b, "shrieking", "false"));
        return;
    }
    if (name == "sponge") {
        soak(x, y, z);
        return;
    }
    const Reader at = [this](int bx, int by, int bz) { return block(bx, by, bz); };
    if (!livingCoral(name) || wetAround(x, y, z, b, at)) return;
    const auto dead = registry_.find("dead_" + name);
    if (!dead || !host_.setBlock) return;
    Block out = *dead;
    for (const BlockProperty& property : registry_.type(b).properties) out = registry_.with(out, property.name, registry_.get(b, property.name));
    host_.setBlock(x, y, z, out);
}

// SpongeBlock.removeWaterBreadthFirstSearch: the water up to six blocks off through itself, 64 cells of it at most, and the sponge is wet.
void BlockPhysics::soak(int x, int y, int z) {
    const auto wet = registry_.find("wet_sponge");
    if (!wet || !host_.setBlock) return;
    static constexpr int kDir[6][3] = {{0, -1, 0}, {0, 1, 0}, {0, 0, -1}, {0, 0, 1}, {-1, 0, 0}, {1, 0, 0}};
    std::vector<std::array<int, 4>> open{{x, y, z, 0}};
    std::set<std::array<int, 3>> seen{{x, y, z}};
    std::vector<std::array<int, 3>> soaked;
    for (std::size_t i = 0; i < open.size() && soaked.size() < 64; ++i) {
        const std::array<int, 4> from = open[i];
        for (const auto& d : kDir) {
            const std::array<int, 3> to = {from[0] + d[0], from[1] + d[1], from[2] + d[2]};
            if (soaked.size() >= 64 || !seen.insert(to).second || !registry_.state(block(to[0], to[1], to[2])).has(kStateWater)) continue;
            soaked.push_back(to);
            if (from[3] + 1 < 6) open.push_back({to[0], to[1], to[2], from[3] + 1});
        }
    }
    if (soaked.empty()) return;
    host_.setBlock(x, y, z, *wet);  // (first, so that the water it takes does not set it off again)
    for (const std::array<int, 3>& at : soaked) {
        const Block there = block(at[0], at[1], at[2]);
        // SpongeBlock.removeWaterBreadthFirstSearch: kelp and seagrass are dropResources'd before they go, so their loot comes out.
        const std::string& soakedName = registry_.type(there).name;
        if (host_.drops && (soakedName == "kelp" || soakedName == "kelp_plant" || soakedName == "seagrass" || soakedName == "tall_seagrass")) {
            for (const ItemStack& stack : host_.drops(there, 0.0f)) items_.spawn(stack, at[0] + 0.5, at[1] + 0.5, at[2] + 0.5, 0.0, 0.1, 0.0, 10, nextFloat() * 6.2831855f);
        }
        // A waterlogged block dries; water, kelp and seagrass are gone.
        host_.setBlock(at[0], at[1], at[2], registry_.get(there, "waterlogged") == "true" ? registry_.with(there, "waterlogged", "false") : Block::Air);
    }
    if (host_.sound) host_.sound("block.sponge.absorb", 1.0f, 1.0f, x + 0.5, y + 0.5, z + 0.5);
}

bool BlockPhysics::playerStands(double px, double py, double pz, double fallen) {
    const int x = static_cast<int>(std::floor(px)), y = static_cast<int>(std::floor(py - 0.2)), z = static_cast<int>(std::floor(pz));
    if (!level_.isLoaded(x, z) || !host_.setBlock) return false;
    const Block b = block(x, y, z);
    const std::string& name = registry_.type(b).name;
    if (name == "farmland" && fallen > 0.5 && nextFloat() < static_cast<float>(fallen - 0.5)) {  // FarmBlock.fallOn
        if (const auto dirt = registry_.find("dirt")) return host_.setBlock(x, y, z, *dirt);
    }
    // TurtleEggBlock.fallOn: landing from a fall crushes an egg of the clutch one time in three. The walking roll (stepOn, one in a
    // hundred, skipped while sneaking) is made in GameSession::trampleTurtleEgg, so it is not rolled here a second time.
    if (name == "turtle_egg" && fallen > 0.0 && nextInt(3) == 0) {
        const int eggs = std::atoi(std::string(registry_.get(b, "eggs")).c_str());
        host_.setBlock(x, y, z, eggs > 1 ? registry_.with(b, "eggs", std::to_string(eggs - 1)) : Block::Air);
        if (host_.sound) host_.sound("entity.turtle.egg_break", 0.7f, 0.9f + nextFloat() * 0.2f, x + 0.5, y + 0.5, z + 0.5);
    }
    if (name == "big_dripleaf" && registry_.get(b, "tilt") == "none") host_.setBlock(x, y, z, registry_.with(b, "tilt", "unstable"));  // BigDripleafBlock.entityInside
    return false;
}

// BuddingAmethystBlock.randomTick: one time in five a side is picked, and a bud starts there or the one there grows.
void BlockPhysics::growAmethyst(int x, int y, int z) {
    static constexpr struct {
        const char* name;
        int dx, dy, dz;
    } kFaces[6] = {{"down", 0, -1, 0}, {"up", 0, 1, 0}, {"north", 0, 0, -1}, {"south", 0, 0, 1}, {"west", -1, 0, 0}, {"east", 1, 0, 0}};
    static constexpr const char* kStages[] = {"small_amethyst_bud", "medium_amethyst_bud", "large_amethyst_bud", "amethyst_cluster"};
    const auto& face = kFaces[nextInt(6)];
    const int bx = x + face.dx, by = y + face.dy, bz = z + face.dz;
    const Block there = block(bx, by, bz);
    const std::string& name = registry_.type(there).name;
    const bool water = name == "water" && registry_.state(there).fluidLevel == 0;
    std::size_t next = 0;
    if (!registry_.isAir(there) && !water) {
        while (next < 3 && (name != kStages[next] || registry_.get(there, "facing") != face.name)) ++next;
        if (next >= 3) return;
        ++next;
    }
    const auto grown = registry_.find(kStages[next]);
    if (!grown || !host_.setBlock) return;
    const bool wet = water || registry_.get(there, "waterlogged") == "true";
    host_.setBlock(bx, by, bz, registry_.with(registry_.with(*grown, "facing", face.name), "waterlogged", wet ? "true" : "false"));
}

// A new tip on a column, and the lengths behind it thickened to match (PointedDripstoneBlock.createDripstone / calculateDripstoneThickness).
void BlockPhysics::placeDripstone(int x, int y, int z, bool down) {
    const auto pointed = registry_.find("pointed_dripstone");
    if (!pointed || !host_.setBlock) return;
    const Block there = block(x, y, z);
    Block tip = registry_.with(registry_.with(*pointed, "tip_direction", down ? "down" : "up"), "thickness", "tip");
    if (registry_.type(there).name == "water") tip = registry_.with(tip, "waterlogged", "true");
    host_.setBlock(x, y, z, tip);
    const int back = down ? 1 : -1;
    for (int i = 1; i < 12; ++i) {
        const Block b = block(x, y + back * i, z);
        if (registry_.state(b).block != registry_.state(tip).block || registry_.get(b, "tip_direction") != (down ? "down" : "up")) break;
        const bool base = registry_.state(block(x, y + back * (i + 1), z)).block != registry_.state(tip).block;
        const char* thickness = i == 1 ? "frustum" : base ? "base" : "middle";
        if (registry_.get(b, "thickness") != thickness) host_.setBlock(x, y + back * i, z, registry_.with(b, "thickness", thickness));
    }
}

// PointedDripstoneBlock.randomTick, on the top of a hanging column: the water or lava over its ceiling drips into a cauldron below, and a
// column under water and dripstone slowly lengthens, up or down.
void BlockPhysics::dripstoneRandomTick(int x, int y, int z, Block b) {
    const int self = registry_.state(b).block;
    if (registry_.get(b, "tip_direction") != "down" || registry_.state(block(x, y + 1, z)).block == self) return;
    const Block source = block(x, y + 2, z);
    const bool water = registry_.type(source).name == "water" && registry_.state(source).fluidLevel == 0;
    const bool lava = registry_.type(source).name == "lava" && registry_.state(source).fluidLevel == 0;
    // maybeTransferFluid: mud over the roof drips out its water now and then, and sets to clay.
    if (registry_.type(source).name == "mud" && host_.setBlock && nextFloat() < 0.17578125f) {
        if (const auto clay = registry_.find("clay")) host_.setBlock(x, y + 2, z, *clay);
        return;
    }
    if (!water && !lava) return;
    int tip = y;
    while (y - tip < 10 && registry_.state(block(x, tip - 1, z)).block == self) --tip;
    if (nextFloat() < (water ? 0.17578125f : 0.05859375f)) {
        for (int k = 1; k <= 11; ++k) {
            const Block below = block(x, tip - k, z);
            if (registry_.isAir(below)) continue;
            if (cauldron::isCauldron(registry_, below) && host_.setBlock) {
                cauldron::Contents held = cauldron::contentsOf(registry_, below);
                const bool takes = water ? held.fill == cauldron::Fill::Empty || (held.fill == cauldron::Fill::Water && held.level < cauldron::kMaxLevel)
                                         : held.fill == cauldron::Fill::Empty;
                if (takes) {
                    held.level = water ? held.level + 1 : 0;
                    held.fill = water ? cauldron::Fill::Water : cauldron::Fill::Lava;
                    host_.setBlock(x, tip - k, z, cauldron::stateOf(registry_, held));
                }
            }
            break;
        }
    }
    if (nextFloat() >= 0.011377778f || !water || registry_.type(block(x, y + 1, z)).name != "dripstone_block" || y - tip >= 6) return;
    const auto open = [&](Block at) { return registry_.isAir(at) || registry_.type(at).name == "water"; };
    if (nextInt(2) == 0) {
        if (open(block(x, tip - 1, z))) placeDripstone(x, tip - 1, z, true);
        return;
    }
    for (int k = 1; k <= 10; ++k) {  // the stalagmite under it
        const Block below = block(x, tip - k, z);
        if (registry_.state(below).block == self && registry_.get(below, "tip_direction") == "up") {
            if (open(block(x, tip - k + 1, z))) placeDripstone(x, tip - k + 1, z, false);
            return;
        }
        if (open(below)) continue;
        if (k > 1 && registry_.state(below).has(kStateFullCollision)) placeDripstone(x, tip - k + 1, z, false);
        return;
    }
}

Block BlockPhysics::chorusShape(Block b, int x, int y, int z, const Reader& at) const {
    static constexpr struct {
        const char* name;
        int dx, dz;
    } kSides[4] = {{"north", 0, -1}, {"south", 0, 1}, {"west", -1, 0}, {"east", 1, 0}};
    const auto nameAt = [&](int px, int py, int pz) -> const std::string& { return registry_.type(at(px, py, pz)).name; };
    const auto holds = [&](const std::string& n) { return n == "chorus_plant" || n == "end_stone"; };
    const std::string& self = registry_.type(b).name;
    const bool stands = holds(nameAt(x, y - 1, z));
    int beside = 0;
    bool carried = false;
    for (const auto& side : kSides) {
        if (nameAt(x + side.dx, y, z + side.dz) != "chorus_plant") continue;
        ++beside;
        carried = carried || holds(nameAt(x + side.dx, y - 1, z + side.dz));
    }
    if (self == "chorus_flower") return stands || (beside == 1 && registry_.isAir(at(x, y - 1, z))) ? b : Block::Air;
    if (!stands && !carried) return Block::Air;
    const auto joins = [&](const std::string& n) { return n == "chorus_plant" || n == "chorus_flower"; };
    Block out = registry_.with(b, "up", joins(nameAt(x, y + 1, z)) ? "true" : "false");
    out = registry_.with(out, "down", joins(nameAt(x, y - 1, z)) || stands ? "true" : "false");
    for (const auto& side : kSides) out = registry_.with(out, side.name, joins(nameAt(x + side.dx, y, z + side.dz)) ? "true" : "false");
    return out;
}

// ChorusFlowerBlock.randomTick: the flower climbs, or splits into branches, leaving stalk behind it; after five years, or with no room, it dies.
void BlockPhysics::growChorus(int x, int y, int z, Block b) {
    const auto plant = registry_.find("chorus_plant");
    const int age = std::atoi(std::string(registry_.get(b, "age")).c_str());
    if (!plant || !host_.setBlock || age >= 5 || y + 1 >= kMaxY || !registry_.isAir(block(x, y + 1, z))) return;
    const auto nameAt = [&](int px, int py, int pz) -> const std::string& { return registry_.type(block(px, py, pz)).name; };
    const auto empty = [&](int px, int py, int pz) { return registry_.isAir(block(px, py, pz)); };
    // No block on any side but the one it came from.
    const auto clearBeside = [&](int px, int py, int pz, int fromX, int fromZ) {
        static constexpr int kSides[4][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}};
        return std::all_of(std::begin(kSides), std::end(kSides), [&](const int(&d)[2]) { return (d[0] == fromX && d[1] == fromZ) || empty(px + d[0], py, pz + d[1]); });
    };
    const Reader at = [this](int bx, int by, int bz) { return block(bx, by, bz); };
    const auto stalk = [&] { host_.setBlock(x, y, z, chorusShape(*plant, x, y, z, at)); };
    const auto flower = [&](int px, int py, int pz, int years) {
        host_.setBlock(px, py, pz, registry_.with(b, "age", std::to_string(years)));
        if (host_.sound) host_.sound(years >= 5 ? "block.chorus_flower.death" : "block.chorus_flower.grow", 1.0f, 1.0f, px + 0.5, py + 0.5, pz + 0.5);
    };
    bool climb = false, rooted = false;
    const std::string& below = nameAt(x, y - 1, z);
    if (below == "end_stone" || empty(x, y - 1, z)) {
        climb = true;
    } else if (below == "chorus_plant") {
        int tall = 1;
        for (int k = 0; k < 4; ++k) {
            if (nameAt(x, y - tall - 1, z) != "chorus_plant") {
                rooted = nameAt(x, y - tall - 1, z) == "end_stone";
                break;
            }
            ++tall;
        }
        climb = tall < 2 || tall <= nextInt(rooted ? 5 : 4);
    }
    if (climb && clearBeside(x, y + 1, z, 0, 0) && empty(x, y + 2, z)) {
        stalk();
        flower(x, y + 1, z, age);
        // (the stalk looks again, now that there is a flower over it)
        host_.setBlock(x, y, z, chorusShape(block(x, y, z), x, y, z, at));
        return;
    }
    if (age < 4) {
        const int tries = nextInt(4) + (rooted ? 1 : 0);
        static constexpr int kSides[4][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}};
        bool split = false;
        for (int i = 0; i < tries; ++i) {
            const int(&d)[2] = kSides[nextInt(4)];
            const int bx = x + d[0], bz = z + d[1];
            if (!empty(bx, y, bz) || !empty(bx, y - 1, bz) || !clearBeside(bx, y, bz, -d[0], -d[1])) continue;
            if (!split) stalk();  // (first, so that the branch has something to hold on to)
            split = true;
            flower(bx, y, bz, age + 1);
        }
        if (split) {
            host_.setBlock(x, y, z, chorusShape(block(x, y, z), x, y, z, at));
            return;
        }
    }
    flower(x, y, z, 5);
}

bool BlockPhysics::ageingRandomTick(int x, int y, int z, Block b) {
    if (registry_.type(b).name == "ice") {  // IceBlock.randomTick: the block light in the ice's own cell (not the one above) melts it
        int sky = 0, lamp = 0;
        if (host_.light) host_.light(x, y, z, sky, lamp);
        if (lamp > 11 - registry_.state(b).dampening) meltIce(x, y, z);
        return true;
    }
    if (registry_.type(b).name == "budding_amethyst") {
        if (nextInt(5) == 0) growAmethyst(x, y, z);
        return true;
    }
    if (registry_.type(b).name == "pointed_dripstone") {
        dripstoneRandomTick(x, y, z, b);
        return true;
    }
    const std::string& name = registry_.type(b).name;
    if (name == "crimson_nylium" || name == "warped_nylium") {  // NyliumBlock.randomTick: smothered, it is netherrack again
        const StateInfo& above = registry_.state(block(x, y + 1, z));
        if (above.has(kStateOpaqueCube) || above.dampening >= 15) {
            if (const auto rack = registry_.find("netherrack"); rack && host_.setBlock) host_.setBlock(x, y, z, *rack);
        }
        return true;
    }
    if (name == "redstone_ore" || name == "deepslate_redstone_ore") {  // RedStoneOreBlock.randomTick: the glow goes out
        if (registry_.get(b, "lit") == "true" && host_.setBlock) host_.setBlock(x, y, z, registry_.with(b, "lit", "false"));
        return true;
    }
    if (name == "chorus_flower") {
        growChorus(x, y, z, b);
        return true;
    }
    if (name == "turtle_egg") {  // TurtleEggBlock.randomTick: on sand it cracks twice and then hatches, mostly just before dawn
        const std::string& floor = registry_.type(block(x, y - 1, z)).name;
        if (!host_.hatchBaby || !host_.setBlock || (floor != "sand" && floor != "red_sand" && floor != "suspicious_sand")) return true;
        if (!(host_.beforeDawn && host_.beforeDawn()) && nextInt(500) != 0) return true;
        const int hatch = std::atoi(std::string(registry_.get(b, "hatch")).c_str());
        if (hatch < 2) {
            host_.setBlock(x, y, z, registry_.with(b, "hatch", std::to_string(hatch + 1)));
            if (host_.sound) host_.sound("entity.turtle.egg_crack", 0.7f, 0.9f + nextFloat() * 0.2f, x + 0.5, y + 0.5, z + 0.5);
            return true;
        }
        const int eggs = std::atoi(std::string(registry_.get(b, "eggs")).c_str());
        host_.setBlock(x, y, z, Block::Air);
        if (host_.sound) host_.sound("entity.turtle.egg_hatch", 0.7f, 0.9f + nextFloat() * 0.2f, x + 0.5, y + 0.5, z + 0.5);
        for (int i = 0; i < eggs; ++i) host_.hatchBaby("turtle", x + 0.3 + i * 0.2, y, z + 0.3);
        return true;
    }
    return weatherCopper(x, y, z, b);
}

}  // namespace falcon
