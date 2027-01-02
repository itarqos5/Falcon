// The sulfur cube's side of the player and the items: what it swallows, what is done to it by hand, and its bucket (SulfurCube.mobInteract).
#include <cmath>
#include <string>

#include "falcon/game/game_session.hpp"
#include "falcon/world/breeding.hpp"
#include "falcon/world/mob.hpp"
#include "falcon/world/sulfur_cube.hpp"

namespace falcon {

int GameSession::sulfurArchetypeOf(Item item) const {
    if (animalFoods_ == nullptr || item == Item::Air) return -1;
    for (std::size_t i = 0; i < kSulfurArchetypes.size(); ++i) {
        if (animalFoods_->inTag(kSulfurArchetypes[i].tag, item)) return static_cast<int>(i);
    }
    return -1;
}

// Takes a block in: the one it had comes out first (SulfurCube.equipItem).
void GameSession::giveCubeBlock(Mob& mob, Item item) {
    const int kind = sulfurArchetypeOf(item);
    const auto block = blockRegistry().find(itemRegistry().item(item).name);
    if (kind < 0 || !block) return;
    if (mob.carried != Block::Air) {
        if (const auto old = itemRegistry().find(blockRegistry().type(mob.carried).name)) {
            itemEntities_.spawn(ItemStack(*old, 1), mob.x, mob.y + mob.height, mob.z, 0.0, 0.2, 0.0, 40, randomFloat() * 6.2831855f);
        }
    }
    mob.carried = *block;
    mob.variant = kind + 1;
    mob.persistent = true;
    const std::array<double, 3> where = {mob.x, mob.y + 0.5, mob.z};
    playWorldSound("entity.sulfur_cube.absorb", SoundSource::Neutral, 1.0f, 1.0f, &where);
}

bool GameSession::useOnSulfurCube(Mob& mob, bool offhand) {
    ItemStack& held = offhand ? inventory_.offhand() : inventory_.selectedItem();
    if (held.isEmpty()) return false;
    const std::string name = held.type().name;
    const std::array<double, 3> where = {mob.x, mob.y + 0.5, mob.z};
    const auto useOne = [&] {
        if (creative()) return;
        held.shrink(1);
        if (held.isEmpty()) held = ItemStack();
    };
    if (mob.baby()) {  // a slime ball takes a tenth off what is left of its growing
        if (name != "slime_ball") return false;
        mobSim_->setAge(mob.id, mob.growingAge - mob.growingAge / 10);
        playWorldSound("entity.sulfur_cube.eat", SoundSource::Neutral, 1.0f, 1.0f, &where);
        useOne();
        return true;
    }
    if (mob.ignited) return false;
    const bool explosive = mob.variant > 0 && kSulfurArchetypes[static_cast<std::size_t>(mob.variant - 1)].fuse > 0;
    if (explosive && (name == "flint_and_steel" || name == "fire_charge")) {
        mob.ignited = true;
        mob.stateTicks = kSulfurArchetypes[static_cast<std::size_t>(mob.variant - 1)].fuse;
        playWorldSound("entity.tnt.primed", SoundSource::Neutral, 1.0f, 1.0f, &where);
        if (!creative()) {
            if (name == "flint_and_steel") damageHeldTool(1);
            else useOne();
        }
        return true;
    }
    if (name == "shears" && mob.carried != Block::Air) {
        if (const auto item = itemRegistry().find(blockRegistry().type(mob.carried).name)) {
            itemEntities_.spawn(ItemStack(*item, 1), mob.x, mob.y + mob.height, mob.z, 0.0, 0.2, 0.0, 10, randomFloat() * 6.2831855f);
        }
        mob.carried = Block::Air;
        mob.variant = 0;
        mob.pickupTimer = 100;  // (it leaves what is on the ground alone for five seconds)
        playWorldSound("entity.sulfur_cube.eject", SoundSource::Neutral, 1.0f, 1.0f, &where);
        if (!creative()) damageHeldTool(1);
        return true;
    }
    const Item item = held.item;
    if (sulfurArchetypeOf(item) >= 0) {
        if (mob.carried != Block::Air && blockRegistry().type(mob.carried).name == name) return false;
        giveCubeBlock(mob, item);
        // (Player.interactOn: PlayerInteractedWithEntity with what was held, the cube grown: give_tnt_directly, uh_oh)
        advancementEvent("player_interacted_with_entity", "sulfur_cube", name, "", "", "", "", -1, -1.0, {"is_baby=false"});
        useOne();
        swingArm(offhand);
        return true;
    }
    // Bucketable: only an empty one here, as the bucket does not carry the block.
    if (name == "bucket" && mob.carried == Block::Air) {
        const auto filled = itemRegistry().find("sulfur_cube_bucket");
        if (!filled) return false;
        playWorldSound("item.bucket.fill_sulfur_cube", SoundSource::Neutral, 1.0f, 1.0f, &where);
        if (creative()) {
            ItemStack made(*filled, 1);
            inventory_.add(made);
        } else if (held.count <= 1) {
            held = ItemStack(*filled, 1);
        } else {
            held.shrink(1);
            ItemStack made(*filled, 1);
            if (!inventory_.add(made)) dropFromPlayer(made);
        }
        mobSim_->remove([id = mob.id](const Mob& m) { return m.id == id; });
        return true;
    }
    return false;
}

bool GameSession::placeSulfurCube(const std::array<double, 3>& eye, const std::array<double, 3>& look, bool offhand) {
    ItemStack& held = offhand ? inventory_.offhand() : inventory_.selectedItem();
    if (remote_ || held.isEmpty() || mobSim_ == nullptr) return false;
    const Level& level = renderer_.level();
    const auto cellOf = [](double v) { return static_cast<int>(std::floor(v)); };
    std::array<int, 3> before = {cellOf(eye[0]), cellOf(eye[1]), cellOf(eye[2])};
    for (double t = 0.0; t <= 5.0; t += 0.02) {
        const std::array<int, 3> cell{cellOf(eye[0] + look[0] * t), cellOf(eye[1] + look[1] * t), cellOf(eye[2] + look[2] * t)};
        if (registry_->isAir(level.block(cell[0], cell[1], cell[2]))) {
            before = cell;
            continue;
        }
        if (mobSim_->spawn("sulfur_cube", before[0] + 0.5, before[1], before[2] + 0.5, /*persistent=*/true) == nullptr) return false;
        const std::array<double, 3> where = {before[0] + 0.5, before[1] + 0.5, before[2] + 0.5};
        playWorldSound("item.bucket.empty_sulfur_cube", SoundSource::Neutral, 1.0f, 1.0f, &where);
        if (const auto bucket = itemRegistry().find("bucket"); bucket && !creative()) held = ItemStack(*bucket, 1);
        swingArm(offhand);
        return true;
    }
    return false;
}

}  // namespace falcon
