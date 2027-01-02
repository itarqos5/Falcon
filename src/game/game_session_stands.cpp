#include "falcon/game/game_session.hpp"
#include "game_session_internal.hpp"

#include "falcon/util/log.hpp"
#include "falcon/world/enchantments.hpp"
#include "falcon/world/item_registry.hpp"
#include "falcon/world/vanilla_world.hpp"
#include "falcon/world/world_save.hpp"

#include <algorithm>
#include <cmath>

// GameSession: the armor stands put down in a world of this computer (ArmorStandItem.useOn). A stand goes on the block face the player
// aims at, except the bottom one, and turns to the player in steps of 45 degrees. It is drawn with the mob renderer's stand model
// (ArmorStandModel) in the pose it was given, and what it wears and holds is drawn on it.

namespace falcon {

using namespace session;

namespace {

// The slots of a stand (LocalStand::slots): what it wears, head first (the order the renderer reads them in), then what it holds.
constexpr std::size_t kStandHead = 0, kStandChest = 1, kStandLegs = 2, kStandFeet = 3, kStandMain = 4, kStandOff = 5;

// LivingEntity.getEquipmentSlotForItem: an armour piece goes in its own slot, a shield in the off hand, anything else in the main hand.
std::size_t standSlotFor(const ItemStack& stack) {
    switch (stack.type().armorSlot) {
        case EquipSlot::Head: return kStandHead;
        case EquipSlot::Chest: return kStandChest;
        case EquipSlot::Legs: return kStandLegs;
        case EquipSlot::Feet: return kStandFeet;
        case EquipSlot::OffHand: return kStandOff;
        default: return kStandMain;
    }
}

// ArmorStand.isDisabled: a hand is closed to items while the stand shows no arms (flag 4).
bool standSlotDisabled(const GameSession::LocalStand& stand, std::size_t slot) {
    return (slot == kStandMain || slot == kStandOff) && (stand.flags & 4) == 0;
}

// ArmorStand.getClickedSlot: the slot the hit height is on, if it wears or holds something there. A small stand's height is doubled first.
// The bands are the game's: feet 0.1 to 0.55 (0.9 small), legs 0.4 to 1.2, chest 0.9 (1.2 small) to 1.6, head from 1.6 up; else the main
// hand, or the off hand when only that one holds something.
std::size_t standSlotClicked(const GameSession::LocalStand& stand, double localY) {
    const bool small = (stand.flags & 1) != 0;
    const double y = small ? localY * 2.0 : localY;  // (the height over the stand's scale and age scale: a small one's is half)
    const auto has = [&](std::size_t slot) { return !stand.slots[slot].isEmpty(); };
    if (y >= 0.1 && y < 0.1 + (small ? 0.8 : 0.45) && has(kStandFeet)) return kStandFeet;
    if (y >= 0.9 + (small ? 0.3 : 0.0) && y < 0.9 + (small ? 1.0 : 0.7) && has(kStandChest)) return kStandChest;
    if (y >= 0.4 && y < 0.4 + (small ? 1.0 : 0.8) && has(kStandLegs)) return kStandLegs;
    if (y >= 1.6 && has(kStandHead)) return kStandHead;
    if (!has(kStandMain) && has(kStandOff)) return kStandOff;
    return kStandMain;
}

// ArmorStand.swapItem on one slot: an empty hand takes what is worn; a creative player's item is copied in; a single item goes on an empty
// slot; otherwise the item and what is worn trade places (a stack of several does not go on a slot that is taken).
bool swapStandSlot(ItemStack& worn, ItemStack& held, bool creative) {
    if (held.isEmpty()) {
        if (worn.isEmpty()) return false;
        held = worn;
        worn = ItemStack();
        return true;
    }
    if (creative && worn.isEmpty()) {
        worn = held.copyWithCount(1);
        return true;
    }
    if (worn.isEmpty() && held.count > 1) {
        worn = held.split(1);
        return true;
    }
    if (!worn.isEmpty() && held.count > 1) return false;
    std::swap(worn, held);
    return true;
}

}  // namespace

// ArmorStandItem.useOn: a stand on the face the player looks at, at the cell it would go in. It needs room for its box (0.5 wide and 1.975
// tall: the cell it stands in and the one above it must be air, or what a block put down would replace). Another mob or entity in the
// way is not looked at yet. One stand is used up. Its yaw is the player's, turned about and rounded to 45 degrees, as the game does it.
bool GameSession::placeArmorStand(ItemStack& stack) {
    if (remote_ || stack.isEmpty() || !target_ || stack.type().name != "armor_stand") return false;
    if (target_->face == kDown) return false;
    const std::array<int, 3> at = target_->placePosition();
    if (at[1] < kMinY || at[1] + 1 >= kMaxY) return false;
    for (int dy = 0; dy < 2; ++dy) {
        const Block cell = renderer_.level().block(at[0], at[1] + dy, at[2]);
        if (!registry_->isAir(cell) && !registry_->state(cell).has(kStateReplaceable)) return false;
    }
    LocalStand stand;
    stand.id = nextStandId_++;
    stand.x = at[0] + 0.5;
    stand.y = at[1];
    stand.z = at[2] + 0.5;
    stand.yaw = std::floor((wrapDegrees(static_cast<float>(player_.yaw) - 180.0f) + 22.5f) / 45.0f) * 45.0f;
    localStands_.push_back(stand);
    stack.shrink(1);
    falcon::log::line("put an armor stand at %d %d %d\n", at[0], at[1], at[2]);
    const std::array<double, 3> soundAt = {at[0] + 0.5, at[1] + 0.5, at[2] + 0.5};
    playWorldSound("entity.armor_stand.place", SoundSource::Neutral, 1.0f, 1.0f, &soundAt);
    return true;
}

// A structure's decorations: an armour stand a template holds (a taiga armorer's, with its helmet or chestplate on), and the End ship's
// item frame with the elytra.
// What a world saved by Minecraft keeps among its entities that is not a creature: frames, paintings, stands, boats and carts.
void GameSession::addSavedEntity(const PendingMob& pending) {
    const NbtTag& saved = *pending.saved;
    const auto stack = [](const NbtTag* item) { return item != nullptr ? stackFromNbt(savedItemStack(*item)) : ItemStack(); };
    const auto contents = [&](SimpleContainer& into) {
        const NbtTag* items = saved.get("Items");
        if (items == nullptr) return;
        for (const NbtTag& item : items->items) {
            const int slot = static_cast<int>(item.getInt("Slot"));
            if (slot >= 0 && slot < into.size()) into.setItem(slot, stack(&item));
        }
    };
    const int cx = static_cast<int>(std::floor(pending.x)), cy = static_cast<int>(std::floor(pending.y)), cz = static_cast<int>(std::floor(pending.z));
    if (pending.id == "item") {  // a dropped stack, with the age it had and what is left of its delay
        ItemStack held = stack(saved.get("Item"));
        if (held.isEmpty()) return;
        ItemEntity& item = itemEntities_.spawn(std::move(held), pending.x, pending.y, pending.z, 0.0, 0.0, 0.0,
                                               static_cast<int>(saved.getInt("PickupDelay", 0)), randomFloat() * 6.2831855f);
        item.age = static_cast<int>(saved.getInt("Age", 0));
        return;
    }
    if (pending.id == "experience_orb") {
        if (const int value = static_cast<int>(saved.getInt("Value", 0)); value > 0) {
            XpOrb& orb = xpOrbs_.spawn(value, pending.x, pending.y, pending.z, 0.0, 0.0, 0.0);
            orb.count = std::max(1, static_cast<int>(saved.getInt("Count", 1)));
            orb.age = static_cast<int>(saved.getInt("Age", 0));
        }
        return;
    }
    if (pending.id == "item_frame" || pending.id == "glow_item_frame") {
        // Facing is a Direction of six: 2 north, 3 south, 4 west, 5 east. One on a floor or a ceiling is not kept: Falcon hangs on walls only.
        const int facing = static_cast<int>(saved.getInt("Facing", 3));
        if (facing < 2 || facing > 5) return;
        static constexpr int kTurned[4] = {2, 0, 1, 3};
        LocalHanging frame;
        frame.frame = true;
        frame.glow = pending.id == "glow_item_frame";
        frame.x = cx;
        frame.y = cy;
        frame.z = cz;
        frame.facing = kTurned[facing - 2];
        frame.item = stack(saved.get("Item"));
        frame.rotation = static_cast<int>(saved.getInt("ItemRotation", 0)) & 7;
        frame.id = nextStandId_++;
        localHangings_.push_back(std::move(frame));
        return;
    }
    if (pending.id == "painting") {
        std::string asset = saved.getString("variant", "minecraft:kebab");
        asset.erase(0, asset.find(':') + 1);
        for (const PaintingVariant& variant : paintingVariants()) {
            if (variant.asset != asset) continue;
            const int facing = static_cast<int>(saved.getInt("facing", 0)) & 3;
            // The saved position is the middle of the picture: the corner it hangs from is the one whose middle that is.
            for (int y = cy - variant.height; y <= cy + variant.height; ++y) {
                for (int x = cx - variant.width; x <= cx + variant.width; ++x) {
                    for (int z = cz - variant.width; z <= cz + variant.width; ++z) {
                        const PaintingPlacement place = placePainting(x, y, z, facing, variant.width, variant.height);
                        if (std::abs(place.middle[0] - pending.x) > 0.1 || std::abs(place.middle[1] - pending.y) > 0.1 || std::abs(place.middle[2] - pending.z) > 0.1) continue;
                        LocalHanging painting;
                        painting.variant = asset;
                        painting.width = variant.width;
                        painting.height = variant.height;
                        painting.x = x;
                        painting.y = y;
                        painting.z = z;
                        painting.facing = facing;
                        painting.id = nextStandId_++;
                        localHangings_.push_back(std::move(painting));
                        return;
                    }
                }
            }
        }
        return;
    }
    if (pending.id == "armor_stand") {
        LocalStand stand;
        stand.id = nextStandId_++;
        stand.x = pending.x;
        stand.y = pending.y;
        stand.z = pending.z;
        stand.yaw = pending.yaw;
        stand.flags = (saved.getBool("Small", false) ? 1 : 0) | (saved.getBool("ShowArms", false) ? 4 : 0) | (saved.getBool("NoBasePlate", false) ? 8 : 0);
        if (const NbtTag* pose = saved.get("Pose")) {
            static constexpr const char* kParts[6] = {"Head", "Body", "LeftArm", "RightArm", "LeftLeg", "RightLeg"};
            for (std::size_t part = 0; part < 6; ++part) {
                const NbtTag* turn = pose->get(kParts[part]);
                if (turn == nullptr || turn->items.size() != 3) continue;
                for (std::size_t axis = 0; axis < 3; ++axis) stand.pose[part][axis] = static_cast<float>(turn->items[axis].real);
            }
        }
        if (const NbtTag* equipment = saved.get("equipment")) {
            static constexpr const char* kSlots[6] = {"head", "chest", "legs", "feet", "mainhand", "offhand"};
            for (std::size_t slot = 0; slot < 6; ++slot) stand.slots[slot] = stack(equipment->get(kSlots[slot]));
        }
        localStands_.push_back(stand);
        return;
    }
    if (pending.id.ends_with("_boat") || pending.id.ends_with("_raft")) {
        LocalBoat boat;
        boat.type = pending.id;
        boat.body.x = boat.xo = pending.x;
        boat.body.y = boat.yo = pending.y;
        boat.body.z = boat.zo = pending.z;
        boat.body.yaw = boat.yawo = pending.yaw;
        if (pending.id.find("_chest_") != std::string::npos) {
            boat.chest = std::make_shared<SimpleContainer>(27);
            contents(*boat.chest);
        }
        boat.id = nextBoatId_++;
        localBoats_.push_back(std::move(boat));
        return;
    }
    if (pending.id.ends_with("minecart")) {
        LocalMinecart cart;
        cart.type = pending.id;
        cart.body.x = cart.xo = pending.x;
        cart.body.y = cart.yo = pending.y;
        cart.body.z = cart.zo = pending.z;
        cart.body.yaw = cart.yawo = pending.yaw;
        cart.items = SimpleContainer(pending.id == "chest_minecart" ? 27 : pending.id == "hopper_minecart" ? 5 : 0);
        contents(cart.items);
        cart.fuel = static_cast<int>(saved.getInt("Fuel", 0));
        cart.command = saved.getString("Command");
        cart.id = nextMinecartId_++;
        localMinecarts_.push_back(std::move(cart));
    }
}

void GameSession::addStructureStand(const PendingMob& pending) {
    if (pending.saved) {
        addSavedEntity(pending);
        return;
    }
    if (pending.id == "item_frame") {
        LocalHanging frame;
        frame.frame = true;
        frame.x = static_cast<int>(std::floor(pending.x));
        frame.y = static_cast<int>(std::floor(pending.y));
        frame.z = static_cast<int>(std::floor(pending.z));
        frame.facing = static_cast<int>(pending.yaw / 90.0f) & 3;
        if (const auto item = itemRegistry().find(pending.mainHand)) frame.item = ItemStack(*item, 1);
        frame.id = nextStandId_++;
        localHangings_.push_back(std::move(frame));
        return;
    }
    if (pending.id != "armor_stand") return;
    LocalStand stand;
    stand.id = nextStandId_++;
    stand.x = pending.x;
    stand.y = pending.y;
    stand.z = pending.z;
    stand.yaw = pending.yaw;
    for (std::size_t part = 0; part < 2; ++part) stand.pose[part] = {pending.pose[part * 3], pending.pose[part * 3 + 1], pending.pose[part * 3 + 2]};
    for (std::size_t slot = 0; slot < pending.armor.size(); ++slot) {
        if (pending.armor[slot].empty()) continue;
        if (const auto item = itemRegistry().find(pending.armor[slot])) stand.slots[slot] = ItemStack(*item, 1);
    }
    localStands_.push_back(stand);
}

// LivingEntity.travel for a stand: gravity 0.08 a tick with a drag of 0.98, until its feet meet a block.
void GameSession::tickStands() {
    for (LocalStand& stand : localStands_) {
        const int cx = static_cast<int>(std::floor(stand.x)), cz = static_cast<int>(std::floor(stand.z));
        if (!renderer_.level().isLoaded(cx, cz)) continue;
        const auto rests = [&](double y) {  // whether a stand with its feet at y is into a block
            const Aabb feet{stand.x - 0.25, y, stand.z - 0.25, stand.x + 0.25, y + 0.001, stand.z + 0.25};
            for (int bx = static_cast<int>(std::floor(feet.minX)); bx <= static_cast<int>(std::floor(feet.maxX)); ++bx) {
                for (int bz = static_cast<int>(std::floor(feet.minZ)); bz <= static_cast<int>(std::floor(feet.maxZ)); ++bz) {
                    for (int by = static_cast<int>(std::floor(y)) - 1; by <= static_cast<int>(std::floor(y)); ++by) {  // (a fence stands up into the cell above)
                        if (by < kMinY || by >= kMaxY) continue;
                        const VoxelShape shape = collisionShapes().shape(renderer_.level().block(bx, by, bz));
                        if (!shape.empty() && shape.intersects(feet, bx, by, bz)) return true;
                    }
                }
            }
            return false;
        };
        if (rests(stand.y - 0.002)) {
            stand.vy = 0.0;
            continue;
        }
        stand.vy = (stand.vy - 0.08) * 0.98;
        double left = -stand.vy;
        while (left > 0.0) {
            const double step = std::min(left, 1.0 / 32.0);
            if (rests(stand.y - step)) {
                stand.vy = 0.0;
                break;
            }
            stand.y -= step;
            left -= step;
        }
    }
    std::erase_if(localStands_, [](const LocalStand& stand) { return stand.y < kMinY - 64; });  // (the void takes it)
}

// ArmorStandRenderer: the stand is lit where its feet are, and drawn with its pose, flags, worn armour and held item.
void GameSession::renderLocalStands(const std::array<double, 3>& camPos) {
    if (remote_ || !mobs_ || localStands_.empty()) return;
    const Matrix4f viewProj = renderer_.viewProjection();
    const double maxDist = static_cast<double>(renderDistance()) * 16.0;
    const double maxDistSq = maxDist * maxDist;
    const float fogEnd = static_cast<float>(renderDistance()) * 16.0f;
    const std::array<float, 3> fogColor = renderer_.fogColor();
    const std::array<float, 2> fogRange = renderer_.fogRange(fogEnd);
    const auto envFog = renderer_.envFog();
    for (const GameSession::LocalStand& stand : localStands_) {
        const double dx = stand.x - camPos[0], dz = stand.z - camPos[2];
        if (dx * dx + dz * dz > maxDistSq) continue;
        if (!renderer_.isChunkVisible(chunkOf(static_cast<int>(std::floor(stand.x))), chunkOf(static_cast<int>(std::floor(stand.z))))) continue;
        int sky = 15, block = 0;
        renderer_.lightAtWithCarried(static_cast<int>(std::floor(stand.x)), static_cast<int>(std::floor(stand.y)), static_cast<int>(std::floor(stand.z)), sky, block);
        MobPose pose;
        pose.position = {stand.x, stand.y, stand.z};
        pose.bodyYaw = stand.yaw;
        pose.standFlags = stand.flags;
        pose.standPose = stand.pose;
        pose.light = entityLightColor(sky, block, static_cast<float>(services_.options.gamma));
        pose.skyLight = sky;
        pose.blockLight = block;
        for (int slot = 0; slot < 4; ++slot) {  // head, chest, legs, feet
            if (!stand.slots[static_cast<std::size_t>(slot)].isEmpty()) {
                pose.armor[static_cast<std::size_t>(slot)] = stand.slots[static_cast<std::size_t>(slot)].type().name;
                pose.armorTint[static_cast<std::size_t>(slot)] = stand.slots[static_cast<std::size_t>(slot)].tintColor;  // (dyed leather on the stand)
            }
        }
        if (!stand.slots[4].isEmpty()) pose.mainHand = stand.slots[4].type().name;
        mobs_->render(viewProj, camPos, "armor_stand", pose, fogColor, fogRange, envFog);
    }
}

// ArmorStand.hurtServer for a blow by a player. An adventure player may not break one (Abilities.mayBuild). A creative player breaks it at once,
// and nothing drops. In survival the first blow only sets it wobbling (lastHit); a second within five ticks breaks it: the stand itself drops
// where it stands (brokenByPlayer), and what it wears drops one block up (brokenByAnything), except what the curse of vanishing destroys.
// The drops follow the entity_drops rule, as the frames' do. The hit sound on the first blow is the game's hurt sound, heard here instead of
// the wobble, which is not drawn yet.
void GameSession::hitLocalStand(int id) {
    const auto it = std::find_if(localStands_.begin(), localStands_.end(), [id](const GameSession::LocalStand& stand) { return stand.id == id; });
    if (it == localStands_.end() || info_.gameType == 2) return;
    const int bx = static_cast<int>(std::floor(it->x)), by = static_cast<int>(std::floor(it->y)), bz = static_cast<int>(std::floor(it->z));
    const std::array<double, 3> where = {bx + 0.5, by + 0.5, bz + 0.5};
    // ArmorStand.showBreakingParticles: ten splinters of oak planks from two thirds of the way up.
    const auto splinters = [&] {
        const float layer = static_cast<float>(models_.layerFor("block/oak_planks"));
        std::normal_distribution<double> spread(0.0, 1.0);
        const double height = (it->flags & 1) != 0 ? 0.9875 : 1.975;
        for (int i = 0; i < 10; ++i) {
            particles_.spawnTerrainBit(it->x + spread(rng_) * 0.125, it->y + height * 2.0 / 3.0 + spread(rng_) * height * 0.25, it->z + spread(rng_) * 0.125,
                                       spread(rng_) * 0.05, spread(rng_) * 0.05, spread(rng_) * 0.05, static_cast<int>(layer), 0xFFFFFF);
        }
    };
    if (creative()) {
        playWorldSound("entity.armor_stand.break", SoundSource::Neutral, 1.0f, 1.0f, &where);
        splinters();
        localStands_.erase(it);
        return;
    }
    if (gameTime() - it->lastHit > 5) {
        it->lastHit = gameTime();
        playWorldSound("entity.armor_stand.hit", SoundSource::Neutral, 0.3f, 1.0f, &where);
        return;
    }
    playWorldSound("entity.armor_stand.break", SoundSource::Neutral, 1.0f, 1.0f, &where);
    splinters();
    if (gameRuleOn("entity_drops")) {
        if (const auto stand = itemRegistry().find("armor_stand"); stand && *stand != Item::Air) {
            itemEntities_.spawn(ItemStack(*stand, 1), where[0], where[1], where[2], (randomFloat() - 0.5) * 0.2, 0.1, (randomFloat() - 0.5) * 0.2, 10, randomFloat() * 6.2831855f);
        }
        const EnchantmentRegistry* registry = enchantments();
        for (ItemStack& worn : it->slots) {
            if (worn.isEmpty()) continue;
            if (registry == nullptr || !enchantmentDestroysOnDeath(worn, *registry)) {
                itemEntities_.spawn(worn, where[0], where[1] + 1.0, where[2], (randomFloat() - 0.5) * 0.2, 0.1, (randomFloat() - 0.5) * 0.2, 10, randomFloat() * 6.2831855f);
            }
            worn = ItemStack();
        }
    }
    localStands_.erase(it);
}

// ArmorStand.interactAt, for a stand that exists and a world that is not a remote one: an empty hand takes from the slot the hit is on
// (when that slot has nothing, from the main hand); with an item, the item goes to its own slot, unless that hand is closed to items.
bool GameSession::interactLocalStand(int id, bool offhand, double hitY) {
    if (remote_) return false;
    LocalStand* stand = nullptr;
    for (LocalStand& candidate : localStands_) {
        if (candidate.id == id) stand = &candidate;
    }
    if (stand == nullptr) return false;
    ItemStack& held = offhand ? inventory_.offhand() : inventory_.selectedItem();
    // ArmorStand.interact: a name tag is left to the entity's own interaction (NameTagItem names the stand), so the stand never takes it in a hand.
    if (!held.isEmpty() && held.type().name == "name_tag") return false;
    if (held.isEmpty()) {
        const std::size_t clicked = standSlotClicked(*stand, hitY - stand->y);
        const std::size_t target = standSlotDisabled(*stand, clicked) ? kStandMain : clicked;
        return swapStandSlot(stand->slots[target], held, creative());
    }
    const std::size_t slot = standSlotFor(held);
    if (standSlotDisabled(*stand, slot)) return false;
    return swapStandSlot(stand->slots[slot], held, creative());
}

// The stands of this world, for the save: where each one stands, which way it faces, its flags and what it wears and holds. Its pose is not
// kept: nothing in this game poses a stand yet.
std::vector<SavedStand> GameSession::savedStands() const {
    std::vector<SavedStand> out;
    out.reserve(localStands_.size());
    for (const GameSession::LocalStand& stand : localStands_) {
        SavedStand saved;
        saved.x = stand.x;
        saved.y = stand.y;
        saved.z = stand.z;
        saved.yaw = stand.yaw;
        saved.flags = stand.flags;
        saved.slots = stand.slots;
        out.push_back(std::move(saved));
    }
    return out;
}

void GameSession::loadStands(const std::vector<SavedStand>& stands) {
    localStands_.clear();
    nextStandId_ = 1;
    for (const SavedStand& saved : stands) {
        LocalStand stand;
        stand.id = nextStandId_++;
        stand.x = saved.x;
        stand.y = saved.y;
        stand.z = saved.z;
        stand.yaw = saved.yaw;
        stand.flags = saved.flags;
        stand.slots = saved.slots;
        localStands_.push_back(std::move(stand));
    }
    if (!localStands_.empty()) falcon::log::line("the save has %zu armor stands\n", localStands_.size());
}

}  // namespace falcon
