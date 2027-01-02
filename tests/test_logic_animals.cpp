// The animals (world/breeding.hpp and the animals of world/mob.cpp): the game's love, age, growth, partner and tame rules on their own, the foods read
// from the game's item tags, and a pair of cows that is fed until there is a baby between them, which is sheared, dyed, tamed and saved. (The food tags
// need the game's data; without it the built-in table is checked against items a test registry has.)
#include "test_logic.hpp"

#include "falcon/assets/asset_locator.hpp"
#include "falcon/world/block_registry.hpp"
#include "falcon/world/breeding.hpp"
#include "falcon/world/chunk.hpp"
#include "falcon/world/item_registry.hpp"
#include "falcon/world/mob.hpp"

#include <cmath>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

using namespace falcon;

namespace {

// Chunks -1..1 of stone with the ground at y = -1 and air above (an animal stands in the cells at y = 0).
Level flatWorld(Block stone) {
    Level level;
    for (int cz = -1; cz <= 1; ++cz) {
        for (int cx = -1; cx <= 1; ++cx) {
            auto chunk = std::make_shared<Chunk>();
            for (int s = 0; s < 4; ++s) chunk->sections[static_cast<std::size_t>(s)] = uniformSection(stone);  // y -64 to -1
            level.putChunk({cx, cz}, chunk);
        }
    }
    return level;
}

MobTick calmTick(const Level& level) {
    MobTick in;
    in.level = &level;
    in.player = {0.0, 0.0, 0.0};
    in.playerEyeY = 1.62;
    in.playerTargetable = true;
    in.difficulty = 0;  // (peaceful: nothing hunts, no mobs are thrown away)
    in.dayTime = 6000;
    in.daylightBurns = false;
    in.spawnMobs = false;
    in.spawnMonsters = false;
    return in;
}

const Mob* babyOf(const Mobs& mobs) {
    for (const Mob& m : mobs.mobs()) {
        if (m.baby()) return &m;
    }
    return nullptr;
}

}  // namespace

void testAnimals() {
    // ---- the numbers and the rules, on their own ----
    LCHECK(kAnimalLoveTicks == 600);
    LCHECK(kAnimalBreedCooldown == 6000);
    LCHECK(kAnimalBabyAge == -24000);
    LCHECK(animalIsBaby(-1) && !animalIsBaby(0) && !animalIsBaby(6000));
    LCHECK(animalScale(-24000) == 0.5f && animalScale(0) == 1.0f);
    // AgeableMob.getSpeedUpSecondsWhenFeeding: a tenth of the seconds left, and nothing for a grown animal.
    LCHECK(animalGrowthPerFeeding(-24000) == 2400);
    LCHECK(animalGrowthPerFeeding(-1200) == 120);
    LCHECK(animalGrowthPerFeeding(-3) == 0);  // (under a fifth of a second, the game's whole seconds round it away)
    LCHECK(animalGrowthPerFeeding(0) == 0);
    LCHECK(animalGrowthPerFeeding(6000) == 0);
    // Animal.canFallInLove: grown, and not already in love.
    LCHECK(animalCanFallInLove(0, 0));
    LCHECK(!animalCanFallInLove(0, 1));
    LCHECK(!animalCanFallInLove(-24000, 0));
    LCHECK(!animalCanFallInLove(6000, 0));  // (the cooldown after a baby)
    LCHECK(animalCanMate(0, 5, 0, 5) && !animalCanMate(0, 5, 0, 0) && !animalCanMate(0, 5, -20, 5) && !animalCanMate(6000, 5, 0, 5));
    // The inheritance: the mean of the parents, moved a twentieth either way by the draw (so the same parents do not always give the same baby).
    LCHECK(std::abs(animalInherit(10.0f, 10.0f, 0.0f) - 9.5f) < 1.0e-5f);
    LCHECK(std::abs(animalInherit(10.0f, 10.0f, 0.5f) - 10.0f) < 1.0e-5f);
    LCHECK(std::abs(animalInherit(10.0f, 10.0f, 1.0f) - 10.5f) < 1.0e-5f);
    LCHECK(animalInherit(10.0f, 10.0f, 1.0f) <= 10.5f && animalInherit(10.0f, 10.0f, 1.0f) >= 9.5f);
    LCHECK(animalInherit(8.0f, 12.0f, 0.5f) == 10.0f);

    // ---- which species breed, and what tames them ----
    LCHECK(animalRules().size() >= 15);
    LCHECK(animalRule("cow") != nullptr && std::string(animalRule("cow")->food) == "cow_food" && animalRule("cow")->tameItem == nullptr);
    LCHECK(animalRule("mooshroom") != nullptr && std::string(animalRule("mooshroom")->food) == "cow_food");
    LCHECK(animalRule("donkey") != nullptr && std::string(animalRule("donkey")->food) == "horse_food");
    LCHECK(animalRule("wolf") != nullptr && std::string(animalRule("wolf")->tameItem) == "bone" && animalRule("wolf")->tameOneIn == 3);
    LCHECK(animalRule("cat") != nullptr && animalRule("cat")->tameIsTag && animalRule("cat")->tameOneIn == 3);
    LCHECK(animalRule("parrot") != nullptr && animalRule("parrot")->tameOneIn == 10);
    LCHECK(animalRule("horse") != nullptr && animalRule("horse")->tameByHand);
    LCHECK(animalRule("polar_bear") == nullptr);  // (the game does not let a polar bear be bred)
    LCHECK(animalRule("zombie") == nullptr);
    LCHECK(animalRule("villager") == nullptr);  // (a villager breeds by its beds, not with food)

    // ---- the dyes ----
    LCHECK(std::string(kAnimalDyes[0].name) == "white" && kAnimalDyes[0].color == 0xF9FFFE);
    LCHECK(std::string(kAnimalDyes[14].name) == "red" && kAnimalDyes[14].color == 0xB02E26);
    LCHECK(woolItemName(0) == "white_wool" && woolItemName(3) == "light_blue_wool" && woolItemName(14) == "red_wool");
    LCHECK(woolItemName(-1).empty() && woolItemName(16).empty());
    LCHECK(dyeOfItem("red_dye") == 14 && dyeOfItem("light_blue_dye") == 3 && dyeOfItem("white_dye") == 0);
    LCHECK(dyeOfItem("bone") == -1 && dyeOfItem("dye") == -1 && dyeOfItem("red_dye_ish") == -1);

    installBlockRegistry(BlockRegistry::makeMinimal());
    installItemRegistry(ItemRegistry::makeMinimal());
    {  // the foods of the built-in table, with the few items a test registry has
        AnimalFoods foods = AnimalFoods::builtIn(itemRegistry());
        const auto apple = itemRegistry().find("apple");
        LCHECK(apple.has_value());
        if (apple) {
            LCHECK(!foods.isFood("cow", *apple));  // (a cow eats wheat, which this small registry does not have)
            foods.define("cow_food", {itemId(*apple)});
            LCHECK(foods.isFood("cow", *apple));
            LCHECK(!foods.isFood("pig", *apple));
            LCHECK(foods.breeds("cow") && !foods.breeds("polar_bear") && !foods.breeds("zombie"));
            // A cat's tame item is the cat_food tag; a wolf's is the item "bone".
            foods.define("cat_food", {itemId(*apple)});
            const AnimalRule* cat = animalRule("cat");
            LCHECK(cat != nullptr && animalTameItem(*cat, foods, "apple", *apple));
            LCHECK(cat != nullptr && !animalTameItem(*cat, foods, "cod", Item::Air));  // (a cod is not what this cat_food holds)
            const AnimalRule* wolf = animalRule("wolf");
            LCHECK(wolf != nullptr && animalTameItem(*wolf, foods, "bone", *apple));   // (by name: the bone is not in the registry)
            LCHECK(wolf != nullptr && !animalTameItem(*wolf, foods, "apple", *apple));
        }
    }

    // ---- the animal itself: love, a baby, growth, wool, a taming ----
    const auto stone = blockRegistry().find("stone");
    const auto grass = blockRegistry().find("grass_block");
    const auto dirt = blockRegistry().find("dirt");
    LCHECK(stone.has_value() && grass.has_value() && dirt.has_value());
    if (!stone || !grass || !dirt) return;
    Level level = flatWorld(*stone);
    level.setBlock(0, -1, 0, *grass);
    int dropped = 0, experience = 0;
    MobsHost host;
    host.dropItem = [&dropped](ItemStack, double, double, double) { ++dropped; };
    host.addExperience = [&experience](int, double, double, double) { ++experience; };
    host.rollTable = [](const std::string& table, const MobLoot&) { return std::vector<ItemStack>(table == "shearing/sheep" || table == "entities/cow" ? 1 : 0); };
    bool grazed = false;
    host.setBlock = [&grazed](int x, int y, int z, Block b) {
        if (x == 0 && y == -1 && z == 0 && std::string(blockRegistry().type(b).name) == "dirt") grazed = true;
        return true;
    };
    {
        Mobs mobs(host, 21);
        const MobTick in = calmTick(level);
        // (the ids are taken as each one is made: the list a mob lives in is the one a second spawn may move)
        Mob* cowA = mobs.spawn("cow", 0.5, 0.0, 0.5, true);
        const int idA = cowA != nullptr ? cowA->id : 0;
        Mob* cowB = mobs.spawn("cow", 3.5, 0.0, 0.5, true);
        const int idB = cowB != nullptr ? cowB->id : 0;
        LCHECK(idA != 0 && idB != 0);
        if (idA == 0 || idB == 0) return;
        // Animal.mobInteract: the first feeding puts a grown animal in love, a second one (while it is in love) does nothing.
        LCHECK(mobs.feed(idA) == Mobs::Fed::InLove);
        LCHECK(mobs.find(idA)->love == kAnimalLoveTicks);
        LCHECK(mobs.feed(idA) == Mobs::Fed::Nothing);
        LCHECK(mobs.feed(idB) == Mobs::Fed::InLove);
        // The two walk to each other and the baby is made between them; both parents then take the five-minute cooldown.
        int born = 0;
        for (int t = 0; t < 200 && born == 0; ++t) {
            mobs.tick(in);
            if (babyOf(mobs) != nullptr) born = t;
        }
        const Mob* baby = babyOf(mobs);
        LCHECK(baby != nullptr);
        LCHECK(born < 200);
        // Both parents take the 6000-tick cooldown at the moment of the birth (spawnChildFromBreeding's setAge). The one whose age has not yet been counted
        // down this tick keeps the whole 6000; the other one has already lost its tick, as it would in the game, where aiStep runs before the goals.
        for (const int parent : {idA, idB}) {
            const int age = mobs.find(parent)->growingAge;
            LCHECK(age >= kAnimalBreedCooldown - 1 && age <= kAnimalBreedCooldown);
            LCHECK(!animalCanFallInLove(age, mobs.find(parent)->love));  // (it cannot be fed into love again for five minutes)
        }
        LCHECK(mobs.find(idA)->love == 0 && mobs.find(idB)->love == 0);
        LCHECK(experience >= kAnimalBreedXpMin && experience <= kAnimalBreedXpMax);  // (the orb the birth pays)
        if (baby != nullptr) {
            std::printf("  a calf after %d ticks: %.2f x %.2f blocks, speed %.3f, health %.1f\n", born, static_cast<double>(baby->width), static_cast<double>(baby->height),
                        static_cast<double>(baby->speedValue()), static_cast<double>(baby->healthValue()));
            LCHECK(baby->baby() && baby->growingAge == kAnimalBabyAge);
            LCHECK(std::abs(baby->width - 0.9f * 0.5f) < 1.0e-4f && std::abs(baby->height - 1.4f * 0.5f) < 1.0e-4f);  // (AgeableMob's half size)
            LCHECK(baby->health == baby->healthValue());
            LCHECK(std::abs(baby->healthValue() - 10.0f) <= 0.5f);  // (the mean of its parents, up or down a twentieth)
            LCHECK(baby->x > 0.4 && baby->x < 3.6);                  // (between the two)
            const int babyId = baby->id;
            // A baby drops nothing and pays no experience; a grown cow pays its own one to three points (its beef and leather need the game's items, which
            // this small registry has not: the section at the end of this test kills one with them).
            const int xpBeforeBaby = experience;
            LCHECK(mobs.hurt(babyId, 100.0f, 0.0, 0.0, 0.0f, true));
            LCHECK(dropped == 0 && experience == xpBeforeBaby);
            const int xpBeforeCow = experience;
            LCHECK(mobs.hurt(idA, 100.0f, 0.0, 0.0, 0.0f, true));
            LCHECK(experience > xpBeforeCow);
        }
    }
    {  // absorption takes a blow first and ends with its last point; health boost gives hearts and takes them back
        Mobs mobs(host, 32);
        const MobTick in = calmTick(level);
        Mob* cow = mobs.spawn("cow", 4.5, 0.0, 4.5, true);
        const int id = cow != nullptr ? cow->id : 0;
        LCHECK(id != 0);
        if (id == 0) return;
        const float full = mobs.find(id)->healthValue();
        mobs.addEffect(id, "health_boost", 20, 0);
        mobs.addEffect(id, "instant_health", 1, 3);
        LCHECK(mobs.find(id)->health == full + 4.0f);
        mobs.addEffect(id, "absorption", 600, 0);
        LCHECK(mobs.hurt(id, 3.0f, 0.0, 0.0, 0.0f, false, true));
        LCHECK(mobs.find(id)->health == full + 4.0f && mobs.find(id)->absorption == 1.0f);
        for (int t = 0; t < 30; ++t) mobs.tick(in);
        LCHECK(mobs.find(id)->health == full && mobs.find(id)->effectLevel("absorption") == 1);
        LCHECK(mobs.hurt(id, 2.0f, 0.0, 0.0, 0.0f, false, true));
        mobs.tick(in);
        LCHECK(mobs.find(id)->health == full - 1.0f && mobs.find(id)->effectLevel("absorption") == 0);
    }
    {  // standing in fire and on magma hurts
        const auto fire = blockRegistry().find("fire"), magma = blockRegistry().find("magma_block");
        LCHECK(fire && magma);
        if (!fire || !magma) return;
        Level hot = flatWorld(*stone);
        hot.setBlock(0, 0, 0, *fire);
        hot.setBlock(8, -1, 8, *magma);
        Mobs mobs(host, 31);
        const MobTick in = calmTick(hot);
        Mob* inFire = mobs.spawn("pig", 0.5, 0.0, 0.5, true);
        const int fireId = inFire != nullptr ? inFire->id : 0;
        Mob* onMagma = mobs.spawn("cow", 8.5, 0.0, 8.5, true);
        const int magmaId = onMagma != nullptr ? onMagma->id : 0;
        LCHECK(fireId != 0 && magmaId != 0);
        if (fireId == 0 || magmaId == 0) return;
        const float pigHealth = mobs.find(fireId)->health, cowHealth = mobs.find(magmaId)->health;
        for (int t = 0; t < 30; ++t) mobs.tick(in);
        const Mob* pigNow = mobs.find(fireId);
        const Mob* cowNow = mobs.find(magmaId);
        LCHECK(pigNow == nullptr || pigNow->health < pigHealth);
        LCHECK(cowNow == nullptr || cowNow->health < cowHealth);
    }
    {  // feeding a baby grows it: a tenth of the way it had left each time, and it is grown when the age reaches 0
        Mobs mobs(host, 22);
        const MobTick in = calmTick(level);
        Mob* pig = mobs.spawn("pig", 0.5, 0.0, 0.5, true);
        LCHECK(pig != nullptr);
        if (pig == nullptr) return;
        const int id = pig->id;
        mobs.setAge(id, kAnimalBabyAge);  // (a baby's box is half of the pig's)
        LCHECK(std::abs(mobs.find(id)->width - 0.45f) < 1.0e-4f);
        LCHECK(mobs.feed(id) == Mobs::Fed::Grown);
        LCHECK(mobs.find(id)->growingAge == kAnimalBabyAge + 2400);
        // A tenth of what is left each time, until a feeding is worth less than a whole twenty-second step of the game's own arithmetic; the last
        // few seconds are then the age counting down a tick at a time.
        for (int i = 0; i < 200 && animalGrowthPerFeeding(mobs.find(id)->growingAge) > 0; ++i) mobs.feed(id);
        for (int t = 0; t < 400 && mobs.find(id)->baby(); ++t) mobs.tick(in);
        LCHECK(!mobs.find(id)->baby() && mobs.find(id)->growingAge == 0);
        LCHECK(mobs.find(id)->width > 0.85f);  // (grown: its full box again)
        LCHECK(mobs.feed(id) == Mobs::Fed::InLove);  // (a grown pig is a pig that breeds)
    }
    {  // Sheep.shear, the dye, and the wool that grows back on grass
        Mobs mobs(host, 23);
        const MobTick in = calmTick(level);
        Mob* sheep = mobs.spawn("sheep", 0.5, 0.0, 0.5, true);
        LCHECK(sheep != nullptr);
        if (sheep == nullptr) return;
        const int id = sheep->id;
        const std::vector<ItemStack> wool = mobs.shear(id);  // (what shearing/sheep gave: the host's roll)
        LCHECK(!wool.empty());
        LCHECK(mobs.find(id)->sheared);
        LCHECK(mobs.shear(id).empty());  // (shorn: nothing left to give)
        LCHECK(mobs.dye(id, 14));     // red
        LCHECK(mobs.find(id)->woolColor == 14);
        LCHECK(!mobs.dye(id, 14));  // (already that colour)
        LCHECK(!mobs.dye(id, 16));  // (a colour the game does not have)
        mobs.find(id)->eatGoalTick = 3;  // (a graze under way: it eats with two ticks left, EatBlockGoal.tick)
        mobs.tick(in);
        LCHECK(!mobs.find(id)->sheared && grazed);  // (it ate the grass under it)
        grazed = false;
        const Mob* pig = mobs.spawn("pig", 1.5, 0.0, 0.5, true);
        LCHECK(pig != nullptr && !mobs.dye(pig->id, 3));  // (a pig is not dyed)
    }
    {  // TamableAnimal.tame: one wolf in three (the same draw every run: the seed is fixed)
        Mobs mobs(host, 24);
        int tamed = 0;
        const int attempts = 300;
        for (int i = 0; i < attempts; ++i) {
            Mob* wolf = mobs.spawn("wolf", 0.5 + (i % 5) * 0.1, 0.0, 0.5, true);
            if (wolf != nullptr && mobs.tame(wolf->id)) ++tamed;
        }
        std::printf("  %d of %d wolves tamed (one in three)\n", tamed, attempts);
        LCHECK(tamed > attempts / 6 && tamed < attempts / 2);
        LCHECK(!mobs.tame(0));  // (no such mob)
    }
    {  // the save: the age, the love, the taming, the sitting, the collar and the wool come back as they were
        Mobs mobs(host, 25);
        Mob* sheep = mobs.spawn("sheep", 0.5, 0.0, 0.5, true);
        const int sheepId = sheep != nullptr ? sheep->id : 0;
        Mob* wolf = mobs.spawn("wolf", 2.5, 0.0, 0.5, true);
        const int wolfId = wolf != nullptr ? wolf->id : 0;
        LCHECK(sheepId != 0 && wolfId != 0);
        if (sheepId == 0 || wolfId == 0) return;
        mobs.find(sheepId)->woolColor = 4;
        mobs.shear(sheepId);
        mobs.setAge(sheepId, -1200);  // (a lamb, after it was shorn: the two states together)
        mobs.find(wolfId)->love = 200;
        for (int i = 0; i < 100 && !mobs.find(wolfId)->tamed; ++i) mobs.tame(wolfId);
        LCHECK(mobs.find(wolfId)->tamed);
        mobs.setSitting(wolfId, true);
        LCHECK(mobs.find(wolfId)->sitting);
        const NbtTag saved = mobs.toNbt();
        Mobs loaded(host, 99);
        loaded.fromNbt(saved);
        const Mob* sheepBack = nullptr;
        const Mob* wolfBack = nullptr;
        for (const Mob& m : loaded.mobs()) {
            if (std::string(m.species->id) == "sheep") sheepBack = &m;
            if (std::string(m.species->id) == "wolf") wolfBack = &m;
        }
        LCHECK(sheepBack != nullptr && wolfBack != nullptr);
        if (sheepBack != nullptr && wolfBack != nullptr) {
            LCHECK(sheepBack->growingAge == -1200 && sheepBack->baby());  // (and it is still half size)
            LCHECK(sheepBack->woolColor == 4 && sheepBack->sheared);
            LCHECK(std::abs(sheepBack->width - 0.45f) < 1.0e-4f);
            LCHECK(wolfBack->tamed && wolfBack->sitting && wolfBack->love == 200);
        }
    }

    // ---- the game's own tags ----
    const auto assets = locateAssets(std::nullopt);
    if (!assets.location) {
        std::printf("  animal tests: no game data found, the item tag checks are skipped\n");
        return;
    }
    const std::filesystem::path dataRoot = assets.location->root.parent_path();
    std::string error;
    const std::filesystem::path cache = std::filesystem::temp_directory_path() / "falcon_logic_animal_cache";
    const auto blocks = BlockRegistry::loadFromGameData(dataRoot, cache, error);
    if (!blocks) {
        std::printf("  animal tests: %s\n", error.c_str());
        return;
    }
    const auto items = ItemRegistry::loadFromGameData(dataRoot, cache, blocks.get(), error);
    if (!items) {
        std::printf("  animal tests: %s\n", error.c_str());
        return;
    }
    installBlockRegistry(blocks);
    installItemRegistry(items);
    std::string tagError;
    const AnimalFoods foods = AnimalFoods::load(dataRoot, *items, tagError);
    if (!tagError.empty()) {
        std::printf("  animal tests: %s\n", tagError.c_str());
        return;
    }
    std::printf("  %zu animal food tags read\n", foods.size());
    const auto food = [&](const char* species, const char* item) {
        const auto id = items->find(item);
        return id && foods.isFood(species, *id);
    };
    LCHECK(foods.breeds("cow") && foods.breeds("pig") && foods.breeds("chicken") && foods.breeds("wolf") && foods.breeds("horse"));
    LCHECK(!foods.breeds("polar_bear") && !foods.breeds("zombie"));
    LCHECK(food("cow", "wheat") && !food("cow", "carrot"));
    LCHECK(food("mooshroom", "wheat"));  // (a mooshroom eats what a cow eats)
    LCHECK(food("pig", "carrot") && food("pig", "potato") && food("pig", "beetroot") && !food("pig", "wheat"));
    LCHECK(food("chicken", "wheat_seeds") && food("chicken", "pumpkin_seeds"));
    LCHECK(food("sheep", "wheat") && food("goat", "wheat"));
    LCHECK(food("cat", "cod") && food("cat", "salmon") && !food("cat", "wheat"));
    LCHECK(food("wolf", "beef") && food("wolf", "cod") && food("wolf", "rotten_flesh"));  // (the meat tag, resolved)
    LCHECK(food("horse", "hay_block") && food("donkey", "wheat") && food("mule", "apple"));
    LCHECK(food("llama", "hay_block") && !food("llama", "carrot"));
    LCHECK(food("rabbit", "dandelion") && food("fox", "sweet_berries") && food("panda", "bamboo") && food("turtle", "seagrass"));
    LCHECK(food("hoglin", "crimson_fungus") && food("strider", "warped_fungus"));
    LCHECK(foods.tag("cow_food").size() == 1);  // (26.3's cow_food is wheat alone)
    LCHECK(foods.tag("wolf_food").size() >= 15);
    {  // the loot, now that the game's items are there: a grown cow gives its beef and leather, a calf nothing at all
        Mobs mobs(host, 26);
        dropped = 0;
        Mob* adult = mobs.spawn("cow", 0.5, 0.0, 0.5, true);
        const int adultId = adult != nullptr ? adult->id : 0;
        Mob* calf = mobs.spawn("cow", 2.5, 0.0, 0.5, true);
        const int calfId = calf != nullptr ? calf->id : 0;
        LCHECK(adultId != 0 && calfId != 0);
        if (adultId == 0 || calfId == 0) return;
        mobs.setAge(calfId, kAnimalBabyAge);
        LCHECK(mobs.hurt(calfId, 100.0f, 0.0, 0.0, 0.0f, true));
        LCHECK(dropped == 0);
        LCHECK(mobs.hurt(adultId, 100.0f, 0.0, 0.0, 0.0f, true));
        LCHECK(dropped > 0);
        std::printf("  a grown cow's death: %d stacks of loot\n", dropped);
    }

    {  // the rules of a mount (world/mount.hpp)
        LCHECK(mountSpeciesMate("horse", "donkey") && mountSpeciesMate("llama", "llama") && !mountSpeciesMate("mule", "horse"));
        LCHECK(mountFood("horse", "golden_carrot").love && !mountFood("horse", "wheat").love && !mountFood("horse", "stick").edible());
        LCHECK(mountJumpCharge(0) == 0.0f && std::abs(mountJumpCharge(10) - 1.0f) < 1.0e-4f && mountJumpCharge(30) < 1.0f);
        LCHECK(mountJumpScale(100) == 1.0f && std::abs(mountJumpScale(0) - 0.4f) < 1.0e-6f);
        LCHECK(std::abs(foalAttribute(20.0, 20.0, 15.0, 30.0, 0.5f, 0.5f, 0.5f) - 20.0) < 1.0e-6);
        LCHECK(foalAttribute(30.0, 30.0, 15.0, 30.0, 1.0f, 1.0f, 1.0f) <= 30.0);
        LCHECK(horseArmorMaterial("golden_horse_armor") == "gold" && horseArmorMaterial("iron_chestplate").empty());
        LCHECK(coatPicture("horse", 3 | (1 << 8)) == "horse/horse_brown" && markingsPicture("horse", 3 | (1 << 8)) == "horse/horse_markings_white");
    }
}
