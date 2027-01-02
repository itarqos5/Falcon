// GameSession: the player on an animal's back. AbstractHorse.mobInteract and doPlayerRide put them there, Entity.positionRider keeps them there, and
// sneaking gets them off again. What the animal does under them is the mob's own (world/mount.hpp).
#include "falcon/game/game_session.hpp"
#include "falcon/game/screen_services.hpp"
#include "falcon/ui/gui_graphics.hpp"
#include "falcon/net/multiplayer_client.hpp"
#include "falcon/render/player_preview.hpp"

#include <algorithm>
#include <cmath>
#include <string>
#include <string_view>
#include <utility>

namespace falcon {
namespace {

constexpr double kDegreesPerRadian = 57.29577951308232;
constexpr double kRiderAttachment = 0.6;  // Player.DEFAULT_VEHICLE_ATTACHMENT: how far below the seat the rider's feet hang

// EntityTypes' passengerAttachments, and the llama's step back along its body.
double seatHeight(std::string_view species) {
    if (species == "cushion") return 0.25;
    if (species == "donkey") return 1.1125;
    if (species == "mule") return 1.2125;
    if (species == "llama") return 1.37;
    if (species == "pig") return 0.86875;
    if (species == "strider") return 1.7;
    return 1.44375;
}

std::array<double, 3> seatOf(const Mob& m) {
    const std::string_view species = m.species->id;
    const double yaw = static_cast<double>(m.yaw) / kDegreesPerRadian;
    const double back = species == "llama" ? -0.3 : 0.0;
    return {m.x - std::sin(yaw) * back, m.y + seatHeight(species) - kRiderAttachment, m.z + std::cos(yaw) * back};
}

}  // namespace

bool GameSession::interactMount(int mobId, bool offhand) {
    Mob* mob = mobSim_ ? mobSim_->find(mobId) : nullptr;
    if (mob == nullptr || mob->dead() || mob->baby() || mob->mount.ridden) return false;
    ItemStack& held = offhand ? inventory_.offhand() : inventory_.selectedItem();
    if (std::string_view(mob->species->id) == "cushion") {  // Cushion.interact: sit down, unless sneaking
        if (player_.sneaking) return false;
        const std::array<double, 3> at = {mob->x, mob->y, mob->z};
        playWorldSound("entity.cushion.sit", SoundSource::Blocks, 1.0f, 1.0f, &at);
        boardMob(mobId);
        return true;
    }
    // Equippable's body slot for a happy ghast (allowed entity: happy_ghast): any of the sixteen harnesses, on a grown one that wears none yet, with no
    // taming in it. It comes before the boarding below, which a ghast would otherwise take as a pig does.
    if (std::string_view(mob->species->id) == "happy_ghast" && !held.isEmpty() && held.type().name.ends_with("_harness") && !mob->baby() && mob->mount.bodyArmor.isEmpty()) {
        mob->mount.bodyArmor = held;
        mob->mount.bodyArmor.count = 1;
        if (!creative()) {
            held.shrink(1);
            if (held.isEmpty()) held = ItemStack();
        }
        return true;
    }
    if (!isHorseKind(mob->species->id)) {  // Pig.mobInteract, Strider.mobInteract: a saddled one carries whoever does not sneak
        if (!mob->mount.saddled || player_.sneaking) return false;
        boardMob(mobId);
        return true;
    }
    if (mob->tamed && player_.sneaking) {
        openHorseInventory(mobId);
        return true;
    }
    if (saddleMob(mobId, offhand)) return true;
    if (!held.isEmpty() && !mob->tamed) {  // AbstractHorse.makeMad: an untamed one will not have things held at it
        const std::array<double, 3> where = {mob->x, mob->y + 1.0, mob->z};
        playWorldSound(std::string("entity.") + mob->species->id + ".angry", SoundSource::Neutral, 1.0f, 1.0f, &where);
        return true;
    }
    if (player_.sneaking) return false;
    boardMob(mobId);
    return true;
}

// Equippable.interactLivingEntity with a saddle, and Mob.attemptToShearEquipment with shears on an animal that wears one and carries nobody.
bool GameSession::saddleMob(int mobId, bool offhand) {
    Mob* mob = mobSim_ ? mobSim_->find(mobId) : nullptr;
    if (mob == nullptr || mob->dead() || mob->mount.ridden) return false;
    ItemStack& held = offhand ? inventory_.offhand() : inventory_.selectedItem();
    if (held.isEmpty()) return false;
    const std::string& item = held.type().name;
    const std::array<double, 3> where = {mob->x, mob->y + static_cast<double>(mob->height) * 0.5, mob->z};
    if (item == "saddle" && canSaddle(*mob)) {
        mob->mount.saddled = true;
        mob->persistent = true;
        if (!creative()) {
            held.shrink(1);
            if (held.isEmpty()) held = ItemStack();
        }
        const std::string species = mob->species->id;
        // AbstractNautilus.getEquipSound: a nautilus's saddle has its own sound, the underwater one when it is under water. (The game asks
        // isUnderWater, the eyes; the middle of the body is the nearest test made here.)
        if (species.ends_with("nautilus")) {
            const int bx = static_cast<int>(std::floor(mob->x)), bz = static_cast<int>(std::floor(mob->z));
            const int by = static_cast<int>(std::floor(mob->y + static_cast<double>(mob->height) * 0.5));
            const bool underWater = registry_->state(renderer_.level().block(bx, by, bz)).has(kStateWater);
            playWorldSound(underWater ? "item.nautilus_saddle_underwater_equip" : "item.nautilus_saddle_equip", SoundSource::Neutral, 0.5f, 1.0f, &where);
            return true;
        }
        playWorldSound(species == "pig" || species == "strider" || species == "camel" || species == "camel_husk" ? "entity." + species + ".saddle" : std::string("entity.horse.saddle"), SoundSource::Neutral, 0.5f, 1.0f, &where);
        return true;
    }
    // Equippable's body slot, for a tamed, grown mob that wears nothing there yet: a horse's armour, a wolf armour (allowed entity: wolf), a dye carpet (allowed entities: llama and trader llama),
    // or a nautilus armour (AbstractNautilus.canUseSlot: alive, not a baby and tamed).
    const std::string_view armourSpecies = mob->species->id;
    const bool horseArmour = armourSpecies == "horse" && !horseArmorMaterial(item).empty();
    const bool wolfArmour = armourSpecies == "wolf" && item == "wolf_armor";
    const bool llamaCarpet = (armourSpecies == "llama" || armourSpecies == "trader_llama") && !llamaCarpetMaterial(item).empty();
    const bool nautilusArmour = armourSpecies == "nautilus" && !nautilusArmorMaterial(item).empty();
    if ((horseArmour || wolfArmour || llamaCarpet || nautilusArmour) && mob->tamed && !mob->baby() && mob->mount.bodyArmor.isEmpty()) {
        mob->mount.bodyArmor = held;
        mob->mount.bodyArmor.count = 1;
        mob->persistent = true;
        if (!creative()) {
            held.shrink(1);
            if (held.isEmpty()) held = ItemStack();
        }
        playWorldSound(wolfArmour ? "item.armor.equip_wolf" : nautilusArmour ? "item.armor.equip_nautilus" : llamaCarpet ? "entity.llama.swag" : "entity.horse.armor", SoundSource::Neutral, 0.5f, 1.0f, &where);
        return true;
    }
    // AbstractChestedHorse.equipChest: a chest on a tamed, grown donkey, mule or llama.
    if (item == "chest" && takesChest(mob->species->id) && mob->tamed && !mob->baby() && !mob->mount.chested) {
        mob->mount.chested = true;
        mob->mount.chest.assign(15, ItemStack());
        mob->persistent = true;
        if (!creative()) {
            held.shrink(1);
            if (held.isEmpty()) held = ItemStack();
        }
        playWorldSound("entity.donkey.chest", SoundSource::Neutral, 1.0f, 1.0f, &where);
        return true;
    }
    if (item == "shears" && !mob->mount.bodyArmor.isEmpty()) {  // (the armour comes off before the saddle)
        itemEntities_.spawn(mob->mount.bodyArmor, mob->x, mob->y + 0.5, mob->z, 0.0, 0.2, 0.0, 10, randomFloat() * 6.2831855f);
        mob->mount.bodyArmor = ItemStack();
        playWorldSound("item.shears.snip", SoundSource::Neutral, 1.0f, 1.0f, &where);
        if (mob->species != nullptr && std::string_view(mob->species->id) == "wolf") advancementEvent("player_sheared_equipment", "wolf", "wolf_armor");  // (Shear Brilliance)
        if (!creative()) damageHeldTool(1);
        return true;
    }
    if (item == "shears" && mob->mount.saddled) {
        mob->mount.saddled = false;
        if (const auto saddle = itemRegistry().find("saddle")) {
            itemEntities_.spawn(ItemStack(*saddle, 1), mob->x, mob->y + 0.5, mob->z, 0.0, 0.2, 0.0, 10, randomFloat() * 6.2831855f);
        }
        playWorldSound("item.shears.snip", SoundSource::Neutral, 1.0f, 1.0f, &where);
        if (!creative()) damageHeldTool(1);
        return true;
    }
    return false;
}

void GameSession::boardMob(int mobId) {
    Mob* mob = mobSim_ ? mobSim_->find(mobId) : nullptr;
    if (mob == nullptr) return;
    stopUsingItem();
    if (usingSpyglass_) stopUsingSpyglass();
    ridingBoatId_ = -1;
    ridingMinecartId_ = -1;
    ridingMobId_ = mobId;
    // Entity.startRiding: GameEvent.ENTITY_MOUNT at the animal's position (frequency 6), which a sculk sensor in range hears.
    if (redstone_ && !remote_) {
        redstone_->vibrate(static_cast<int>(std::floor(mob->x)), static_cast<int>(std::floor(mob->y)), static_cast<int>(std::floor(mob->z)),
                           vibration::entityMount);
    }
    // (and a warden hears it: its listener tag has entity_mount, and the rider is the one who did it)
    if (mobSim_ && !remote_) mobSim_->hearVibration(mob->x, mob->y, mob->z, true, survivalBars(), false);
    advancementEvent("started_riding");
    jumpRidingTicks_ = 0;
    jumpRidingScale_ = 0.0f;
    jumpRidingHeld_ = false;
    mob->mount.ridden = true;
    mob->path.clear();
    const std::array<double, 3> seat = seatOf(*mob);
    player_.setPosition(seat[0], seat[1], seat[2]);
    player_.xo = player_.x;
    player_.yo = player_.y;
    player_.zo = player_.z;
    player_.yaw = player_.yawO = mob->yaw;  // (doPlayerRide turns the rider the animal's way)
    player_.vx = player_.vy = player_.vz = 0.0;
    player_.fallDistance = 0.0;
    if (physics_) physics_->reset();
}

// LivingEntity.getDismountLocationForPassenger: beside the animal, on whichever side there is room, else on top of where it stands.
void GameSession::dismountMob() {
    Mob* mob = mobSim_ ? mobSim_->find(ridingMobId_) : nullptr;
    ridingMobId_ = -1;
    player_.vx = player_.vy = player_.vz = 0.0;
    player_.fallDistance = 0.0;
    if (mob == nullptr) return;
    // Entity.removeVehicle: GameEvent.ENTITY_DISMOUNT at the animal's position (frequency 5), which a sculk sensor in range hears.
    if (redstone_ && !remote_) {
        redstone_->vibrate(static_cast<int>(std::floor(mob->x)), static_cast<int>(std::floor(mob->y)), static_cast<int>(std::floor(mob->z)),
                           vibration::entityDismount);
    }
    if (std::string_view(mob->species->id) == "cushion") {
        const std::array<double, 3> at = {mob->x, mob->y, mob->z};
        playWorldSound("entity.cushion.get_up", SoundSource::Blocks, 1.0f, 1.0f, &at);
    }
    mob->mount.ridden = false;
    mob->mount.steered = false;
    mob->mount.jumpPending = 0.0f;
    const Level& level = renderer_.level();
    const double yaw = static_cast<double>(mob->yaw) / kDegreesPerRadian;
    const double out = static_cast<double>(mob->width + 0.6f) * 0.5 + 0.05;
    double x = mob->x, y = mob->y + seatHeight(mob->species->id), z = mob->z;
    // AbstractHorse.getDismountLocationForPassenger tries the side of the passenger's main hand first (yaw + 90 for the right hand, the default), then the other.
    for (const double side : {-1.0, 1.0}) {
        const double sx = mob->x + std::cos(yaw) * out * side, sz = mob->z + std::sin(yaw) * out * side;
        const int bx = static_cast<int>(std::floor(sx)), by = static_cast<int>(std::floor(mob->y + 0.01)), bz = static_cast<int>(std::floor(sz));
        if (!mobBlocks(level.block(bx, by, bz)) && !mobBlocks(level.block(bx, by + 1, bz)) && mobBlocks(level.block(bx, by - 1, bz))) {
            x = sx;
            y = mob->y;
            z = sz;
            break;
        }
    }
    player_.setPosition(x, y, z);
    player_.xo = player_.x;
    player_.yo = player_.y;
    player_.zo = player_.z;
    if (physics_) physics_->reset();
}

// The player's side of a tick on an animal, before the mobs think: what was where a tick ago, and whether they are getting off.
void GameSession::tickRidingMob(const PlayerInput& input) {
    Mob* mob = mobSim_ ? mobSim_->find(ridingMobId_) : nullptr;
    player_.xo = player_.x;
    player_.yo = player_.y;
    player_.zo = player_.z;
    player_.yawO = player_.yaw;
    player_.pitchO = player_.pitch;
    player_.vx = player_.vy = player_.vz = 0.0;
    player_.fallDistance = 0.0;
    player_.usingItem = false;
    if (mob == nullptr || mob->dead() || !mob->mount.ridden || input.shift) {  // (thrown off, or getting off)
        dismountMob();
        return;
    }
    // AbstractHorse.getRiddenInput: half as fast sideways, a quarter backwards. Without a saddle the rider has no say in it.
    const std::string_view stick = steeringItem(mob->species->id);
    const auto holds = [stick](const ItemStack& stack) { return !stack.isEmpty() && std::string_view(stack.type().name) == stick; };
    mob->mount.steered = mob->mount.saddled && (stick.empty() ? isHorseKind(mob->species->id) || std::string_view(mob->species->id).ends_with("nautilus") : holds(inventory_.selectedItem()) || holds(inventory_.offhand()));
    mob->mount.sideways = 0.5f * 0.98f * static_cast<float>((input.left ? 1 : 0) - (input.right ? 1 : 0));
    mob->mount.ahead = 0.98f * static_cast<float>((input.forward ? 1 : 0) - (input.backward ? 1 : 0));
    if (mob->mount.ahead <= 0.0f) mob->mount.ahead *= 0.25f;
    mob->mount.riderYaw = player_.yaw;
    mob->mount.riderPitch = player_.pitch;
    if (std::string_view(mob->species->id).ends_with("nautilus") && (gameTime_ % 40 == 0 || !hasEffect("breath_of_the_nautilus"))) addEffect("breath_of_the_nautilus", 60, 0, true, true);
    // LocalPlayer.aiStep: the jump is charged while the key is held and made when it is let go.
    // (LocalPlayer.aiStep: no charge at all while the jumpable vehicle's getJumpCooldown is above zero, a camel's or a nautilus's dash; the bar stays empty)
    const bool dashCooling = mob->mount.boostTime > 0 && (std::string_view(mob->species->id).starts_with("camel") || std::string_view(mob->species->id).ends_with("nautilus"));
    if (!mob->mount.steered || dashCooling) {
        jumpRidingScale_ = 0.0f;
    } else {
        if (jumpRidingTicks_ < 0 && ++jumpRidingTicks_ == 0) jumpRidingScale_ = 0.0f;
        if (jumpRidingHeld_ && !input.jump) {
            jumpRidingTicks_ = -10;
            mob->mount.jumpPending = mountJumpScale(static_cast<int>(std::floor(jumpRidingScale_ * 100.0f)));
        } else if (!jumpRidingHeld_ && input.jump) {
            jumpRidingTicks_ = 0;
            jumpRidingScale_ = 0.0f;
        } else if (jumpRidingHeld_) {
            jumpRidingScale_ = mountJumpCharge(++jumpRidingTicks_);
        }
    }
    jumpRidingHeld_ = input.jump;
    // ServerPlayer.trackEnteredOrExitedLavaOnVehicle: how far across lava the ride has come since it went in (Feels Like Home: a strider in the Overworld).
    const Block under = renderer_.level().block(static_cast<int>(std::floor(mob->x)), static_cast<int>(std::floor(mob->y + 0.01)), static_cast<int>(std::floor(mob->z)));
    if (!registry_->isAir(under) && registry_->type(under).name == "lava") {
        if (!rideLavaStart_) rideLavaStart_ = std::array<double, 2>{mob->x, mob->z};
        else if (dimension_ == 0) {
            advancementEvent("ride_entity_in_lava", mob->species->id, "", "", "", "", "", 0, std::hypot(mob->x - (*rideLavaStart_)[0], mob->z - (*rideLavaStart_)[1]));
        }
    } else {
        rideLavaStart_.reset();
    }
}

void GameSession::openHorseInventory(int mobId) {
    Mob* mob = mobSim_ ? mobSim_->find(mobId) : nullptr;
    if (mob == nullptr || mob->dead() || mob->baby() || !mob->tamed || !isHorseKind(mob->species->id)) return;
    const std::string species = mob->species->id;
    stopUsingItem();
    horseMenu_ = std::make_unique<HorseMenu>(inventoryMenu_->player(), takesSaddle(species), species == "horse", mountColumns(*mob));
    if (mob->mount.saddled) {
        if (const auto saddle = itemRegistry().find("saddle")) horseMenu_->gear().item(0) = ItemStack(*saddle, 1);
    }
    horseMenu_->gear().item(1) = mob->mount.bodyArmor;
    horseMenu_->drawMount = [this, mobId](GuiGraphics& g, int x0, int y0, int x1, int y1, float mouseX, float mouseY) {
        if (const Mob* shown = mobSim_ ? mobSim_->find(mobId) : nullptr) drawMountPreview(g, x0, y0, x1, y1, mouseX, mouseY, shown->species->id, shown->mount.variant, shown->height);
    };
    horseContainerId_ = 0;
    for (int i = 0; i < horseMenu_->chest().size() && i < static_cast<int>(mob->mount.chest.size()); ++i) horseMenu_->chest().item(i) = mob->mount.chest[static_cast<std::size_t>(i)];
    horseMenu_->onClicked = [this](int, int, ClickType, const std::vector<std::pair<int, ItemStack>>&, const ItemStack&) { syncHorseMenu(); };
    horseMenu_->onRemoved = [this] {
        syncHorseMenu();
        horseMenuMobId_ = -1;
    };
    horseMenuMobId_ = mobId;
    horseMenuTitle_ = services_.language.get("entity.minecraft." + species);
    horseOpenRequested_ = true;
}

void GameSession::drawMountPreview(GuiGraphics& g, int x0, int y0, int x1, int y1, float mouseX, float mouseY, const std::string& type, int variant, float height) {
    if (!playerPreview_ || horseMenu_ == nullptr) return;
    PlayerPreview::View view;
    view.x0 = x0;
    view.y0 = y0;
    view.x1 = x1;
    view.y1 = y1;
    view.guiScale = std::max(g.guiScale(), 1);
    view.scale = 17.0f;    // AbstractMountInventoryScreen: scale 17, offset 0.25
    view.offsetY = 0.25f;
    view.mouseX = mouseX;
    view.mouseY = mouseY;
    PlayerPreview::Mount mount;
    mount.type = type;
    mount.coat = coatPicture(type, variant);
    if (mount.coat.empty()) mount.coat = type == "donkey" || type == "mule" ? "horse/" + type : type + "/" + type;
    mount.markings = markingsPicture(type, variant);
    mount.saddled = !horseMenu_->gear().item(0).isEmpty();
    if (const ItemStack& armor = horseMenu_->gear().item(1); !armor.isEmpty()) mount.armor = horseArmorMaterial(armor.type().name);
    mount.height = height;
    const Image picture = playerPreview_->renderMount(view, mount);
    g.textures().add("falcon:mount_preview", picture);
    g.blit(g.textures().get("falcon:mount_preview"), x0, y0, 0.0f, 0.0f, x1 - x0, y1 - y0, x1 - x0, y1 - y0);
}

void GameSession::openRemoteMount(int containerId, int columns, int entityId) {
    const net::RemotePlayer* animal = remote_ ? remote_->entity(entityId) : nullptr;
    const std::string* type = animal != nullptr ? remote_->mobName(animal->type) : nullptr;
    if (type == nullptr) {
        if (remote_) remote_->sendContainerClose(containerId);
        return;
    }
    const std::string species = *type;
    const bool llama = species == "llama" || species == "trader_llama";
    stopUsingItem();
    horseMenu_ = std::make_unique<HorseMenu>(inventoryMenu_->player(), !llama, llama || species == "horse" || species == "zombie_horse", std::clamp(columns, 0, 5), llama);
    horseMenu_->onClicked = [this, containerId](int slot, int button, ClickType click, const std::vector<std::pair<int, ItemStack>>& changed, const ItemStack& carried) {
        if (remote_ && remote_->inPlay()) remote_->sendContainerClick(containerId, slot, button, static_cast<int>(click), changed, carried);
    };
    horseMenu_->onRemoved = [this, containerId] {
        if (remote_ && remote_->inPlay() && horseContainerId_ == containerId) remote_->sendContainerClose(containerId);
        horseContainerId_ = 0;
    };
    const float height = species == "llama" || species == "trader_llama" ? 1.87f : species == "donkey" ? 1.5f : species == "camel" ? 2.375f : 1.6f;
    horseMenu_->drawMount = [this, species, height](GuiGraphics& g, int x0, int y0, int x1, int y1, float mouseX, float mouseY) {
        drawMountPreview(g, x0, y0, x1, y1, mouseX, mouseY, species, 0, height);
    };
    horseContainerId_ = containerId;
    horseMenuMobId_ = -1;
    horseMenuTitle_ = services_.language.get("entity.minecraft." + species);
    horseOpenRequested_ = true;
}

bool GameSession::openRiddenInventory() {
    if (remote_) {  // MultiPlayerGameMode.isServerControlledInventory: on an animal with a window of its own, or a chest boat, the server opens it
        if (!riding()) return false;
        const net::RemotePlayer* vehicle = remote_->entity(remote_->vehicle());
        const std::string* type = vehicle != nullptr ? remote_->mobName(vehicle->type) : nullptr;
        if (type == nullptr) return false;
        const std::string& t = *type;
        const bool own = isHorseKind(t) || t == "trader_llama" || t == "camel" || t == "skeleton_horse" || t == "zombie_horse" || t.ends_with("_chest_boat") || t.ends_with("_chest_raft") ||
                         t.ends_with("nautilus");
        if (own) remote_->sendOpenInventory();
        return own;
    }
    if (LocalBoat* boat = ridingLocalBoat() ? localBoat(ridingBoatId_) : nullptr; boat != nullptr && boat->chest) {
        openBoatChest(*boat);  // (AbstractChestBoat.openCustomInventoryScreen)
        return true;
    }
    const Mob* mob = ridingMobId_ >= 0 && mobSim_ ? mobSim_->find(ridingMobId_) : nullptr;
    if (mob == nullptr || !isHorseKind(mob->species->id)) return false;
    openHorseInventory(ridingMobId_);  // (nothing opens on an untamed one: AbstractHorse.openCustomInventoryScreen)
    return true;
}

void GameSession::syncHorseMenu() {
    Mob* mob = horseMenuMobId_ >= 0 && mobSim_ ? mobSim_->find(horseMenuMobId_) : nullptr;
    if (horseMenu_ == nullptr || mob == nullptr || mob->dead()) return;
    mob->mount.saddled = !horseMenu_->gear().item(0).isEmpty();
    mob->mount.bodyArmor = horseMenu_->gear().item(1);
    for (int i = 0; i < horseMenu_->chest().size() && i < static_cast<int>(mob->mount.chest.size()); ++i) mob->mount.chest[static_cast<std::size_t>(i)] = horseMenu_->chest().item(i);
    if (mob->mount.saddled) mob->persistent = true;
}

void GameSession::tickHorseMenu() {
    const Mob* mob = mobSim_ ? mobSim_->find(horseMenuMobId_) : nullptr;
    if (mob != nullptr && !mob->dead()) {
        const double dx = mob->x - player_.x, dy = mob->y - player_.y, dz = mob->z - player_.z;
        if (dx * dx + dy * dy + dz * dz <= 64.0) return;
        syncHorseMenu();
    }
    horseMenuMobId_ = -1;
    containerCloseRequested_ = true;
}

bool GameSession::boostMount(bool offhand) {
    Mob* mob = ridingMobId_ >= 0 && mobSim_ ? mobSim_->find(ridingMobId_) : nullptr;
    ItemStack& held = offhand ? inventory_.offhand() : inventory_.selectedItem();
    if (mob == nullptr || held.isEmpty() || !mob->mount.saddled) return false;
    const std::string_view stick = steeringItem(mob->species->id);
    if (stick.empty() || std::string_view(held.type().name) != stick || !startBoost(mob->mount, randomFloat())) return false;
    if (!creative() && held.isDamageable()) {  // consumeItemDamage: 7 for a pig, 1 for a strider; a stick worn through is a fishing rod again
        advancementEvent("item_durability_changed", mob->species->id, held.type().name);  // (This Boat Has Legs: the entity is what is ridden)
        // FoodOnAStickItem.use: hurtAndConvertOnBreak(consumeItemDamage), so unbreaking takes its share of those points first.
        const int points = std::string_view(mob->species->id) == "pig" ? 7 : 1;
        int wear = 0;
        for (int i = 0; i < points; ++i) wear += wearSkipped(held) ? 0 : 1;
        held.damage += wear;
        if (held.damage >= held.maxDamage()) {
            const auto rod = itemRegistry().find("fishing_rod");
            held = rod ? ItemStack(*rod, 1) : ItemStack();
        }
    }
    return true;
}

bool GameSession::showsJumpBar() const {
    const Mob* mob = ridingMobId_ >= 0 && mobSim_ ? mobSim_->find(ridingMobId_) : nullptr;
    // (LocalPlayer.jumpableVehicle: any PlayerRideableJumping that can jump, so a saddled camel too, Camel.canJump)
    return mob != nullptr && (isHorseKind(mob->species->id) || std::string_view(mob->species->id).starts_with("camel") || std::string_view(mob->species->id).ends_with("nautilus")) &&
           mob->mount.saddled;
}

// JumpableVehicleBarRenderer: it takes the experience bar's place.
void GameSession::drawJumpBar(GuiGraphics& g, int guiWidth, int guiHeight) {
    const int left = (guiWidth - 182) / 2, top = guiHeight - 24 - 5;
    g.blitSprite("hud/jump_bar_background", left, top, 182, 5);
    // JumpableVehicleBar.extractBackground: while a camel's dash or a nautilus's dash cools down (getJumpCooldown above zero: 55 and 40 ticks, in mount.boostTime),
    // the bar is the cooldown sprite and shows no charge.
    const Mob* rider = ridingMobId_ >= 0 && mobSim_ ? mobSim_->find(ridingMobId_) : nullptr;
    if (rider != nullptr && rider->mount.boostTime > 0 && (std::string_view(rider->species->id).starts_with("camel") || std::string_view(rider->species->id).ends_with("nautilus"))) {
        g.blitSprite("hud/jump_bar_cooldown", left, top, 182, 5);
        return;
    }
    // JumpableVehicleBar: the fill is Mth.lerpDiscrete(scale, 0, 182), which is floor(scale * 181) pixels.
    if (const int filled = static_cast<int>(std::floor(jumpRidingScale_ * 181.0f)); filled > 0) {
        g.pushScissor(left, top, left + std::min(filled, 182), top + 5);
        g.blitSprite("hud/jump_bar_progress", left, top, 182, 5);
        g.popScissor();
    }
}

// Entity.positionRider, after the animal has moved.
void GameSession::seatOnMob() {
    Mob* mob = ridingMobId_ >= 0 && mobSim_ ? mobSim_->find(ridingMobId_) : nullptr;
    if (mob == nullptr) return;
    if (!mob->mount.ridden || mob->dead()) {
        dismountMob();
        return;
    }
    const std::array<double, 3> seat = seatOf(*mob);
    player_.x = seat[0];
    player_.y = seat[1];
    player_.z = seat[2];
    player_.onGround = mob->onGround;
    if (const float fall = std::exchange(mob->mount.landedFall, 0.0f); fall > 3.0f && survivalBars()) {  // Entity.propagateFallToPassengers
        if (const int damage = static_cast<int>(std::floor((fall - 3.0f) * 0.5f)); damage > 0) fallDamage(damage);
    }
}

}  // namespace falcon
