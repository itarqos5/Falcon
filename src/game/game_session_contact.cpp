#include "falcon/game/game_session.hpp"
#include "game_session_internal.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <string>

// GameSession: what the blocks the player touches do to them (Block.stepOn and Block.entityInside).

namespace falcon {

using namespace session;

// TurtleEggBlock.destroyEgg: an egg under a walker cracks on a roll of one in `chance`. decreaseEggs then plays the crack (entity.turtle.egg_break,
// volume 0.7, pitch 0.9 to 1.1) and takes one egg away: the last one is broken with no drops, the rest are one fewer. The game does this on the
// server only, which is this client for a world of its own.
void GameSession::trampleTurtleEgg(int x, int y, int z, int chance) {
    const Block egg = renderer_.level().block(x, y, z);
    if (registry_->type(egg).name != "turtle_egg" || randomInt(chance) != 0) return;
    const std::array<double, 3> at = {x + 0.5, y + 0.5, z + 0.5};
    playWorldSound("entity.turtle.egg_break", SoundSource::Blocks, 0.7f, 0.9f + randomFloat() * 0.2f, &at);
    const int eggs = std::atoi(std::string(registry_->get(egg, "eggs")).c_str());
    if (redstone_) redstone_->vibrate(x, y, z, vibration::blockDestroy);  // GameEvent.BLOCK_DESTROY
    if (eggs <= 1) {
        setBlock(x, y, z, Block::Air);
        spawnBlockBreakParticles(egg, x, y, z);  // (levelEvent 2001: the block's own bits)
    } else {
        setBlock(x, y, z, registry_->with(egg, "eggs", std::to_string(eggs - 1)));
    }
}

void GameSession::tickContact() {
    if (remote_ || dead_) return;  // (on a server the server does the hurting)
    // RedStoneOreBlock.stepOn: ore walked on without sneaking glows until a random tick puts it out again.
    if (player_.onGround && !player_.sneaking && !player_.spectator) {
        const int x = static_cast<int>(std::floor(player_.x)), y = static_cast<int>(std::floor(player_.y - 0.2)), z = static_cast<int>(std::floor(player_.z));
        const Block under = renderer_.level().block(x, y, z);
        if (registry_->type(under).name.ends_with("redstone_ore") && registry_->get(under, "lit") == "false") setBlock(x, y, z, registry_->with(under, "lit", "true"));
    }
    // SculkShriekerBlock.stepOn: it shrieks under whoever walks on it; one the world itself grew brings the dark with it.
    if (player_.onGround && !player_.spectator) {
        const int x = static_cast<int>(std::floor(player_.x)), y = static_cast<int>(std::floor(player_.y - 0.2)), z = static_cast<int>(std::floor(player_.z));
        const Block under = renderer_.level().block(x, y, z);
        if (registry_->type(under).name == "sculk_shrieker" && registry_->get(under, "shrieking") == "false") {
            setBlock(x, y, z, registry_->with(under, "shrieking", "true"));
            const std::array<double, 3> at = {x + 0.5, y + 0.5, z + 0.5};
            playWorldSound("block.sculk_shrieker.shriek", SoundSource::Blocks, 2.0f, 0.6f + randomFloat() * 0.4f, &at);
            if (registry_->get(under, "can_summon") == "true" && difficulty_ != 0) addEffect("darkness", 260, 0);
        }
    }
    // TurtleEggBlock.stepOn: walked on without sneaking (Entity.isSteppingCarefully), a clutch gets a one in a hundred roll every tick.
    if (player_.onGround && !player_.sneaking && !player_.spectator) {
        trampleTurtleEgg(static_cast<int>(std::floor(player_.x)), static_cast<int>(std::floor(player_.y - 0.2)), static_cast<int>(std::floor(player_.z)), 100);
    }
    if (!survivalBars()) return;
    const bool fireHurts = gameRuleOn("fire_damage") && !hasEffect("fire_resistance");
    // MagmaBlock.stepOn: whoever walks on it without sneaking is burnt (minecraft:hot_floor, one point).
    // (frost_walker.json's damage_immunity: the boots keep the feet off it)
    const bool frostBoots = !inventory_.item(Inventory::kFeet).enchantments.empty() && enchantmentLevel(inventory_.item(Inventory::kFeet), "minecraft:frost_walker") > 0;
    if (player_.onGround && !player_.sneaking && fireHurts && !frostBoots) {
        const int x = static_cast<int>(std::floor(player_.x)), y = static_cast<int>(std::floor(player_.y - 0.2)), z = static_cast<int>(std::floor(player_.z));
        if (registry_->type(renderer_.level().block(x, y, z)).name == "magma_block") hurt(1.0f, false, false, DamageKind::Fire, "hotFloor");
    }
    // LivingEntity.baseTick and Entity.isInWall: a head inside a block that suffocates (a full, solid cube: glass and leaves do not) takes a
    // point a tick, through armour. The box tested is flat, at eye height, and four fifths of the body wide.
    if (!sleeping_) {
        const double half = Player::kWidth * 0.8 / 2.0, eye = player_.eyeY();
        bool buried = false;
        for (int x = static_cast<int>(std::floor(player_.x - half)); x <= static_cast<int>(std::floor(player_.x + half)); ++x) {
            for (int z = static_cast<int>(std::floor(player_.z - half)); z <= static_cast<int>(std::floor(player_.z + half)); ++z) {
                const StateInfo& info = registry_->state(renderer_.level().block(x, static_cast<int>(std::floor(eye)), z));
                buried = buried || (info.has(kStateOpaqueCube) && info.has(kStateFullCollision));
            }
        }
        if (buried) hurt(1.0f, false, true, DamageKind::Generic, "inWall");
    }
    // LivingEntity.pushEntities: the mobs pressing on the body (not the ones riding something) are counted every tick; with max_entity_cramming of them
    // or more, a quarter of the ticks the body takes six points (DamageSources.cramming). 0 in the rule turns it off.
    if (const int maxCramming = std::atoi(gameRuleValue("max_entity_cramming").c_str()); maxCramming > 0 && mobSim_) {
        const Aabb body = player_.boundingBox();
        int pressing = 0;
        for (const Mob& m : mobSim_->mobs()) {
            if (!m.dead() && m.vehicle == 0 && body.intersects(m.box())) ++pressing;
        }
        if (pressing >= maxCramming && randomInt(4) == 0) hurt(6.0f, false, false, DamageKind::Generic, "cramming");
    }
    // Entity.checkInsideBlocks: every cell the body overlaps (a hair inside its faces) gets a say.
    const Aabb box = player_.boundingBox().deflated(1.0E-5);
    bool cactus = false;
    float campfire = 0.0f;
    bool berries = false;
    bool witherRose = false;
    for (int y = static_cast<int>(std::floor(box.minY)); y <= static_cast<int>(std::floor(box.maxY)); ++y) {
        for (int x = static_cast<int>(std::floor(box.minX)); x <= static_cast<int>(std::floor(box.maxX)); ++x) {
            for (int z = static_cast<int>(std::floor(box.minZ)); z <= static_cast<int>(std::floor(box.maxZ)); ++z) {
                const Block cell = renderer_.level().block(x, y, z);
                const std::string& name = registry_->type(cell).name;
                if (name == "cactus") cactus = true;
                if (name == "wither_rose") witherRose = true;
                if (name == "sweet_berry_bush" && registry_->get(cell, "age") != "0") berries = true;
                // CampfireBlock.entityInside: a lit one burns, a soul campfire twice as hard.
                if (name.ends_with("campfire") && registry_->get(cell, "lit") == "true") campfire = std::max(campfire, name == "soul_campfire" ? 2.0f : 1.0f);
            }
        }
    }
    if (cactus) hurt(1.0f, false, false, DamageKind::Generic, "cactus");  // CactusBlock.entityInside
    if (witherRose && difficulty_ != 0) addEffect("wither", 40, 0);  // WitherRoseBlock.entityInside (not in peaceful)
    // SweetBerryBushBlock.entityInside: a bush past its first stage scratches whoever moves through it (0.003 of a block a tick is enough).
    const bool moved = std::abs(player_.x - player_.xo) >= 0.003 || std::abs(player_.z - player_.zo) >= 0.003;
    if (berries && moved) hurt(1.0f, false, false, DamageKind::Generic, "sweetBerryBush");
    if (campfire > 0.0f && fireHurts) hurt(campfire, false, false, DamageKind::Fire, "inFire");  // (campfire damage says "went up in flames")
}

}  // namespace falcon
