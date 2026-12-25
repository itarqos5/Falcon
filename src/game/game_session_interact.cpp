// What an item in the hand, or the hand itself, does to the block clicked: the useOn and useItemOn methods of the 26.3 tools and blocks.

#include "falcon/game/game_session.hpp"

#include <algorithm>
#include <cmath>
#include <string>

namespace falcon {

namespace {

// ComposterBlock.bootStrap: the chance each thing adds a layer.
float compostChance(const std::string& item) {
    const auto any = [&item](std::initializer_list<const char*> names) {
        for (const char* n : names) {
            if (item == n) return true;
        }
        return false;
    };
    if (any({"cake", "pumpkin_pie"})) return 1.0f;
    if (any({"baked_potato", "bread", "cookie", "hay_block", "brown_mushroom_block", "red_mushroom_block", "mushroom_stem", "nether_wart_block", "warped_wart_block",
             "flowering_azalea", "pitcher_plant", "torchflower"})) return 0.85f;
    if (any({"apple", "azalea", "beetroot", "big_dripleaf", "carrot", "cocoa_beans", "crimson_fungus", "warped_fungus", "crimson_roots", "warped_roots", "fern", "large_fern",
             "lily_pad", "melon", "moss_block", "brown_mushroom", "red_mushroom", "nether_wart", "potato", "pumpkin", "carved_pumpkin", "sea_pickle", "shroomlight",
             "spore_blossom", "wheat", "dandelion", "poppy", "blue_orchid", "allium", "azure_bluet", "red_tulip", "orange_tulip", "white_tulip", "pink_tulip", "oxeye_daisy",
             "cornflower", "lily_of_the_valley", "wither_rose", "sunflower", "lilac", "rose_bush", "peony"})) return 0.65f;
    if (any({"cactus", "dried_kelp_block", "flowering_azalea_leaves", "glow_lichen", "melon_slice", "nether_sprouts", "sugar_cane", "tall_grass", "twisting_vines", "vine",
             "weeping_vines"})) return 0.5f;
    if (item.ends_with("_leaves") || item.ends_with("_sapling") || item.ends_with("_seeds") ||
        any({"dried_kelp", "glow_berries", "sweet_berries", "short_grass", "hanging_roots", "kelp", "mangrove_propagule", "mangrove_roots", "moss_carpet", "pink_petals",
             "seagrass", "small_dripleaf"})) return 0.3f;
    return 0.0f;
}

}  // namespace

// The block of another kind with every property this one has kept (a copper stair stays the stair it was).
Block GameSession::sameShape(Block from, Block to) const {
    for (const BlockProperty& property : registry_->type(from).properties) to = registry_->with(to, property.name, registry_->get(from, property.name));
    return to;
}

void GameSession::useUpOne(ItemStack& stack) {
    if (creative()) return;
    stack.shrink(1);
    if (stack.isEmpty()) stack = ItemStack();
}

void GameSession::wearTool(ItemStack& tool, int amount) {
    if (creative() || tool.maxDamage() <= 0) return;
    tool.damage += amount;
    if (tool.damage < tool.maxDamage()) return;
    spawnEatingCrumbs(tool.type(), 5);  // (LivingEntity.breakItem: bits of the broken thing)
    playWorldSound("entity.item.break", SoundSource::Players, 0.8f, 0.8f + 0.4f * randomFloat());
    tool = ItemStack();
}

// Block.popResource: the item jumps out about where the block is.
void GameSession::popItem(const char* name, int count, int x, int y, int z) {
    const auto item = itemRegistry().find(name);
    if (!item || count <= 0) return;
    itemEntities_.spawn(ItemStack(*item, count), x + 0.25 + randomFloat() * 0.5, y + 0.25 + randomFloat() * 0.5, z + 0.25 + randomFloat() * 0.5, randomFloat() * 0.2 - 0.1,
                        0.2, randomFloat() * 0.2 - 0.1, 10, randomFloat() * 6.2831855f);
}

bool GameSession::useItemOnBlock(ItemStack& stack, const BlockHit& hit) {
    const int x = hit.x, y = hit.y, z = hit.z;
    const Block clicked = renderer_.level().block(x, y, z);
    const std::string block = registry_->type(clicked).name;
    const std::string item = stack.isEmpty() ? std::string() : stack.type().name;
    const std::array<double, 3> where = {x + 0.5, y + 0.5, z + 0.5};
    const bool handFree = !(player_.sneaking && !stack.isEmpty());  // (sneaking with something in hand leaves the block alone)
    const auto sound = [&](const char* event) { playWorldSound(event, SoundSource::Blocks, 1.0f, 1.0f, &where); };
    const bool clearAbove = registry_->isAir(renderer_.level().block(x, y + 1, z));
    (void)handFree;
    (void)sound;
    (void)clearAbove;
    // ShovelItem.useOn: grass and dirt with nothing on them are trodden into a path, and a lit campfire is put out.
    if (item.ends_with("_shovel") && hit.face != kDown) {
        const bool soil = block == "grass_block" || block == "dirt" || block == "coarse_dirt" || block == "podzol" || block == "mycelium" || block == "rooted_dirt";
        if (soil && clearAbove) {
            if (const auto path = registry_->find("dirt_path")) {
                setBlock(x, y, z, *path);
                sound("item.shovel.flatten");
                wearTool(stack, 1);
                return true;
            }
        }
        if (block.ends_with("campfire") && registry_->get(clicked, "lit") == "true") {
            setBlock(x, y, z, registry_->with(clicked, "lit", "false"));
            sound("block.fire.extinguish");
            wearTool(stack, 1);
            return true;
        }
    }
    // HoeItem.useOn: farmland from grass and dirt, dirt from coarse dirt, and the hanging roots out of rooted dirt.
    if (item.ends_with("_hoe")) {
        const char* into = nullptr;
        if (hit.face != kDown && clearAbove) {
            if (block == "grass_block" || block == "dirt" || block == "dirt_path") into = "farmland";
            if (block == "coarse_dirt") into = "dirt";
        }
        if (block == "rooted_dirt") into = "dirt";
        if (into != nullptr) {
            if (const auto tilled = registry_->find(into)) {
                setBlock(x, y, z, *tilled);
                if (block == "rooted_dirt") popItem("hanging_roots", 1, x, y + 1, z);
                sound("item.hoe.till");
                wearTool(stack, 1);
                return true;
            }
        }
    }
    // HoneycombItem.useOn: waxing copper keeps it from weathering further.
    if (item == "honeycomb" && block.find("copper") != std::string::npos && !block.starts_with("waxed_")) {
        if (const auto waxed = registry_->find("waxed_" + block)) {
            setBlock(x, y, z, sameShape(clicked, *waxed));
            sparkleFaces("wax_on", x, y, z);
            sound("item.honeycomb.wax_on");
            useUpOne(stack);
            return true;
        }
    }
    // AxeItem.useOn on copper: the wax comes off first, then a stage of the weathering.
    if (item.ends_with("_axe") && block.find("copper") != std::string::npos) {
        std::string into;
        const bool waxed = block.starts_with("waxed_");
        if (waxed) {
            into = block.substr(6);
        } else {
            for (const auto& [from, to] : {std::pair{"oxidized_", "weathered_"}, std::pair{"weathered_", "exposed_"}, std::pair{"exposed_", ""}}) {
                if (!block.starts_with(from)) continue;
                into = to + block.substr(std::string(from).size());
                if (into == "copper") into = "copper_block";
                break;
            }
        }
        if (!into.empty()) {
            if (const auto next = registry_->find(into)) {
                setBlock(x, y, z, sameShape(clicked, *next));
                sparkleFaces(waxed ? "wax_off" : "scrape", x, y, z);
                sound(waxed ? "item.axe.wax_off" : "item.axe.scrape");
                wearTool(stack, 1);
                return true;
            }
        }
    }
    // CakeBlock: a slice by hand, the whole of it gone after the seventh.
    if (block == "cake" && handFree && (creative() || vitals_.food < 20)) {
        vitals_.food = std::min(20, vitals_.food + 2);
        vitals_.saturation = std::min(vitals_.saturation + 0.4f, static_cast<float>(vitals_.food));
        const int bites = std::atoi(std::string(registry_->get(clicked, "bites")).c_str());
        setBlock(x, y, z, bites < 6 ? registry_->with(clicked, "bites", std::to_string(bites + 1)) : Block::Air);
        return true;
    }
    // FlowerPotBlock: a plant goes into an empty pot, and comes out again to a free hand.
    if (block == "flower_pot" && handFree && !item.empty()) {
        const std::string potted = "potted_" + item + (item.ends_with("azalea") ? "_bush" : "");
        if (const auto full = registry_->find(potted)) {
            setBlock(x, y, z, *full);
            useUpOne(stack);
            return true;
        }
    }
    if (block.starts_with("potted_") && handFree) {
        std::string plant = block.substr(7);
        if (plant.ends_with("azalea_bush")) plant.resize(plant.size() - 5);
        if (const auto pot = registry_->find("flower_pot")) {
            setBlock(x, y, z, *pot);
            popItem(plant.c_str(), 1, x, y, z);
            return true;
        }
    }
    // SweetBerryBushBlock and CaveVines.use: ripe berries are picked by hand.
    if (block == "sweet_berry_bush" && handFree && item != "bone_meal") {
        const int age = std::atoi(std::string(registry_->get(clicked, "age")).c_str());
        if (age >= 2) {
            popItem("sweet_berries", 1 + randomInt(2) + (age == 3 ? 1 : 0), x, y, z);
            setBlock(x, y, z, registry_->with(clicked, "age", "1"));
            sound("block.sweet_berry_bush.pick_berries");
            return true;
        }
    }
    if (block.starts_with("cave_vines") && handFree && registry_->get(clicked, "berries") == "true") {
        popItem("glow_berries", 1, x, y, z);
        setBlock(x, y, z, registry_->with(clicked, "berries", "false"));
        sound("block.cave_vines.pick_berries");
        return true;
    }
    // PumpkinBlock.useItemOn: shears carve a face toward the player and shake out the seeds.
    if (block == "pumpkin" && item == "shears") {
        if (const auto carved = registry_->find("carved_pumpkin")) {
            const float turn = player_.yaw * 3.14159265f / 180.0f;
            const float lookX = -std::sin(turn), lookZ = std::cos(turn);
            const char* facing = std::abs(lookX) > std::abs(lookZ) ? (lookX > 0.0f ? "west" : "east") : (lookZ > 0.0f ? "north" : "south");
            setBlock(x, y, z, registry_->with(*carved, "facing", facing));
            popItem("pumpkin_seeds", 4, x, y, z);
            sound("block.pumpkin.carve");
            wearTool(stack, 1);
            return true;
        }
    }
    // AbstractCandleBlock.useItemOn: a free hand snuffs a lit candle.
    if ((block.ends_with("candle") || block.ends_with("candle_cake")) && item.empty() && registry_->get(clicked, "lit") == "true") {
        setBlock(x, y, z, registry_->with(clicked, "lit", "false"));
        particles_.spawnNamed("smoke", x + 0.5, y + 0.6, z + 0.5, 0.0, 0.1, 0.0);
        sound("block.candle.extinguish");
        return true;
    }
    // BoneMealItem.useOn: the same growth a dispenser gets, from the hand.
    if (item == "bone_meal" && physics_ != nullptr && physics_->boneMeal(x, y, z)) {
        growthParticles(x, y, z, 15);
        sound("item.bone_meal.use");
        useUpOne(stack);
        return true;
    }
    // ComposterBlock: plants go in, each with its own chance of adding a layer; a full one gives bone meal.
    if (block == "composter" && handFree) {
        const int level = std::atoi(std::string(registry_->get(clicked, "level")).c_str());
        if (level == 8) {
            popItem("bone_meal", 1, x, y + 1, z);
            setBlock(x, y, z, registry_->with(clicked, "level", "0"));
            sound("block.composter.empty");
            return true;
        }
        const float chance = compostChance(item);
        if (chance > 0.0f && level < 7) {
            const bool added = level == 0 || randomFloat() < chance;
            // (The game waits a second before a seventh layer is ready to take out; here it is ready at once.)
            if (added) setBlock(x, y, z, registry_->with(clicked, "level", std::to_string(level + 1 == 7 ? 8 : level + 1)));
            sound(added ? "block.composter.fill_success" : "block.composter.fill");
            for (int i = 0; i < 10; ++i) {  // (ComposterBlock.handleFill)
                particles_.spawnNamed("composter", x + 0.13125 + 0.7375 * randomFloat(), y + 0.125 * (level + 1) + 0.04 + randomFloat() * 0.8,
                                      z + 0.13125 + 0.7375 * randomFloat(), gaussian() * 0.02, gaussian() * 0.02, gaussian() * 0.02);
            }
            useUpOne(stack);
            return true;
        }
    }
    return false;
}

// ParticleUtils.spawnParticlesOnBlockFaces: three to five on each face of the block, drifting.
void GameSession::sparkleFaces(const char* particle, int x, int y, int z) {
    for (int face = 0; face < 6; ++face) {
        const int axis = face / 2, side = face % 2 == 0 ? -1 : 1;
        for (int i = 0; i < 3 + randomInt(3); ++i) {
            double at[3] = {x + static_cast<double>(randomFloat()), y + static_cast<double>(randomFloat()), z + static_cast<double>(randomFloat())};
            at[axis] = (axis == 0 ? x : axis == 1 ? y : z) + 0.5 + 0.55 * side;
            particles_.spawnNamed(particle, at[0], at[1], at[2], randomFloat() - 0.5, randomFloat() - 0.5, randomFloat() - 0.5);
        }
    }
}

// BoneMealItem.addGrowthParticles: green sparks over what grew, spread wide over grass.
void GameSession::growthParticles(int x, int y, int z, int count) {
    const Block block = renderer_.level().block(x, y, z);
    const std::string& name = registry_->type(block).name;
    const bool wide = name == "grass_block" || name == "water";
    for (int i = 0; i < (wide ? count * 3 : count); ++i) {
        const double spread = wide ? 3.0 : 0.5;
        particles_.spawnNamed("happy_villager", x + 0.5 + (randomFloat() * 2.0 - 1.0) * spread, y + (wide ? 1.0 : static_cast<double>(randomFloat())),
                              z + 0.5 + (randomFloat() * 2.0 - 1.0) * spread, gaussian() * 0.02, gaussian() * 0.02, gaussian() * 0.02);
    }
}

}  // namespace falcon
