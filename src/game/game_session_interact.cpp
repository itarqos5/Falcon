// What an item in the hand, or the hand itself, does to the block clicked: the useOn and useItemOn methods of the 26.3 tools and blocks.

#include "falcon/game/game_session.hpp"

#include "falcon/world/block_render.hpp"
#include "falcon/world/block_support.hpp"
#include "falcon/world/mod_world.hpp"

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
    if (any({"baked_potato", "bread", "cookie", "hay_block", "brown_mushroom_block", "red_mushroom_block", "nether_wart_block", "warped_wart_block",
             "flowering_azalea", "pitcher_plant", "torchflower", "straw_bed"})) return 0.85f;
    if (any({"apple", "azalea", "beetroot", "big_dripleaf", "carrot", "cocoa_beans", "crimson_fungus", "warped_fungus", "crimson_roots", "warped_roots", "fern", "large_fern",
             "lily_pad", "melon", "moss_block", "brown_mushroom", "red_mushroom", "nether_wart", "potato", "pumpkin", "carved_pumpkin", "sea_pickle", "shroomlight",
             "spore_blossom", "wheat", "dandelion", "poppy", "blue_orchid", "allium", "azure_bluet", "red_tulip", "orange_tulip", "white_tulip", "pink_tulip", "oxeye_daisy",
             "cornflower", "lily_of_the_valley", "wither_rose", "sunflower", "lilac", "rose_bush", "peony", "mushroom_stem", "closed_eyeblossom", "open_eyeblossom", "pale_moss_block", "shelf_mushroom"})) return 0.65f;
    if (any({"cactus", "dried_kelp_block", "flowering_azalea_leaves", "glow_lichen", "melon_slice", "nether_sprouts", "sugar_cane", "tall_grass", "twisting_vines", "vine",
             "weeping_vines"})) return 0.5f;
    if (item.ends_with("_leaves") || item.ends_with("_sapling") || item.ends_with("_seeds") ||
        any({"dried_kelp", "glow_berries", "sweet_berries", "short_grass", "hanging_roots", "kelp", "mangrove_propagule", "mangrove_roots", "moss_carpet", "pink_petals",
             "seagrass", "small_dripleaf", "bush", "cactus_flower", "firefly_bush", "leaf_litter", "pale_hanging_moss", "pale_moss_carpet", "pitcher_pod", "red_shrub", "short_dry_grass", "tall_dry_grass", "wildflowers"})) return 0.3f;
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
    // ItemStack.hurtAndBreak: every point of wear is first run through unbreaking (EnchantmentHelper.processDurabilityChange, the
    // item_damage remove_binomial), so a point it saves is not taken. Armour, shields and the tools used on blocks all wear this way.
    int points = 0;
    for (int i = 0; i < amount; ++i) points += wearSkipped(tool) ? 0 : 1;
    if (points == 0) return;
    tool.damage += points;
    if (tool.damage < tool.maxDamage()) return;
    breakItem(tool.type());
    tool = ItemStack();
}

// Block.popResource: the item jumps out about where the block is.
void GameSession::popItem(const char* name, int count, int x, int y, int z) {
    const auto item = itemRegistry().find(name);
    if (!item || count <= 0) return;
    itemEntities_.spawn(ItemStack(*item, count), x + 0.25 + randomFloat() * 0.5, y + 0.25 + randomFloat() * 0.5, z + 0.25 + randomFloat() * 0.5, randomFloat() * 0.2 - 0.1,
                        0.2, randomFloat() * 0.2 - 0.1, 10, randomFloat() * 6.2831855f);
}

bool GameSession::growWaterPlant(const BlockHit& hit) {
    static constexpr const char* kColours[] = {"tube", "brain", "bubble", "fire", "horn"};
    static constexpr const char* kHorizontal[] = {"north", "east", "south", "west"};
    const std::array<int, 3> from = hit.placePosition();
    const auto at = [this](int x, int y, int z) { return renderer_.level().block(x, y, z); };
    const auto source = [&](int x, int y, int z) {
        const Block b = at(x, y, z);
        return registry_->type(b).name == "water" && registry_->get(b, "level") == "0";
    };
    if (!source(from[0], from[1], from[2])) return false;
    const char* clickedSide = hit.face == kEast ? "east" : hit.face == kWest ? "west" : hit.face == kSouth ? "south" : hit.face == kNorth ? "north" : nullptr;

    for (int j = 0; j < 128; ++j) {
        std::array<int, 3> pos = from;
        bool blocked = false;
        for (int i = 0; i < j / 16 && !blocked; ++i) {
            pos[0] += randomInt(3) - 1;
            const int up = randomInt(3) - 1;
            pos[1] += up * randomInt(3) / 2;
            pos[2] += randomInt(3) - 1;
            const Block there = at(pos[0], pos[1], pos[2]);
            blocked = !registry_->isAir(there) && support_->isSupport(there);
        }
        if (blocked) continue;

        std::string grows = "seagrass";
        bool wall = false;
        std::string biome;
        if (modWorld().biomeAt(pos[0], pos[1], pos[2], biome) && biome.substr(biome.find(':') + 1) == "warm_ocean") {  // (produces_corals_from_bonemeal)
            if (j == 0 && clickedSide != nullptr) {  // (the wall fan faces out of the side that was clicked)
                grows = std::string(kColours[randomInt(5)]) + "_coral_wall_fan[facing=" + clickedSide + "]";
                wall = true;
            } else if (randomInt(4) == 0) {  // (underwater_bonemeals: seagrass, the corals and fans, the wall fans)
                const int pick = randomInt(16);
                if (pick >= 11) {
                    grows = std::string(kColours[pick - 11]) + "_coral_wall_fan[facing=north]";
                    wall = true;
                } else if (pick >= 6) {
                    grows = std::string(kColours[pick - 6]) + "_coral_fan";
                } else if (pick >= 1) {
                    grows = std::string(kColours[pick - 1]) + "_coral";
                }
            }
        }
        std::optional<Block> state = registry_->parse(grows);
        if (!state) continue;
        bool stands = support_->canSurvive(*state, pos[0], pos[1], pos[2], at);
        for (int d = 0; wall && !stands && d < 4; ++d) {
            state = registry_->with(*state, "facing", kHorizontal[randomInt(4)]);
            stands = support_->canSurvive(*state, pos[0], pos[1], pos[2], at);
        }
        if (!stands) continue;
        if (source(pos[0], pos[1], pos[2])) {
            setBlock(pos[0], pos[1], pos[2], *state);
        } else if (registry_->type(at(pos[0], pos[1], pos[2])).name == "seagrass" && source(pos[0], pos[1] + 1, pos[2]) && randomInt(10) == 0) {
            // (SeagrassBlock.performBonemeal: it grows tall)
            const auto lower = registry_->parse("tall_seagrass[half=lower]"), upper = registry_->parse("tall_seagrass[half=upper]");
            if (lower && upper) {
                setBlock(pos[0], pos[1], pos[2], *lower);
                setBlock(pos[0], pos[1] + 1, pos[2], *upper);
            }
        }
    }
    growthParticles(from[0], from[1], from[2], 15);
    return true;
}

bool GameSession::useItemOnBlock(ItemStack& stack, const BlockHit& hit) {
    const int x = hit.x, y = hit.y, z = hit.z;
    const Block clicked = renderer_.level().block(x, y, z);
    const std::string block = registry_->type(clicked).name;
    const std::string item = stack.isEmpty() ? std::string() : stack.type().name;
    const std::array<double, 3> where = {x + 0.5, y + 0.5, z + 0.5};
    const bool handFree = !(player_.sneaking && !stack.isEmpty());  // (sneaking with something in hand leaves the block alone)
    const bool mayBuild = info_.gameType != 2;  // (ItemStack.useOn does nothing for an adventure player; the block's own answers still come)
    const auto sound = [&](const char* event) { playWorldSound(event, SoundSource::Blocks, 1.0f, 1.0f, &where); };
    const bool clearAbove = registry_->isAir(renderer_.level().block(x, y + 1, z));
    (void)handFree;
    (void)sound;
    (void)clearAbove;
    if (handFree && block.ends_with("_fence") && useFenceKnot(x, y, z)) return true;
    // ShovelItem.useOn: grass and dirt with nothing on them are trodden into a path, and a lit campfire is put out.
    if (mayBuild && item.ends_with("_shovel") && hit.face != kDown) {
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
    if (mayBuild && item.ends_with("_hoe")) {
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
    // PotionItem.useOn: a water bottle soaks dirt into mud (not from underneath), and the empty bottle stays.
    if (mayBuild && item == "potion" && stack.potion.type == "water" && hit.face != kDown && (block == "dirt" || block == "coarse_dirt" || block == "rooted_dirt")) {
        if (const auto mud = registry_->find("mud")) {
            setBlock(x, y, z, *mud);
            sound("entity.generic.splash");
            sound("item.bottle.empty");
            for (int i = 0; i < 5; ++i) particles_.spawnNamed("splash", x + randomFloat(), y + 1.0, z + randomFloat(), 0.0, 1.0, 0.0);
            if (const auto bottle = itemRegistry().find("glass_bottle"); bottle && !creative()) stack = ItemStack(*bottle, 1);
            return true;
        }
    }
    // BeehiveBlock.useItemOn: a full hive gives three honeycombs to shears, or a bottle of honey to a glass bottle, and starts over.
    if ((block == "beehive" || block == "bee_nest") && registry_->get(clicked, "honey_level") == "5" && (item == "shears" || item == "glass_bottle")) {
        if (item == "shears") {
            popItem("honeycomb", 3, x, y, z);
            sound("block.beehive.shear");
            wearTool(stack, 1);
        } else if (const auto honey = itemRegistry().find("honey_bottle")) {
            ItemStack bottle(*honey, 1);
            sound("item.bottle.fill");
            if (!creative()) {
                if (stack.count <= 1) {
                    stack = bottle;
                } else {
                    stack.shrink(1);
                    if (!inventory_.add(bottle)) dropFromPlayer(bottle);
                }
            }
        }
        setBlock(x, y, z, registry_->with(clicked, "honey_level", "0"));
        if (!smokedFromBelow({x, y, z})) releaseBees({x, y, z}, true);  // (without smoke the bees are not having it)
        return true;
    }
    // HoneycombItem.useOn: waxing copper keeps it from weathering further.
    if (mayBuild && item == "honeycomb" && waxCopper(x, y, z)) {
        useUpOne(stack);
        return true;
    }
    // AxeItem.useOn on copper: the wax comes off first, then a stage of the weathering.
    // (the lightning rod is scraped like the copper: axe.json has exposed_lightning_rod -> lightning_rod and so on)
    if (mayBuild && item.ends_with("_axe") && (block.find("copper") != std::string::npos || block.find("lightning_rod") != std::string::npos)) {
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
    // WeatheringCopperGolemStatueBlock.useItemOn: an axe on an unweathered statue takes it apart. The golem comes out where the statue stood, turned the
    // way its facing says (CopperGolemStatueBlockEntity.removeStatue: the spawn sound), the axe takes a point of durability, and the statue is gone.
    // The waxed statue is not this block, and the weathered ones are scraped above.
    if (block == "copper_golem_statue" && item.ends_with("_axe")) {
        static constexpr float kFacingYaw[] = {0.0f, 90.0f, 180.0f, 270.0f};  // south, west, north, east: Direction.toYRot
        const std::string_view facing = registry_->get(clicked, "facing");
        const int quarter = facing == "west" ? 1 : facing == "north" ? 2 : facing == "east" ? 3 : 0;
        if (mobSim_ != nullptr) {
            if (Mob* golem = mobSim_->spawn("copper_golem", x + 0.5, y, z + 0.5); golem != nullptr) {  // (EntityType.create: not persistent)
                golem->yaw = golem->yawo = golem->headYaw = kFacingYaw[quarter];
                setBlock(x, y, z, Block::Air);
                wearTool(stack, 1);
                const std::array<double, 3> at = {x + 0.5, y + 0.5, z + 0.5};
                playWorldSound("entity.copper_golem.spawn", SoundSource::Neutral, 1.0f, 1.0f, &at);
                return true;
            }
        }
    }
    // CopperGolemStatueBlock.useItemOn: any click turns the statue to its next pose (STANDING, SITTING, RUNNING, STAR, then STANDING again),
    // with the golem's own sound. An axe is left to the scraping above (the game passes it on with PASS).
    if (block.ends_with("copper_golem_statue") && !item.ends_with("_axe")) {
        static constexpr const char* kPoses[] = {"standing", "sitting", "running", "star"};
        const std::string_view pose = registry_->get(clicked, "pose");
        const char* next = kPoses[0];
        for (int i = 0; i < 4; ++i) {
            if (pose == kPoses[i]) next = kPoses[(i + 1) % 4];
        }
        setBlock(x, y, z, registry_->with(clicked, "pose", next));
        sound("entity.copper_golem_become_statue");
        return true;
    }
    lightRedstoneOre(x, y, z);  // (and the click goes on: a block can still be put against it)
    if (handFree && teleportDragonEgg(x, y, z)) return true;
    if (useRespawnAnchor(stack, hit)) return true;
    if (washInCauldron(stack, hit)) return true;
    if (handFree && useShelf(stack, hit)) return true;
    if (handFree && useShelfBlock(stack, hit)) return true;
    if (handFree && usePot(stack, hit)) return true;
    if (handFree && useCampfire(stack, hit)) {
        addStat("custom/interact_with_campfire");
        return true;
    }
    // BellBlock.useWithoutItem: a hand on the side of the bell rings it (the top of a standing one and the posts do not).
    if (block == "bell" && handFree && hit.face != kDown && hit.face != kUp) {
        playWorldSound("block.bell.use", SoundSource::Blocks, 2.0f, 1.0f, &where);
        if (!remote_) ringBell(x, y, z, hit.face);  // (a server's bell swings on the server: its own ring and resonance come with the server's)
        addStat("custom/bell_ring");
        return true;
    }
    // CakeBlock.useItemOn: a candle stuck into a cake nobody has cut yet.
    if (block == "cake" && handFree && (item == "candle" || item.ends_with("_candle")) && registry_->get(clicked, "bites") == "0") {
        if (const auto topped = registry_->find(item + "_cake")) {
            setBlock(x, y, z, *topped);
            useUpOne(stack);
            sound("block.cake.add_candle");
            return true;
        }
    }
    // CandleCakeBlock: eating takes the first slice, and the candle drops off.
    if (block.ends_with("candle_cake") && handFree && (creative() || vitals_.food < 20)) {
        if (const auto cake = registry_->find("cake")) {
            vitals_.food = std::min(20, vitals_.food + 2);
            vitals_.saturation = std::min(vitals_.saturation + 0.4f, static_cast<float>(vitals_.food));
            setBlock(x, y, z, registry_->with(*cake, "bites", "1"));
            addStat("custom/eat_cake_slice");
            popItem(block.substr(0, block.size() - 5).c_str(), 1, x, y, z);
            return true;
        }
    }
    // CakeBlock: a slice by hand, the whole of it gone after the seventh.
    if (block == "cake" && handFree && (creative() || vitals_.food < 20)) {
        vitals_.food = std::min(20, vitals_.food + 2);
        vitals_.saturation = std::min(vitals_.saturation + 0.4f, static_cast<float>(vitals_.food));
        addStat("custom/eat_cake_slice");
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
            addStat("custom/pot_flower");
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
    // GrowingPlantHeadBlock.useItemOn: shears trim the tip of kelp or a hanging vine, which then grows no further.
    if (item == "shears" && (block == "kelp" || block == "weeping_vines" || block == "twisting_vines" || block == "cave_vines") && registry_->get(clicked, "age") != "25") {
        setBlock(x, y, z, registry_->with(clicked, "age", "25"));
        sound("block.growing_plant.crop");
        wearTool(stack, 1);
        return true;
    }
    // AbstractCandleBlock.useItemOn: a free hand snuffs a lit candle.
    if (mayBuild && (block.ends_with("candle") || block.ends_with("candle_cake")) && item.empty() && registry_->get(clicked, "lit") == "true") {
        setBlock(x, y, z, registry_->with(clicked, "lit", "false"));
        particles_.spawnNamed("smoke", x + 0.5, y + 0.6, z + 0.5, 0.0, 0.1, 0.0);
        sound("block.candle.extinguish");
        return true;
    }
    // BoneMealItem.useOn: the same growth a dispenser gets, from the hand.
    if (mayBuild && item == "bone_meal" && physics_ != nullptr && physics_->boneMeal(x, y, z)) {
        growthParticles(x, y, z, 15);
        sound("item.bone_meal.use");
        useUpOne(stack);
        return true;
    }
    // BoneMealItem.growWaterPlant: against a sturdy face with a full water source beyond it, 128 tries scatter seagrass; in a warm ocean corals too.
    if (mayBuild && item == "bone_meal" && support_ != nullptr && support_->isSupport(clicked) && growWaterPlant(hit)) {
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
        if (compostInto(x, y, z, item)) {
            useUpOne(stack);
            return true;
        }
    }
    return false;
}

// ComposterBlock.addItem: one of `item` goes in, and may add a layer. False (nothing is used) for what does not compost or a full composter.
bool GameSession::compostInto(int x, int y, int z, const std::string& item) {
    const Block composter = renderer_.level().block(x, y, z);
    const int level = std::atoi(std::string(registry_->get(composter, "level")).c_str());
    const float chance = compostChance(item);
    if (chance <= 0.0f || level >= 7) return false;
    const bool added = level == 0 || randomFloat() < chance;
    if (added) setBlock(x, y, z, registry_->with(composter, "level", std::to_string(level + 1)));  // (the seventh turns ready a second on)
    const std::array<double, 3> where = {x + 0.5, y + 0.5, z + 0.5};
    playWorldSound(added ? "block.composter.fill_success" : "block.composter.fill", SoundSource::Blocks, 1.0f, 1.0f, &where);
    for (int i = 0; i < 10; ++i) {  // (ComposterBlock.handleFill)
        particles_.spawnNamed("composter", x + 0.13125 + 0.7375 * randomFloat(), y + 0.125 * (level + 1) + 0.04 + randomFloat() * 0.8,
                              z + 0.13125 + 0.7375 * randomFloat(), gaussian() * 0.02, gaussian() * 0.02, gaussian() * 0.02);
    }
    return true;
}

// ParticleUtils.spawnParticlesOnBlockFaces: three to five on each face of the block, drifting.
// HoneycombItem.getWaxed: the waxed copy of the copper block at a cell, with its sparkle and sound (a hand's and a dispenser's).
bool GameSession::waxCopper(int x, int y, int z) {
    const Block at = renderer_.level().block(x, y, z);
    const std::string& name = registry_->type(at).name;
    // (the lightning rod is copper too, though its name does not say so: honeycomb.json waxes it and its two weathered stages)
    const bool copperLike = name.find("copper") != std::string::npos || name.find("lightning_rod") != std::string::npos;
    if (!copperLike || name.starts_with("waxed_")) return false;
    const auto waxed = registry_->find("waxed_" + name);
    if (!waxed) return false;
    setBlock(x, y, z, sameShape(at, *waxed));
    sparkleFaces("wax_on", x, y, z);
    const std::array<double, 3> where = {x + 0.5, y + 0.5, z + 0.5};
    playWorldSound("item.honeycomb.wax_on", SoundSource::Blocks, 1.0f, 1.0f, &where);
    return true;
}

void GameSession::sparkleFaces(const char* particle, int x, int y, int z, int first, int spread) {
    for (int face = 0; face < 6; ++face) {
        const int axis = face / 2, side = face % 2 == 0 ? -1 : 1;
        for (int i = 0; i < first + randomInt(spread); ++i) {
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

namespace {

// The raiders of a raid (data/minecraft/tags/entity_type/raiders.json, EntityTypeTags.RAIDERS).
bool isRaiderSpecies(std::string_view id) {
    return id == "evoker" || id == "pillager" || id == "ravager" || id == "vindicator" || id == "illusioner" || id == "witch";
}

// BellBlockEntity.isRaiderWithinRange / areRaidersNearby: a living raider closer than `radius` to the centre of the bell (in all three dimensions).
bool raiderNear(const Mob& m, double cx, double cy, double cz, double radius) {
    if (m.dead() || !isRaiderSpecies(m.species->id)) return false;
    const double dx = m.x - cx, dy = m.y - cy, dz = m.z - cz;
    return dx * dx + dy * dy + dz * dz < radius * radius;
}

}  // namespace

// BellBlockEntity.triggerEvent(1): a ring starts the swing from nothing, and a resonance that is running starts counting over.
void GameSession::ringBell(int x, int y, int z, int face) {
    auto bell = std::find_if(bells_.begin(), bells_.end(), [&](const BellRing& b) { return b.x == x && b.y == y && b.z == z; });
    if (bell == bells_.end()) {
        BellRing fresh;
        fresh.x = x;
        fresh.y = y;
        fresh.z = z;
        bells_.push_back(fresh);
        bell = bells_.end() - 1;
    }
    bell->face = face;  // (BellBlockEntity.onHit: the side struck sets clickDirection, which the swing leans away from)
    bell->shaking = true;
    bell->ticks = 0;
    bell->resonationTicks = 0;
}

// BellBlockEntity.tick (serverTick): the swing counts up for 50 ticks. From the fifth tick, with a raider within 32 blocks and no resonance yet, the bell
// resonates (block.bell.resonate), and after 40 ticks of it the raiders within 48 blocks glow for 60 ticks. The game takes the raiders it hears from a
// list made when the bell is rung; this looks at the mobs each tick, which is the same while the raiders stand still.
void GameSession::tickBells() {
    if (bells_.empty() || !mobSim_) return;
    for (BellRing& bell : bells_) {
        if (bell.shaking) bell.ticks++;
        if (bell.ticks >= 50) {
            bell.shaking = false;
            bell.ticks = 0;
        }
        const double cx = bell.x + 0.5, cy = bell.y + 0.5, cz = bell.z + 0.5;
        if (bell.ticks >= 5 && bell.resonationTicks == 0) {
            const auto& mobs = mobSim_->mobs();
            const bool heard = std::any_of(mobs.begin(), mobs.end(), [&](const Mob& m) { return raiderNear(m, cx, cy, cz, 32.0); });
            if (heard) {
                bell.resonating = true;
                const std::array<double, 3> where = {cx, cy, cz};
                playWorldSound("block.bell.resonate", SoundSource::Blocks, 1.0f, 1.0f, &where);
            }
        }
        if (bell.resonating) {
            if (bell.resonationTicks < 40) {
                bell.resonationTicks++;
            } else {
                std::vector<int> glowing;  // (Mob.addEffect changes the list it reads, so the raiders are gathered first)
                for (const Mob& m : mobSim_->mobs()) {
                    if (raiderNear(m, cx, cy, cz, 48.0)) glowing.push_back(m.id);
                }
                for (const int id : glowing) mobSim_->addEffect(id, "glowing", 60, 0);
                bell.resonating = false;
            }
        }
    }
    std::erase_if(bells_, [](const BellRing& b) { return !b.shaking && !b.resonating; });
}

// BellBlockEntity.clientTick: a bell rung on a server swings for 50 ticks on the client too. The resonance and the glow are the server's own
// (tickBells is not run here), so only the count goes on.
void GameSession::tickRemoteBellSwings() {
    for (BellRing& bell : bells_) {
        if (!bell.shaking) continue;
        if (++bell.ticks >= 50) {
            bell.shaking = false;
            bell.ticks = 0;
        }
    }
    std::erase_if(bells_, [](const BellRing& b) { return !b.shaking && !b.resonating; });
}

}  // namespace falcon
