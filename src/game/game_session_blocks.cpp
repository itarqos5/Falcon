#include "falcon/game/game_session.hpp"
#include "falcon/worldgen/overworld_generator.hpp"
#include "game_session_internal.hpp"

#include "falcon/game/block_placement.hpp"
#include "falcon/game/effect_rules.hpp"
#include "falcon/world/block_outlines.hpp"
#include "falcon/world/block_stacking.hpp"
#include "falcon/world/components.hpp"
#include "falcon/game/creative_tabs.hpp"
#include "falcon/game/item_names.hpp"
#include "falcon/game/item_render.hpp"
#include "falcon/game/menu_background.hpp"
#include "falcon/platform/memory.hpp"
#include "falcon/util/log.hpp"
#include "falcon/text/styled_text.hpp"
#include "falcon/util/text_util.hpp"
#include "falcon/world/recipes.hpp"
#include "falcon/world/water_fog.hpp"
#include "falcon/world/wither_summon.hpp"
#include "falcon/worldgen/underground.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cctype>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <numeric>
#include <stdexcept>
#include <thread>
#include <vector>

#include <GLFW/glfw3.h>

#include "falcon/world/bundle.hpp"
#include "falcon/game/snbt.hpp"

// GameSession: what the player does to blocks: digging, drops, placing, fire starters, the right click.

namespace falcon {

// A block broken in survival drops its item into the world (Block.popResource): a little above the middle of the block, thrown up a little.
// What drops is the block's loot table (data/minecraft/loot_table/blocks), and only when the tool in the hand is the right one for the block
// (a block of stone dug by hand gives nothing; with a pickaxe it gives cobblestone).
void GameSession::collectDrop(Block broken, int x, int y, int z, const ItemStack& tool, bool correctTool) {
    if (!correctTool) return;
    std::vector<ItemStack> drops;
    if (loot_) {
        // (the luck effect weighs what the table picks; the tool's own fortune and silk touch are read by the table itself, in
        // world/loot.cpp: the table_bonus chances, the apply_bonus formulas and the tool/can_silk_touch predicate)
        drops = loot_->drops(broken, tool, rng_, lootLuck());
    } else if (const Item own = itemRegistry().itemOfBlock(registry_->state(broken).block); own != Item::Air) {
        drops.emplace_back(own, 1);
    }
    const auto jitter = [this] { return static_cast<double>(randomFloat()) * 0.5 - 0.25; };
    for (const ItemStack& drop : drops) {
        itemEntities_.spawn(drop, x + 0.5 + jitter(), y + 0.5 + jitter() - 0.125, z + 0.5 + jitter(), static_cast<double>(randomFloat()) * 0.2 - 0.1, 0.2,
                            static_cast<double>(randomFloat()) * 0.2 - 0.1, 10, randomFloat() * 6.2831855f);
    }
}

// --hurt: a scripted blow to every mob of one type, in place (no knockback). The frames of invulnerability a blow leaves behind are cleared
// first, so two blows a few seconds apart both count and a run can wear the dragon down to nothing. It counts as the player's blow, so what
// a mob pays for dying (its experience, as orbs) is dropped here as it is for a kill by hand.
int GameSession::hurtMobsOfType(const std::string& species, float amount) {
    if (!mobSim_) return 0;
    int hit = 0;
    for (Mob& mob : mobSim_->mobs()) {
        if (mob.dead() || mob.species == nullptr || mob.species->id != species) continue;
        mob.invulnerable = 0;
        mobSim_->hurt(mob.id, amount, mob.x, mob.z, 0.0f, true);
        ++hit;
    }
    return hit;
}

namespace {

// The state of a block as advancement facts ("state:lit=true"): every property it has, with its value (the criteria's block state predicates).
std::set<std::string> blockStateFacts(const BlockRegistry& registry, Block block) {
    std::set<std::string> facts;
    for (const BlockProperty& property : registry.type(block).properties) facts.insert("state:" + property.name + "=" + std::string(registry.get(block, property.name)));
    return facts;
}

}  // namespace

// The advancement criteria that look at the blocks next to the event (AdvancementTree::LocationLookup): the block, its state and its biome, read from the
// world at the offset from (x, y, z). Falcon's biome is the generator's, as the F3 screen shows it.
LocationLookup GameSession::locationAround(int x, int y, int z) {
    return [this, x, y, z](int dx, int dy, int dz) {
        const int bx = x + dx, by = y + dy, bz = z + dz;
        const Block block = renderer_.level().block(bx, by, bz);
        LocationView view;
        view.block = registry_->type(block).name;
        view.facts = blockStateFacts(*registry_, block);
        if (const worldgen::OverworldGenerator* generator = activeGenerator()) view.biome = std::string(generator->biomeNameAt(bx, by, bz));
        return view;
    };
}

// advancementEvent for the criteria that look at the blocks around the event (placed_block, item_used_on_block). Same as advancementEvent otherwise.
void GameSession::advancementEventAt(const char* trigger, const std::string& item, const std::string& block, const std::set<std::string>& facts, const LocationLookup& around) {
    if (!advancementTree_ || remote_) return;
    advancementTree_->happened(advancements_, trigger, {}, item, block, [this](const AdvancementDef& d) {
        advancements_.erase(d.id);  // (grantAdvancement adds it again and tells the chat)
        grantAdvancement(d.id);
    }, {}, {}, {}, -1, -1.0, {}, facts, around);
}

namespace {

// Blocks.java's noTerrainParticles(): nothing flies off these when they are hit or broken.
bool throwsBits(const BlockRegistry& registry, Block block) {
    const std::string& name = registry.type(block).name;
    return name != "fire" && name != "soul_fire" && name != "structure_void";
}
// Mth.sin/Mth.cos(D)F: the yaw in float radians, the sine and cosine rounded back to float like the game's helpers.
struct YawDir {
    double sin = 0.0, cos = 0.0;
};
YawDir yawDirection(float yawDegrees) {
    const float radians = yawDegrees * 0.017453292f;
    return {static_cast<double>(static_cast<float>(std::sin(static_cast<double>(radians)))),
            static_cast<double>(static_cast<float>(std::cos(static_cast<double>(radians))))};
}
// Player.getDirection (Direction.fromYRot) as a block's horizontal facing name: 0 south, 90 west, 180 north, 270 east.
std::string_view horizontalFacingName(float yawDegrees) {
    static constexpr std::string_view kName[4] = {"south", "west", "north", "east"};
    return kName[static_cast<int>(std::floor(yawDegrees / 90.0f + 0.5f)) & 3];
}

// DebugStickItem.handleInteraction: what the stick does to the block it is used on. A right click (`cycle`) moves the block's selected property's
// value on to the next one (back with sneaking, and the block takes the new state); a left click selects the block's next property (back with
// sneaking). The choice is kept on the stick, for each block (its debug_stick_state). The caller shows the message (a language key and its arguments).
struct DebugStickResult {
    bool changed = false;  // a right click: the block takes `state`
    Block state{};
    std::string key;  // "" for none
    std::vector<std::string> args;
};

DebugStickResult debugStickClick(const BlockRegistry& registry, ItemStack& stick, Block block, bool cycle, bool backward) {
    DebugStickResult result;
    const BlockType& type = registry.type(block);
    if (type.properties.empty()) {  // (the block has no properties: its name is said, and nothing changes)
        result.key = "item.minecraft.debug_stick.empty";
        result.args = {"minecraft:" + type.name};
        return result;
    }
    // Util.findNextInIterable / findPreviousInIterable: the entry after (before) `current`, wrapping round; with no `current` (or one not in the
    // list) the first going on, the last going back.
    const auto relative = [](std::size_t count, std::size_t current, bool back) -> std::size_t {
        if (current >= count) return back ? count - 1 : 0;
        return back ? (current + count - 1) % count : (current + 1) % count;
    };
    const auto entry = std::find_if(stick.debugSelection.begin(), stick.debugSelection.end(), [&](const auto& e) { return e.first == type.name; });
    std::size_t selected = std::string::npos;  // the index of the property the stick has chosen for this block
    if (entry != stick.debugSelection.end()) {
        for (std::size_t i = 0; i < type.properties.size(); ++i) {
            if (type.properties[i].name == entry->second) selected = i;
        }
    }
    if (cycle) {  // (DebugStickItem: no property chosen yet means the first one, whichever way the click goes)
        const BlockProperty& property = type.properties[selected >= type.properties.size() ? 0 : selected];
        std::size_t valueIndex = std::string::npos;
        const std::string_view value = registry.get(block, property.name);
        for (std::size_t i = 0; i < property.values.size(); ++i) {
            if (property.values[i] == value) valueIndex = i;
        }
        const std::string next = property.values[relative(property.values.size(), valueIndex, backward)];
        result.state = registry.with(block, property.name, next);
        result.changed = true;
        result.key = "item.minecraft.debug_stick.update";
        result.args = {property.name, std::string(registry.get(result.state, property.name))};
        return result;
    }
    const std::string& name = type.properties[relative(type.properties.size(), selected, backward)].name;
    if (entry != stick.debugSelection.end()) {
        entry->second = name;
    } else {
        stick.debugSelection.emplace_back(type.name, name);
    }
    result.key = "item.minecraft.debug_stick.select";
    result.args = {name, std::string(registry.get(block, name))};
    return result;
}
}  // namespace

// Player.attack's numbers from the world's state (world/melee.cpp holds the arithmetic): the item's attack damage (with the strength
// effect's own addition) and speed, the attack cooldown, the weapon's enchantments (sharpness/smite/bane against this victim, density
// on a mace), a falling mace's smash, the crit and the sweep test. No side effects: the caller does the hurts, sounds, wear and pushes.
MeleeResult GameSession::blowDamage(bool targetLiving, std::string_view victimSpecies, float attackDamageOverride) {
    const ItemStack& held = inventory_.selectedItem();
    const EnchantmentRegistry* registry = held.enchantments.empty() ? nullptr : enchantments();
    MeleeAttacker attacker;
    // MobEffects.DAMAGE_BOOST puts +3 on the ATTACK_DAMAGE attribute a level (the "effect.strength" modifier): it is part of the base the cooldown scales.
    attacker.attackDamage = (held.isEmpty() ? 1.0f : held.attackDamage()) + effectAttackDamageBonus(effectAmplifier("strength"));
    attacker.attackDamage = std::max(0.0f, attacker.attackDamage - effectAttackDamagePenalty(effectAmplifier("weakness")));
    // Player.attack: a riptide spin's base is LivingEntity.autoSpinAttackDmg instead of the attribute (the effects do not touch it).
    if (attackDamageOverride >= 0.0f) attacker.attackDamage = attackDamageOverride;
    attacker.attackSpeed = (held.isEmpty() ? 4.0f : held.attackSpeed()) * effectAttackSpeedMultiplier(effectAmplifier("haste"), effectAmplifier("mining_fatigue"));
    attacker.ticksSinceAttack = sinceAttack_;
    attacker.fallDistance = player_.fallDistance;
    attacker.onGround = player_.onGround;
    attacker.onClimbable = player_.isClimbableAt(renderer_.level());
    attacker.inWater = player_.inWater;
    attacker.mobilityRestricted = effectAmplifier("blindness") >= 0;
    attacker.passenger = ridingLocalBoat() || ridingLocalMinecart() || ridingMobId_ >= 0;
    attacker.sprinting = player_.sprinting;
    attacker.fallFlying = player_.fallFlying;
    attacker.horizontalSpeedSqr = player_.vx * player_.vx + player_.vz * player_.vz;  // getKnownMovement().horizontalDistanceSqr()
    attacker.movementSpeed = static_cast<float>(player_.attributes.movementSpeed);    // Entity.getSpeed(): the movement_speed attribute itself
    if (itemTags_ != nullptr && !held.isEmpty()) {
        const std::vector<std::uint16_t>& swords = itemTags_->items("minecraft:swords");
        attacker.mainHandSword = std::binary_search(swords.begin(), swords.end(), itemId(held.item));
    }
    MeleeEnchantments enchants;
    if (registry != nullptr) {
        enchants.attackBonus = enchantmentAttackBonus(held, victimSpecies, *registry);
        enchants.smashPerBlock = enchantmentEffectValue(held, "minecraft:smash_damage_per_fallen_block", *registry);
    }
    MeleeWeapon weapon;
    weapon.mace = !held.isEmpty() && held.type().name == "mace";
    return computeMeleeAttack(attacker, enchants, weapon, targetLiving);
}

// EnchantmentHelper.doPostAttackEffectsWithItemSource for the player's main-hand item, once for each struck entity: fire aspect's
// ignite on a mob (post_attack's affected: victim) and Wind Burst's explosion. Wind Burst's affected entity is the attacker
// (Enchantment.doPostAttack: ATTACKER -> source.getEntity()), so the blast is centred on the player, and it is applied per struck
// LivingEntity while the fall distance still satisfies the requirements (MaceItem.postHurtEnemy clears it afterwards).
void GameSession::applyPostAttackEffects(const ItemStack& held, int mobId) {
    if (held.isEmpty() || held.enchantments.empty()) return;
    const EnchantmentRegistry* registry = enchantments();
    if (registry == nullptr) return;
    if (mobId >= 0 && mobSim_ != nullptr) {  // fire aspect: four seconds a level (EnchantmentEffectComponents.POST_ATTACK ignite)
        const float igniteSeconds = enchantmentIgniteSeconds(held, *registry);
        if (igniteSeconds > 0.0f) {
            if (Mob* victim = mobSim_->find(mobId); victim != nullptr) {
                victim->burn = std::max(victim->burn, static_cast<int>(std::lround(igniteSeconds * 20.0f)));
            }
        }
        // bane_of_arthropods' post_attack (bane_of_arthropods.json, apply_mob_effect): an arthropod struck is slowed to slowness IV (amplifier 3)
        // for 1.5 seconds, and half a second more for each level above the first, the length picked at random up to that (randomBetween).
        const int bane = enchantmentLevel(held, "minecraft:bane_of_arthropods");
        if (bane > 0) {
            const Mob* victim = mobSim_->find(mobId);
            if (victim != nullptr && victim->species != nullptr && registry->entityTag("sensitive_to_bane_of_arthropods", victim->species->id)) {
                const float maxSeconds = 1.5f + 0.5f * static_cast<float>(bane - 1);
                const float seconds = 1.5f + (maxSeconds - 1.5f) * randomFloat();
                mobSim_->addEffect(mobId, "slowness", static_cast<int>(std::lround(seconds * 20.0f)), 3);
            }
        }
    }
    const std::optional<WindBurstEffect> windBurst = enchantmentWindBurst(held, *registry);
    if (!windBurst.has_value() || windBurst->explode == nullptr) return;
    if (!windBurstRequirementsMet(*windBurst->explode, player_.fallDistance, player_.flying || player_.fallFlying)) return;
    if (registry_ != nullptr) {
        const TriggerBlast blast = windBurstBlast(*windBurst->explode, windBurst->level, *registry_, *registry);
        explosionPushCause_ = "player";  // (Wind Burst's explosion source is the player: the push is onExplosionHit with the player as cause)
        if (physics_ != nullptr) physics_->triggerExplosion(player_.x, player_.y, player_.z, blast);
        explosionPushCause_.clear();
    }
    // ClientPacketListener.handleExplosion: the blast's sound (blocks, volume 4.0, the random 0.7..0.9 pitch) and its gust particles.
    // Wind Burst is radius 3.5 and interacts with blocks, so ServerExplosion.isSmall() is false: the packet's particle is the large emitter,
    // added at the centre with speed (1, 0, 0) (an emitter overrides the limiter).
    const std::array<double, 3> at = {player_.x, player_.y, player_.z};
    playWorldSound("entity.wind_charge.wind_burst", SoundSource::Blocks, 4.0f, explosionSoundPitch(randomFloat(), randomFloat()), &at);
    particles_.spawnNamed("gust_emitter_large", player_.x, player_.y, player_.z, 1.0, 0.0, 0.0, true);
}

// doSweepAttack: always announces itself with the sweep sound, then cuts every other living body in the victim's box grown by a block each
// way (a quarter up and down) within three blocks of the player, pushing it along the look and running the weapon's post-attack effects
// on it. The arc particle is spawned whether or not anyone stood there.
void GameSession::sweepAttack(const MeleeResult& result, const ItemStack& held, const EnchantmentRegistry* registry, const Aabb& victimBox, int victimMobId) {
    playWorldSound("entity.player.attack.sweep", SoundSource::Players, 1.0f, 1.0f);
    const float sweepingRatio = registry != nullptr ? enchantmentAttribute(held, "sweeping_damage_ratio", 0.0f, *registry) : 0.0f;
    const float sweepBase = sweepBaseDamage(result.base, sweepingRatio);
    const YawDir look = yawDirection(player_.yaw);
    if (mobSim_ != nullptr) {
        const Aabb reach = sweepReach(victimBox);
        std::vector<int> beside;  // (ids first: a blow may take a mob out of the list the loop walks)
        for (const Mob& m : mobSim_->mobs()) {
            if (m.id != victimMobId && !m.dead() && m.box().intersects(reach)) beside.push_back(m.id);
        }
        for (const int otherId : beside) {
            const Mob* other = mobSim_->find(otherId);
            if (other == nullptr || other->dead()) continue;
            const double dx = other->x - player_.x, dy = other->y - player_.y, dz = other->z - player_.z;
            const std::string otherSpecies = other->species != nullptr ? other->species->id : std::string();
            // isAlliedTo: no teams here; a tamed animal is the player's ally.
            if (!sweepTargetEligible(otherId == victimMobId, other->tamed, false, dx * dx + dy * dy + dz * dz)) continue;
            const float otherBonus = registry != nullptr ? enchantmentAttackBonus(held, otherSpecies, *registry) : 0.0f;
            const float damage = sweepVictimDamage(sweepBase, otherBonus, result.strength);
            if (mobSim_->hurt(otherId, damage, player_.x, player_.z, 0.4f, true)) {
                // LivingEntity.knockback(0.4, sin(yaw), -cos(yaw), source, victimDamage): the 0.4 is cut by the target's resistance.
                mobSim_->push(otherId, 0.4f * (1.0f - meleeKnockbackResistance(otherSpecies)), look.sin, -look.cos);
                applyPostAttackEffects(held, otherId);
            }
        }
    }
    const SweepParticleOrigin origin = sweepParticleOrigin(player_.x, player_.y, player_.z, Player::kHeight, player_.yaw);
    particles_.spawnNamed("sweep_attack", origin.x, origin.y, origin.z, origin.dx, 0.0, origin.dz);
}

// The lunge (enchantment effects post_piercing_attack, 26.3 enchantment/lunge.json): change_item_damage 1 (hurtAndBreak), apply_exhaustion
// 4 + 4 a level beyond the first (so 4 a level), and apply_impulse along the look, flat, of 0.458 a level (scaled by the pitch's cosine, since
// only the horizontal part of the look's unit vector is kept). The play_sound is one of the three spear lunges. Requirements: not in a vehicle,
// not gliding, not in water, and a survival player has at least 7 food.
void GameSession::postPiercingAttack(ItemStack& weapon) {
    const int level = weapon.isEmpty() || weapon.enchantments.empty() ? 0 : enchantmentLevel(weapon, "minecraft:lunge");
    if (level <= 0) return;
    if (ridingLocalBoat() || ridingLocalMinecart() || ridingMobId_ >= 0) return;
    if (player_.fallFlying || player_.inWater) return;
    if (!creative() && vitals_.food < 7) return;
    damageHeldTool(1);
    causeExhaustion(4.0f * static_cast<float>(level));
    const double magnitude = 0.458 * level * std::cos(static_cast<double>(player_.pitch) * 0.017453292519943295);
    const double yawRad = static_cast<double>(player_.yaw) * 0.017453292519943295;
    player_.vx += -std::sin(yawRad) * magnitude;
    player_.vz += std::cos(yawRad) * magnitude;
    playWorldSound("item.spear.lunge_" + std::to_string(1 + randomInt(3)), SoundSource::Players, 1.0f, 1.0f);
}

// Player.attack on a mob. The order of the game: the numbers from blowDamage (Player.attack's base, f, crit, mace bonus, sweep test);
// the sprinting knockback sound before the hit; the hurt (LivingEntity.hurtServer, its own 0.4 knockback included); on a hit the
// extra knockback from the stick and the knockback enchantment (causeExtraKnockback: a push along where the player looks, the
// player slowed and taken out of sprinting), the sweep (doSweepAttack), the visual effects (attackVisualEffects), the weapon's
// hurtEnemy (MaceItem: falling smash -> the player bounces, the smash sound and the shockwave push), the post-attack enchantments
// (fire aspect, Wind Burst), postHurtEnemy (MaceItem uses up the fall), the damage statistics (damageStatsAndHearts), the wear of a
// weapon and the arm's exhaustion. A blow that does not land only plays the nodamage sound.
void GameSession::attackMob(int id) {
    const ItemStack& held = inventory_.selectedItem();
    const EnchantmentRegistry* registry = held.enchantments.empty() ? nullptr : enchantments();
    std::string species;
    double mobX = player_.x, mobY = player_.y, mobZ = player_.z;
    double victimHeight = Player::kHeight;
    bool victimOnGround = false;
    bool wasAlive = false;
    Aabb victimBox{player_.x - 0.3, player_.y, player_.z - 0.3, player_.x + 0.3, player_.y + Player::kHeight, player_.z + 0.3};
    if (mobSim_ != nullptr) {
        for (const Mob& m : mobSim_->mobs()) {
            if (m.id != id) continue;
            wasAlive = !m.dead();
            if (m.species != nullptr) species = m.species->id;
            mobX = m.x;
            mobY = m.y;
            mobZ = m.z;
            victimHeight = static_cast<double>(m.height);
            victimOnGround = m.onGround;
            victimBox = m.box();
        }
    }
    MeleeResult result = blowDamage(true, species);
    if (result.skipped) {
        postPiercingAttack(inventory_.selectedItem());  // (Player.attack: the lunge is after the blow, which did not happen here)
        return;
    }
    {
        wasm::ModAsk asked;
        asked.id = id;
        asked.entity = species;
        asked.amount = result.damage;
        if (!askMods(wasm::kEventAttackEntity, asked)) return;
        result.damage = asked.amount;
    }
    const YawDir look = yawDirection(player_.yaw);
    if (result.sprintKnockback) playWorldSound("entity.player.attack.knockback", SoundSource::Players, 1.0f, 1.0f);
    float healthBefore = 0.0f;
    if (mobSim_ != nullptr) {
        if (const Mob* victim = mobSim_->find(id); victim != nullptr) healthBefore = victim->health;
    }
    // CombatRules.getDamageAfterAbsorb: the held weapon's armor_effectiveness (Breach on a mace) is counted onto the armour fraction.
    const float armorBreach = registry != nullptr ? enchantmentEffectValue(held, "minecraft:armor_effectiveness", *registry) : 0.0f;
    const bool hurtLanded = mobSim_ != nullptr && mobSim_->hurt(id, result.damage, player_.x, player_.z, 0.4f, true, false, killerLooting(), armorBreach);
    // LivingEntity.getDamageAfterMagicAbsorb: the Resistance the victim cut off this blow is the player's damage_dealt_resisted (in tenths).
    if (hurtLanded && mobSim_->lastHurtResisted() > 0.0f) stats_["custom/damage_dealt_resisted"] += static_cast<std::int64_t>(std::lround(mobSim_->lastHurtResisted() * 10.0f));
    if (!hurtLanded) {  // Player.attack's else branch: PLAYER_ATTACK_NODAMAGE on the server-side channel (at the player)
        playWorldSound("entity.player.attack.nodamage", SoundSource::Players, 1.0f, 1.0f);
        postPiercingAttack(inventory_.selectedItem());  // (Player.attack: postPiercingAttack follows the blow whether or not it landed)
        return;
    }
    // causeExtraKnockback: the player's ATTACK_KNOCKBACK attribute (0) modified by the weapon's knockback enchantment, plus the
    // sprinting push. Only when there is a push does the player lose speed and their sprint.
    const float knockbackBonus = registry != nullptr ? meleeKnockbackBonus(enchantmentEffectValue(held, "minecraft:knockback", *registry)) : 0.0f;
    const float extraKnockback = meleeExtraKnockback(knockbackBonus, result.sprintKnockback);
    if (extraKnockback > 0.0f) {
        // LivingEntity.knockback: the strength is cut by the mob's knockback resistance.
        mobSim_->push(id, extraKnockback * (1.0f - meleeKnockbackResistance(species)), look.sin, -look.cos);
        player_.vx *= 0.6;
        player_.vz *= 0.6;
        player_.sprinting = false;
    }
    // doSweepAttack: the sweep sound, the other bodies around the victim cut, pushed and given the post-attack effects, and the arc.
    if (result.sweep) sweepAttack(result, held, registry, victimBox, id);
    // attackVisualEffects: crit sound + stars, the strong/weak sound on other non-sweep hits, and the magic crit stars whenever the
    // enchantments add damage.
    const MeleeVisualEffects visuals = meleeVisualEffects(result);
    if (!visuals.sound.empty()) playWorldSound(std::string(visuals.sound), SoundSource::Players, 1.0f, 1.0f);
    if (visuals.crit || visuals.magicCrit) {
        const double cx = (victimBox.minX + victimBox.maxX) * 0.5, cz = (victimBox.minZ + victimBox.maxZ) * 0.5;
        const double width = victimBox.maxX - victimBox.minX, height = victimBox.maxY - victimBox.minY;
        if (visuals.crit) particles_.spawnAttack(cx, victimBox.minY, cz, width, height, false);
        if (visuals.magicCrit) particles_.spawnAttack(cx, victimBox.minY, cz, width, height, true);
    }
    // itemAttackInteraction's hurtEnemy: MaceItem.hurtEnemy on a smash attack. The sound comes from where the attacker stands, in the
    // attacker's own sound source (Players); heavy when the victim stands on the ground and the fall was over five blocks.
    if (result.smash) {
        player_.vy = 0.01;
        // MaceItem.hurtEnemy: the attacker's fall-damage grace is tied to the impact anchor (calculateImpactPosition keeps the
        // higher of the current position and an existing anchor at or below the feet).
        const std::array<double, 3> impact = player_.smashImpactPosition();
        player_.setIgnoreFallDamageFromCurrentImpulse(true, impact[0], impact[1], impact[2]);
        playWorldSound(std::string(maceSmashSound(victimOnGround, player_.fallDistance)), SoundSource::Players, 1.0f, 1.0f);
        // MaceItem.knockback: level event 2013 at the victim's supporting block (Entity.getOnPos: floor of the feet, y nudged down
        // 1.0e-5 so a body exactly on a block's top counts the block under it) with data 750 - the dust pillar and its ring.
        levelEventParticles(2013, static_cast<int>(std::floor(mobX)), static_cast<int>(std::floor(mobY - 1.0e-5)),
                            static_cast<int>(std::floor(mobZ)), 750);
        // Then every living body in the victim's box grown by 3.5 blocks that the predicate accepts is thrown away from the victim:
        // the push is added straight to the velocity, its power already cut by the target's knockback resistance.
        if (mobSim_ != nullptr) {
            const Aabb smashBox{victimBox.minX - 3.5, victimBox.minY - 3.5, victimBox.minZ - 3.5,
                                victimBox.maxX + 3.5, victimBox.maxY + 3.5, victimBox.maxZ + 3.5};
            std::vector<int> thrown;
            for (const Mob& m : mobSim_->mobs()) {
                if (!m.dead() && m.box().intersects(smashBox)) thrown.push_back(m.id);
            }
            for (const int otherId : thrown) {
                Mob* other = mobSim_->find(otherId);
                if (other == nullptr || other->dead()) continue;
                const double dx = other->x - mobX, dy = other->y - mobY, dz = other->z - mobZ;
                const double distanceSqr = dx * dx + dy * dy + dz * dz;
                // No spectators, no tame-owned-by-victim relation, no marker armor stands and no flying creative mobs in this world:
                // the player's tamed animals are allies.
                if (!maceKnockbackTargetEligible(false, false, otherId == id, other->tamed, false, false, false, distanceSqr)) continue;
                const std::string otherSpecies = other->species != nullptr ? other->species->id : std::string();
                const MaceKnockback knock = maceKnockbackFor(dx, dy, dz, player_.fallDistance, meleeKnockbackResistance(otherSpecies));
                if (knock.pushes) {
                    other->vx += knock.x;
                    other->vy += knock.y;
                    other->vz += knock.z;
                }
            }
        }
    }
    // The weapon's post-attack enchantment effects (fire aspect on the victim, Wind Burst centred on the player), then MaceItem's
    // postHurtEnemy: a smash attack uses up the fall (after Wind Burst has read it).
    applyPostAttackEffects(held, id);
    if (result.smash) player_.fallDistance = 0.0;
    // postHurtEnemy's WEAPON component (ItemStack.hurtAndBreak(itemDamagePerAttack)) and hurtEnemy's item-used statistic: only items
    // with the weapon component wear on a hit. (The creative player's tools do not wear.)
    const bool weaponItem = held.hasWeapon();
    const int wear = weaponItem ? held.weaponDamagePerAttack() : 0;
    const std::string itemName = weaponItem ? held.type().name : std::string();
    if (weaponItem) {
        addStat("used/" + itemName);
        if (!creative()) damageHeldTool(wear);
    }
    // damageStatsAndHearts: the damage dealt statistic from the health the victim really lost and a damage indicator per two
    // hearts lost over two health.
    float healthLost = 0.0f;
    if (const Mob* victim = mobSim_->find(id); victim != nullptr) healthLost = healthBefore - victim->health;
    stats_["custom/damage_dealt"] += meleeDamageDealtStat(healthLost);
    const int indicators = meleeDamageIndicatorCount(healthLost);
    for (int i = 0; i < indicators; ++i) {
        const MeleeParticleSpawn at = meleeDamageIndicator(mobX, mobY, mobZ, victimHeight, gaussian(), gaussian(), gaussian());
        particles_.spawnNamed("damage_indicator", at.x, at.y, at.z, at.vx, at.vy, at.vz);
    }
    postPiercingAttack(inventory_.selectedItem());  // the lunge: Player.attack's postPiercingAttack, after the blow and its wear
    // The kill statistics (Mob.awardKillScore through LivingEntity.die): the mob was alive and the blow left it dead, or the dragon
    // dying (phase 9).
    if (wasAlive) {
        for (const Mob& m : mobSim_->mobs()) {
            if (m.id == id && (m.dead() || ((m.species->traits & kMobDragon) != 0 && m.dragonPhase == 9))) {
                ++stats_["custom/mob_kills"];
                ++stats_["killed/" + species];
                advancementEvent("player_killed_entity", species, {}, {}, {}, {}, {}, -1, -1.0, m.captain ? std::set<std::string>{"ominous_banner_head"} : std::set<std::string>());  // (a raid captain: its ominous banner)
                axolotlSupport(id);
            }
        }
    }
    // PlayerHurtEntityTrigger: what the blow came from directly (the player, and the item in hand) and how much it dealt.
    advancementEvent("player_hurt_entity", "player", inventory_.selectedItem().isEmpty() ? std::string() : inventory_.selectedItem().type().name, "", "", "", "", 0, result.damage);
    causeExhaustion(0.1f);
}

// How far the attack has charged, 0 to 1, over the 20 / attack speed ticks the held item takes (4 when the hand is empty).
// The attack indicator and the damage of a hit are both this.
float GameSession::attackStrengthScale() {
    const ItemStack& held = inventory_.selectedItem();
    const float speed = (held.isEmpty() ? 4.0f : held.attackSpeed()) * effectAttackSpeedMultiplier(effectAmplifier("haste"), effectAmplifier("mining_fatigue"));
    return std::clamp((static_cast<float>(sinceAttack_) + static_cast<float>(partialTick_)) / (20.0f / speed), 0.0f, 1.0f);
}

void GameSession::damageHeldTool(int amount) {
    ItemStack& tool = inventory_.selectedItem();
    if (tool.isEmpty() || !tool.isDamageable() || amount <= 0) return;
    // A point of wear each, except what unbreaking saves (its remove_binomial roll).
    int wear = 0;
    for (int i = 0; i < amount; ++i) wear += wearSkipped(tool) ? 0 : 1;
    if (wear == 0) return;
    tool.damage += wear;
    if (tool.damage >= tool.maxDamage()) {  // worn out: it breaks, with its sound
        breakItem(tool.type());  // worn out
        tool = ItemStack();
    }
}

// TerrainParticle's colour in the game: 0.6 times the block's first tint source at the block's place (BlockColors.getTintSource(state, 0).colorAsTerrainParticle,
// then the particle's constructor). A grass block's tint source answers -1 there (BiomeColors is not asked: its bits are dirt, untinted), most blocks have no
// tint source at all; foliage, stems, sugar cane and water take their biome's colour.
void GameSession::spawnBlockBreakParticles(Block broken, int x, int y, int z) {
    const StateRender& state = models_.render(broken);
    if (registry_->isAir(broken) || !throwsBits(*registry_, broken)) return;
    std::uint32_t tint = 0xFFFFFF;
    if (registry_->type(broken).name != "grass_block") {
        int biome = -1;
        if (const Chunk* chunk = renderer_.level().chunk({chunkOf(x), chunkOf(z)}); chunk != nullptr && chunk->biomes) {
            biome = chunk->biomes->at(x & 15, y, z & 15);
        }
        tint = models_.tintColorForBiome(state, biome, x, z);
    }
    particles_.spawnTerrainParticles(x, y, z, static_cast<int>(state.particleLayer), tint, blockOutlines().shape(broken).boxes);
}

// ParticleEngine.crack: while a block is being dug, a smaller bit of it flies off the face being hit every tick.
void GameSession::crackParticle(Block block, int x, int y, int z, int face) {
    if (!throwsBits(*registry_, block)) return;
    const StateRender& state = models_.render(block);
    double at[3] = {x + 0.1 + randomFloat() * 0.8, y + 0.1 + randomFloat() * 0.8, z + 0.1 + randomFloat() * 0.8};
    if (face == kDown) at[1] = y - 0.1;
    if (face == kUp) at[1] = y + 1.1;
    if (face == kNorth) at[2] = z - 0.1;
    if (face == kSouth) at[2] = z + 1.1;
    if (face == kWest) at[0] = x - 0.1;
    if (face == kEast) at[0] = x + 1.1;
    std::uint32_t tint = 0xFFFFFF;
    if (registry_->type(block).name != "grass_block") {
        int biome = -1;
        if (const Chunk* chunk = renderer_.level().chunk({chunkOf(x), chunkOf(z)}); chunk != nullptr && chunk->biomes) biome = chunk->biomes->at(x & 15, y, z & 15);
        tint = models_.tintColorForBiome(state, biome, x, z);
    }
    particles_.spawnTerrainBit(at[0], at[1], at[2], 0.0, 0.0, 0.0, static_cast<int>(state.particleLayer), tint);
}

// DecoratedPotBlock.getDrops of a cracked pot: the item of each side, a brick for one with no sherd.
void GameSession::dropPotSides(const std::string& sherds, int x, int y, int z) {
    int sides = 0;
    for (std::size_t at = sherds.find("minecraft:"); at != std::string::npos && sides < 4; at = sherds.find("minecraft:", at + 10), ++sides) {
        std::size_t end = at + 10;
        while (end < sherds.size() && (std::isalnum(static_cast<unsigned char>(sherds[end])) != 0 || sherds[end] == '_')) ++end;
        popItem(sherds.substr(at + 10, end - at - 10).c_str(), 1, x, y, z);
    }
    if (sides < 4) popItem("brick", 4 - sides, x, y, z);
}

// DecoratedPotBlock.onProjectileHit: what flies into a pot shatters it (the game rule projectiles_can_break_blocks); what it held spills.
void GameSession::shatterPot(int x, int y, int z) {
    const Block pot = renderer_.level().block(x, y, z);
    if (registry_->type(pot).name != "decorated_pot" || !gameRuleOn("projectiles_can_break_blocks")) return;
    std::string sherds;
    if (const BlockStorage* storage = storages_.find({x, y, z}); storage != nullptr && storage->kind == StorageKind::DecoratedPot) sherds = storage->sherds;
    Block left = Block::Air;
    if (registry_->get(pot, "waterlogged") == "true") {
        if (const auto water = registry_->find("water")) left = *water;
    }
    spawnBlockBreakParticles(pot, x, y, z);
    {  // the pot's own break sound, heard where it was: a cracked pot shatters (playBlockSound picks it from the state)
        const std::array<double, 3> where = {x + 0.5, y + 0.5, z + 0.5};
        const BlockType& potType = registry_->type(pot);
        playBlockSound(pot, "break", breakOrPlaceMix(potType.soundVolume, potType.soundPitch), SoundSource::Blocks, &where);
    }
    setBlock(x, y, z, left);
    if (gameRuleOn("block_drops")) dropPotSides(sherds, x, y, z);
}

void GameSession::breakBlockAt(int x, int y, int z, bool survival) {
    const Block broken = renderer_.level().block(x, y, z);
    // Block.playerWillDestroy, which ServerPlayerGameMode.destroyBlock calls just before the block goes (the creative instant break goes through the
    // same call): a piece of string cut with shears in the main hand is left disarmed, which is what lets a tripwire line be taken apart without letting
    // it off. It has to run while the string is still there. (On a server the break is the server's: it disarms the line and this client is told.)
    if (redstone_ && !remote_ && !registry_->isAir(broken)) {
        redstone_->playerWillDestroy(x, y, z, inventory_.selectedItem().type().name == "shears");
    }
    // Falcon's own mods may keep the block where it is, or have it leave nothing (kEventBlockBreaking).
    wasm::ModAsk asked;
    asked.x = x;
    asked.y = y;
    asked.z = z;
    if (!registry_->isAir(broken)) {
        asked.block = registry_->type(broken).name;
        if (!askMods(wasm::kEventBlockBreaking, asked)) {
            swingArm();
            return;
        }
        survival = survival && asked.drops;
        // Block.playerWillDestroy: a block of the guarded_by_piglins tag (gold, chests, barrels, shulker boxes) angers the idle piglins near the player
        // that see it, before the block goes (PiglinAi.angerNearbyPiglins). Only a survival or adventure player is a target for them.
        if (!remote_ && mobSim_ && blockTags_ != nullptr && blockTags_->contains("#minecraft:guarded_by_piglins", static_cast<std::size_t>(registry_->state(broken).block))) {
            mobSim_->angerPiglins(renderer_.level(), player_.x, player_.y, player_.z, player_.eyeY(), survivalBars());
        }
    }
    // (what a pot's sides are, read before the block and what it holds are gone: a shattered one drops them)
    std::string sherds;
    if (const BlockStorage* pot = storages_.find({x, y, z}); pot != nullptr && pot->kind == StorageKind::DecoratedPot) sherds = pot->sherds;
    // BeehiveBlock.playerDestroy: the bees inside a hive or nest, read before the block and its storage are gone (-1: not a hive).
    int beesInside = -1;
    if (const BlockStorage* hive = storages_.find({x, y, z}); hive != nullptr && hive->kind == StorageKind::Beehive) beesInside = static_cast<int>(hive->bees.size());
    // Level.destroyBlock: a waterlogged block leaves its water behind, not air.
    Block left = Block::Air;
    if (registry_->get(broken, "waterlogged") == "true") {
        if (const auto water = registry_->find("water")) left = *water;
    }
    setBlock(x, y, z, left);
    swingArm();
    if (registry_->isAir(broken)) return;
    if (survival && !remote_) breakExtras(broken, x, y, z);
    if (!remote_ && registry_->type(broken).name == "creaking_heart") breakCreakingHeart(broken, x, y, z, survival);
    // A sculk sensor within eight blocks hears the block come apart (VibrationSystem: BLOCK_DESTROY).
    if (redstone_) redstone_->vibrate(x, y, z, vibration::blockDestroy);
    // (a block broken by the player in survival is the player's doing: the wardens near by hear and blame them; the other callers are no one)
    if (mobSim_) mobSim_->hearVibration(x + 0.5, y + 0.5, z + 0.5, survival, survival, false);
    // Falcon's own mods hear of it (kEventBlockBroken), by the name the game gives the block ("minecraft:stone").
    if (wasm::ModHost* wasmHost = wasmMods()) {
        wasmHost->blockGone(x, y, z);
        const std::string& id = registry_->type(broken).name;
        wasmHost->blockBroken(x, y, z, id.find(':') == std::string::npos ? "minecraft:" + id : id);
    }
    // ServerPlayerGameMode.destroyBlock: Item.mineBlock runs for every survival break, and a tool in the hand counts its item as used (Stats.ITEM_USED).
    // Block.playerDestroy (Stats.BLOCK_MINED, then the exhaustion and the drops) runs only when the hand is the right tool for the block.
    if (survival) {
        const ItemStack& held = inventory_.selectedItem();
        if (!held.isEmpty() && held.isTool()) addStat("used/" + held.type().name);
        if (!mining_ || mining_->correctForDrops(held, broken)) ++stats_["mined/" + registry_->type(broken).name];
        // BeehiveBlock.playerDestroy (after Block.playerDestroy, so only with the right tool): BEE_NEST_DESTROYED, with the tool's enchantments.
        if (beesInside >= 0 && !remote_ && advancementTree_ && (!mining_ || mining_->correctForDrops(held, broken))) {
            std::set<std::string> enchantments;
            if (enchantmentLevel(held, "minecraft:silk_touch") > 0) enchantments.insert("silk_touch");
            advancementTree_->beeNestDestroyed(advancements_, registry_->type(broken).name, enchantments, beesInside, [this](const AdvancementDef& d) {
                advancements_.erase(d.id);  // (grantAdvancement adds it again and tells the chat)
                grantAdvancement(d.id);
            });
        }
    }
    // (Block.playerDestroy's food exhaustion: it runs only when the tool in the hand is the right one for the block, as the mined/ statistic above)
    if (survival && (!mining_ || mining_->correctForDrops(inventory_.selectedItem(), broken))) causeExhaustion(0.005f);
    {  // the break sound of the block, heard where it was (a fire put out hisses instead)
        const std::array<double, 3> where = {x + 0.5, y + 0.5, z + 0.5};
        const BlockType& type = registry_->type(broken);
        if (behaviours_ && behaviours_->isFire(registry_->state(broken).block)) {
            playWorldSound("block.fire.extinguish", SoundSource::Blocks, 0.5f, 2.6f + (randomFloat() - randomFloat()) * 0.8f, &where);
        } else {
            playBlockSound(broken, "break", breakOrPlaceMix(type.soundVolume, type.soundPitch), SoundSource::Blocks, &where);
        }
    }
    // Video Settings' Particles does not touch these: a broken block always throws its bits (ClientLevel.addDestroyBlockEffect is called straight from the
    // break event, past ClientLevel.addParticle). On a server that event comes with the server's answer, so it is not done twice here.
    if (!remote_) spawnBlockBreakParticles(broken, x, y, z);
    if (!survival || remote_ || !gameRuleOn("block_drops")) return;  // (on a server the loot is the server's)
    const ItemStack tool = inventory_.selectedItem();
    // DecoratedPotBlock.playerWillDestroy: a tool shatters a pot into its four sides; a bare hand or silk touch takes it whole.
    const std::string& held = tool.isEmpty() ? std::string() : tool.type().name;
    if (registry_->type(broken).name == "decorated_pot" && enchantmentLevel(tool, "minecraft:silk_touch") == 0 &&
        (held.ends_with("_sword") || held.ends_with("_pickaxe") || held.ends_with("_axe") || held.ends_with("_shovel") || held.ends_with("_hoe") || held == "trident" || held == "mace")) {
        dropPotSides(sherds, x, y, z);
    } else {
        collectDrop(broken, x, y, z, tool, !mining_ || mining_->correctForDrops(tool, broken));
    }
    // IceBlock.playerDestroy: ice dug without silk touch leaves water, where something is under it to hold it (and not in the Nether).
    if (registry_->type(broken).name == "ice" && dimension_ != 1 && enchantmentLevel(tool, "minecraft:silk_touch") == 0) {
        const StateInfo& below = registry_->state(renderer_.level().block(x, y - 1, z));
        if (below.has(kStateFullCollision) || below.has(kStateOpaqueCube) || below.has(kStateLiquid)) {
            if (const auto water = registry_->find("water")) setBlock(x, y, z, *water);
        }
    }
    // A tool wears by one use (more for some) from a block that was not instant to dig (Item.mineBlock: getDestroySpeed != 0). Shears are
    // their own rule (ShearsItem.mineBlock): they wear from any block but fire, so a torch or a flower they cut wears them too.
    const bool shears = !tool.isEmpty() && tool.type().name == "shears";
    const bool firePiece = behaviours_ && behaviours_->isFire(registry_->state(broken).block);
    const bool wears = shears ? !firePiece : registry_->state(broken).hardness != 0.0f;
    if (!tool.isEmpty() && tool.isTool() && wears) damageHeldTool(tool.toolDamagePerBlock());
}

// FlintAndSteelItem.useOn / FireChargeItem.useOn, and TntBlock.useItemOn for TNT: the block clicked decides.
bool GameSession::useFireStarter(const std::string& item, const BlockHit& hit) {
    if (!physics_ || !behaviours_) return false;
    const bool flint = item == "flint_and_steel";
    const Block clicked = renderer_.level().block(hit.x, hit.y, hit.z);
    const int index = registry_->state(clicked).block;
    const std::array<double, 3> where = {hit.x + 0.5, hit.y + 0.5, hit.z + 0.5};
    const auto spend = [&] {
        if (creative()) return;
        if (flint) {
            damageHeldTool(1);
        } else {
            ItemStack& held = inventory_.selectedItem();
            held.shrink(1);
            if (held.isEmpty()) held = ItemStack();
        }
    };
    if (behaviours_->isTnt(index)) {  // the TNT is lit where it stands: it becomes primed TNT
        setBlock(hit.x, hit.y, hit.z, Block::Air);
        physics_->primeTnt(hit.x, hit.y, hit.z, 80, true);  // (lit by the player: its blast is explosion.player)
        swingArm();
        spend();
        return true;
    }
    const std::string& name = registry_->type(index).name;
    if ((name.find("campfire") != std::string::npos || name.find("candle") != std::string::npos) && registry_->get(clicked, "lit") == "false" &&
        registry_->get(clicked, "waterlogged") != "true") {  // CampfireBlock.canLight, CandleBlock.canLight
        setBlock(hit.x, hit.y, hit.z, registry_->with(clicked, "lit", "true"));
        playWorldSound(flint ? "item.flintandsteel.use" : "item.firecharge.use", SoundSource::Blocks, 1.0f, flint ? randomFloat() * 0.4f + 0.8f : (randomFloat() - randomFloat()) * 0.2f + 1.0f, &where);
        swingArm();
        spend();
        return true;
    }
    const std::array<int, 3> at = hit.placePosition();
    if (!physics_->canPlaceFireAt(at[0], at[1], at[2])) return false;
    const std::array<double, 3> fireAt = {at[0] + 0.5, at[1] + 0.5, at[2] + 0.5};
    playWorldSound(flint ? "item.flintandsteel.use" : "item.firecharge.use", SoundSource::Blocks, 1.0f, flint ? randomFloat() * 0.4f + 0.8f : (randomFloat() - randomFloat()) * 0.2f + 1.0f, &fireAt);
    setBlock(at[0], at[1], at[2], physics_->fireStateAt(at[0], at[1], at[2]));
    swingArm();
    spend();
    return true;
}

void GameSession::swingArm(bool offhand) {
    // LivingEntity.getModifiedSwingDuration: a dig speed (haste, or a conduit's power, whichever is the higher) takes 1 + its level off the
    // swing; without one, mining fatigue adds (1 + its level) * 2.
    const int haste = effectAmplifier("haste"), conduit = effectAmplifier("conduit_power");
    const int digSpeed = haste > conduit ? haste : conduit;
    const int fatigue = effectAmplifier("mining_fatigue");
    const int durationChange = digSpeed >= 0 ? -(1 + digSpeed) : fatigue >= 0 ? (1 + fatigue) * 2 : 0;
    hand_.swing(offhand, durationChange);
    if (remote_) remote_->sendSwing();
}

// MultiPlayerGameMode.stopDestroyBlock: a dig that is let go of before it is done is told to the server as aborted.
void GameSession::stopDigging(bool abort) {
    // MultiPlayerGameMode.stopDestroyBlock: a break that is given up is told to the tutorial at progress -1 (a break that finishes is not: it has no stop).
    if (abort && digPos_ && tutorial_) {
        const std::array<int, 3>& at = *digPos_;
        tutorial_->onDestroyBlock(static_cast<std::size_t>(registry_->state(renderer_.level().block(at[0], at[1], at[2])).block), -1.0f);
    }
    if (abort && digPos_ && remote_) remote_->sendDig(net::kActionAbortDestroy, (*digPos_)[0], (*digPos_)[1], (*digPos_)[2], digFace_);
    digPos_.reset();
    digProgress_ = 0.0f;
    digTicks_ = 0;
}

// Survival digging, as MultiPlayerGameMode does it. The click starts it (a block that is instant to dig goes at once); each game tick after that takes
// another share off the block until it is gone, then comes a pause of 5 ticks. Aiming at another block, or another item in the hand, starts over.
void GameSession::digSurvival(double dt, bool fresh) {
    ItemStack& tool = inventory_.selectedItem();
    if (!target_ || (digPos_ && (*digPos_ != std::array<int, 3>{target_->x, target_->y, target_->z} || digItem_ != tool.item))) stopDigging();
    if (!target_) return;
    const std::array<int, 3> pos = {target_->x, target_->y, target_->z};
    // The submerged mining speed attribute (Player.getAttributeValue): a fifth of the dig speed with the eyes under water, and aqua
    // affinity's add_multiplied_total of 4 takes it back to all of it (the game's 0.2 * (1 + 4)).
    float submerged = 0.2f;
    const ItemStack& helmet = inventory_.item(Inventory::kHead);
    if (!helmet.isEmpty() && !helmet.enchantments.empty()) {
        if (const EnchantmentRegistry* registry = enchantments()) submerged = enchantmentAttribute(helmet, "submerged_mining_speed", 0.2f, *registry);
    }
    const auto perTick = [&](Block b) {
        // (haste and mining fatigue, and what the tool's efficiency adds: Player.getDigSpeed)
        return mining_ ? mining_->progressPerTick(tool, b, player_.onGround, player_.isUnderWater(), digSpeedMultiplier(), toolEfficiencyBonus(tool), submerged) : 1.0f;
    };
    if (fresh) digClock_ = 0.0;
    digClock_ += dt;
    int ticks = static_cast<int>(digClock_ / kTickSeconds);
    digClock_ -= ticks * kTickSeconds;
    for (; ticks > 0 && digDelay_ > 0; --ticks) --digDelay_;  // (the pause only runs while the button is held)
    if (!digPos_) {
        const Block block = renderer_.level().block(pos[0], pos[1], pos[2]);
        if (registry_->isAir(block) || pos[1] <= kMinY) return;
        if (digDelay_ > 0 && !fresh) return;
        digFace_ = target_->face;
        if (teleportDragonEgg(pos[0], pos[1], pos[2])) return;  // (DragonEggBlock.attack: it is gone before the blow lands)
        if (registry_->type(block).name == "note_block") playNoteBlock(pos[0], pos[1], pos[2]);  // (NoteBlock.attack)
        lightRedstoneOre(pos[0], pos[1], pos[2]);
        if (remote_) remote_->sendDig(net::kActionStartDestroy, pos[0], pos[1], pos[2], digFace_);  // (also for a block that goes at once)
        // (MultiPlayerGameMode.startDestroyBlock: the tutorial hears of the start at progress 0, even when the block goes at once)
        if (tutorial_) tutorial_->onDestroyBlock(static_cast<std::size_t>(registry_->state(block).block), 0.0f);
        if (perTick(block) >= 1.0f) {
            breakBlockAt(pos[0], pos[1], pos[2], true);
            return;
        }
        digPos_ = pos;
        digProgress_ = 0.0f;
        digTicks_ = 0;
        digItem_ = tool.item;
        swingArm();
        return;
    }
    for (; ticks > 0 && digPos_; --ticks) {
        const Block block = renderer_.level().block(pos[0], pos[1], pos[2]);
        if (registry_->isAir(block)) {
            stopDigging();
            break;
        }
        digProgress_ += perTick(block);
        // (MultiPlayerGameMode.continueDestroyBlock: the tutorial hears the progress, clamped to 0..1)
        if (tutorial_) tutorial_->onDestroyBlock(static_cast<std::size_t>(registry_->state(block).block), std::min(std::max(digProgress_, 0.0f), 1.0f));
        if (digTicks_ % 4 == 0) {  // the hit sound, every fourth tick: quieter and lower than the break
            const std::array<double, 3> where = {pos[0] + 0.5, pos[1] + 0.5, pos[2] + 0.5};
            const BlockType& type = registry_->type(block);
            playBlockSound(block, "hit", {(type.soundVolume + 1.0f) / 8.0f, type.soundPitch * 0.5f}, SoundSource::Blocks, &where);
        }
        ++digTicks_;
        swingArm();
        crackParticle(block, pos[0], pos[1], pos[2], digFace_);
        if (digProgress_ >= 1.0f) {
            if (remote_) remote_->sendDig(net::kActionStopDestroy, pos[0], pos[1], pos[2], digFace_);  // the block is done
            breakBlockAt(pos[0], pos[1], pos[2], true);
            stopDigging(false);
            digDelay_ = 5;
        }
    }
}

// MultiPlayerGameMode.useItemOn on a server: the click is told with where on the block it hit; the server decides what it does (opens a door, puts the block
// down ...) and says so in block changes. True when the click can also be played out here at once (a block in the hand put down on a block that does not answer to
// a click, or any block when sneaking), so that the new block does not wait for the answer.
bool GameSession::useItemRemote(bool offHand) {
    const std::array<double, 3> eye = player_.eyePosition(partialTick_);
    const auto look = Look{player_.yaw, player_.pitch}.forward();
    remote_->sendUseItemOn(target_->x, target_->y, target_->z, target_->face, eye[0] + look[0] * target_->distance - target_->x, eye[1] + look[1] * target_->distance - target_->y,
                           eye[2] + look[2] * target_->distance - target_->z, offHand);
    const ItemStack& held = offHand ? inventory_.offhand() : inventory_.selectedItem();
    if (player_.sneaking && (!held.isEmpty() || !inventory_.offhand().isEmpty())) return true;
    const std::string& name = registry_->type(registry_->state(renderer_.level().block(target_->x, target_->y, target_->z)).block).name;
    static const char* const kAnswers[] = {"door", "trapdoor", "button", "lever", "chest", "barrel", "furnace", "smoker", "crafting_table", "anvil", "_bed", "shulker_box", "hopper",
                                           "dispenser", "dropper", "note_block", "jukebox", "cauldron", "composter", "lectern", "loom", "grindstone", "stonecutter", "cartography_table",
                                           "smithing_table", "enchanting_table", "brewing_stand", "beacon", "command_block", "repeater", "comparator", "daylight_detector", "fence_gate",
                                           "_sign", "bell", "respawn_anchor", "cake", "flower_pot", "ender_chest", "crafter", "vault", "decorated_pot", "candle", "campfire", "end_portal_frame"};
    for (const char* part : kAnswers) {
        if (name.find(part) != std::string::npos) {
            swingArm(offHand);
            return false;
        }
    }
    return true;
}

void GameSession::interact(double dt, bool active) {
    if (sleeping_) return;
    const auto look = Look{player_.yaw, player_.pitch}.forward();
    const std::array<double, 3> eye = player_.eyePosition(partialTick_);
    // Player.blockInteractionRange: 4.5 blocks (Attributes.BLOCK_INTERACTION_RANGE), and 5 in creative (ServerPlayer's +0.5 modifier).
    const double reach = creative() ? kReach : 4.5;
    // LightBlock.getShape: a light is aimed at and outlined as a whole block only while the main hand holds a light (isHoldingItem).
    const bool holdingLight = inventory_.selectedItem().type().name == "light";
    renderer_.setSelectionHoldsLight(holdingLight);
    target_ = raycastBlocks(renderer_.level(), eye, look, reach, holdingLight);
    // End portal frames have a raised outline. If a stale or minimal outline table omitted that shape, the normal ray
    // would miss the frame and the EnderEyeItem fallback would launch the eye. A frame-specific cell probe keeps the
    // interaction reliable without changing how any other block is aimed at.
    const bool holdingEye = inventory_.selectedItem().type().name == "ender_eye" || inventory_.offhand().type().name == "ender_eye";
    if (holdingEye) {
        const double probeLimit = target_ ? std::min(reach, target_->distance + 0.05) : reach;
        for (double distance = 0.0; distance <= probeLimit; distance += 0.025) {
            const int bx = static_cast<int>(std::floor(eye[0] + look[0] * distance));
            const int by = static_cast<int>(std::floor(eye[1] + look[1] * distance));
            const int bz = static_cast<int>(std::floor(eye[2] + look[2] * distance));
            if (by < kMinY || by >= kMaxY) continue;
            if (!isBlockNamed(renderer_.level().block(bx, by, bz), "end_portal_frame")) continue;
            const int face = std::abs(look[0]) >= std::abs(look[1]) && std::abs(look[0]) >= std::abs(look[2]) ? (look[0] > 0.0 ? kWest : kEast) :
                             std::abs(look[1]) >= std::abs(look[2]) ? (look[1] > 0.0 ? kDown : kUp) : (look[2] > 0.0 ? kNorth : kSouth);
            target_ = BlockHit{bx, by, bz, face, distance};
            if (std::getenv("FALCON_USE_LOG") != nullptr) falcon::log::line("--use: Ender Eye targeted frame %d %d %d at %.3f\n", bx, by, bz, distance);
            break;
        }
    }
    breakCooldown_ = std::max(0.0, breakCooldown_ - dt);
    placeCooldown_ = std::max(0.0, placeCooldown_ - dt);
    missCooldown_ = std::max(0.0, missCooldown_ - dt);
    if (!active) {  // a screen open lets go of a toggled key
        attackLatched_ = useLatched_ = attackRawO_ = useRawO_ = false;
        useHeld_ = false;
        interactionWasActive_ = false;
        if (usingSpyglass_) stopUsingSpyglass();
        if (remote_ && usingRemote_) {
            remote_->sendAction(net::kActionReleaseUse);
            usingRemote_ = false;
        }
        if (usingItem_) releaseUsingItem();
        return;
    }
    // Abilities.mayBuild: adventure mode refuses breaking, placing and every ItemStack.useOn. Hitting things, a block's own answer to a click (a
    // chest, a door, a bed) and using the item in the air are as in survival. A spectator's clicks are handled below.
    const bool mayBuild = info_.gameType != 2;

    if (!interactionWasActive_) {  // a screen has just closed: the button that closed it is not an attack or a use
        interactionWasActive_ = true;
        attackHoldOff_ = isDown("key.attack");
        useHoldOff_ = isDown("key.use");
    }
    // ToggleKeyMapping: with the option on a press switches the action on or off instead of holding it.
    const bool attackRaw = isDown("key.attack"), useRaw = isDown("key.use");
    if (attackHoldOff_ && !attackRaw) attackHoldOff_ = false;
    if (useHoldOff_ && !useRaw) useHoldOff_ = false;
    const bool attackDown = attackRaw && !attackHoldOff_;
    const bool useDown = useRaw && !useHoldOff_;
    if (attackDown && !attackRawO_) attackLatched_ = !attackLatched_;
    if (useDown && !useRawO_) useLatched_ = !useLatched_;
    attackRawO_ = attackDown;
    useRawO_ = useDown;
    bool attack = !handsBusy_ && (services_.options.toggleAttack ? attackLatched_ : attackDown);  // (busy rowing)
    const bool use = !handsBusy_ && (services_.options.toggleUse ? useLatched_ : useDown);
    // Minecraft.continueAttack(false) clears missTime the moment the attack button is let go, so the lock only holds while it is held.
    if (!attack) missCooldown_ = 0.0;
    const auto attackReady = [&] { return attack && missCooldown_ <= 0.0; };
    if (std::getenv("FALCON_USE_LOG") != nullptr) {  // (a test aid: the use key and whether a screen is taking the tick)
        static int lastUseState = -1, lastActiveState = -1;
        if (static_cast<int>(use) != lastUseState || static_cast<int>(active) != lastActiveState) {
            lastUseState = use ? 1 : 0;
            lastActiveState = active ? 1 : 0;
            falcon::log::line("--use: use %d, active %d, using %d, held %d\n", use ? 1 : 0, active ? 1 : 0, usingRemote_ ? 1 : 0, useHeld_ ? 1 : 0);
        }
    }
    bool hitEntity = false;  // this click hit a mob, not the block behind it
    // A fresh press places at once, even if the hold timer from the last use is still running. Holding
    // keeps that timer, so a held button still repeats at 5 a second.
    const bool freshUse = use && !useHeld_;
    useHeld_ = use;
    if (freshUse) placeCooldown_ = 0.0;
    const bool pressed = attack;
    const bool freshPress = pressed && !digHeld_;
    // Spears reach four blocks (the game's item attribute): the entity pick, not the block ray,
    // uses this.
    const ItemStack& aimed = inventory_.selectedItem();
    const std::string& aimedName = aimed.type().name;
    const bool spear = !aimed.isEmpty() && aimedName.size() > 6 && aimedName.compare(aimedName.size() - 6, 6, "_spear") == 0;
    // Player.entityInteractionRange: 3 blocks (Attributes.ENTITY_INTERACTION_RANGE), and 2 more in creative (ServerPlayer's +2 modifier).
    const double entityReach = (spear ? 4.0 : 3.0) + (creative() ? 2.0 : 0.0);
    // A spectator does nothing to the world (Minecraft.startAttack and startUseItem). An attack on a mob spectates it, and any other attack stops
    // spectating (MultiPlayerGameMode.spectate, spectatorNoAction). A use opens the menu of the block under the crosshair, read-only
    // (ServerPlayerGameMode.useItemOn: a spectator's MenuProvider). On a server the server is told, which is not done yet; here the camera rides on the mob.
    if (info_.gameType == 3) {
        digHeld_ = pressed;
        if (freshPress && !remote_) {
            const double pickReach = std::min(entityReach, target_ ? target_->distance : entityReach);
            spectateId_ = mobSim_ ? mobSim_->pick(eye, look, pickReach) : -1;
        }
        if (freshUse && target_ && !remote_) useBlockContainer(target_->x, target_->y, target_->z);
        return;
    }
    // A use press walks the two hands: the main hand first, then the offhand when the
    // main one has nothing that can be used (a sword or a pickaxe, say) or is empty.
    ItemStack& mainStack = inventory_.selectedItem();
    const std::string mainName = mainStack.isEmpty() ? std::string() : mainStack.type().name;
    bool mainUse = false;
    if (!mainStack.isEmpty()) {
        mainUse = mainStack.type().blockIndex >= 0 || (mainStack.type().consumable && canConsume(mainStack)) || mainStack.type().armorSlot != EquipSlot::None || mainName == "elytra" ||
                  !mainStack.type().spawnEntityOrDerived().empty();
        static const char* const kUseItems[] = {"compass", "spyglass", "goat_horn", "firework_rocket", "flint_and_steel", "fire_charge", "ender_eye", "bucket", "water_bucket",
                                                "lava_bucket", "milk_bucket", "powder_snow_bucket", "shield", "trident", "bow", "crossbow", "fishing_rod", "lead", "brush",
                                                "shears", "honey_bottle", "saddle", "name_tag", "bone", "item_frame", "glow_item_frame", "painting", "armor_stand",
                                                "end_crystal", "egg", "brown_egg", "blue_egg", "snowball", "ender_pearl", "experience_bottle", "wind_charge", "minecart", "oak_boat", "splash_potion",
                                                "lingering_potion", "glass_bottle", "honeycomb", "bone_meal"};
        for (const char* name : kUseItems) if (mainName == name) mainUse = true;
        if (mainName.ends_with("_boat") || mainName.ends_with("_raft") || mainName.ends_with("_minecart") || mainName.ends_with("_bucket") || mainName.ends_with("_shovel") ||
            mainName.ends_with("_hoe") || mainName.ends_with("_spear") || mainName.ends_with("_cushion")) mainUse = true;
        if (mainName == "bundle" || mainName.ends_with("_bundle")) mainUse = true;
        if (mainName.ends_with("_sword") || mainName.ends_with("_pickaxe") || mainName == "mace") mainUse = false;
        if (mainName.ends_with("_axe")) {  // the axe strips only a log, wood, stem or hyphae; elsewhere the offhand may act
            mainUse = false;
            if (target_) {
                const std::string& clicked = registry_->type(registry_->state(renderer_.level().block(target_->x, target_->y, target_->z)).block).name;
                mainUse = clicked.find("_log") != std::string::npos || clicked.find("_wood") != std::string::npos ||
                          clicked.find("_stem") != std::string::npos || clicked.find("_hyphae") != std::string::npos || clicked == "bamboo_block" ||
                          clicked.find("copper") != std::string::npos;
            }
        }
    }
    // ShovelItem and HoeItem pass on a block they cannot change, so a shield in the other hand comes up.
    const bool shovel = mainName.ends_with("_shovel");
    if (mainUse && (shovel || mainName.ends_with("_hoe")) && !inventory_.offhand().isEmpty() && inventory_.offhand().type().name == "shield") {
        mainUse = false;
        if (target_) {
            const std::string& clicked = registry_->type(registry_->state(renderer_.level().block(target_->x, target_->y, target_->z)).block).name;
            mainUse = clicked == "grass_block" || clicked == "dirt" || clicked == "coarse_dirt" || clicked == "rooted_dirt" ||
                      (shovel ? clicked == "podzol" || clicked == "mycelium" || clicked.ends_with("campfire") : clicked == "dirt_path");
        }
    }
    const bool useOffHand = !mainUse && !inventory_.offhand().isEmpty();
    ItemStack& useStack = useOffHand ? inventory_.offhand() : mainStack;
    const bool useSpear = !useStack.isEmpty() && useStack.type().name.size() > 6 && useStack.type().name.compare(useStack.type().name.size() - 6, 6, "_spear") == 0;
    // EndPortalFrameBlock.useItemOn must run before ThrowableItemProjectile.use. The frame is a raised block and
    // stale outline data can otherwise leave the generic Ender Eye path with the click, launching the eye instead.
    if (use && !remote_ && !useStack.isEmpty() && useStack.type().name == "ender_eye" && target_) {
        const Block frame = renderer_.level().block(target_->x, target_->y, target_->z);
        if (isBlockNamed(frame, "end_portal_frame") && registry_->get(frame, "eye") != "true") {
            if (std::getenv("FALCON_USE_LOG") != nullptr) falcon::log::line("--use: filling End Portal frame %d %d %d\n", target_->x, target_->y, target_->z);
            setBlock(target_->x, target_->y, target_->z, registry_->with(frame, "eye", "true"));
            const std::array<double, 3> where = {target_->x + 0.5, target_->y + 0.5, target_->z + 0.5};
            playWorldSound("block.end_portal_frame.fill", SoundSource::Blocks, 1.0f, 1.0f, &where);
            swingArm(useOffHand);
            // (EnderEyeItem.useOn shrinks the stack with no creative check: a creative player's eye is used up too)
            useStack.shrink(1);
            if (useStack.isEmpty()) useStack = ItemStack();
            tryActivateEndPortal(target_->x, target_->y, target_->z);
            placeCooldown_ = kPlaceDelay;
            return;
        }
    }
    if (!use) useCancelled_ = false;
    if (use && freshUse && !modsAllowUse(useStack, eye, look, entityReach)) {  // (Falcon's own mods may take the click for themselves)
        useCancelled_ = true;
        swingArm(useOffHand);
    }
    if (useCancelled_) return;
    if (remote_ && attackReady()) {  // a player or mob under the crosshair, nearer than what is behind it, is hit (not dug at): the server is told, the arm swings, the attack timer starts over
        const int entity = entityUnderCrosshair(eye, look, std::min(entityReach, target_ ? target_->distance : entityReach));
        if (entity >= 0) {
            stopDigging();
            if (freshPress) {
                remote_->sendAttack(entity);
                swingArm();
                hand_.resetAttackStrength();
                sinceAttack_ = 0;  // the cooldown starts over on the client too, like the server's answer
            }
            attack = false;
            hitEntity = true;
            breakCooldown_ = kRepeatDelay;  // one click = one hit, not two
        }
    }
    if (!remote_ && attackReady() && info_.gameType != 3 && (mobSim_ || !localBoats_.empty() || !localMinecarts_.empty() || !localHangings_.empty() || !localStands_.empty() || !modEntities().empty())) {  // a mob, boat, cart, painting or mod entity under the crosshair, nearer than what is behind it, is hit (not dug at)
        const double pickReach = std::min(entityReach, target_ ? target_->distance : entityReach);
        double mobDistance = pickReach, boatDistance = pickReach, cartDistance = pickReach, hangingDistance = pickReach, modEntityDistance = pickReach, standDistance = pickReach;
        const int mob = mobSim_ ? mobSim_->pick(eye, look, pickReach, &mobDistance) : -1;
        const int boat = localBoatUnderCrosshair(eye, look, pickReach, &boatDistance);
        const int cart = localMinecartUnderCrosshair(eye, look, pickReach, &cartDistance);
        const int hanging = localHangingUnderCrosshair(eye, look, pickReach, &hangingDistance);
        const int standHit = localStandUnderCrosshair(eye, look, pickReach, &standDistance);
        std::array<int, 3> knotPost{};
        double knotDistance = pickReach;
        const bool knotHit = leashKnotUnderCrosshair(eye, look, pickReach, &knotDistance, &knotPost);
        const int modEntity = modEntityUnderCrosshair(eye, look, pickReach, &modEntityDistance);
        double shotDistance = pickReach;
        const int shot = mobSim_ ? mobSim_->pickRedirectable(eye, look, pickReach, &shotDistance) : -1;
        // Whichever of them the line meets first is the one that is hit.
        int nearest = -1;
        double nearestDistance = pickReach;
        const auto consider = [&](int kind, int id, double distance) {
            if (id >= 0 && distance <= nearestDistance) {
                nearest = kind;
                nearestDistance = distance;
            }
        };
        consider(0, mob, mobDistance);
        consider(1, boat, boatDistance);
        consider(2, cart, cartDistance);
        consider(3, hanging, hangingDistance);
        consider(5, standHit, standDistance);
        consider(6, knotHit ? 1 : -1, knotDistance);
        consider(4, modEntity, modEntityDistance);
        consider(7, shot, shotDistance);
        if (nearest >= 0) {
            stopDigging();
            // (a spear's minimum_attack_charge is 1: it does not jab again until its cooldown is over)
            const bool winded = spear && static_cast<float>(sinceAttack_) < 20.0f / std::max(0.1f, 4.0f + aimed.type().attackSpeedBonus);
            if (freshPress && !winded) {
                if (nearest == 0) attackMob(mob);
                else if (nearest == 1) attackLocalBoat(boat);
                else if (nearest == 2) attackLocalMinecart(cart);
                else if (nearest == 4) attackModEntity(modEntity);  // (a mod's own entity: the mod hears of the blow before it lands)
                else if (nearest == 6) hitLeashKnot(knotPost);  // (the knot lets its creatures go, and a lead comes out for each)
                else if (nearest == 5) hitLocalStand(standHit);  // (a stand wobbles at the first blow, and breaks at the second)
                else if (nearest == 7) {  // Player.deflectProjectile: a fireball or wind charge is turned back, and the blow does no damage
                    mobSim_->deflectByPlayer(shot, look);
                    playWorldSound("entity.player.attack.nodamage", SoundSource::Players, 1.0f, 1.0f);
                }
                else hitLocalHanging(hanging);  // (a painting breaks; a frame gives up its item, then breaks)
                swingArm();
                hand_.resetAttackStrength();
                sinceAttack_ = 0;
            }
            attack = false;
            hitEntity = true;
            breakCooldown_ = kRepeatDelay;  // one click = one hit, not two
        }
    }
    digHeld_ = pressed;
    const ItemStack& heldStack = useStack;
    const std::string heldName = heldStack.isEmpty() ? std::string() : heldStack.type().name;
    // On a server the packet goes for whatever is in the hand, empty or not: the server is what decides whether the item does anything (a plugin's
    // lobby selector, a written book, a menu item, an item that answers a click). Only what Falcon itself *shows* has to be recognised here.
    const bool chargeable = heldName == "bow" || heldName == "crossbow" || heldName == "shield" || heldName == "trident";
    const bool showsLocally = !heldStack.isEmpty() && (heldStack.foodInfo().has_value() || heldName == "spyglass" || heldStack.type().consumable ||
                                                       heldStack.type().armorSlot != EquipSlot::None || chargeable);  // (a chargeable item: the pose and the charge are predicted, the arrow is the server's)
    const auto startHeldItemUse = [&] {
        if (std::getenv("FALCON_USE_LOG") != nullptr) falcon::log::line("--use: '%s' sent, pitch %.1f\n", heldName.c_str(), player_.pitch);  // (a test aid)
        remote_->sendUseItem(player_.yaw, player_.pitch, useOffHand);
        usingRemote_ = true;
        placeCooldown_ = kPlaceDelay;
        if (heldName == "spyglass") startUsingSpyglass();
        else if (showsLocally && !usingItem_ && (!heldStack.type().consumable || canConsume(heldStack))) startUsingItem(useOffHand);  // (the bites are heard and the hand brings it up while the server counts)
    };
    const auto entityConsumesInteract = [&](const net::RemotePlayer& thing) {
        if (remote_->isPlayerEntity(thing)) return false;
        const std::string* type = remote_->mobName(thing.type);
        if (type == nullptr) return false;
        const std::string& t = *type;
        if (heldName == "name_tag" || heldName == "lead") return true;
        if (t == "creeper" && (heldName == "flint_and_steel" || heldName == "fire_charge")) return true;
        return t == "villager" || t == "wandering_trader" || t == "item_frame" || t == "glow_item_frame" || t == "armor_stand" || t == "cushion" ||
               t == "boat" || t.ends_with("_boat") || t.ends_with("_raft") || t == "minecart" || t.ends_with("_minecart") ||
               t == "horse" || t == "donkey" || t == "mule" || t == "camel" || t == "llama" || t == "trader_llama" ||
               t == "skeleton_horse" || t == "zombie_horse" || t == "pig" || t == "strider" || t == "happy_ghast" ||
               t == "wolf" || t == "cat" || t == "parrot" || t == "sheep" || t == "cow" || t == "mooshroom" || t == "goat" ||
               t == "chicken" || t == "rabbit" || t == "fox" || t == "ocelot" || t == "panda" || t == "axolotl" || t == "frog" ||
               t == "turtle" || t == "sniffer" || t == "armadillo" || t == "allay" || t == "iron_golem" || t == "snow_golem" ||
               t == "copper_golem" || t == "dolphin" || t == "bee" || t == "hoglin" || t == "piglin";
    };
    if (remote_ && use && !usingRemote_ && !usingItem_ && placeCooldown_ <= 0.0 && info_.gameType != 3) {  // MultiPlayerGameMode.interact: a thing under the crosshair, nearer than any block, gets the click
        double distance = 0.0;
        const int entity = entityUnderCrosshair(eye, look, std::min(entityReach, target_ ? target_->distance : entityReach), &distance);
        if (entity >= 0) {
            const auto found = remote_->players().find(entity);
            if (found != remote_->players().end()) {
                const net::RemotePlayer& thing = found->second;
                const double hx = eye[0] + look[0] * distance, hy = eye[1] + look[1] * distance, hz = eye[2] + look[2] * distance;
                const double px = thing.xo + (thing.x - thing.xo) * partialTick_, py = thing.yo + (thing.y - thing.yo) * partialTick_, pz = thing.zo + (thing.z - thing.zo) * partialTick_;
                remote_->sendInteract(entity, hx - px, hy - py, hz - pz, player_.sneaking);
                if (entityConsumesInteract(thing) || !showsLocally) {
                    swingArm();
                    placeCooldown_ = kPlaceDelay;
                    return;  // (the server's answer is the whole of it: no item is used on what is behind)
                }
                // Another player or hostile mob returns PASS on a plain right-click: fall straight through to using the held/offhand item (shield, bow, food...).
                startHeldItemUse();
                return;
            }
        }
    }
    if (info_.gameType == 3 && !remote_) return;
    // (Minecraft.startAttack swings at a block it may not break)
    if (!mayBuild && !remote_ && attackReady() && freshPress && target_ && !hitEntity) swingArm();
    if (!remote_ && use && placeCooldown_ <= 0.0 && ridingMobId_ >= 0 && boostMount(useOffHand)) {  // (the stick in the hand urges the mount on)
        placeCooldown_ = kPlaceDelay;
        swingArm(useOffHand);
        return;
    }
    if (!remote_ && use && placeCooldown_ <= 0.0 && !ridingLocalBoat() && !ridingLocalMinecart() && ridingMobId_ < 0) {
        // Mob.interact: a villager under the crosshair, nearer than the block behind it, opens its trades (Villager.mobInteract). Its own box is
        // what the line has to meet, so a click on the chest behind it is still the chest's.
        if (mobSim_ && !mobSim_->mobs().empty()) {
            const double villagerReach = target_ ? std::min(entityReach, target_->distance) : entityReach;
            const int id = mobSim_->pick(eye, look, villagerReach);
            const Mob* hit = id >= 0 ? mobSim_->find(id) : nullptr;
            if (hit != nullptr && hit->species != nullptr && std::string(hit->species->id) == "villager" &&
                (useOffHand ? inventory_.offhand() : inventory_.selectedItem()).type().name != "name_tag" && interactVillager(id)) {
                placeCooldown_ = kPlaceDelay;
                swingArm(useOffHand);
                return;
            }
            // Mob.interact on an animal: the food in the hand (Animal.mobInteract's love and a baby's growth), shears or a dye on a sheep, what tames it
            // (TamableAnimal.tame), the empty hand that sits a tamed one down. An animal with nothing to say to the item leaves the click to the block.
            // The hands in the game's order, the main one first whatever it holds: an empty main hand mounts a horse though the other has a torch.
            const bool byMain = id >= 0 && interactAnimal(id, false);
            if (byMain || (id >= 0 && !inventory_.offhand().isEmpty() && interactAnimal(id, true))) {
                placeCooldown_ = kPlaceDelay;
                swingArm(!byMain);
                return;
            }
        }
        // A right click on a picture or a frame is the frame's own (ItemFrame.interact: put the held item in, or turn what is in it),
        // then a boat or a minecart is boarded (Boat.interact, Minecart's own), with anything in the hand; then a boat item puts a boat
        // down (BoatItem.use) on the water, ice or ground that is looked at, a cart item a cart on a rail (MinecartItem.use), or a
        // picture or a frame is put on the wall (PaintingItem.useOn).
        // ArmorStand.interactAt: a right click on a stand takes or puts an item, sneaking or not (the entity's interaction comes first)
        {
            const double standReach = target_ ? std::min(entityReach, target_->distance) : entityReach;  // (not through a wall)
            double standDistance = standReach;
            const int standId = localStandUnderCrosshair(eye, look, standReach, &standDistance);
            if (standId >= 0 && interactLocalStand(standId, useOffHand, eye[1] + look[1] * standDistance)) {
                placeCooldown_ = kPlaceDelay;
                swingArm(useOffHand);
                return;
            }
        }
        if (!player_.sneaking) {
            const double hangingReach = target_ ? std::min(entityReach, target_->distance) : entityReach;  // (not through a wall)
            const int hangingId = localHangingUnderCrosshair(eye, look, hangingReach);
            if (hangingId >= 0) {
                interactLocalHanging(hangingId, useOffHand);
                placeCooldown_ = kPlaceDelay;
                swingArm(useOffHand);
                return;
            }
            const double boatReach = target_ ? std::min(entityReach, target_->distance) : entityReach;  // (not through a wall)
            double boatDistance = boatReach, cartDistance = boatReach;
            const int boatId = localBoatUnderCrosshair(eye, look, boatReach, &boatDistance);
            const int cartId = localMinecartUnderCrosshair(eye, look, boatReach, &cartDistance);
            if (cartId >= 0 && (boatId < 0 || cartDistance < boatDistance)) {
                LocalMinecart* clicked = localMinecart(cartId);
                if (clicked != nullptr && clicked->type == "command_block_minecart") {
                    openCommandCart(cartId);  // (MinecartCommandBlock.interact: its editor for an operator, and never a seat)
                } else if (clicked != nullptr && clicked->type == "furnace_minecart") {
                    fuelLocalFurnaceCart(cartId, useStack);
                }  // (MinecartFurnace.interact: fuel, never a seat)
                else if (clicked != nullptr && (clicked->type == "chest_minecart" || clicked->type == "hopper_minecart")) openLocalContainerCart(cartId);
                else boardLocalMinecart(cartId);  // (MinecartItem/Minecart.interact: a right click on a cart sits in it; a chest cart opens its chest)
                placeCooldown_ = kPlaceDelay;
                swingArm(useOffHand);
                return;
            }
            if (boatId >= 0) {
                boardLocalBoat(boatId);
                placeCooldown_ = kPlaceDelay;
                swingArm(useOffHand);
                return;
            }
        }
        const std::string& itemName = useStack.type().name;
        const bool boatItem = !useStack.isEmpty() && itemName.size() > 5 &&
                              (itemName.compare(itemName.size() - 5, 5, "_boat") == 0 || itemName.compare(itemName.size() - 5, 5, "_raft") == 0);
        if (boatItem && placeBoat(useStack)) {
            placeCooldown_ = kPlaceDelay;
            swingArm(useOffHand);
            return;
        }
        // MinecartItem.use: a cart goes down on the rail the click is on.
        const bool minecartItem = !useStack.isEmpty() && (itemName == "minecart" || (itemName.size() > 9 && itemName.compare(itemName.size() - 9, 9, "_minecart") == 0));
        if (minecartItem && placeMinecart(useStack)) {
            placeCooldown_ = kPlaceDelay;
            swingArm(useOffHand);
            return;
        }
        if (placeHanging(useStack)) {
            placeCooldown_ = kPlaceDelay;
            swingArm(useOffHand);
            return;
        }
        if (placeCushion(useStack, eye, look)) {
            placeCooldown_ = kPlaceDelay;
            swingArm(useOffHand);
            return;
        }
        if (placeArmorStand(useStack)) {
            placeCooldown_ = kPlaceDelay;
            swingArm(useOffHand);
            return;
        }
    }
    if (!attack && !hitEntity) {  // (a mob hit keeps the cooldown it just set, so the click cannot dig the block behind it)
        breakCooldown_ = 0.0;
        stopDigging();
    }
    // Holding keeps the 4-tick use delay. Letting go and pressing again is a new click, and that click is not delayed.
    //
    // The order is Minecraft.startUseItem's: a block under the crosshair takes the click first (MultiPlayerGameMode.useItemOn, sent below),
    // and the item's use (ServerboundUseItemPacket) is what the click falls back to when no block took it. This block used to send the item's
    // use first, and the use cooldown it set then swallowed the block's click in the same press: a chest stayed shut (the lab's container row
    // saw no use_item_on at all), and a riptide trident's use was started and then stopped again by the block click that followed.
    if (remote_) {  // using an item (eating, drawing a bow ...) goes to the server once; letting go tells it that the use stopped
        if (use && !usingRemote_ && placeCooldown_ <= 0.0 && !target_) startHeldItemUse();  // (no block to take the click: the item is used here)
        if (!use && usingRemote_) {
            remote_->sendAction(net::kActionReleaseUse);
            usingRemote_ = false;
            if (usingSpyglass_) stopUsingSpyglass();
            if (usingItem_) releaseUsingItem();  // (a predicted bow comes down; the arrow is the server's and none is shot here)
        }
    }
    if (usingSpyglass_) {
        const ItemStack& held = useStack;
        if (!use || dead_ || info_.gameType == 3 || held.isEmpty() || held.type().name != "spyglass") {
            stopUsingSpyglass();
        } else {
            if (mobSim_ != nullptr && !remote_) {  // UsingItemTrigger: a spyglass held on a parrot, a ghast or the dragon
                const YawDir dir = yawDirection(player_.yaw);
                const double pitch = player_.pitch * 3.14159265358979 / 180.0, flat = std::cos(pitch);
                const std::array<double, 3> spyEye{player_.x, player_.eyeY(), player_.z};
                const std::array<double, 3> spyLook{-dir.sin * flat, -std::sin(pitch), dir.cos * flat};
                if (const Mob* seen = mobSim_->find(mobSim_->pick(spyEye, spyLook, 100.0)); seen != nullptr && seen->species != nullptr) {
                    advancementEvent("using_item", seen->species->id, "spyglass");
                }
            }
            return;
        }
    }
    if (usingItem_) return;  // (with something being used, nothing is dug, hit or put down)
    // Minecraft.startAttack's MISS branch: a left click at nothing swings the arm, resets the attack strength and sets missTime to ten ticks.
    // While missTime is running neither continueAttack nor a dig starts; letting the button go clears it at once.
    if (attackReady() && freshPress && !target_) {
        missCooldown_ = kMissTime;
        swingArm();
        hand_.resetAttackStrength();
        sinceAttack_ = 0;
    }
    if (attackReady() && !creative() && info_.gameType < 2) digSurvival(dt, freshPress);
    // SignBlock.useWithoutItem / useItemOn: a sign takes the click, with an empty hand too (sneaking with something in the hand puts it down instead,
    // and a hanging sign hangs under another). Writing and dyeing need the right to build. On a server the click has gone to it already.
    // A bed takes the click before the item in the hand does (sneaking with something in the hand puts that down instead). On a server the
    // click has gone to it already.
    if (use && placeCooldown_ <= 0.0 && !remote_ && target_ && info_.gameType != 3 && !(player_.sneaking && !useStack.isEmpty()) &&
        useBed(target_->x, target_->y, target_->z)) {
        swingArm(useOffHand);
        placeCooldown_ = kPlaceDelay;
        return;
    }
    if (use && placeCooldown_ <= 0.0 && !remote_ && target_ && info_.gameType < 2 && !(player_.sneaking && !useStack.isEmpty()) &&
        isSignBlockName(registry_->type(renderer_.level().block(target_->x, target_->y, target_->z)).name) &&
        !(!useStack.isEmpty() && useStack.type().name.ends_with("_hanging_sign") && target_->face == kDown) && useSign(useStack, *target_)) {
        swingArm(useOffHand);
        placeCooldown_ = kPlaceDelay;
        return;
    }
    if (use && placeCooldown_ <= 0.0 && !remote_ && !useStack.isEmpty()) {  // (on a server the click goes to it)
        // FoodOnAStickItem.use: a stick that did not boost its mount (not riding one, or it is boosting already) passes, and the use is Stats.ITEM_USED.
        // A boost that went through returned above (boostMount), so it is not counted here.
        if (useStack.type().name == "carrot_on_a_stick" || useStack.type().name == "warped_fungus_on_a_stick") addStat("used/" + useStack.type().name);
        // FishingRodItem.use: a rod with a bobber out reels that one in, and a rod without one casts a bobber out from the eye. A block
        // that answers to the click (a chest, a lever) takes it first, as the game's useItemOn does before the item is used.
        if (useStack.type().name == "fishing_rod") {
            const bool answers = target_ && !player_.sneaking &&
                                 ((redstone_ && redstone_->use(target_->x, target_->y, target_->z, horizontalFacingName(player_.yaw))) || useBlockContainer(target_->x, target_->y, target_->z));
            if (answers || useFishingRod(useStack)) {
                placeCooldown_ = kPlaceDelay;
                swingArm(useOffHand);
                return;
            }
        }
        // Item.use on a kinetic weapon: a spear's right click couches it, and it stays out while the key is held (tickSpearCharge).
        if (useSpear && !usingItem_ && info_.gameType != 3) {
            startUsingItem(useOffHand);
            // KineticWeapon.makeSound: a wooden spear couches with SPEAR_WOOD_USE, the others with SPEAR_USE.
            playWorldSound(useStack.type().name == "wooden_spear" ? "item.spear_wood.use" : "item.spear.use", SoundSource::Players, 1.0f, 1.0f);
            placeCooldown_ = kPlaceDelay;
            return;
        }
        if (!usingSpyglass_ && useStack.type().name == "spyglass") {
            if (target_ && !player_.sneaking && redstone_ && redstone_->use(target_->x, target_->y, target_->z, horizontalFacingName(player_.yaw))) {
                swingArm(useOffHand);
                placeCooldown_ = kPlaceDelay;
                return;
            }
            if (target_ && !player_.sneaking && useBlockContainer(target_->x, target_->y, target_->z)) {
                swingArm(useOffHand);
                placeCooldown_ = kPlaceDelay;
                return;
            }
            startUsingSpyglass();
            return;
        }
        // SplashPotionItem.use: a splash (or lingering) potion is thrown, not drunk — a bottle of gunpowder and a potion.
        if ((useStack.type().name == "splash_potion" || useStack.type().name == "lingering_potion") && !usingItem_ && throwPotion(useStack, useOffHand)) {
            placeCooldown_ = kPlaceDelay;
            swingArm(useOffHand);
            return;
        }
        // A block that answers the click (a chest, a furnace, a brewing stand) takes it before the item does: the game's useItemOn
        // runs before Item.use, so a potion in the hand opens the stand it is clicked on instead of being drunk at it.
        if (target_ && !player_.sneaking && useBlockContainer(target_->x, target_->y, target_->z)) {
            swingArm(useOffHand);
            placeCooldown_ = kPlaceDelay;
            return;
        }
        // EndCrystalItem.useOn: a crystal stands on obsidian or bedrock, with nothing above it and nothing standing there.
        if (target_ && mayBuild && useStack.type().name == "end_crystal" && mobSim_) {
            const std::string& base = registry_->type(renderer_.level().block(target_->x, target_->y, target_->z)).name;
            const int x = target_->x, y = target_->y + 1, z = target_->z;
            if ((base == "obsidian" || base == "bedrock") && y < kMaxY && registry_->isAir(renderer_.level().block(x, y, z))) {
                const Aabb room{static_cast<double>(x), static_cast<double>(y), static_cast<double>(z), x + 1.0, y + 2.0, z + 1.0};
                const bool taken = room.intersects(player_.boundingBox()) ||
                                   std::any_of(mobSim_->mobs().begin(), mobSim_->mobs().end(), [&](const Mob& m) { return !m.dead() && room.intersects(m.box()); });
                if (!taken) {
                    if (Mob* crystal = mobSim_->spawn("end_crystal", x + 0.5, y, z + 0.5, true)) crystal->crystalHidesBase = true;
                    tryRespawnDragon();
                    if (!creative()) {
                        useStack.shrink(1);
                        if (useStack.isEmpty()) useStack = ItemStack();
                    }
                    swingArm(useOffHand);
                    placeCooldown_ = kPlaceDelay;
                    return;
                }
            }
        }
        // LecternBlock.tryPlaceBook: a book put on a lectern that has none. (LecternBlock.use on a lectern that already has one opens it,
        // which useBlockContainer above has just done.)
        if (target_ && !player_.sneaking && (useStack.type().name == "written_book" || useStack.type().name == "writable_book")) {
            const Block clicked = renderer_.level().block(target_->x, target_->y, target_->z);
            if (registry_->type(clicked).name == "lectern") {
                BlockStorage& storage = storages_.ensure({target_->x, target_->y, target_->z}, StorageKind::Lectern);
                if (storage.items.item(0).isEmpty()) {
                    storage.items.item(0) = useStack.copyWithCount(1);
                    storage.lectern.page = 0;
                    if (!creative()) {
                        useStack.shrink(1);
                        if (useStack.isEmpty()) useStack = ItemStack();
                    }
                    const std::array<double, 3> where = {target_->x + 0.5, target_->y + 0.5, target_->z + 0.5};
                    playWorldSound("item.book.put", SoundSource::Blocks, 1.0f, 1.0f, &where);
                    swingArm(useOffHand);
                    placeCooldown_ = kPlaceDelay;
                    falcon::log::line("put a book on the lectern at %d %d %d\n", target_->x, target_->y, target_->z);
                    return;
                }
            }
        }
        // MapItem.useOn on a banner (a sneaking player's click does not reach a block's useItemOn): MapItemSavedData.toggleBanner marks the
        // banner on the map, or unmarks it. A banner the map cannot take (off the picture, or at the limit of icons) fails: no swing.
        if (useStack.type().name == "filled_map" && mayBuild && useStack.mapId >= 0 && target_ && !player_.sneaking &&
            !bannerIconOf(renderer_.level().block(target_->x, target_->y, target_->z)).empty()) {
            MapData* map = maps_.find(useStack.mapId);
            if (map != nullptr && map->dimension == dimension_ && toggleMapBanner(*map, target_->x, target_->y, target_->z)) {
                swingArm(useOffHand);
                placeCooldown_ = kPlaceDelay;
            }
            return;
        }
        // EmptyMapItem.use: an empty map becomes a map of where the player stands. WrittenBookItem.use / WritableBookItem.use: the book
        // opens on the page it was left at (the same window a lectern shows, with the Sign button for a writable one).
        if (useStack.type().name == "map" && useEmptyMap(useStack)) {
            swingArm(useOffHand);
            placeCooldown_ = kPlaceDelay;
            return;
        }
        if ((useStack.type().name == "written_book" || useStack.type().name == "writable_book") &&
            !(target_ && !player_.sneaking && isBlockNamed(renderer_.level().block(target_->x, target_->y, target_->z), "chiseled_bookshelf")) &&
            openBook(useOffHand ? Inventory::kOffhand : inventory_.selected)) {
            swingArm(useOffHand);
            placeCooldown_ = kPlaceDelay;
            return;
        }
        // KnowledgeBookItem.use: the book is used up (consume, before it looks at its recipes), then every recipe it names is awarded to the
        // player (awardRecipes) and the use is counted (Stats.ITEM_USED). A book that names none fails: nothing is awarded, the arm does not swing.
        if (useStack.type().name == "knowledge_book") {
            std::vector<std::string> ids;
            if (const std::optional<NbtTag> list = parseSnbt(std::string(componentValue(useStack.components, "recipes")));
                list && list->type == NbtTag::Type::List) {
                for (const NbtTag& id : list->items) {
                    if (id.type == NbtTag::Type::String) ids.push_back(id.text.substr(id.text.find(':') + 1));  // (the recipe book keeps paths)
                }
            }
            useUpOne(useStack);
            if (ids.empty()) return;
            for (const std::string& id : ids) {
                recipeBookState().known.insert(id);
                advancements_.insert("recipe:" + id);  // (kept with the progress, so that it is still known after a reload: checkRecipeUnlocks)
            }
            addStat("used/knowledge_book");
            swingArm(useOffHand);
            placeCooldown_ = kPlaceDelay;
            return;
        }
        // BowItem.use / CrossbowItem.use / ShieldItem.use / TridentItem.use: the click takes up the use of what the hand holds — the bow
        // is drawn, the crossbow winds itself up, the shield goes up, the trident is raised — and what they do when the key is let go is
        // releaseUsingItem. A crossbow that is already loaded fires there and then instead (CrossbowItem.use on a charged crossbow).
        const std::string& chargeName = useStack.type().name;
        if (!usingItem_ && chargeName == "crossbow" && useStack.charged && fireCrossbow(useStack, useOffHand)) {
            placeCooldown_ = kPlaceDelay;
            swingArm(useOffHand);
            return;
        }
        if (!usingItem_ && (chargeName == "bow" || chargeName == "crossbow" || chargeName == "shield" || chargeName == "trident")) {
            // TridentItem.use answers "fail" for a riptide trident outside water and rain: nothing is raised there.
            const bool riptide = chargeName == "trident" && !useStack.enchantments.empty() && enchantmentLevel(useStack, "minecraft:riptide") > 0;
            const bool wet = player_.inWater || rainsAt(static_cast<int>(std::floor(player_.x)), static_cast<int>(std::floor(player_.y)), static_cast<int>(std::floor(player_.z)));
            if (!riptide || wet) {
                startUsingItem(useOffHand);
                placeCooldown_ = kPlaceDelay;
                swingArm(useOffHand);
                return;
            }
        }
        // BrushItem.useOn: a brush held against a suspicious block brushes it; BrushItem.use brushes any block it is held against (tickBrush).
        if (!usingItem_ && useStack.type().name == "brush" && target_) {
            startUsingItem(useOffHand);
            placeCooldown_ = kPlaceDelay;
            return;
        }
        // BundleItem.use: holding the key throws out what the bundle holds, a stack at a time.
        if (!usingItem_ && bundle::isBundle(useStack) && !useStack.contents.empty()) {
            startUsingItem(useOffHand);
            placeCooldown_ = kPlaceDelay;
            return;
        }
        // ThrowableItemProjectile.use: a snowball, an egg, an ender pearl or a wind charge is thrown out of the eye.
        if (!usingItem_ && throwThrowable(useStack, useOffHand)) {
            placeCooldown_ = kPlaceDelay;
            swingArm(useOffHand);
            return;
        }
        // Food, a potion, milk ...: using it starts (a block item, a carrot say, is put down first when there is a place for it).
        if (!usingItem_ && useStack.type().consumable && (!target_ || useStack.type().blockIndex < 0) && canConsume(useStack) && !blockTakesFood(useStack)) {
            startUsingItem(useOffHand);
            placeCooldown_ = kPlaceDelay;
            return;
        }
        // Equippable.swapWithEquipmentSlot: armor used in the hand (aimed at a block or at the air) goes on, and what was worn there comes into the hand.
        // (an elytra has no armour of its own, so only its equippable component says it goes on the chest)
        const EquipSlot armorSlot = useStack.type().name == "elytra" ? EquipSlot::Chest : useStack.type().armorSlot;
        if (armorSlot == EquipSlot::Head || armorSlot == EquipSlot::Chest || armorSlot == EquipSlot::Legs || armorSlot == EquipSlot::Feet) {
            const int slot = armorSlot == EquipSlot::Head ? Inventory::kHead : armorSlot == EquipSlot::Chest ? Inventory::kChest : armorSlot == EquipSlot::Legs ? Inventory::kLegs : Inventory::kFeet;
            ItemStack& worn = inventory_.item(slot);
            // Curse of Binding (the data's prevent_armor_change): the piece stays on the body, and the click does nothing — outside
            // creative, which takes anything off (InventoryMenu's ArmorSlot.mayPickup).
            if (!creative() && !worn.isEmpty() && !worn.enchantments.empty()) {
                if (const EnchantmentRegistry* registry = enchantments(); registry != nullptr && enchantmentKeepsArmorOn(worn, *registry)) {
                    placeCooldown_ = kPlaceDelay;
                    return;
                }
            }
            // (the piece's own equip sound, read before the swap puts the old one in the hand)
            const char* equipSound = armorEquipSound(useStack.type().name);
            // (Equippable.swapWithEquipmentSlot: Stats.ITEM_USED for the piece, unless the same piece is already worn there)
            if (!isSameItemSameComponents(useStack, worn)) addStat("used/" + useStack.type().name);
            std::swap(useStack, worn);
            placeCooldown_ = kPlaceDelay;
            playWorldSound(equipSound, SoundSource::Players, 1.0f, 1.0f);
            swingArm(useOffHand);
            return;
        }
        // FireworkRocketItem.use: a rocket used in the air while gliding goes off attached to the player and pushes the glide along for about a second (10 ticks of the flight duration
        // of 1, and up to 11 more by chance); it is used up (not in creative).
        if (useStack.type().name == "firework_rocket" && player_.fallFlying) {
            const int boost = rocketLifeTicks(useStack);  // (longer with more gunpowder; asked before the stack shrinks)
            if (!creative()) {
                useStack.shrink(1);
                if (useStack.isEmpty()) useStack = ItemStack();
            }
            player_.rocketBoostTicks = boost;
            placeCooldown_ = kPlaceDelay;
            playWorldSound("entity.firework_rocket.launch", SoundSource::Ambient, 3.0f, 1.0f);
            addStat("used/firework_rocket");  // FireworkRocketItem.use: Stats.ITEM_USED for a rocket used in the air
            swingArm(useOffHand);
            return;
        }
        // GoatHornItem.use: play the horn and wait its seven seconds.
        const std::string& hornName = useStack.type().name;
        if (hornName == "goat_horn" && !coolingDown(hornName)) {
            // The horn's instrument component says which of the eight calls it has (Instruments, in their sound order); ponder by default.
            static constexpr const char* kCalls[8] = {"ponder", "sing", "seek", "feel", "admire", "call", "yearn", "dream"};
            int call = 0;
            for (int i = 1; i < 8; ++i) {
                if (useStack.components.find(std::string(kCalls[i]) + "_goat_horn") != std::string::npos) call = i;
            }
            playWorldSound("item.goat_horn.sound." + std::to_string(call), SoundSource::Players, 1.0f, 1.0f);
            // InstrumentItem.use: GameEvent.INSTRUMENT_PLAY at the player (frequency 3), which a sculk sensor in range hears.
            if (redstone_ && !remote_) {
                redstone_->vibrate(static_cast<int>(std::floor(player_.x)), static_cast<int>(std::floor(player_.y)), static_cast<int>(std::floor(player_.z)),
                                   vibration::instrumentPlay);
            }
            startCooldown(hornName, 140);  // (InstrumentItem: the instrument's use_duration, seven seconds)
            addStat("used/goat_horn");  // InstrumentItem.use: Stats.ITEM_USED for the horn that plays
            placeCooldown_ = kPlaceDelay;
            swingArm(useOffHand);
            return;
        }
        // CompassItem.useOn: a compass used on a lodestone is bound to it and becomes a lodestone compass.
        if (heldName == "compass" && mayBuild && target_ && isBlockNamed(renderer_.level().block(target_->x, target_->y, target_->z), "lodestone")) {
            useCompassOnLodestone(useStack, target_->x, target_->y, target_->z);
            placeCooldown_ = kPlaceDelay;
            swingArm(useOffHand);
            return;
        }
    }
    // BucketItem.use: an empty bucket scoops up a source of water or lava (or milks a cow, or takes the powder snow), a full one puts its source
    // down, and a bucket of a fish puts the fish back into the water: aimed at the air or at a block, in range.
    if (use && placeCooldown_ <= 0.0 && !remote_ && !usingItem_ && info_.gameType != 3 && !useStack.isEmpty()) {
        const std::string& bucketName = useStack.type().name;
        const bool bucketItem = bucketName == "bucket" || bucketName == "water_bucket" || bucketName == "lava_bucket" || bucketName == "powder_snow_bucket" ||
                                bucketName == "sulfur_cube_bucket" || !fishSpeciesOfBucket(bucketName).empty();
        // (a dyed item or a coloured shulker box is washed in a water cauldron)
        const bool washable = bucketName.ends_with("_shulker_box") || useStack.components.find("dyed_color") != std::string::npos;
        if ((bucketItem && mayBuild && useBucket(eye, look, useOffHand)) || (washable && useCauldron(eye, look, useOffHand))) {
            placeCooldown_ = kPlaceDelay;
            return;
        }
        if (mayBuild && placeOnWater(useStack, eye, look, useOffHand)) {
            placeCooldown_ = kPlaceDelay;
            return;
        }
        // BottleItem.use: a glass bottle dipped in a water source becomes a bottle of water (what the brewing stand starts from).
        if (bucketName == "glass_bottle" && fillBottle(useStack, useOffHand)) {
            placeCooldown_ = kPlaceDelay;
            swingArm(useOffHand);
            return;
        }
    }
    if (!target_) return;

    if (attackReady() && creative() && breakCooldown_ <= 0.0) {  // creative: every block goes at once, five ticks apart
        breakCooldown_ = kRepeatDelay;
        // (the bedrock floor too: under it is the void)
        if (remote_) remote_->sendDig(net::kActionStartDestroy, target_->x, target_->y, target_->z, target_->face);
        ItemStack& stick = inventory_.selectedItem();
        if (stick.type().name == "debug_stick") {  // DebugStickItem.canDestroyBlock: the stick never breaks a block; a left click selects the block's next property
            if (!remote_ && (info_.allowCommands || permissionLevel_ >= 2)) {
                const Block struck = renderer_.level().block(target_->x, target_->y, target_->z);
                const DebugStickResult r = debugStickClick(*registry_, stick, struck, false, player_.sneaking);
                if (!r.key.empty()) overlays_.showActionBar(plainStyledText(formatLanguageString(services_.language.get(r.key), r.args)));
            }
        } else {
            breakBlockAt(target_->x, target_->y, target_->z, false);
        }
        target_ = raycastBlocks(renderer_.level(), eye, look, reach, holdingLight);
    }
    if (attack && !creative()) target_ = raycastBlocks(renderer_.level(), eye, look, reach, holdingLight);  // (a block that was dug is gone: aim past it)
    if (use && placeCooldown_ <= 0.0 && target_) {
        placeCooldown_ = kPlaceDelay;
        if (remote_ && !useItemRemote(useOffHand)) return;  // (the server answers a lever, a chest ...: only a block put down is shown at once)
        // MultiPlayerGameMode.useItemOn answered PASS (the block said nothing to the click): the press goes on to the item in the hand, as
        // Minecraft.startUseItem does. A chest, a lever or a door returns above and never reaches this; a trident, a bow or a bucket does.
        if (remote_ && use && !usingRemote_) startHeldItemUse();
        if (info_.gameType >= 2 && remote_) return;  // adventure players on a server do not predict local block placement
        // A lever, button, door, trapdoor or fence gate answers to the right click (sneaking with something in the hand puts the item down instead).
        if (redstone_ && !(player_.sneaking && !useStack.isEmpty()) && redstone_->use(target_->x, target_->y, target_->z, horizontalFacingName(player_.yaw))) {
            swingArm(useOffHand);
            return;
        }
        // A note block: right-click cycles its note and plays it.
        if (!(player_.sneaking && !useStack.isEmpty())) {
            const Block clicked = renderer_.level().block(target_->x, target_->y, target_->z);
            if (isBlockNamed(clicked, "note_block")) {
                const std::string noteStr(registry_->get(clicked, "note"));
                int note = std::atoi(noteStr.c_str());
                note = (note + 1) % 25;
                setBlock(target_->x, target_->y, target_->z, registry_->with(clicked, "note", std::to_string(note)));
                playNoteBlock(target_->x, target_->y, target_->z);
                addStat("custom/tune_noteblock");
                addStat("custom/play_noteblock");
                swingArm(useOffHand);
                return;
            }
            // A light block: a game master (cheats, or permission level 2) right-clicks it to cycle its level 0 to 15 (LightBlock.useWithoutItem).
            if (isBlockNamed(clicked, "light") && !remote_ && (info_.allowCommands || permissionLevel_ >= 2)) {
                const int level = std::atoi(std::string(registry_->get(clicked, "level")).c_str());
                setBlock(target_->x, target_->y, target_->z, registry_->with(clicked, "level", std::to_string(level >= 15 ? 0 : level + 1)));
                swingArm(useOffHand);
                return;
            }
            // StructureBlock.useWithoutItem -> StructureBlockEntity.usedBy: a game master (creative, and an operator) right-clicks it and its settings open.
            if (isBlockNamed(clicked, "structure_block") && !remote_ && info_.gameType == 1 && (info_.allowCommands || permissionLevel_ >= 2)) {
                openStructureBlockEditor({target_->x, target_->y, target_->z});
                swingArm(useOffHand);
                return;
            }
            // A jukebox: a disc goes in, or the one that is in comes out.
            if (!remote_ && useJukebox(useStack, target_->x, target_->y, target_->z)) {
                swingArm(useOffHand);
                return;
            }
            // AxeItem strips a log, wood, stem or hyphae: the stripped block keeps its axis and the
            // axe loses a point of durability (not in creative).
            if (!remote_ && mayBuild) {
                const ItemStack& held = useStack;
                const std::string axeName = held.isEmpty() ? std::string() : held.type().name;
                if (!held.isEmpty() && axeName.size() > 4 && axeName.compare(axeName.size() - 4, 4, "_axe") == 0) {
                    const std::string blockName = registry_->type(clicked).name;
                    const std::size_t colon = blockName.find(':');
                    const std::string path = colon == std::string::npos ? blockName : blockName.substr(colon + 1);
                    const bool strippable = path.find("_log") != std::string::npos || path.find("_wood") != std::string::npos ||
                                            path.find("_stem") != std::string::npos || path.find("_hyphae") != std::string::npos || path == "bamboo_block";
                    if (strippable) {
                        const std::string nameSpace = colon == std::string::npos ? std::string("minecraft:") : blockName.substr(0, colon + 1);
                        if (const auto stripped = registry_->find(nameSpace + "stripped_" + path)) {
                            Block replaced = *stripped;
                            if (const std::string_view axis = registry_->get(clicked, "axis"); !axis.empty()) replaced = registry_->with(replaced, "axis", axis);
                            setBlock(target_->x, target_->y, target_->z, replaced);
                            const std::array<double, 3> where = {target_->x + 0.5, target_->y + 0.5, target_->z + 0.5};
                            playWorldSound("item.axe.strip", SoundSource::Blocks, 1.0f, 1.0f, &where);
                            // BlockTransformer: hurtAndBreak(itemDamagePerUse) on the tool, so unbreaking may save the point.
                            if (!creative() && !wearSkipped(useStack)) {
                                ItemStack& axe = useStack;
                                const int max = axe.maxDamage();
                                if (max > 0 && ++axe.damage >= max) axe = ItemStack();
                            }
                            swingArm(useOffHand);
                            return;
                        }
                    }
                }
            }
        }
        // Tools, bone meal and the small blocks that answer a click (game_session_interact.cpp).
        // (ItemUsedOnLocation: the item and the block are named before the use, which may spend the item)
        const std::string usedItem = useStack.isEmpty() ? std::string() : useStack.type().name;
        const Block usedState = renderer_.level().block(target_->x, target_->y, target_->z);
        const std::string usedBlock = registry_->type(usedState).name;
        const std::set<std::string> usedFacts = blockStateFacts(*registry_, usedState);  // (the block before the use, as the criteria's state asks)
        if (useTrialBlock(useStack, *target_)) {
            swingArm(useOffHand);
            return;
        }
        if (!remote_ && useItemOnBlock(useStack, *target_)) {
            // (the music discs are the items with minecraft:jukebox_playable: the meadow jukebox criterion asks for that as a fact)
            std::set<std::string> useFacts = usedFacts;
            if (usedItem.starts_with("music_disc_")) useFacts.insert("jukebox_playable");
            advancementEventAt("item_used_on_block", usedItem, usedBlock, useFacts, locationAround(target_->x, target_->y, target_->z));
            swingArm(useOffHand);
            return;
        }
        // DebugStickItem.useOn: a stick in the hand takes the click instead of the block (a chest does not open). Only a game master in creative
        // (canUseGameMasterBlocks) gets anything from it: a right click moves the block's property on, back with sneaking.
        if (useStack.type().name == "debug_stick") {
            if (!remote_ && creative() && (info_.allowCommands || permissionLevel_ >= 2)) {
                const Block struck = renderer_.level().block(target_->x, target_->y, target_->z);
                const DebugStickResult r = debugStickClick(*registry_, useStack, struck, true, player_.sneaking);
                if (r.changed) setBlock(target_->x, target_->y, target_->z, r.state);
                if (!r.key.empty()) overlays_.showActionBar(plainStyledText(formatLanguageString(services_.language.get(r.key), r.args)));
                swingArm(useOffHand);
            }
            return;
        }
        // A crafting table, chest, furnace ...: its window opens (sneaking with something in the hand puts the item down instead).
        if (!remote_ && !(player_.sneaking && !useStack.isEmpty()) && useBlockContainer(target_->x, target_->y, target_->z)) {
            swingArm(useOffHand);
            return;
        }
        // SpawnEggItem on a monster spawner sets the mob the spawner makes (SpawnerBlockEntity.setEntityId) instead of
        // spawning the egg's mob on top of the block.
        if (!remote_ && mayBuild && !useStack.isEmpty() && isBlockNamed(renderer_.level().block(target_->x, target_->y, target_->z), "spawner")) {
            const std::string& egg = useStack.type().spawnEntityOrDerived();
            if (!egg.empty() && mobSpecies(egg) != nullptr) {
                BlockStorage& storage = storages_.ensure({target_->x, target_->y, target_->z}, StorageKind::Spawner);
                storage.spawner.mob = egg;
                storage.spawner.delay = 20;
                addStat("used/" + useStack.type().name);  // SpawnEggItem.useOn: a success on a spawner is Stats.ITEM_USED for the egg
                const std::array<double, 3> where = {target_->x + 0.5, target_->y + 0.5, target_->z + 0.5};
                playWorldSound("block.spawner.place", SoundSource::Blocks, 1.0f, 1.0f, &where);
                swingArm(useOffHand);
                if (!creative()) {
                    useStack.shrink(1);
                    if (useStack.isEmpty()) useStack = ItemStack();
                }
                placeCooldown_ = kPlaceDelay;
                return;
            }
        }
        // SpawnEggItem.useOn: a spawn egg right-clicked on a block spawns its mob on top of that block.
        if (mayBuild && !useStack.isEmpty() && mobSim_) {
            const std::string& egg = useStack.type().spawnEntityOrDerived();
            if (!egg.empty()) {
                const std::array<double, 3> where = {target_->x + 0.5, static_cast<double>(target_->y) + 1.0, target_->z + 0.5};
                Mob* mob = mobSim_->spawn(egg, where[0], where[1], where[2], false);
                if (mob == nullptr) return;  // (no species for it: the egg is not used up)
                mob->yaw = mob->yawo = static_cast<float>(randomFloat() * 360.0f - 180.0f);
                playWorldSound("entity." + egg + ".ambient", SoundSource::Neutral, 1.0f, 1.0f, &where);
                addStat("used/" + useStack.type().name);  // SpawnEggItem.useOn: the mob is spawned, so the egg is Stats.ITEM_USED
                swingArm(useOffHand);
                if (!creative()) {
                    useStack.shrink(1);
                    if (useStack.isEmpty()) useStack = ItemStack();
                }
                placeCooldown_ = kPlaceDelay;
                return;
            }
        }
        if (mayBuild && !useStack.isEmpty()) {
            const std::string& clickedWith = useStack.type().name;  // (a name of its own: two others are already in scope)
            if ((clickedWith == "flint_and_steel" || clickedWith == "fire_charge") && useFireStarter(clickedWith, *target_)) return;
            // FireworkRocketItem.useOn: a rocket used on a block goes off from the face that was clicked.
            if (clickedWith == "firework_rocket" && !remote_) {
                static constexpr double kOut[6][3] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
                const int face = target_->face >= 0 && target_->face < 6 ? target_->face : 2;
                const std::array<double, 3> from = {eye[0] + look[0] * target_->distance + kOut[face][0] * 0.15,
                                                    eye[1] + look[1] * target_->distance + kOut[face][1] * 0.15,
                                                    eye[2] + look[2] * target_->distance + kOut[face][2] * 0.15};
                launchRocket(useStack, from, {(randomFloat() - 0.5f) * 0.005, 0.05, (randomFloat() - 0.5f) * 0.005}, false);
                swingArm(useOffHand);
                if (!creative()) {
                    useStack.shrink(1);
                    if (useStack.isEmpty()) useStack = ItemStack();
                }
                return;
            }
        }
        // Block.canBeReplaced by more of itself: a slab's other half, snow layers, candles, sea pickles, turtle eggs, petals. The clicked
        // block is asked first, then whatever stands beside the clicked face.
        if (mayBuild && !useStack.isEmpty() && useStack.type().blockIndex >= 0) {
            const int heldIndex = useStack.type().blockIndex;
            const double cursorY = eye[1] + look[1] * target_->distance - target_->y;
            std::array<int, 3> at{target_->x, target_->y, target_->z};
            auto more = stackedBlock(*registry_, renderer_.level().block(at[0], at[1], at[2]), heldIndex, {target_->face, cursorY, true, player_.sneaking});
            if (!more) {
                at = target_->placePosition();
                if (at[1] >= kMinY && at[1] < kMaxY) {
                    more = stackedBlock(*registry_, renderer_.level().block(at[0], at[1], at[2]), heldIndex, {target_->face, cursorY, false, player_.sneaking});
                }
            }
            if (more) {
                setBlock(at[0], at[1], at[2], *more);
                const std::array<double, 3> where = {at[0] + 0.5, at[1] + 0.5, at[2] + 0.5};
                const BlockType& stacked = registry_->type(*more);
                playBlockSound(*more, "place", breakOrPlaceMix(stacked.soundVolume, stacked.soundPitch), SoundSource::Blocks, &where);
                swingArm(useOffHand);
                if (!creative() && !remote_) {  // (on a server the new count comes from it)
                    useStack.shrink(1);
                    if (useStack.isEmpty()) useStack = ItemStack();
                }
                return;
            }
        }
        // BlockPlaceContext: aiming at a block that can be replaced (grass, ferns, dead bushes, snow, water ...) puts the new block in ITS place; any other
        // block gets the new one next to the face that was hit (a flower, a torch, a slab: beside or on top of it).
        const bool replaceClicked = registry_->state(renderer_.level().block(target_->x, target_->y, target_->z)).has(kStateReplaceable);
        auto place = replaceClicked ? std::array<int, 3>{target_->x, target_->y, target_->z} : target_->placePosition();
        const bool scaffolding = !useStack.isEmpty() && useStack.type().name == "scaffolding";
        if (scaffolding && isBlockNamed(renderer_.level().block(target_->x, target_->y, target_->z), "scaffolding")) {
            // ScaffoldingBlockItem.updatePlacementContext: scaffolding on scaffolding runs on along it, up (from the top: ahead).
            std::array<int, 3> step{0, 1, 0};
            if (player_.sneaking) {
                const auto next = target_->placePosition();
                step = {next[0] - target_->x, next[1] - target_->y, next[2] - target_->z};
            } else if (target_->face == kUp) {
                const float turn = player_.yaw * 3.14159265f / 180.0f;
                const float lookX = -std::sin(turn), lookZ = std::cos(turn);
                if (std::abs(lookX) > std::abs(lookZ)) step = {lookX > 0.0f ? 1 : -1, 0, 0};
                else step = {0, 0, lookZ > 0.0f ? 1 : -1};
            }
            place = {target_->x + step[0], target_->y + step[1], target_->z + step[2]};
            for (int run = 0; run < 7 && place[1] < kMaxY && isBlockNamed(renderer_.level().block(place[0], place[1], place[2]), "scaffolding");) {
                for (int i = 0; i < 3; ++i) place[static_cast<std::size_t>(i)] += step[static_cast<std::size_t>(i)];
                if (step[1] == 0) ++run;
            }
        }
        const Block there = renderer_.level().block(place[0], place[1], place[2]);
        const bool inWorld = place[1] >= kMinY && place[1] < kMaxY;
        // Not into the player's own body (whatever the pose).
        const Aabb cell{static_cast<double>(place[0]), static_cast<double>(place[1]), static_cast<double>(place[2]),
                        static_cast<double>(place[0]) + 1.0, static_cast<double>(place[1]) + 1.0, static_cast<double>(place[2]) + 1.0};
        const bool insidePlayer = cell.intersects(player_.boundingBox());
        // The stack that places a block puts its block down (in the state blockStateForPlacement() chooses) and, outside creative, is used up one at a time.
        // A use press tries the main hand and then the offhand, so a stack of blocks held off hand goes down when the main hand holds nothing
        // that can be put there.
        const auto placeFrom = [&](ItemStack& placing, bool offhand) -> bool {
            const int heldBlock = placing.isEmpty() ? -1 : placing.type().blockIndex;
            if (!mayBuild || heldBlock < 0 || !inWorld || !registry_->state(there).has(kStateReplaceable) || (insidePlayer && !scaffolding)) return false;
            if (physics_ != nullptr && std::any_of(physics_->fallingBlocks().begin(), physics_->fallingBlocks().end(), [&](const FallingBlock& falling) { return cell.intersects(falling.box()); })) return false;
            const std::array<double, 3> cursor = {eye[0] + look[0] * target_->distance - target_->x, eye[1] + look[1] * target_->distance - target_->y, eye[2] + look[2] * target_->distance - target_->z};
            const BlockSupport::Reader at = [this](int bx, int by, int bz) { return renderer_.level().block(bx, by, bz); };
            const BlockSupport::LightReader light = [this](int lx, int ly, int lz) { return rawBrightnessAt(lx, ly, lz); };
            // The states an item may take are asked whether they can stay where it goes (a torch turns through the directions the look runs along).
            const auto stays = [&](Block candidate) { return !support_ || support_->canSurvive(candidate, place[0], place[1], place[2], at, &light); };
            Block placed = blockStateForPlacement({*registry_, heldBlock, *target_, player_.yaw, player_.pitch, player_.sneaking, cursor,
                                                   renderer_.level().block(place[0], place[1] + 1, place[2]), replaceClicked, stays});
            // SimpleWaterloggedBlock.getStateForPlacement: put into a water source, the block holds the water (a slab, stairs, a fence, a chest ...).
            const bool intoSource = registry_->type(there).name == "water" && registry_->state(there).fluidLevel == 0;
            if (!registry_->get(placed, "waterlogged").empty()) {
                // (sea pickles, corals and conduits are waterlogged by default: on dry land they must not bring water with them)
                placed = registry_->with(placed, "waterlogged", intoSource ? "true" : "false");
                if (intoSource && !registry_->get(placed, "lit").empty()) placed = registry_->with(placed, "lit", "false");  // (CampfireBlock: the water has it out)
            }
            // KelpBlock and SeagrassBlock.getStateForPlacement: only into a source of water.
            if ((registry_->type(placed).name == "kelp" || registry_->type(placed).name == "seagrass") && !intoSource) return false;
            // BaseRailBlock.getStateForPlacement: a rail goes down the way the player faces, then joins what is around it (below).
            if (isRail(*registry_, placed)) {
                const float turn = player_.yaw * 3.14159265f / 180.0f;
                placed = registry_->with(placed, "shape", std::abs(std::sin(turn)) > std::abs(std::cos(turn)) ? "east_west" : "north_south");
            }
            // BlockItem.canPlace: a plant needs its soil, and a tall one (DoubleHighBlockItem) the cell above free as well.
            // (A torch's own choice of standing or hanging was made in blockStateForPlacement, from the states that stay.)
            if (support_ && !support_->canSurvive(placed, place[0], place[1], place[2], at, &light) && registry_->defaultState(heldBlock) != placed) placed = registry_->defaultState(heldBlock);
            if (!registry_->get(placed, "hinge").empty()) placed = doorHingedByNeighbours(*registry_, placed, place[0], place[1], place[2], at);
            // HugeMushroomBlock.getStateForPlacement: a face is left out where the block beside it is the same kind (a cap or a stem joins up with it).
            const std::string placedName = registry_->type(placed).name;
            if (placedName.ends_with("mushroom_block") || placedName == "mushroom_stem") {
                const auto sameKind = [&](int dx, int dy, int dz) { return registry_->type(at(place[0] + dx, place[1] + dy, place[2] + dz)).name == placedName ? "false" : "true"; };
                placed = registry_->with(placed, "down", sameKind(0, -1, 0));
                placed = registry_->with(placed, "up", sameKind(0, 1, 0));
                placed = registry_->with(placed, "north", sameKind(0, 0, -1));
                placed = registry_->with(placed, "east", sameKind(1, 0, 0));
                placed = registry_->with(placed, "south", sameKind(0, 0, 1));
                placed = registry_->with(placed, "west", sameKind(-1, 0, 0));
            }
            if (support_ && registry_->type(placed).name == "scaffolding") {
                placed = support_->scaffoldingShaped(placed, place[0], place[1], place[2], at);
                if (registry_->get(placed, "distance") == "7") return false;  // (nothing to stand it on)
            }
            // LanternBlock.getStateForPlacement: with nothing to stand on, it hangs from what is above.
            if (support_ && registry_->get(placed, "hanging") == "false" && !support_->canSurvive(placed, place[0], place[1], place[2], at, &light)) {
                placed = registry_->with(placed, "hanging", "true");
            }
            // DoorBlock.getStateForPlacement: a door put down where a signal reaches either of its halves is open and powered from the start (both halves
            // carry it: the upper one is made from this state).
            if (!remote_ && redstone_ && registry_->type(placed).name.ends_with("_door") &&
                (redstone_->hasNeighborSignal(place[0], place[1], place[2]) || redstone_->hasNeighborSignal(place[0], place[1] + 1, place[2]))) {
                placed = registry_->with(registry_->with(placed, "open", "true"), "powered", "true");
            }
            const bool tall = support_ && support_->isLowerHalf(placed);
            const bool roomAbove = !tall || (place[1] + 1 < kMaxY && registry_->state(at(place[0], place[1] + 1, place[2])).has(kStateReplaceable));
            const bool stands = !support_ || support_->canSurvive(placed, place[0], place[1], place[2], at, &light);
            // Level.isUnobstructed (BlockItem.canPlace): the block's own collision shape may not reach a living mob (a cow, a zombie). A slab, stairs
            // or a fence are tested by their real boxes as much as a whole cube is.
            const VoxelShape placedShape = collisionShapes().shape(placed);
            if (mobSim_ && !placedShape.empty() &&
                std::any_of(mobSim_->mobs().begin(), mobSim_->mobs().end(), [&](const Mob& mob) { return placedShape.intersects(mob.box(), place[0], place[1], place[2]); })) {
                return false;
            }
            if (registry_->isAir(placed) || !roomAbove || !stands) return false;
            {
                wasm::ModAsk asked;
                asked.x = place[0];
                asked.y = place[1];
                asked.z = place[2];
                asked.block = registry_->type(placed).name;
                if (!askMods(wasm::kEventBlockPlacing, asked)) return true;  // (the click is taken; nothing goes down and nothing is used up)
            }
            if (tall) {  // a tall plant or a door is two blocks: the upper half first, so the lower one finds its other half
                renderer_.setBlock(place[0], place[1] + 1, place[2], support_->upperHalf(placed));
            }
            // A bed is two blocks along the way it faces; the head is put in beside the foot, or the whole bed stays out.
            std::array<int, 3> bedHead{};
            bool bed = false;
            if (placedName.size() > 4 && placedName.compare(placedName.size() - 4, 4, "_bed") == 0) {
                const std::string_view facing = registry_->get(placed, "facing");
                const int dx = facing == "east" ? 1 : facing == "west" ? -1 : 0;
                const int dz = facing == "south" ? 1 : facing == "north" ? -1 : 0;
                bedHead = {place[0] + dx, place[1], place[2] + dz};
                const bool bedInWorld = bedHead[1] >= kMinY && bedHead[1] < kMaxY;
                const bool bedRoom = bedInWorld && registry_->state(at(bedHead[0], bedHead[1], bedHead[2])).has(kStateReplaceable);
                const Block head = registry_->with(placed, "part", "head");
                if (!bedRoom || (support_ && !support_->canSurvive(head, bedHead[0], bedHead[1], bedHead[2], at))) return false;
                bed = true;
            }
            if (bed) renderer_.setBlock(bedHead[0], bedHead[1], bedHead[2], registry_->with(placed, "part", "head"));  // (before the foot, so it finds it)
            setBlock(place[0], place[1], place[2], placed);
            // TrapDoorBlock.getStateForPlacement: a trapdoor put down where a signal reaches it is open and powered from the start (no sound).
            if (!remote_ && redstone_ && registry_->type(placed).name.ends_with("trapdoor") && redstone_->hasNeighborSignal(place[0], place[1], place[2])) {
                setBlock(place[0], place[1], place[2], registry_->with(registry_->with(placed, "open", "true"), "powered", "true"));
            }
            // FenceGateBlock.getStateForPlacement: a gate put down where a signal reaches it is open and powered from the start (and makes no sound).
            if (!remote_ && redstone_ && registry_->type(placed).name.ends_with("_fence_gate") && redstone_->hasNeighborSignal(place[0], place[1], place[2])) {
                setBlock(place[0], place[1], place[2], registry_->with(registry_->with(placed, "open", "true"), "powered", "true"));
            }
            if (!remote_) advancementEventAt("placed_block", {}, registry_->type(placed).name, blockStateFacts(*registry_, placed), locationAround(place[0], place[1], place[2]));  // (PlaceBlock: the block the player put down)
            // BlockItem.useOn: the place is a success that is an item interaction, so Stats.ITEM_USED counts the item that was put down.
            if (!remote_) addStat("used/" + placing.type().name);
            if (!remote_ && mobSim_ && difficulty_ > 0 && registry_->type(placed).name.starts_with("wither_skeleton")) {  // (a skull may complete a wither)
                WitherPattern pattern;
                if (findWitherPattern(renderer_.level(), place[0], place[1], place[2], pattern)) {
                    for (const std::array<int, 3>& cell : pattern.cells) setBlock(cell[0], cell[1], cell[2], Block::Air);
                    if (Mob* wither = mobSim_->spawn("wither", pattern.x, pattern.y, pattern.z, true); wither != nullptr) {
                        wither->yaw = wither->yawo = pattern.yaw;
                        wither->stateTicks = 220;  // (WitherBoss.makeInvulnerable)
                        wither->health = wither->healthValue() / 3.0f;
                        advancementEvent("summoned_entity", "wither");
                    }
                }
            }
            if (const std::string& head = registry_->type(placed).name; !remote_ && mobSim_ && (head == "carved_pumpkin" || head == "jack_o_lantern")) {
                GolemPattern golem;
                if (findGolemPattern(renderer_.level(), place[0], place[1], place[2], golem)) {
                    const std::string facing(registry_->get(placed, "facing"));  // (read before the pumpkin goes: the copper chest faces the same way)
                    for (int i = 0; i < golem.count; ++i) {
                        const std::array<int, 3>& cell = golem.cells[static_cast<std::size_t>(i)];
                        setBlock(cell[0], cell[1], cell[2], Block::Air);
                    }
                    // CarvedPumpkinBlock.replaceCopperBlockWithChest: the copper block is left as the copper chest of its weathering stage.
                    if (golem.copperStage >= 0) {
                        static constexpr const char* kCopperChests[] = {"copper_chest", "exposed_copper_chest", "weathered_copper_chest", "oxidized_copper_chest"};
                        if (const auto chest = registry_->find(kCopperChests[golem.copperStage])) {
                            const std::array<int, 3>& copper = golem.cells[1];
                            setBlock(copper[0], copper[1], copper[2], registry_->with(*chest, "facing", facing));
                        }
                    }
                    if (Mob* made = mobSim_->spawn(golem.species, golem.x, golem.y, golem.z, true); made != nullptr) {
                        made->playerCreated = true;
                        if (golem.copperStage >= 0) {  // CopperGolem.spawn: its weather, and the spawn sound
                            made->copperStage = golem.copperStage;
                            const std::array<double, 3> golemAt = {golem.x, golem.y, golem.z};
                            playWorldSound("entity.copper_golem.spawn", SoundSource::Neutral, 1.0f, 1.0f, &golemAt);
                        }
                        advancementEvent("summoned_entity", golem.species);
                    }
                }
            }
            if (!remote_ && isRail(*registry_, placed)) {
                connectRail(*registry_, place[0], place[1], place[2], at, [this](int bx, int by, int bz, Block b) { setBlock(bx, by, bz, b); },
                            redstone_ && redstone_->hasNeighborSignal(place[0], place[1], place[2]), true);
            }
            // A sculk sensor within eight blocks hears the block go down (VibrationSystem: BLOCK_PLACE).
            if (redstone_) redstone_->vibrate(place[0], place[1], place[2], vibration::blockPlace);
            if (mobSim_) mobSim_->hearVibration(place[0] + 0.5, place[1] + 0.5, place[2] + 0.5, true, survivalBars(), false);  // (the player placed it)
            if (!remote_) connectChest(place[0], place[1], place[2]);  // a chest next to a single chest makes a double one
            // (a hive put down has its block entity from the start, and is empty: only a nest the world grew comes with bees)
            if (!remote_ && storageKindOf(registry_->type(placed).name) == StorageKind::Beehive) {
                BlockStorage& hive = storages_.ensure({place[0], place[1], place[2]}, StorageKind::Beehive);
                for (const std::string_view bee : compoundsOf(componentValue(placing.components, "bees"))) {  // (the bees it was taken with)
                    const auto number = [&](std::string_view key, int otherwise) {
                        const std::string_view value = compoundField(bee, key);
                        return value.empty() ? otherwise : std::atoi(std::string(value).c_str());
                    };
                    hive.bees.push_back({number("ticks_in_hive", 0), number("min_ticks_in_hive", 600), compoundField(bee, "entity_data").find("HasNectar:1b") != std::string_view::npos});
                }
            }
            // SignItem.updateCustomBlockEntityTag: a sign put down opens to be written on.
            if (!remote_ && isSignBlockName(registry_->type(placed).name)) openSignEditor({place[0], place[1], place[2]}, true);
            swingArm(offhand);
            {  // the place sound of the new block
                const std::array<double, 3> where = {place[0] + 0.5, place[1] + 0.5, place[2] + 0.5};
                const BlockType& type = registry_->type(placed);
                playBlockSound(placed, "place", breakOrPlaceMix(type.soundVolume, type.soundPitch), SoundSource::Blocks, &where);
                // DriedGhastBlock.setPlacedBy: the dried ghast's own place sound (its SoundType has none), the splash one when it went into water.
                if (type.name == "dried_ghast") {
                    playWorldSound(registry_->get(placed, "waterlogged") == "true" ? "block.dried_ghast.place_in_water" : "block.dried_ghast.place", SoundSource::Blocks, 1.0f, 1.0f, &where);
                }
            }
            // (a shulker box put down has what it was carrying)
            if (!remote_ && !placing.contents.empty() && registry_->type(placed).name.ends_with("shulker_box")) {
                BlockStorage& box = storages_.ensure({place[0], place[1], place[2]}, StorageKind::Shulker);
                for (int i = 0; i < box.items.size() && i < static_cast<int>(placing.contents.size()); ++i) box.items.item(i) = placing.contents[static_cast<std::size_t>(i)];
            }
            // (a banner put down keeps its patterns)
            if (!remote_ && !placing.components.empty() && registry_->type(placed).name.ends_with("_banner")) {
                storages_.ensure({place[0], place[1], place[2]}, StorageKind::Banner).banner = placing.components;
            }
            // (BlockEntity.applyComponentsFromItemStack: a container put down with a name keeps it, and its window is titled by it)
            if (!remote_ && !placing.customName.empty()) {
                const StorageKind named = storageKindOf(registry_->type(placed).name);
                if (named == StorageKind::Chest || named == StorageKind::Barrel || named == StorageKind::Shulker || named == StorageKind::Hopper || named == StorageKind::Dispenser ||
                    named == StorageKind::Furnace || named == StorageKind::BlastFurnace || named == StorageKind::Smoker || named == StorageKind::BrewingStand || named == StorageKind::Beacon ||
                    named == StorageKind::Crafter) {
                    storages_.ensure({place[0], place[1], place[2]}, named).customName = plainText(placing.customName);
                }
            }
            // (DecoratedPotBlockEntity.applyImplicitComponents: a pot put down has the sherds its item carried)
            if (!remote_ && registry_->type(placed).name == "decorated_pot") {
                if (const std::string_view sherds = componentValue(placing.components, "pot_decorations"); !sherds.empty()) {
                    storages_.ensure({place[0], place[1], place[2]}, StorageKind::DecoratedPot).sherds = std::string(sherds);
                }
            }
            // (the block_state an item was given when its block was broken, copy_state: its properties are put back on the block, as BlockItem does)
            if (!remote_) {
                if (const std::string_view states = componentValue(placing.components, "block_state"); !states.empty()) {
                    std::string body(states);
                    if (body.size() >= 2 && body.front() == '{') body = body.substr(1, body.size() - 2);
                    Block shaped = placed;
                    std::size_t start = 0;
                    while (start < body.size()) {
                        std::size_t comma = body.find(',', start);
                        if (comma == std::string::npos) comma = body.size();
                        const std::string token = body.substr(start, comma - start);
                        const std::size_t colon = token.find(':');
                        if (colon != std::string::npos) {
                            std::string value = token.substr(colon + 1);
                            if (value.size() >= 2 && value.front() == '"') value = value.substr(1, value.size() - 2);
                            const std::string key = token.substr(0, colon);
                            if (!registry_->get(shaped, key).empty()) shaped = registry_->with(shaped, key, value);
                        }
                        start = comma + 1;
                    }
                    if (shaped != placed) setBlock(place[0], place[1], place[2], shaped);
                }
            }
            if (!creative() && !remote_) {
                placing.shrink(1);
                if (placing.isEmpty()) placing = ItemStack();
            }
            return true;
        };
        if (!placeFrom(useStack, useOffHand)) {
            const bool otherOff = !useOffHand;
            ItemStack& other = otherOff ? inventory_.offhand() : mainStack;
            if (!placeFrom(other, otherOff)) {
                if (!usingItem_ && other.type().consumable && canConsume(other)) {
                    startUsingItem(otherOff);
                    placeCooldown_ = kPlaceDelay;
                }
            }
        }
    }
}

}  // namespace falcon
