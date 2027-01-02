#include "test_logic.hpp"

#include "falcon/assets/asset_locator.hpp"
#include "falcon/game/remote_menu.hpp"
#include "falcon/world/block_registry.hpp"
#include "falcon/world/chunk.hpp"
#include "falcon/world/enchantments.hpp"
#include "falcon/world/item_registry.hpp"
#include "falcon/world/mob.hpp"
#include "falcon/world/trading.hpp"
#include "falcon/world/world_save.hpp"

#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <random>
#include <string>

// Villager trading (world/trading.hpp and the villagers of world/mob.cpp) on the game's own data: how many offers a profession and level
// gives and what they cost, the uses and the restock, the experience that makes a level, a workstation's claim and loss, and that a
// villager's whole trade survives the save. (Without the game's data the test says so and passes.)

using namespace falcon;

namespace {

// Chunks -1..1 with the ground at y = -1 and air above (a villager stands in the cells at y = 0).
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

MobTick tradeTick(const Level& level, const TradeData& trades, long long gameTime) {
    MobTick in;
    in.level = &level;
    in.player = {0.0, 0.0, 0.0};
    in.difficulty = 2;
    in.gameTime = gameTime;
    in.trades = &trades;
    in.spawnMobs = false;
    in.spawnMonsters = false;
    return in;
}

const MerchantOffer* findOffer(const std::vector<MerchantOffer>& offers, const char* cost, const char* result) {
    for (const MerchantOffer& offer : offers) {
        if (offer.costA.type().name == cost && offer.result.type().name == result) return &offer;
    }
    return nullptr;
}

}  // namespace

void testVillagers() {
    // The professions' table and the levels, which need no data.
    LCHECK(std::string(professionOfWorkstation("composter")) == "farmer");
    LCHECK(std::string(professionOfWorkstation("blast_furnace")) == "armorer");
    LCHECK(std::string(professionOfWorkstation("water_cauldron")) == "leatherworker");
    LCHECK(std::string(professionOfWorkstation("stone")).empty());
    LCHECK(isTradingProfession("librarian"));
    LCHECK(!isTradingProfession("nitwit"));
    LCHECK(villagerLevelForXp(0) == 1);
    LCHECK(villagerLevelForXp(9) == 1);
    LCHECK(villagerLevelForXp(10) == 2);
    LCHECK(villagerLevelForXp(69) == 2);
    LCHECK(villagerLevelForXp(70) == 3);
    LCHECK(villagerLevelForXp(150) == 4);
    LCHECK(villagerLevelForXp(249) == 4);
    LCHECK(villagerLevelForXp(250) == 5);
    LCHECK(villagerLevelForXp(100000) == 5);
    LCHECK(villagerNextLevelXp(1) == 10);
    LCHECK(villagerNextLevelXp(4) == 250);
    LCHECK(villagerNextLevelXp(5) == 0);

    installBlockRegistry(BlockRegistry::makeMinimal());
    installItemRegistry(ItemRegistry::makeMinimal());
    {  // the slots of the window (MerchantMenu): the offer's two costs are the window's own, and only a payable result leaves it
        const auto stone = itemRegistry().find("stone");
        const auto apple = itemRegistry().find("apple");
        if (stone && apple) {
            Inventory inventory;
            SimpleContainer tradeSlots(3);
            MenuPlayer player;
            player.inventory = &inventory;
            int capacity = 0;
            bool traded = false;
            RemoteMenu menu(player, RemoteMenuKind::Merchant, 0, 1, &tradeSlots, /*local=*/true);
            menu.canTakeTrade = [&] { return capacity > 0; };
            menu.onTradeTaken = [&] {
                ++capacity;
                traded = true;
            };
            LCHECK(menu.localMerchant());
            LCHECK(menu.slotCount() == 3 + 36);  // (the game's 27 and its hotbar)
            LCHECK(menu.imageWidth() == 276);
            tradeSlots.item(0) = ItemStack(*stone, 3);
            tradeSlots.item(2) = ItemStack(*apple, 2);
            LCHECK(!menu.slot(0).mayPickup(player));               // a cost cannot be taken out
            LCHECK(!menu.slot(0).mayPlace(ItemStack(*stone, 1)));  // and nothing can be put in
            LCHECK(!menu.slot(2).mayPlace(ItemStack(*stone, 1)));
            LCHECK(!menu.slot(2).mayPickup(player));  // not payable yet
            capacity = 1;
            LCHECK(menu.slot(2).mayPickup(player));
            const ItemStack out = menu.slot(2).safeTake(64, 64, player);
            LCHECK(out.item == *apple && out.count == 2);
            LCHECK(traded);  // taking the result is the trade
            tradeSlots.item(2) = ItemStack(*apple, 2);
            const ItemStack moved = menu.quickMoveStack(2);  // a shift-click of the result goes to the inventory
            LCHECK(moved.count == 2 && inventory.countOf(*apple) == 2);
            tradeSlots.item(0) = ItemStack(*stone, 3);
            menu.quickMoveStack(0);  // a cost slot shift-clicks back into the inventory (MerchantMenu.quickMoveStack)
            LCHECK(tradeSlots.item(0).isEmpty() && inventory.countOf(*stone) == 3);
        }
    }
    {  // the uses, the price the demand moves and the restock
        const auto emerald = itemRegistry().find("emerald");
        const auto wheat = itemRegistry().find("wheat");
        if (emerald && wheat) {
            MerchantOffer offer;
            offer.costA = ItemStack(*wheat, 20);
            offer.result = ItemStack(*emerald, 1);
            offer.maxUses = 16;
            offer.priceMultiplier = 0.05f;
            LCHECK(!offer.outOfStock());
            LCHECK(offer.getCostA().count == 20);  // no demand yet
            for (int i = 0; i < 16; ++i) offer.increaseUses();
            LCHECK(offer.outOfStock());
            LCHECK(offer.getCostA().count == 20);  // the price does not move while the offer is being used
            offer.updateDemand();
            offer.resetUses();
            LCHECK(!offer.outOfStock());
            LCHECK(offer.getCostA().count > 20);  // sold out: dearer after the restock
            offer.updateDemand();
            LCHECK(offer.getCostA().count == 20);  // left unsold until the next one: the base price again
            offer.maxUses = 2;
            offer.increaseUses();
            LCHECK(!offer.outOfStock());
            offer.increaseUses();
            LCHECK(offer.outOfStock());
        }
    }

    const auto assets = locateAssets(std::nullopt);
    if (!assets.location) {
        std::printf("  villager trade tests: no game data found, the data checks are skipped\n");
        return;
    }
    const std::filesystem::path dataRoot = assets.location->root.parent_path();
    std::string error;
    const std::filesystem::path cache = std::filesystem::temp_directory_path() / "falcon_logic_villager_cache";
    const auto blocks = BlockRegistry::loadFromGameData(dataRoot, cache, error);
    if (!blocks) {
        std::printf("  villager trade tests: %s\n", error.c_str());
        return;
    }
    const auto items = ItemRegistry::loadFromGameData(dataRoot, cache, blocks.get(), error);
    if (!items) return;
    installBlockRegistry(blocks);
    installItemRegistry(items);
    const auto trades = TradeData::loadFromGameData(dataRoot, *items, error);
    if (!trades) {
        std::printf("  villager trade tests: %s\n", error.c_str());
        return;
    }
    const auto enchantments = EnchantmentRegistry::loadFromGameData(dataRoot, *items, error);
    std::mt19937 random(1234);

    {  // every profession makes at least one offer of each level, and a level's offers are the game's own data
        for (const char* profession : {"armorer", "butcher", "cartographer", "cleric", "farmer", "fisherman", "fletcher", "leatherworker", "librarian", "mason", "shepherd", "toolsmith",
                                       "weaponsmith"}) {
            for (int level = 1; level <= 5; ++level) {
                const auto offers = trades->rollOffers(profession, level, random, enchantments.get());
                LCHECK(!offers.empty());
                for (const MerchantOffer& offer : offers) {
                    LCHECK(!offer.costA.isEmpty());
                    LCHECK(!offer.result.isEmpty());
                    LCHECK(offer.maxUses >= 1);
                    LCHECK(!offer.outOfStock());
                }
            }
        }
        // The first level of a villager is two offers (trade_set/farmer/level_1.json says amount 2).
        LCHECK(trades->rollOffers("farmer", 1, random, enchantments.get()).size() == 2);
        // ... from the five the game's tag lists, and wheat for an emerald is one of them.
        LCHECK(trades->offerIds("farmer", 1).size() == 5);
        bool wheat = false;
        for (int i = 0; i < 20 && !wheat; ++i) {  // (the offers are drawn at random: look for it a few times)
            const auto offers = trades->rollOffers("farmer", 1, random, enchantments.get());
            if (findOffer(offers, "wheat", "emerald") != nullptr) wheat = true;
        }
        LCHECK(wheat);
        // A librarian's offer of an enchanted book is not made without the enchantments (its price is the enchantment's, which the data does not
        // spell out), so its first level has the bookshelf and the paper and no book (the game's data has three).
        LCHECK(trades->offerIds("librarian", 1).size() == 3);
        const auto noEnchants = trades->rollOffers("librarian", 1, random, nullptr);
        LCHECK(noEnchants.size() == 2);
        for (const MerchantOffer& offer : noEnchants) LCHECK(offer.result.type().name != "enchanted_book");
        // With them it is: priced by the enchantment (2 + rand(5 + 10 * level) + 3 * level, doubled for a treasure one) and a book beside.
        bool soldBook = false, stew = false, tipped = false, dyed = false;
        for (int i = 0; i < 60; ++i) {
            for (const MerchantOffer& offer : trades->rollOffers("librarian", 1, random, enchantments.get())) {
                if (offer.result.type().name != "enchanted_book") continue;
                soldBook = true;
                LCHECK(offer.result.enchantments.size() == 1 && offer.costB.type().name == "book" && offer.costA.count >= 5 && offer.costA.count <= 64);
            }
            for (const MerchantOffer& offer : trades->rollOffers("farmer", 4, random, enchantments.get())) {
                stew = stew || offer.result.components.find("suspicious_stew_effects") != std::string::npos;
            }
            for (const MerchantOffer& offer : trades->rollOffers("fletcher", 5, random, enchantments.get())) tipped = tipped || !offer.result.potion.isEmpty();
            for (const MerchantOffer& offer : trades->rollOffers("leatherworker", 1, random, enchantments.get())) {
                dyed = dyed || offer.result.components.find("dyed_color") != std::string::npos;
            }
        }
        LCHECK(soldBook && stew && tipped && dyed);
        // A master armorer's diamond armor comes enchanted: without the enchantment files it cannot be made, with them it is.
        const auto armoreWithEnchants = trades->rollOffers("armorer", 4, random, enchantments.get());
        LCHECK(!armoreWithEnchants.empty());
        for (const MerchantOffer& offer : armoreWithEnchants) LCHECK(!offer.result.enchantments.empty());
        LCHECK(trades->rollOffers("armorer", 4, random, nullptr).empty());
    }

    {  // the farmer's chores: a ripe crop is broken and sown again, wheat becomes bread, spare seeds go into the composter
        const auto stone = blocks->find("stone");
        const auto composter = blocks->find("composter");
        const auto farmland = blocks->find("farmland");
        const auto wheat = blocks->find("wheat");
        if (!stone || !composter || !farmland || !wheat) return;
        Level level = flatWorld(*stone);
        level.setBlock(2, 0, 0, *composter);
        level.setBlock(0, -1, 2, *farmland);
        level.setBlock(0, 0, 2, blocks->with(*wheat, "age", "7"));
        int harvested = 0, composted = 0;
        MobsHost host;
        host.setBlock = [&level](int x, int y, int z, Block b) { return level.setBlock(x, y, z, b); };
        host.harvestCrop = [&](int x, int y, int z) {
            ++harvested;
            level.setBlock(x, y, z, Block::Air);
        };
        host.compost = [&composted](int, int, int, const std::string&) {
            ++composted;
            return true;
        };
        Mobs mobs(host, 7);
        Mob* villager = mobs.spawn("villager", 0.5, 0.0, 0.5, true);
        LCHECK(villager != nullptr);
        if (villager == nullptr) return;
        const int id = villager->id;
        MobTick in = tradeTick(level, *trades, 1000);
        in.dayTime = 3000;
        for (int tick = 0; tick < 40; ++tick) {
            in.gameTime = 1000 + tick;
            mobs.tick(in);
        }
        Mob* farmer = mobs.find(id);
        LCHECK(farmer != nullptr && farmer->trader->profession == "farmer");
        if (farmer == nullptr) return;
        ItemStack seeds(*itemRegistry().find("wheat_seeds"), 16);
        ItemStack grain(*itemRegistry().find("wheat"), 9);
        LCHECK(mobs.villagerTakesFood(*farmer, seeds) && mobs.villagerTakesFood(*farmer, grain));
        for (int tick = 0; tick < 1600; ++tick) {
            in.gameTime = 1040 + tick;
            mobs.tick(in);
        }
        farmer = mobs.find(id);
        LCHECK(harvested >= 1);
        LCHECK(blocks->type(level.block(0, 0, 2)).name == "wheat" && blocks->get(level.block(0, 0, 2), "age") == "0");
        int bread = 0, left = 0;
        for (const ItemStack& stack : farmer->trader->inventory) {
            if (stack.isEmpty()) continue;
            if (stack.type().name == "bread") bread += stack.count;
            if (stack.type().name == "wheat_seeds") left += stack.count;
        }
        LCHECK(bread == 3);
        // (one of the sixteen was sown; whether before or after the composter was fed, what is spare goes in and about ten stay)
        LCHECK(left + composted == 15 && (left == 10 || left == 9));
    }

    {  // the villager itself: a free workstation gives it the job and the two offers of a novice; taking the block away loses them again
        const auto stone = blocks->find("stone");
        const auto composter = blocks->find("composter");
        LCHECK(stone.has_value() && composter.has_value());
        if (!stone || !composter) return;
        Level level = flatWorld(*stone);
        level.setBlock(2, 0, 0, *composter);
        MobsHost host;  // (no sounds, no drops: nothing else of the world is needed)
        Mobs mobs(host, 7);
        Mob* villager = mobs.spawn("villager", 0.5, 0.0, 0.5, true);
        LCHECK(villager != nullptr);
        if (villager == nullptr) return;
        LCHECK(villager->trader.has_value());
        const int villagerId = villager->id;
        MobTick in = tradeTick(level, *trades, 1000);
        for (int tick = 0; tick < 40; ++tick) {
            in.gameTime = 1000 + tick;
            mobs.tick(in);
        }
        const Mob* it = mobs.find(villagerId);
        LCHECK(it != nullptr);
        if (it == nullptr) return;
        LCHECK(it->trader->profession == "farmer");
        LCHECK(it->trader->workstation[0] == 2 && it->trader->workstation[1] == 0 && it->trader->workstation[2] == 0);
        LCHECK(it->trader->level == 1);
        LCHECK(it->trader->offers.size() == 2);

        // A second villager cannot have the same workstation.
        const Mob* second = mobs.spawn("villager", -1.5, 0.0, 0.5, true);
        LCHECK(second != nullptr);
        const int secondId = second->id;
        for (int tick = 0; tick < 40; ++tick) {
            in.gameTime = 1040 + tick;
            mobs.tick(in);
        }
        const Mob* other = mobs.find(secondId);
        LCHECK(other != nullptr && other->trader->profession.empty());

        // The restock: twice a day and 2400 ticks apart, and only when something has been used. (The mobs are looked up again after every tick: a
        // mob that walks into a chunk being populated can move the vector.)
        const auto worker = [&]() -> Mob* { return mobs.find(villagerId); };
        LCHECK(worker()->trader->offers.size() == 2);
        worker()->trader->offers[0].uses = worker()->trader->offers[0].maxUses;  // used up
        LCHECK(worker()->trader->offers[0].outOfStock());
        worker()->trader->lastRestock = 1200;
        // (the restock happens when a turn of work starts: at the job site, in the work hours, 300 ticks after the last look and on a coin's flip)
        const auto work = [&](long long time) {
            in.dayTime = 3000;
            worker()->trader->workCheck = 0;
            for (int tick = 0; tick < 100; ++tick) {
                in.gameTime = time;
                mobs.tick(in);
            }
        };
        work(1300);  // the first of a day waits for nothing (allowedToRestock)
        LCHECK(!worker()->trader->offers[0].outOfStock());
        LCHECK(worker()->trader->restocksToday == 1);
        // The second of the day needs 2400 ticks after it ...
        worker()->trader->offers[0].uses = 1;
        work(1400);
        LCHECK(worker()->trader->restocksToday == 1 && worker()->trader->offers[0].uses == 1);
        work(1300 + 2401);
        LCHECK(worker()->trader->restocksToday == 2 && worker()->trader->offers[0].uses == 0);
        // ... and a third has to wait for the next day.
        worker()->trader->offers[0].uses = 1;
        work(3700 + 7200);
        LCHECK(worker()->trader->restocksToday == 2 && worker()->trader->offers[0].uses == 1);
        work(24000 + 100000);  // (a later day: the counter starts again, but the 2400 ticks of this offer's own clock are long past)
        LCHECK(worker()->trader->restocksToday == 1 && worker()->trader->offers[0].uses == 0);
        in.dayTime = 0;

        // The block is gone: the villager loses the job and its offers (and takes it back when a workstation is put down again).
        level.setBlock(2, 0, 0, *stone);
        for (int tick = 0; tick < 20; ++tick) {
            in.gameTime += 1;
            mobs.tick(in);
        }
        LCHECK(worker()->trader->profession.empty());
        LCHECK(worker()->trader->offers.empty());

        // A villager's trade survives the save: the job, its level, its experience, its site and its offers with their uses.
        level.setBlock(0, 0, 2, *composter);
        for (int tick = 0; tick < 20; ++tick) {
            in.gameTime += 1;
            mobs.tick(in);
        }
        LCHECK(!worker()->trader->profession.empty());
        worker()->trader->xp = 40;
        worker()->trader->offers[0].uses = 3;
        const NbtTag saved = mobs.toNbt();
        Mobs loaded(host, 7);
        loaded.fromNbt(saved);
        const Mob* restored = loaded.find(villagerId);
        LCHECK(restored != nullptr);
        if (restored == nullptr) return;
        LCHECK(restored->trader.has_value());
        LCHECK(restored->trader->profession == worker()->trader->profession);
        LCHECK(restored->trader->level == worker()->trader->level);
        LCHECK(restored->trader->xp == 40);
        LCHECK(restored->trader->workstation == worker()->trader->workstation);
        LCHECK(restored->trader->offers.size() == worker()->trader->offers.size());
        if (restored->trader->offers.size() == worker()->trader->offers.size() && !restored->trader->offers.empty()) {
            LCHECK(restored->trader->offers[0].uses == 3);
            LCHECK(restored->trader->offers[0].maxUses == worker()->trader->offers[0].maxUses);
            LCHECK(restored->trader->offers[0].result.item == worker()->trader->offers[0].result.item);
            LCHECK(restored->trader->offers[0].costA.item == worker()->trader->offers[0].costA.item);
            LCHECK(restored->trader->offers[0].costA.count == worker()->trader->offers[0].costA.count);
        }
    }
}
