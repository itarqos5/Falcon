#include "falcon/world/block_containers.hpp"

#include "falcon/world/item_registry.hpp"
#include "falcon/world/recipes.hpp"
#include "falcon/world/world_save.hpp"

#include <algorithm>
#include <cmath>

namespace falcon {

namespace {

bool endsWith(std::string_view s, std::string_view suffix) { return s.size() >= suffix.size() && s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0; }

NbtTag integer(std::int64_t v) { return NbtTag::ofInteger(NbtTag::Type::Int, v); }

}  // namespace

StorageKind storageKindOf(std::string_view name) {
    if (name == "chest" || name == "trapped_chest" || endsWith(name, "copper_chest")) return StorageKind::Chest;
    if (name == "ender_chest") return StorageKind::EnderChest;
    if (name == "barrel") return StorageKind::Barrel;
    if (endsWith(name, "shulker_box")) return StorageKind::Shulker;
    if (name == "hopper") return StorageKind::Hopper;
    if (name == "dispenser" || name == "dropper") return StorageKind::Dispenser;
    if (name == "furnace") return StorageKind::Furnace;
    if (name == "blast_furnace") return StorageKind::BlastFurnace;
    if (name == "smoker") return StorageKind::Smoker;
    if (name == "brewing_stand") return StorageKind::BrewingStand;
    if (name == "beacon") return StorageKind::Beacon;
    if (name == "lectern") return StorageKind::Lectern;
    if (name == "crafter") return StorageKind::Crafter;
    if (name == "spawner") return StorageKind::Spawner;
    if (name == "trial_spawner") return StorageKind::TrialSpawner;
    if (name == "vault") return StorageKind::Vault;
    if (name == "beehive" || name == "bee_nest") return StorageKind::Beehive;
    if (name == "chiseled_bookshelf") return StorageKind::ChiseledBookshelf;
    if (name == "decorated_pot") return StorageKind::DecoratedPot;
    if (name == "jukebox") return StorageKind::Jukebox;
    if (endsWith(name, "_banner")) return StorageKind::Banner;
    if (name == "campfire" || name == "soul_campfire") return StorageKind::Campfire;
    return StorageKind::None;
}

// A block a mod registered holds what its behaviour said it holds: so many slots, and a window of its own.
StorageKind storageKindOf(const BlockRegistry& registry, const BlockBehaviours& behaviours, Block block, int* slots, std::string* titleKey) {
    if (const ModBlockBehaviour* mod = behaviours.modBlock(static_cast<int>(registry.state(block).block)); mod != nullptr && mod->containerSlots > 0) {
        if (slots != nullptr) *slots = mod->containerSlots;
        if (titleKey != nullptr) *titleKey = mod->containerTitle;
        return StorageKind::ModContainer;
    }
    if (slots != nullptr) *slots = 0;
    return storageKindOf(registry.type(block).name);
}

int storageSlotCount(StorageKind kind) {
    switch (kind) {
        case StorageKind::Chest:
        case StorageKind::EnderChest:
        case StorageKind::Barrel:
        case StorageKind::Shulker: return 27;
        case StorageKind::Hopper: return 5;
        case StorageKind::Dispenser: return 9;
        case StorageKind::Furnace:
        case StorageKind::BlastFurnace:
        case StorageKind::Smoker: return 3;
        case StorageKind::BrewingStand: return 5;  // three bottles, the ingredient and the blaze powder
        case StorageKind::Beacon: return 1;        // the payment
        case StorageKind::Lectern: return 1;       // the book on it
        case StorageKind::Crafter: return 9;       // its 3 x 3 grid
        case StorageKind::Spawner: return 0;       // (a spawner keeps no slots)
        case StorageKind::TrialSpawner:
        case StorageKind::Vault:
        case StorageKind::Beehive: return 0;
        case StorageKind::EndGateway: return 0;    // (a gateway keeps no items; its age and cooldown are the block's)
        case StorageKind::Brushable: return 1;     // the item the first brush stroke turned up
        case StorageKind::Shelf: return 3;         // ShelfBlockEntity.MAX_ITEMS: one row of three places
        case StorageKind::ChiseledBookshelf: return 6;
        case StorageKind::DecoratedPot: return 1;
        case StorageKind::Jukebox: return 1;
        case StorageKind::Campfire: return 4;
        case StorageKind::ModContainer: break;     // (the count is the block's own: BlockBehaviours::containerSlots)
        case StorageKind::None: break;
    }
    return 0;
}

CookingKind cookingKindOf(StorageKind kind) {
    return kind == StorageKind::BlastFurnace ? CookingKind::Blasting : kind == StorageKind::Smoker ? CookingKind::Smoking : CookingKind::Smelting;
}

// ---------------------------------------------------------------------------------------------------------------

// A storage knows the block it is at: a container's loot table reads the biome there (BlockLoot::rollAt, location_check).
static BlockStorage& placed(BlockStorage& storage, const std::array<int, 3>& pos) {
    storage.place = pos;
    return storage;
}

BlockStorage& BlockStorages::ensure(const Pos& pos, StorageKind kind) {
    auto it = storages_.find(pos);
    if (it == storages_.end()) return placed(*storages_.emplace(pos, std::make_unique<BlockStorage>(kind)).first->second, pos);
    if (it->second->kind != kind) {
        if (beforeRemove) beforeRemove(pos, *it->second);
        it = storages_.insert_or_assign(pos, std::make_unique<BlockStorage>(kind)).first;
    }
    return placed(*it->second, pos);
}

BlockStorage& BlockStorages::ensure(const Pos& pos, StorageKind kind, int slots) {
    auto it = storages_.find(pos);
    if (it == storages_.end()) return placed(*storages_.emplace(pos, std::make_unique<BlockStorage>(kind, slots)).first->second, pos);
    if (it->second->kind != kind || it->second->items.size() != slots) {
        if (beforeRemove) beforeRemove(pos, *it->second);
        it = storages_.insert_or_assign(pos, std::make_unique<BlockStorage>(kind, slots)).first;
    }
    return placed(*it->second, pos);
}

BlockStorage* BlockStorages::find(const Pos& pos) {
    const auto it = storages_.find(pos);
    return it == storages_.end() ? nullptr : it->second.get();
}

std::unique_ptr<BlockStorage> BlockStorages::take(const Pos& pos) {
    const auto it = storages_.find(pos);
    if (it == storages_.end()) return nullptr;
    if (beforeRemove) beforeRemove(pos, *it->second);
    auto out = std::move(it->second);
    storages_.erase(it);
    return out;
}

void BlockStorages::clear() {
    if (beforeRemove) {
        for (const auto& [pos, storage] : storages_) beforeRemove(pos, *storage);
    }
    storages_.clear();
}

NbtTag BlockStorages::toNbt() const {
    std::vector<NbtTag> list;
    for (const auto& [pos, storage] : storages_) {
        std::vector<NbtTag> slots;
        for (int i = 0; i < storage->items.size(); ++i) {
            const ItemStack& stack = storage->items.item(i);
            if (stack.isEmpty()) continue;
            NbtTag s = stackToNbt(stack);
            s.put("slot", integer(i));
            slots.push_back(std::move(s));
        }
        if (slots.empty() && storage->lootTable.empty() && storage->customName.empty() && !isFurnaceKind(storage->kind) &&  // (an empty chest is the same as none)
            !(storage->kind == StorageKind::BrewingStand && (storage->brewing.fuel > 0 || storage->brewing.brewTime > 0)) &&
            !(storage->kind == StorageKind::Beacon && (storage->beacon.level > 0 || !storage->beacon.primary.empty())) &&
            !(storage->kind == StorageKind::Lectern && storage->lectern.page > 0) &&
            !(storage->kind == StorageKind::Crafter && storage->crafter.disabled != 0) &&
            !(storage->kind == StorageKind::Spawner && !storage->spawner.mob.empty()) && storage->kind != StorageKind::Hopper &&
            !(storage->kind == StorageKind::ChiseledBookshelf && storage->lastShelfSlot >= 0) &&  // (an empty hopper still pulls)
            !(storage->kind == StorageKind::DecoratedPot && !storage->sherds.empty()) &&
            !(storage->kind == StorageKind::Banner && !storage->banner.empty()) &&
            !(storage->kind == StorageKind::EndGateway && (storage->gatewayAge > 0 || storage->gatewayCooldown > 0)) &&
            !(storage->kind == StorageKind::Brushable && storage->brushRolled) && storage->kind != StorageKind::TrialSpawner && storage->kind != StorageKind::Beehive &&
            !(storage->kind == StorageKind::Vault && (storage->vault.rewarded || !storage->vault.eject.empty()))) {
            continue;
        }
        NbtTag t = NbtTag::compound();
        t.put("x", integer(pos[0])).put("y", integer(pos[1])).put("z", integer(pos[2])).put("kind", integer(static_cast<int>(storage->kind)));
        t.put("items", NbtTag::ofList(std::move(slots)));
        if (!storage->customName.empty()) t.put("name", NbtTag::ofString(storage->customName));
        if (!storage->lootTable.empty()) {
            t.put("lootTable", NbtTag::ofString(storage->lootTable));
            t.put("lootSeed", NbtTag::ofInteger(NbtTag::Type::Long, storage->lootSeed));
            t.put("lootRolled", NbtTag::ofBool(storage->lootRolled));
        }
        if (storage->kind == StorageKind::ModContainer) t.put("slots", integer(storage->items.size()));  // (the block's own count: the kind cannot say it)
        if (isFurnaceKind(storage->kind)) {
            const FurnaceState& f = storage->furnace;
            t.put("lit", integer(f.litTimeRemaining)).put("litTotal", integer(f.litTotalTime)).put("cook", integer(f.cookingProgress)).put("cookTotal", integer(f.cookingTotalTime));
            NbtTag used = NbtTag::compound();
            for (const auto& [id, count] : f.recipesUsed) used.put(id, integer(count));
            t.put("used", std::move(used));
        }
        if (storage->kind == StorageKind::BrewingStand) {
            t.put("brewTime", integer(storage->brewing.brewTime)).put("fuel", integer(storage->brewing.fuel));
        }
        if (storage->kind == StorageKind::Beacon) {
            const BeaconState& b = storage->beacon;
            t.put("beaconLevel", integer(b.level)).put("primary", NbtTag::ofString(b.primary)).put("secondary", NbtTag::ofString(b.secondary));
        }
        if (storage->kind == StorageKind::Lectern) t.put("page", integer(storage->lectern.page));
        if (storage->kind == StorageKind::ChiseledBookshelf) t.put("lastSlot", integer(storage->lastShelfSlot));
        if (storage->kind == StorageKind::DecoratedPot && !storage->sherds.empty()) t.put("sherds", NbtTag::ofString(storage->sherds));
        if (storage->kind == StorageKind::Banner) t.put("banner", NbtTag::ofString(storage->banner));
        if (storage->kind == StorageKind::Brushable) t.put("rolled", NbtTag::ofBool(storage->brushRolled)).put("face", integer(storage->brushFace));
        if (storage->kind == StorageKind::EndGateway) t.put("age", NbtTag::ofInteger(NbtTag::Type::Long, storage->gatewayAge)).put("cooldown", integer(storage->gatewayCooldown));
        if (storage->kind == StorageKind::Campfire) {
            for (int i = 0; i < 4; ++i) {
                t.put("cook" + std::to_string(i), integer(storage->campfire.progress[i])).put("cookTotal" + std::to_string(i), integer(storage->campfire.total[i]));
            }
        }
        if (storage->kind == StorageKind::Crafter) {
            const CrafterState& c = storage->crafter;
            t.put("disabled", integer(c.disabled)).put("craftingTicks", integer(c.craftingTicks));
            t.put("crafting", NbtTag::ofBool(c.crafting)).put("triggered", NbtTag::ofBool(c.triggered));
        }
        if (storage->kind == StorageKind::Spawner) {
            const SpawnerState& s = storage->spawner;
            t.put("mob", NbtTag::ofString(s.mob)).put("delay", integer(s.delay)).put("spawnCount", integer(s.spawnCount));
            t.put("maxNearby", integer(s.maxNearby)).put("spawnRange", integer(s.spawnRange)).put("playerRange", integer(s.requiredPlayerRange));
        }
        if (storage->kind == StorageKind::TrialSpawner) {
            const TrialState& s = storage->trial;
            t.put("config", NbtTag::ofString(s.config)).put("mob", NbtTag::ofString(s.mob)).put("ejecting", NbtTag::ofString(s.ejecting));
            t.put("cooldownEndsAt", NbtTag::ofInteger(NbtTag::Type::Long, s.cooldownEndsAt)).put("detected", NbtTag::ofBool(s.detected));
        }
        if (storage->kind == StorageKind::Beehive) {
            std::vector<NbtTag> inside;
            for (const HiveBee& bee : storage->bees) {
                NbtTag b = NbtTag::compound();
                b.put("ticks", integer(bee.ticks)).put("minTicks", integer(bee.minTicks)).put("nectar", NbtTag::ofBool(bee.nectar));
                inside.push_back(std::move(b));
            }
            t.put("bees", NbtTag::ofList(std::move(inside)));
        }
        if (storage->kind == StorageKind::Vault) {
            const VaultData& v = storage->vault;
            std::vector<NbtTag> waiting;
            for (const ItemStack& stack : v.eject) waiting.push_back(stackToNbt(stack));
            t.put("eject", NbtTag::ofList(std::move(waiting))).put("total", integer(v.total)).put("rewarded", NbtTag::ofBool(v.rewarded));
        }
        list.push_back(std::move(t));
    }
    return NbtTag::ofList(std::move(list));
}

void BlockStorages::fromNbt(const NbtTag& list) {
    clear();
    if (list.type != NbtTag::Type::List) return;
    for (const NbtTag& t : list.items) {
        const int kindNumber = static_cast<int>(t.getInt("kind", 0));
        if (kindNumber <= 0 || kindNumber > static_cast<int>(StorageKind::Beehive)) continue;  // (the last kind)
        const auto kind = static_cast<StorageKind>(kindNumber);
        const Pos pos = {static_cast<int>(t.getInt("x")), static_cast<int>(t.getInt("y")), static_cast<int>(t.getInt("z"))};
        // A mod container was written with its own slot count; every other kind has one.
        BlockStorage& storage = kind == StorageKind::ModContainer ? ensure(pos, kind, static_cast<int>(t.getInt("slots", 9))) : ensure(pos, kind);
        if (const NbtTag* slots = t.get("items"); slots != nullptr) {
            for (const NbtTag& s : slots->items) {
                ItemStack stack = stackFromNbt(s);
                const int slot = static_cast<int>(s.getInt("slot", -1));
                if (!stack.isEmpty() && slot >= 0 && slot < storage.items.size()) storage.items.item(slot) = std::move(stack);
            }
        }
        storage.customName = t.getString("name");
        storage.lootTable = t.getString("lootTable");
        storage.lootSeed = t.getInt("lootSeed", 0);
        storage.lootRolled = t.getBool("lootRolled", false);
        if (isFurnaceKind(kind)) {
            FurnaceState& f = storage.furnace;
            f.litTimeRemaining = static_cast<int>(t.getInt("lit"));
            f.litTotalTime = static_cast<int>(t.getInt("litTotal"));
            f.cookingProgress = static_cast<int>(t.getInt("cook"));
            f.cookingTotalTime = static_cast<int>(t.getInt("cookTotal"));
            if (const NbtTag* used = t.get("used"); used != nullptr) {
                for (const auto& [id, count] : used->fields) f.recipesUsed[id] = static_cast<int>(count.integer);
            }
        }
        if (kind == StorageKind::BrewingStand) {
            storage.brewing.brewTime = static_cast<int>(t.getInt("brewTime"));
            storage.brewing.fuel = static_cast<int>(t.getInt("fuel"));
        }
        if (kind == StorageKind::Beacon) {
            storage.beacon.level = static_cast<int>(t.getInt("beaconLevel"));
            storage.beacon.primary = t.getString("primary");
            storage.beacon.secondary = t.getString("secondary");
        }
        if (kind == StorageKind::Lectern) storage.lectern.page = std::max(0, static_cast<int>(t.getInt("page")));
        if (kind == StorageKind::ChiseledBookshelf) storage.lastShelfSlot = static_cast<int>(t.getInt("lastSlot", -1));
        if (kind == StorageKind::DecoratedPot) storage.sherds = t.getString("sherds");
        if (kind == StorageKind::Banner) storage.banner = t.getString("banner");
        if (kind == StorageKind::Brushable) {
            storage.brushRolled = t.getBool("rolled", false);
            storage.brushFace = static_cast<int>(t.getInt("face", -1));
        }
        if (kind == StorageKind::EndGateway) {
            storage.gatewayAge = t.getInt("age", 0);
            storage.gatewayCooldown = static_cast<int>(t.getInt("cooldown", 0));
        }
        if (kind == StorageKind::Campfire) {
            for (int i = 0; i < 4; ++i) {
                storage.campfire.progress[i] = static_cast<int>(t.getInt("cook" + std::to_string(i)));
                storage.campfire.total[i] = static_cast<int>(t.getInt("cookTotal" + std::to_string(i)));
            }
        }
        if (kind == StorageKind::Crafter) {
            CrafterState& c = storage.crafter;
            c.disabled = static_cast<std::uint16_t>(t.getInt("disabled") & 0x1FF);
            c.craftingTicks = static_cast<int>(t.getInt("craftingTicks"));
            c.crafting = t.getBool("crafting", false);
            c.triggered = t.getBool("triggered", false);
        }
        if (kind == StorageKind::TrialSpawner) {
            TrialState& s = storage.trial;
            s.config = t.getString("config");
            s.mob = t.getString("mob");
            s.ejecting = t.getString("ejecting");
            s.cooldownEndsAt = t.getInt("cooldownEndsAt", 0);
            s.detected = t.getBool("detected", false);
        }
        if (kind == StorageKind::Beehive) {
            if (const NbtTag* inside = t.get("bees"); inside != nullptr) {
                for (const NbtTag& b : inside->items) {
                    storage.bees.push_back({static_cast<int>(b.getInt("ticks")), static_cast<int>(b.getInt("minTicks", 600)), b.getBool("nectar", false)});
                }
            }
        }
        if (kind == StorageKind::Vault) {
            VaultData& v = storage.vault;
            if (const NbtTag* waiting = t.get("eject"); waiting != nullptr) {
                for (const NbtTag& s : waiting->items) {
                    if (ItemStack stack = stackFromNbt(s); !stack.isEmpty()) v.eject.push_back(std::move(stack));
                }
            }
            v.total = static_cast<int>(t.getInt("total"));
            v.rewarded = t.getBool("rewarded", false);
        }
        if (kind == StorageKind::Spawner) {
            SpawnerState& s = storage.spawner;
            s.mob = t.getString("mob");
            s.delay = static_cast<int>(t.getInt("delay", 20));
            s.spawnCount = std::max(1, static_cast<int>(t.getInt("spawnCount", 4)));
            s.maxNearby = std::max(1, static_cast<int>(t.getInt("maxNearby", 6)));
            s.spawnRange = std::max(1, static_cast<int>(t.getInt("spawnRange", 4)));
            s.requiredPlayerRange = std::max(1, static_cast<int>(t.getInt("playerRange", 16)));
        }
    }
}

// ---------------------------------------------------------------------------------------------------------------
// Loot into a container

void fillLootContainer(SimpleContainer& items, std::vector<ItemStack> rolled, std::mt19937& random) {
    const auto between = [&random](int lo, int hi) { return std::uniform_int_distribution<int>(lo, hi)(random); };
    std::vector<int> freeSlots;
    for (int i = 0; i < items.size(); ++i) {
        if (items.item(i).isEmpty()) freeSlots.push_back(i);
    }
    for (std::size_t i = freeSlots.size(); i > 1; --i) std::swap(freeSlots[i - 1], freeSlots[static_cast<std::size_t>(between(0, static_cast<int>(i) - 1))]);
    // LootTable.shuffleAndSplitItems: stacks of more than one go into a split list; while there are more free slots than the
    // rolled stacks can fill, one split stack is drawn and split in two (each half returning to the split list with an odd
    // chance when it is still more than one item), then the stacks that remain are shuffled into the slots.
    std::vector<ItemStack> splitList;
    std::vector<ItemStack> kept;
    for (ItemStack& stack : rolled) {
        if (stack.isEmpty()) continue;
        if (stack.count > 1) splitList.push_back(std::move(stack));
        else kept.push_back(std::move(stack));
    }
    while (static_cast<int>(freeSlots.size()) - static_cast<int>(kept.size()) - static_cast<int>(splitList.size()) > 0 && !splitList.empty()) {
        const std::size_t pick = static_cast<std::size_t>(between(0, static_cast<int>(splitList.size()) - 1));
        ItemStack stack = splitList[pick];
        splitList.erase(splitList.begin() + static_cast<std::ptrdiff_t>(pick));
        const int k = between(1, std::max(1, stack.count / 2));
        ItemStack split = stack.split(k);
        if (stack.count > 1 && (random() & 1u) != 0) splitList.push_back(std::move(stack));
        else kept.push_back(std::move(stack));
        if (split.count > 1 && (random() & 1u) != 0) splitList.push_back(std::move(split));
        else kept.push_back(std::move(split));
    }
    kept.insert(kept.end(), splitList.begin(), splitList.end());
    for (std::size_t i = kept.size(); i > 1; --i) std::swap(kept[i - 1], kept[static_cast<std::size_t>(between(0, static_cast<int>(i) - 1))]);
    for (const ItemStack& stack : kept) {
        if (freeSlots.empty()) return;
        const int slot = freeSlots.back();
        freeSlots.pop_back();
        items.item(slot) = stack;
    }
}

// ---------------------------------------------------------------------------------------------------------------
// Furnaces

int fuelBurnTicks(const ItemStack& stack, StorageKind kind) {
    if (stack.isEmpty()) return 0;
    const int ticks = stack.type().fuelBurnTicks;
    return kind == StorageKind::Furnace ? ticks : ticks / 2;
}

namespace {

// AbstractFurnaceBlockEntity.canBurn: there is something to cook and the output has room for what it makes.
bool canBurn(const CookingRecipe* recipe, SimpleContainer& items) {
    if (recipe == nullptr || items.item(0).isEmpty() || recipe->result.isEmpty()) return false;
    const ItemStack& out = items.item(2);
    if (out.isEmpty()) return true;
    if (!isSameItemSameComponents(out, recipe->result)) return false;
    return out.count + recipe->result.count <= out.maxStackSize();
}

// AbstractFurnaceBlockEntity.burn: one of the input becomes the result.
void burn(const CookingRecipe& recipe, SimpleContainer& items) {
    ItemStack& input = items.item(0);
    ItemStack& out = items.item(2);
    if (out.isEmpty()) {
        out = recipe.result;
    } else {
        out.grow(recipe.result.count);
    }
    // A wet sponge dried with an empty bucket in the fuel slot gives up its water into it.
    if (!input.isEmpty() && input.type().name == "wet_sponge" && !items.item(1).isEmpty() && items.item(1).type().name == "bucket") {
        if (const auto full = itemRegistry().find("water_bucket")) items.item(1) = ItemStack(*full, 1);
    }
    input.shrink(1);
    if (input.isEmpty()) input = ItemStack();
}

}  // namespace

FurnaceTickResult tickFurnace(BlockStorage& storage, const RecipeManager* recipes) {
    FurnaceState& f = storage.furnace;
    SimpleContainer& items = storage.items;
    FurnaceTickResult result;
    const bool wasLit = f.litTimeRemaining > 0;
    // Another kind of thing in the input slot starts the cooking over (AbstractFurnaceBlockEntity.setItem).
    const int inputNow = items.item(0).isEmpty() ? 0 : static_cast<int>(itemId(items.item(0).item));
    if (f.lastInput != -1 && f.lastInput != inputNow && f.cookingProgress != 0) f.cookingProgress = 0;
    f.lastInput = inputNow;

    if (f.litTimeRemaining > 0) --f.litTimeRemaining;
    const ItemStack& fuel = items.item(1);
    const bool hasInput = !items.item(0).isEmpty();
    const bool hasFuel = !fuel.isEmpty();
    const CookingRecipe* recipe = hasInput && recipes != nullptr ? recipes->findCooking(cookingKindOf(storage.kind), items.item(0)) : nullptr;
    // AbstractFurnaceBlockEntity.getTotalCookTime: a "fast cooking" block (the smoker and the blast furnace, speed_default 2.0) takes half the
    // recipe's time, rounded up, and its progress goes up by one a tick like any furnace's.
    const bool fast = storage.kind != StorageKind::Furnace;
    const auto totalFor = [fast](const CookingRecipe& r) { return fast ? (r.cookingTime + 1) / 2 : r.cookingTime; };
    if (f.litTimeRemaining > 0 || (hasFuel && hasInput)) {
        if (recipe != nullptr) f.cookingTotalTime = totalFor(*recipe);
        if (f.litTimeRemaining <= 0 && canBurn(recipe, items)) {  // light the next piece of fuel
            const int duration = fuelBurnTicks(fuel, storage.kind);
            f.litTimeRemaining = duration;
            f.litTotalTime = duration;
            if (duration > 0) {
                ItemStack& stack = items.item(1);
                const Item remainder = craftingRemainder(stack.item);
                if (remainder != Item::Air && stack.count == 1) {  // a lava bucket leaves its bucket
                    stack = ItemStack(remainder, 1);
                } else {
                    stack.shrink(1);
                    if (stack.isEmpty()) stack = ItemStack();
                }
            }
        }
        if (f.litTimeRemaining > 0 && canBurn(recipe, items)) {
            f.cookingProgress += 1;
            if (f.cookingProgress >= f.cookingTotalTime) {
                f.cookingProgress = 0;
                f.cookingTotalTime = totalFor(*recipe);
                burn(*recipe, items);
                ++f.recipesUsed[recipe->id];
            }
        } else {
            f.cookingProgress = 0;
        }
    } else if (f.cookingProgress > 0) {  // the fire is out: the progress runs back at twice the speed
        f.cookingProgress = std::clamp(f.cookingProgress - 2, 0, std::max(f.cookingTotalTime, 0));
    }
    const bool lit = f.litTimeRemaining > 0;
    result.lit = lit;
    result.litChanged = lit != wasLit;
    return result;
}

int collectFurnaceExperience(FurnaceState& state, const RecipeManager* recipes, float random) {
    int points = 0;
    for (const auto& [id, count] : state.recipesUsed) {
        float xp = 0.0f;
        if (recipes != nullptr) {
            for (const CookingRecipe& r : recipes->cooking()) {
                if (r.id == id) {
                    xp = r.experience;
                    break;
                }
            }
        }
        const float total = static_cast<float>(count) * xp;
        int whole = static_cast<int>(std::floor(total));
        const float fraction = total - static_cast<float>(whole);
        if (fraction != 0.0f && random < fraction) ++whole;
        points += whole;
    }
    state.recipesUsed.clear();
    return points;
}

// ---------------------------------------------------------------------------------------------------------------
// Brewing stands

namespace {

// The potion a bottle holds as a recipe sees it: its own type, or "water" for a bottle that carries none (the game's
// potion_contents is never absent, and a bottle that was just filled with water is the one that has no effects).
std::string potionOf(const ItemStack& stack) { return stack.potion.isEmpty() ? std::string("water") : stack.potion.type; }

// BrewingStandBlockEntity.isBrewable: the first bottle of the three that the ingredient would brew, and if so which recipe
// that is (null when none of them can be brewed).
const BrewingRecipe* bottleRecipe(const RecipeManager& recipes, SimpleContainer& items) {
    const ItemStack& reagent = items.item(3);
    if (reagent.isEmpty()) return nullptr;
    for (int slot = 0; slot < 3; ++slot) {
        const ItemStack& bottle = items.item(slot);
        if (bottle.isEmpty() || !isPotionBottle(bottle.item)) continue;
        if (const BrewingRecipe* recipe = recipes.findBrewing(bottle.item, potionOf(bottle), reagent.item)) return recipe;
    }
    return nullptr;
}

// BrewingStandBlockEntity.doBrew: every bottle that can be brewed becomes what the ingredient makes of it (they keep the wear
// and the name they had: the game replaces the potion_contents component only), and one ingredient is used up.
void doBrew(const RecipeManager& recipes, SimpleContainer& items) {
    const ItemStack& reagent = items.item(3);
    for (int slot = 0; slot < 3; ++slot) {
        ItemStack& bottle = items.item(slot);
        if (bottle.isEmpty()) continue;
        const BrewingRecipe* recipe = recipes.findBrewing(bottle.item, potionOf(bottle), reagent.item);
        if (recipe == nullptr) continue;
        ItemStack brewed = bottle.copyWithCount(1);
        brewed.item = recipe->output;
        brewed.potion = makePotionContents(recipe->outputPotion);
        brewed.tintColor = brewed.potion.color;
        bottle = std::move(brewed);
    }
    ItemStack& ingredient = items.item(3);
    ingredient.shrink(1);
    if (ingredient.isEmpty()) ingredient = ItemStack();
}

}  // namespace

BrewingTickResult tickBrewingStand(BlockStorage& storage, const RecipeManager* recipes) {
    BrewingTickResult result;
    BrewingState& b = storage.brewing;
    SimpleContainer& items = storage.items;
    // A piece of blaze powder goes into the fuel count when there is none left, and never before (BrewingStandBlockEntity.serverTick).
    ItemStack& powder = items.item(4);
    if (b.fuel <= 0 && !powder.isEmpty() && powder.type().name == "blaze_powder") {
        b.fuel = kBrewingPerPowder;
        powder.shrink(1);
        if (powder.isEmpty()) powder = ItemStack();
    }
    const BrewingRecipe* recipe = recipes != nullptr ? bottleRecipe(*recipes, items) : nullptr;
    if (b.brewTime > 0) {
        --b.brewTime;
        if (b.brewTime == 0) {
            if (recipe != nullptr) {  // (the mix went away mid-brew: nothing is made, and the brew just stops)
                doBrew(*recipes, items);
                result.brewed = true;
            }
        } else if (recipe == nullptr || items.item(3).type().name != b.ingredient) {
            // BrewingStandBlockEntity.serverTick: a brew stops when its ingredient goes or another one is put in (nothing is made).
            b.brewTime = 0;
        }
    } else if (recipe != nullptr && b.fuel > 0) {
        --b.fuel;
        b.brewTime = kBrewingTicks;
        b.ingredient = items.item(3).type().name;  // (BrewingStandBlockEntity.ingredient, set when the brew starts)
    }
    return result;
}

void setCrafterSlotEnabled(CrafterState& crafter, int slot, bool enabled) {
    if (slot < 0 || slot >= 9) return;
    if (enabled) crafter.disabled = static_cast<std::uint16_t>(crafter.disabled & ~(1u << slot));
    else crafter.disabled = static_cast<std::uint16_t>(crafter.disabled | (1u << slot));
}

// CrafterBlockEntity.tryCraft: the grid is read with its switched-off slots empty (the game's CraftingInput ignores them), and the first
// recipe that matches is made. One of every item that took part goes; the result is handed back for the block to throw out. A grid with
// nothing in it, or one nothing can be made of, makes nothing.
CrafterCraft craftFromGrid(BlockStorage& storage, const RecipeManager* recipes) {
    CrafterCraft out;
    if (recipes == nullptr || storage.kind != StorageKind::Crafter) return out;
    std::vector<ItemStack> grid(9);
    for (int i = 0; i < 9; ++i) {
        if (crafterSlotEnabled(storage.crafter, i)) grid[static_cast<std::size_t>(i)] = storage.items.item(i);
    }
    const CraftingInput input = CraftingInput::fromGrid(3, 3, grid);
    const std::optional<CraftingMatch> match = recipes->find(input);
    if (!match || match->result.isEmpty()) return out;
    const int keptSlot = match->kept < 0 ? -1 : (match->kept / input.width + input.top) * 3 + match->kept % input.width + input.left;
    int used = 0;
    for (int i = 0; i < 9; ++i) {
        if (!crafterSlotEnabled(storage.crafter, i)) continue;
        ItemStack& stack = storage.items.item(i);
        if (stack.isEmpty() || i == keptSlot) continue;
        const Item left = craftingRemainder(stack.item);
        if (left != Item::Air) out.remainders.emplace_back(left, 1);
        stack.shrink(1);
        if (stack.isEmpty()) stack = ItemStack();
        ++used;
    }
    if (used == 0) return out;  // (a recipe of nothing: none the game has, and nothing to spend)
    out.made = true;
    out.result = match->result;
    return out;
}

}  // namespace falcon
