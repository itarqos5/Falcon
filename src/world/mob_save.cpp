#include "falcon/world/block_tags.hpp"
#include "falcon/world/mob.hpp"
#include "falcon/world/sulfur_cube.hpp"
#include "falcon/world/copper_golem.hpp"

#include "falcon/render/mob_renderer.hpp"
#include "falcon/util/log.hpp"
#include "falcon/world/day_cycle.hpp"
#include "falcon/world/enchantments.hpp"
#include "falcon/world/player.hpp"
#include "falcon/world/powder_snow.hpp"
#include "falcon/world/projectile_rules.hpp"
#include "falcon/world/trading.hpp"
#include "falcon/world/vanilla_world.hpp"
#include "falcon/world/world_save.hpp"

#include "mob_brain.hpp"
#include "mob_internal.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <functional>
#include <limits>
#include <string_view>

namespace falcon {
using namespace mobimpl;
namespace {

constexpr const char* kMannequinPoses[5] = {"standing", "crouching", "swimming", "fall_flying", "sleeping"};

}  // namespace

NbtTag Mobs::toNbt() const {
    NbtTag root = NbtTag::compound();
    std::vector<NbtTag> list;
    for (const Mob& m : mobs_) {
        if (m.dead() || m.heartBound) continue;  // (a heart brings a new creaking out after a reload)
        list.push_back(mobTag(m));
    }
    if (!list.empty()) root.put("mobs", NbtTag::ofList(std::move(list)));
    NbtTag chunks;
    chunks.type = NbtTag::Type::IntArray;
    for (const auto& c : populated_) {
        chunks.numbers.push_back(c.first);
        chunks.numbers.push_back(c.second);
    }
    root.put("populated", std::move(chunks));
    return root;
}

// One mob as the world saves it (an entry of the list Mobs.toNbt writes): its species, where it is, what it wears and carries, and the tags
// of the game's own save for its class (Entity, Mob and each class's addAdditionalSaveData). Also used to move a mob to another dimension.
namespace {

void readEffects(Mob& mob, const NbtTag& saved) {
    const NbtTag* effects = saved.get("active_effects");
    if (effects == nullptr) return;
    mob.effects.clear();
    for (const NbtTag& effect : effects->items) {
        std::string id = effect.getString("id");
        id.erase(0, id.find(':') + 1);
        int duration = static_cast<int>(effect.getInt("duration", 0));
        if (duration < 0) duration = 1000000000;  // (the game's endless effect)
        if (!id.empty() && duration > 0) mob.effects.push_back({id, duration, static_cast<int>(effect.getInt("amplifier", 0)) & 0xFF});
    }
    mob.absorption = static_cast<float>(saved.getDouble("AbsorptionAmount", 0.0));
}

}  // namespace

NbtTag Mobs::mobTag(const Mob& m) const {
    const auto dbl = [](double v) {
        NbtTag t;
        t.type = NbtTag::Type::Double;
        t.real = v;
        return t;
    };
    const auto flt = [](double v) {
        NbtTag t;
        t.type = NbtTag::Type::Float;
        t.real = v;
        return t;
    };
    NbtTag t = NbtTag::compound();
    t.put("id", NbtTag::ofString(m.species->id));
    t.put("x", dbl(m.x)).put("y", dbl(m.y)).put("z", dbl(m.z));
    t.put("yaw", flt(static_cast<double>(m.yaw)));
    t.put("health", flt(static_cast<double>(m.health)));
    t.put("persistent", NbtTag::ofBool(m.persistent));
    if (m.bed[1] >= 0) {
        NbtTag home;
        home.type = NbtTag::Type::IntArray;
        for (const int part : m.bed) home.numbers.push_back(part);
        t.put("home", std::move(home));
    }
    if (!m.effects.empty()) {  // (LivingEntity.addAdditionalSaveData: active_effects and AbsorptionAmount)
        std::vector<NbtTag> effects;
        for (const Mob::Effect& e : m.effects) {
            NbtTag effect = NbtTag::compound();
            effect.put("id", NbtTag::ofString("minecraft:" + e.id));
            effect.put("amplifier", NbtTag::ofInteger(NbtTag::Type::Byte, e.amplifier));
            effect.put("duration", NbtTag::ofInteger(NbtTag::Type::Int, e.duration));
            effects.push_back(std::move(effect));
        }
        t.put("active_effects", NbtTag::ofList(std::move(effects)));
        if (m.absorption > 0.0f) t.put("AbsorptionAmount", flt(static_cast<double>(m.absorption)));
    }
    if (std::string_view(m.species->id) == "rabbit") {  // (Rabbit.addAdditionalSaveData: RabbitType in the game's ids, brown 0 to black 5 and the killer 99; MoreCarrotTicks)
        t.put("RabbitType", NbtTag::ofInteger(NbtTag::Type::Int, m.variant == 7 ? 99 : std::max(0, m.variant - 1)));
        t.put("MoreCarrotTicks", NbtTag::ofInteger(NbtTag::Type::Int, m.moreCarrotTicks));
    } else if (m.variant != 0) {
        t.put("Variant", NbtTag::ofInteger(NbtTag::Type::Int, m.variant));
    }
    if (std::string_view(m.species->id) == "fox" && m.foxSleeping) t.put("Sleeping", NbtTag::ofBool(true));  // (Fox.addAdditionalSaveData)
    // (Fox.addAdditionalSaveData's Trusted list: the player it trusts, kept as a flag here; without it a fox fed by a player forgets them on a reload)
    if (std::string_view(m.species->id) == "fox" && m.trustsPlayer) t.put("Trusted", NbtTag::ofBool(true));
    if (std::string_view(m.species->id) == "dolphin") t.put("Moistness", NbtTag::ofInteger(NbtTag::Type::Int, m.moistness));  // (Dolphin.addAdditionalSaveData)
    // (Dolphin.addAdditionalSaveData: GotFish; the treasure it was sent to is kept with it, as the goal finds it once, when the fish is eaten)
    if (std::string_view(m.species->id) == "dolphin" && m.gotFish) {
        t.put("GotFish", NbtTag::ofBool(true));
        t.put("TreasureX", NbtTag::ofInteger(NbtTag::Type::Int, m.treasure[0]));
        t.put("TreasureZ", NbtTag::ofInteger(NbtTag::Type::Int, m.treasure[2]));
    }
    // (HappyGhast.addAdditionalSaveData: still_timeout, the ticks it stays still for a player standing on it)
    if (std::string_view(m.species->id) == "happy_ghast" && m.ghastStill != 0) t.put("still_timeout", NbtTag::ofInteger(NbtTag::Type::Int, m.ghastStill));
    // (Phantom.addAdditionalSaveData: anchor_pos, the point its circle goes round; a phantom is given one when it spawns)
    if (std::string_view(m.species->id) == "phantom" && m.phantomAnchor != std::array<int, 3>{}) {
        NbtTag anchor;
        anchor.type = NbtTag::Type::IntArray;
        for (const int part : m.phantomAnchor) anchor.numbers.push_back(part);
        t.put("anchor_pos", std::move(anchor));
    }
    // (CopperGolem.addAdditionalSaveData: next_weather_age, the tick of its next stage (-1 not set yet, -2 waxed), and weather_state)
    if (std::string_view(m.species->id) == "copper_golem") {
        t.put("next_weather_age", NbtTag::ofInteger(NbtTag::Type::Long, m.copperWeatherTick));
        static constexpr std::string_view kWeatherStates[] = {"unaffected", "exposed", "weathered", "oxidized"};  // WeatheringCopper.WeatherState
        t.put("weather_state", NbtTag::ofString(std::string(kWeatherStates[static_cast<std::size_t>(std::clamp(m.copperStage, 0, 3))])));
    }
    if (std::string_view(m.species->id) == "turtle") {  // (Turtle.addAdditionalSaveData: home_pos and has_egg)
        t.put("HomeX", NbtTag::ofInteger(NbtTag::Type::Int, m.turtleHome[0]));
        t.put("HomeY", NbtTag::ofInteger(NbtTag::Type::Int, m.turtleHome[1]));
        t.put("HomeZ", NbtTag::ofInteger(NbtTag::Type::Int, m.turtleHome[2]));
        t.put("HasEgg", NbtTag::ofBool(m.turtleHasEgg));
    }
    if (m.wanderTarget) {  // (WanderingTrader.addAdditionalSaveData: wander_target, the block it walks to)
        NbtTag target;
        target.type = NbtTag::Type::IntArray;
        for (const int part : *m.wanderTarget) target.numbers.push_back(part);
        t.put("wander_target", std::move(target));
    }
    if (std::string_view(m.species->id) == "panda") {
        t.put("MainGene", NbtTag::ofInteger(NbtTag::Type::Int, m.mainGene));
        t.put("HiddenGene", NbtTag::ofInteger(NbtTag::Type::Int, m.hiddenGene));
    }
    if (m.stateTicks != 0) t.put("StateTicks", NbtTag::ofInteger(NbtTag::Type::Int, m.stateTicks));
    if ((m.species->traits & kMobCube) != 0) t.put("Size", NbtTag::ofInteger(NbtTag::Type::Int, m.size));
    t.put("burn", NbtTag::ofInteger(NbtTag::Type::Int, m.burn));
    if (m.charged) t.put("powered", NbtTag::ofBool(true));
    if (m.hornsLost != 0) t.put("HornsLost", NbtTag::ofInteger(NbtTag::Type::Int, m.hornsLost));
    if (m.carried != Block::Air) t.put("carriedBlockState", NbtTag::ofString(std::string(blockRegistry().type(m.carried).name)));
    if (m.ignited) t.put("ignited", NbtTag::ofBool(true));
    if (m.conversion != 0) t.put("ConversionTime", NbtTag::ofInteger(NbtTag::Type::Int, m.conversion));
    if (m.freezeTime > 0) t.put("TicksFrozen", NbtTag::ofInteger(NbtTag::Type::Int, m.freezeTime));  // (Entity.addAdditionalSaveData)
    t.put("angry", NbtTag::ofInteger(NbtTag::Type::Int, m.angry));
    // The animals: AgeableMob's age (a baby's is negative), Animal's love, TamableAnimal's taming and sitting, and what a sheep or a collar was dyed
    // (the game's own tag names: Age, InLove, Tame, Sitting, CollarColor, Color, Sheared).
    t.put("Age", NbtTag::ofInteger(NbtTag::Type::Int, m.growingAge));
    t.put("InLove", NbtTag::ofInteger(NbtTag::Type::Int, m.love));
    // (AgeableMob.addAdditionalSaveData: AgeLocked. A golden dandelion's lock holds a tadpole's age; it is written only when set, and absent reads as unlocked.)
    if (m.ageLocked) t.put("AgeLocked", NbtTag::ofBool(true));
    if (m.captain) t.put("PatrolLeader", NbtTag::ofBool(true));
    if (m.canBreakDoors) t.put("CanBreakDoors", NbtTag::ofBool(true));  // (Zombie.addAdditionalSaveData; absent reads as false)
    t.put("Tame", NbtTag::ofBool(m.tamed));
    t.put("PlayerCreated", NbtTag::ofBool(m.playerCreated));
    if (!m.tags.empty()) {
        std::vector<NbtTag> tags;
        for (const std::string& tag : m.tags) tags.push_back(NbtTag::ofString(tag));
        t.put("Tags", NbtTag::ofList(std::move(tags)));
    }
    if (!m.customName.empty()) t.put("CustomName", NbtTag::ofString(m.customName));
    if (std::string_view(m.species->id) == "cushion") t.put("color", NbtTag::ofString(kAnimalDyes[static_cast<std::size_t>(std::clamp(m.variant, 0, 15))].name));
    if (std::string_view(m.species->id) == "mannequin") {
        if (m.profile) t.put("profile", *m.profile);
        t.put("pose", NbtTag::ofString(kMannequinPoses[static_cast<std::size_t>(std::clamp(m.stance, 0, 4))]));
        t.put("immovable", NbtTag::ofBool(m.immovable));
        if (!m.description.empty()) t.put("description", NbtTag::ofString(m.description));
        t.put("hide_description", NbtTag::ofBool(m.hideDescription));
    }
    t.put("Sitting", NbtTag::ofBool(m.sitting));
    t.put("CollarColor", NbtTag::ofInteger(NbtTag::Type::Int, m.collarColor));
    t.put("Color", NbtTag::ofInteger(NbtTag::Type::Int, m.woolColor));
    t.put("Sheared", NbtTag::ofBool(m.sheared));
    if (m.mount.saddled) t.put("Saddle", NbtTag::ofBool(true));
    if (isHorseKind(m.species->id)) t.put("Variant", NbtTag::ofInteger(NbtTag::Type::Int, m.mount.variant));
    if (m.mount.strength > 0) t.put("Strength", NbtTag::ofInteger(NbtTag::Type::Int, m.mount.strength));
    if (m.mount.chested) {
        t.put("ChestedHorse", NbtTag::ofBool(true));
        std::vector<NbtTag> items;
        for (std::size_t slot = 0; slot < m.mount.chest.size(); ++slot) {
            if (m.mount.chest[slot].isEmpty()) continue;
            NbtTag entry = NbtTag::compound();
            entry.put("Slot", NbtTag::ofInteger(NbtTag::Type::Int, static_cast<int>(slot))).put("item", stackToNbt(m.mount.chest[slot]));
            items.push_back(std::move(entry));
        }
        if (!items.empty()) t.put("Items", NbtTag::ofList(std::move(items)));
    }
    if (!m.mount.bodyArmor.isEmpty()) t.put("body_armor", stackToNbt(m.mount.bodyArmor));
    if (m.mount.temper > 0) t.put("Temper", NbtTag::ofInteger(NbtTag::Type::Int, m.mount.temper));
    if (m.baseSpeed > 0.0f) t.put("SpeedAttr", flt(static_cast<double>(m.baseSpeed)));
    if (m.baseHealth > 0.0f) t.put("HealthAttr", flt(static_cast<double>(m.baseHealth)));
    if (m.mount.jumpStrength > 0.0f) t.put("JumpStrength", flt(static_cast<double>(m.mount.jumpStrength)));
    {  // what it wears and holds (Mob's own tags: HandItems and ArmorItems, CanPickUpLoot, and the drop chance of every slot the game keeps)
        NbtTag kit = NbtTag::compound();
        for (std::size_t slot = 0; slot < static_cast<std::size_t>(kMobSlotCount); ++slot) {
            if (m.equipment[slot].isEmpty()) continue;
            kit.put("slot" + std::to_string(slot), stackToNbt(m.equipment[slot]));
            kit.put("drop" + std::to_string(slot), flt(static_cast<double>(m.equipmentDropChance[slot])));
        }
        if (m.canPickUpLoot) kit.put("canPickUpLoot", NbtTag::ofBool(true));
        if (!kit.fields.empty()) t.put("equipment", std::move(kit));
    }
    if ((m.species->traits & kMobCrystal) != 0) {  // EndCrystal's own tags: ShowBottom, Invulnerable, beam_target
        t.put("ShowBottom", NbtTag::ofBool(!m.crystalHidesBase));
        if (m.crystalInvulnerable) t.put("Invulnerable", NbtTag::ofBool(true));
        if (m.hasBeamTarget) {
            NbtTag target;
            target.type = NbtTag::Type::IntArray;
            for (const int part : m.beamTarget) target.numbers.push_back(part);
            t.put("beam_target", std::move(target));
        }
    }
    if ((m.species->traits & kMobDragon) != 0) {  // EnderDragon's own tags: DragonPhase, sitting_damage_received, and the wing beat
        t.put("DragonPhase", NbtTag::ofInteger(NbtTag::Type::Int, m.dragonPhase));
        t.put("DragonFlameCount", NbtTag::ofInteger(NbtTag::Type::Int, m.dragonFlameCount));
        t.put("DragonXp", NbtTag::ofInteger(NbtTag::Type::Int, m.dragonXp));
        t.put("sitting_damage_received", flt(static_cast<double>(m.sittingDamageReceived)));
        t.put("FlapTime", flt(static_cast<double>(m.flapTime)));
    }
    if (m.trader) {  // a villager's job, its experience, its job site and its offers (Villager's own NBT: Profession, Xp, Offers)
        const VillagerTrader& trader = *m.trader;
        NbtTag job = NbtTag::compound();
        if (!trader.profession.empty()) job.put("profession", NbtTag::ofString(trader.profession));
        job.put("food", NbtTag::ofInteger(NbtTag::Type::Int, trader.food));
        for (std::size_t slot = 0; slot < trader.inventory.size(); ++slot) {
            if (!trader.inventory[slot].isEmpty()) job.put("slot" + std::to_string(slot), stackToNbt(trader.inventory[slot]));
        }
        job.put("level", NbtTag::ofInteger(NbtTag::Type::Int, trader.level)).put("xp", NbtTag::ofInteger(NbtTag::Type::Int, trader.xp));
        if (trader.workstation[0] >= 0) {
            NbtTag site;
            site.type = NbtTag::Type::IntArray;
            for (const int part : trader.workstation) site.numbers.push_back(part);
            job.put("workstation", std::move(site));
        }
        std::vector<NbtTag> offers;
        for (const MerchantOffer& offer : trader.offers) {
            NbtTag o = NbtTag::compound();
            o.put("a", stackToNbt(offer.costA)).put("b", stackToNbt(offer.costB)).put("result", stackToNbt(offer.result));
            o.put("uses", NbtTag::ofInteger(NbtTag::Type::Int, offer.uses)).put("maxUses", NbtTag::ofInteger(NbtTag::Type::Int, offer.maxUses));
            o.put("xp", NbtTag::ofInteger(NbtTag::Type::Int, offer.xp)).put("demand", NbtTag::ofInteger(NbtTag::Type::Int, offer.demand));
            o.put("price", flt(static_cast<double>(offer.priceMultiplier)));
            o.put("special", NbtTag::ofInteger(NbtTag::Type::Int, offer.specialPriceDiff)).put("rewardExp", NbtTag::ofBool(offer.rewardExp));
            offers.push_back(std::move(o));
        }
        if (!offers.empty()) job.put("offers", NbtTag::ofList(std::move(offers)));
        job.put("restocksToday", NbtTag::ofInteger(NbtTag::Type::Int, trader.restocksToday));
        job.put("lastRestock", NbtTag::ofInteger(NbtTag::Type::Int, trader.lastRestock));
        job.put("lastRestockDay", NbtTag::ofInteger(NbtTag::Type::Int, trader.lastRestockDay));
        // (Villager.addAdditionalSaveData: the gossips, each with its target, type and value; and the clocks of the daily decay and of the last talk)
        std::vector<NbtTag> gossips;
        for (const auto& [target, values] : trader.gossip.gossips.entries()) {
            for (std::size_t type = 0; type < kGossipTypes; ++type) {
                if (values[type] == 0) continue;
                NbtTag g = NbtTag::compound();
                g.put("target", NbtTag::ofInteger(NbtTag::Type::Int, target)).put("type", NbtTag::ofInteger(NbtTag::Type::Int, static_cast<std::int64_t>(type)));
                g.put("value", NbtTag::ofInteger(NbtTag::Type::Int, values[type]));
                gossips.push_back(std::move(g));
            }
        }
        if (!gossips.empty()) job.put("gossips", NbtTag::ofList(std::move(gossips)));
        job.put("gossipDecay", NbtTag::ofInteger(NbtTag::Type::Long, trader.gossip.lastDecayTime));
        job.put("lastGossip", NbtTag::ofInteger(NbtTag::Type::Long, trader.gossip.lastGossipTime));
        t.put("trader", std::move(job));
    }
    if (m.leashed && m.leashHolder == 0) t.put("Leashed", NbtTag::ofBool(true));  // (a lead on another mob is not saved: its holder's id is not kept)
    if (m.tied) {
        NbtTag knot;
        knot.type = NbtTag::Type::IntArray;
        for (const int part : m.post) knot.numbers.push_back(part);
        t.put("LeashKnot", std::move(knot));
    }
    if (m.vehicle != 0) {  // (ids are not kept: the mount is named by its place in this list)
        int place = 0;
        for (const Mob& other : mobs_) {
            if (other.dead()) continue;
            if (other.id == m.vehicle) {
                t.put("RidingAt", NbtTag::ofInteger(NbtTag::Type::Int, place));
                break;
            }
            ++place;
        }
    }
    // (Entity.portalCooldown and the arrival at the matching portal, for a mob that came through one: see tickMobPortals)
    if (m.portalCooldown > 0) t.put("PortalCooldown", NbtTag::ofInteger(NbtTag::Type::Int, m.portalCooldown));
    if (m.portalArrival) t.put("PortalArrival", NbtTag::ofBool(true));
    return t;
}

void Mobs::fromNbt(const NbtTag& tag) {
    mobs_.clear();
    populated_.clear();
    if (const NbtTag* list = tag.get("mobs"); list != nullptr) {
        std::vector<int> ids;                         // by place in the list (0: not made)
        std::vector<std::pair<int, int>> riders;      // a rider's id and its mount's place
        for (const NbtTag& t : list->items) {
            Mob* m = spawn(t.getString("id"), t.getDouble("x"), t.getDouble("y"), t.getDouble("z"), t.getBool("persistent"));
            ids.push_back(m != nullptr ? m->id : 0);
            if (m == nullptr) continue;
            m->portalCooldown = static_cast<int>(t.getInt("PortalCooldown", 0));  // (Entity.portalCooldown, kept through a reload)
            m->portalArrival = t.getBool("PortalArrival");
            if (t.get("RidingAt") != nullptr) riders.emplace_back(m->id, static_cast<int>(t.getInt("RidingAt")));
            if ((m->species->traits & kMobCube) != 0) setCubeSize(*m, static_cast<int>(t.getInt("Size", m->size)));
            m->yaw = m->yawo = static_cast<float>(t.getDouble("yaw"));
            m->burn = static_cast<int>(t.getInt("burn"));
            m->charged = t.getBool("powered");
            m->hornsLost = static_cast<int>(t.getInt("HornsLost"));
            if (const auto carried = blockRegistry().find(t.getString("carriedBlockState"))) m->carried = *carried;
            m->ignited = t.getBool("ignited");
            m->conversion = static_cast<int>(t.getInt("ConversionTime"));
            m->freezeTime = static_cast<int>(t.getInt("TicksFrozen"));
            m->variant = static_cast<int>(t.getInt("Variant"));
            if (std::string_view(m->species->id) == "rabbit") {  // (Rabbit.readAdditionalSaveData; a save without RabbitType keeps the Variant read above)
                const int type = static_cast<int>(t.getInt("RabbitType", -1));
                if (type >= 0) m->variant = type == 99 ? 7 : std::min(type, 5) + 1;
                m->moreCarrotTicks = static_cast<int>(t.getInt("MoreCarrotTicks", 0));
            }
            if (std::string_view(m->species->id) == "turtle") {
                // (a save without a home takes the place the turtle stands on, as the game's read does)
                m->turtleHome = t.contains("HomeX") ? std::array<int, 3>{static_cast<int>(t.getInt("HomeX")), static_cast<int>(t.getInt("HomeY")), static_cast<int>(t.getInt("HomeZ"))}
                                                    : std::array<int, 3>{fl(m->x), fl(m->y), fl(m->z)};
                m->turtleHasEgg = t.getBool("HasEgg");
            }
            if (const NbtTag* target = t.get("wander_target"); target != nullptr && target->numbers.size() == 3) {  // (WanderingTrader.readAdditionalSaveData)
                m->wanderTarget = std::array<int, 3>{static_cast<int>(target->numbers[0]), static_cast<int>(target->numbers[1]), static_cast<int>(target->numbers[2])};
            }
            if (std::string_view(m->species->id) == "fox") {  // (Fox.readAdditionalSaveData)
                m->foxSleeping = t.getBool("Sleeping");
                m->trustsPlayer = t.getBool("Trusted");
            }
            if (std::string_view(m->species->id) == "dolphin" && t.getBool("GotFish")) {  // (Dolphin.readAdditionalSaveData)
                m->gotFish = true;
                m->treasure = {static_cast<int>(t.getInt("TreasureX")), 0, static_cast<int>(t.getInt("TreasureZ"))};
            }
            if (std::string_view(m->species->id) == "dolphin") m->moistness = static_cast<int>(t.getInt("Moistness", 2400));
            if (std::string_view(m->species->id) == "happy_ghast") m->ghastStill = static_cast<int>(t.getInt("still_timeout", 0));  // (HappyGhast.readAdditionalSaveData)
            if (std::string_view(m->species->id) == "phantom") {  // (Phantom.readAdditionalSaveData: anchor_pos)
                if (const NbtTag* anchor = t.get("anchor_pos"); anchor != nullptr && anchor->numbers.size() == 3) {
                    m->phantomAnchor = {static_cast<int>(anchor->numbers[0]), static_cast<int>(anchor->numbers[1]), static_cast<int>(anchor->numbers[2])};
                }
            }
            if (std::string_view(m->species->id) == "copper_golem") {  // (CopperGolem.readAdditionalSaveData: next_weather_age and weather_state)
                m->copperWeatherTick = t.getInt("next_weather_age", -1);
                const std::string state = t.getString("weather_state", "unaffected");
                m->copperStage = state == "exposed" ? 1 : state == "weathered" ? 2 : state == "oxidized" ? 3 : 0;
            }
            if (std::string_view(m->species->id) == "panda") {
                m->mainGene = static_cast<int>(t.getInt("MainGene"));
                m->hiddenGene = static_cast<int>(t.getInt("HiddenGene"));
                pandaAttributes(*m);
            }
            m->needsLook = false;  // (a saved mob looks as it did)
            m->stateTicks = static_cast<int>(t.getInt("StateTicks"));
            m->angry = static_cast<int>(t.getInt("angry"));
            m->growingAge = std::clamp(static_cast<int>(t.getInt("Age")), kAnimalBabyAge, kAnimalBreedCooldown);
            m->love = std::max(0, static_cast<int>(t.getInt("InLove")));
            m->ageLocked = t.getBool("AgeLocked", false);
            m->captain = t.getBool("PatrolLeader", false);
            m->canBreakDoors = t.getBool("CanBreakDoors", false);
            m->tamed = t.getBool("Tame");
            m->leashed = t.getBool("Leashed");
            if (const NbtTag* knot = t.get("LeashKnot"); m->leashed && knot != nullptr && knot->numbers.size() == 3) {
                m->tied = true;
                m->post = {static_cast<int>(knot->numbers[0]), static_cast<int>(knot->numbers[1]), static_cast<int>(knot->numbers[2])};
            }
            m->playerCreated = t.getBool("PlayerCreated");
            if (const NbtTag* tags = t.get("Tags"); tags != nullptr) {
                for (const NbtTag& entry : tags->items) m->tags.insert(entry.text);
            }
            m->customName = t.getString("CustomName");
            applyKillerRabbit(*m);  // (a killer bunny: its hostile species and its name, after the CustomName it was saved with)
            if (std::string_view(m->species->id) == "cushion") {
                m->immovable = true;
                for (std::size_t i = 0; i < kAnimalDyes.size(); ++i) {
                    if (t.getString("color") == kAnimalDyes[i].name) m->variant = static_cast<int>(i);
                }
            }
            if (std::string_view(m->species->id) == "mannequin") {
                if (const NbtTag* profile = t.get("profile")) m->profile = std::make_shared<const NbtTag>(*profile);
                const std::string stance = t.getString("pose");
                for (std::size_t i = 0; i < std::size(kMannequinPoses); ++i) {
                    if (stance == kMannequinPoses[i]) m->stance = static_cast<int>(i);
                }
                if (const NbtTag* v = t.get("immovable")) m->immovable = v->integer != 0;
                if (const NbtTag* v = t.get("hide_description")) m->hideDescription = v->integer != 0;
                m->description = t.getString("description");
                static constexpr std::array<float, 5> kHeights = {1.8f, 1.5f, 0.6f, 0.6f, 0.2f};  // Avatar's POSES
                m->height = kHeights[static_cast<std::size_t>(m->stance)];
                m->width = m->stance == 4 ? 0.2f : 0.6f;
            }
            if (!m->customName.empty()) m->persistent = true;
            m->sitting = t.getBool("Sitting");
            m->collarColor = std::clamp(static_cast<int>(t.getInt("CollarColor", kWolfCollarRed)), 0, static_cast<int>(kAnimalDyes.size()) - 1);
            m->woolColor = std::clamp(static_cast<int>(t.getInt("Color")), 0, static_cast<int>(kAnimalDyes.size()) - 1);
            m->sheared = t.getBool("Sheared");
            m->mount.saddled = t.getBool("Saddle");
            m->mount.variant = static_cast<int>(t.getInt("Variant", m->mount.variant));
            m->mount.strength = std::clamp(static_cast<int>(t.getInt("Strength", m->mount.strength)), 0, 5);
            m->mount.chested = t.getBool("ChestedHorse");
            m->mount.chest.clear();
            if (m->mount.chested) {
                m->mount.chest.resize(15);
                if (const NbtTag* items = t.get("Items"); items != nullptr) {
                    for (const NbtTag& entry : items->items) {
                        const int slot = static_cast<int>(entry.getInt("Slot"));
                        if (const NbtTag* stack = entry.get("item"); stack != nullptr && slot >= 0 && slot < 15) m->mount.chest[static_cast<std::size_t>(slot)] = stackFromNbt(*stack);
                    }
                }
            }
            m->mount.bodyArmor = ItemStack();
            if (const NbtTag* armor = t.get("body_armor"); armor != nullptr) m->mount.bodyArmor = stackFromNbt(*armor);
            m->mount.temper = std::clamp(static_cast<int>(t.getInt("Temper")), 0, 100);
            m->baseSpeed = static_cast<float>(t.getDouble("SpeedAttr"));
            // (a horse saved before it rolled its own numbers keeps the ones spawn() has just rolled for it)
            if (t.get("SpeedAttr") != nullptr || !isHorseKind(m->species->id)) m->baseSpeed = static_cast<float>(t.getDouble("SpeedAttr"));
            if (t.get("HealthAttr") != nullptr || !isHorseKind(m->species->id)) m->baseHealth = static_cast<float>(t.getDouble("HealthAttr"));
            m->mount.jumpStrength = static_cast<float>(t.getDouble("JumpStrength", static_cast<double>(m->mount.jumpStrength)));
            // What it wears and holds, as it was saved: the kit a loaded mob has is the saved one (the roll at spawn is overwritten, as the game's
            // own NBT overwrites the equipment of a mob it reads), so a zombie in an iron helmet does not come back in leather.
            m->equipment = {};
            m->equipmentDropChance = {{0.085f, 0.085f, 0.085f, 0.085f, 0.085f}};
            m->canPickUpLoot = false;
            if (const NbtTag* kit = t.get("equipment"); kit != nullptr && kit->type == NbtTag::Type::Compound) {
                for (std::size_t slot = 0; slot < static_cast<std::size_t>(kMobSlotCount); ++slot) {
                    const std::string name = "slot" + std::to_string(slot);
                    if (const NbtTag* stack = kit->get(name); stack != nullptr) m->equipment[slot] = stackFromNbt(*stack);
                    m->equipmentDropChance[slot] = static_cast<float>(kit->getDouble("drop" + std::to_string(slot), 0.085));
                }
                m->canPickUpLoot = kit->getBool("canPickUpLoot");
            }
            if (const NbtTag* home = t.get("home"); home != nullptr && home->numbers.size() == 3) {
                for (std::size_t i = 0; i < 3; ++i) m->bed[i] = static_cast<int>(home->numbers[i]);
            }
            readEffects(*m, t);  // (before the health: a health boost raises what it may have)
            m->health = std::min(static_cast<float>(t.getDouble("health", static_cast<double>(m->health))), m->healthValue());
            applyAgeSize(*m);  // (a baby's box is half its species' again)
            if ((m->species->traits & kMobCrystal) != 0) {
                m->crystalHidesBase = t.get("ShowBottom") != nullptr && !t.getBool("ShowBottom");
                m->crystalInvulnerable = t.getBool("Invulnerable");
                if (const NbtTag* target = t.get("beam_target"); target != nullptr && target->numbers.size() == 3) {
                    m->hasBeamTarget = true;
                    for (std::size_t i = 0; i < 3; ++i) m->beamTarget[i] = static_cast<int>(target->numbers[i]);
                }
            }
            if ((m->species->traits & kMobDragon) != 0) {
                setDragonPhase(*m, std::clamp(static_cast<int>(t.getInt("DragonPhase")), 0, 10));
                m->dragonFlameCount = static_cast<int>(t.getInt("DragonFlameCount"));
                m->dragonXp = static_cast<int>(t.getInt("DragonXp", 12000));
                m->sittingDamageReceived = static_cast<float>(t.getDouble("sitting_damage_received"));
                m->flapTime = m->oFlapTime = static_cast<float>(t.getDouble("FlapTime"));
                m->dragonCrystalId = -1;
            }
            const NbtTag* job = t.get("trader");
            if (job == nullptr || job->type != NbtTag::Type::Compound || !m->trader) continue;
            VillagerTrader& trader = *m->trader;
            trader.profession = job->getString("profession");
            trader.level = static_cast<int>(job->getInt("level"));
            trader.xp = static_cast<int>(job->getInt("xp"));
            trader.food = static_cast<int>(job->getInt("food"));
            for (std::size_t slot = 0; slot < trader.inventory.size(); ++slot) {
                const std::string name = "slot" + std::to_string(slot);
                if (const NbtTag* stack = job->get(name); stack != nullptr) trader.inventory[slot] = stackFromNbt(*stack);
            }
            trader.restocksToday = static_cast<int>(job->getInt("restocksToday"));
            trader.lastRestock = static_cast<int>(job->getInt("lastRestock"));
            trader.lastRestockDay = static_cast<int>(job->getInt("lastRestockDay", -1));
            trader.gossip = VillagerGossip{};
            if (const NbtTag* gossips = job->get("gossips"); gossips != nullptr) {
                for (const NbtTag& g : gossips->items) {
                    const auto type = static_cast<std::size_t>(g.getInt("type"));
                    if (type < kGossipTypes) trader.gossip.gossips.add(static_cast<int>(g.getInt("target")), static_cast<GossipType>(type), static_cast<int>(g.getInt("value")));
                }
            }
            trader.gossip.lastDecayTime = job->getInt("gossipDecay");
            trader.gossip.lastGossipTime = job->getInt("lastGossip");
            trader.workstation = {-1, -1, -1};
            if (const NbtTag* site = job->get("workstation"); site != nullptr && site->numbers.size() == 3) {
                trader.workstation = {static_cast<int>(site->numbers[0]), static_cast<int>(site->numbers[1]), static_cast<int>(site->numbers[2])};
            }
            trader.offers.clear();
            if (const NbtTag* offers = job->get("offers"); offers != nullptr) {
                for (const NbtTag& o : offers->items) {
                    MerchantOffer offer;
                    if (const NbtTag* a = o.get("a")) offer.costA = stackFromNbt(*a);
                    if (const NbtTag* b = o.get("b")) offer.costB = stackFromNbt(*b);
                    if (const NbtTag* result = o.get("result")) offer.result = stackFromNbt(*result);
                    if (offer.result.isEmpty()) continue;  // (an item this game does not know any more)
                    offer.uses = static_cast<int>(o.getInt("uses"));
                    offer.maxUses = static_cast<int>(o.getInt("maxUses", 1));
                    offer.xp = static_cast<int>(o.getInt("xp"));
                    offer.demand = static_cast<int>(o.getInt("demand"));
                    offer.specialPriceDiff = static_cast<int>(o.getInt("special"));
                    offer.priceMultiplier = static_cast<float>(o.getDouble("price"));
                    offer.rewardExp = o.getBool("rewardExp", true);
                    trader.offers.push_back(std::move(offer));
                }
            }
        }
        for (const auto& [riderId, place] : riders) {
            if (place < 0 || place >= static_cast<int>(ids.size())) continue;
            if (Mob* rider = find(riderId)) rider->vehicle = ids[static_cast<std::size_t>(place)];
        }
    }
    if (const NbtTag* chunks = tag.get("populated"); chunks != nullptr) {
        for (std::size_t i = 0; i + 1 < chunks->numbers.size(); i += 2) populated_.emplace(static_cast<int>(chunks->numbers[i]), static_cast<int>(chunks->numbers[i + 1]));
    }
}

void Mobs::applySavedEntity(Mob& mob, const NbtTag& saved) {
    const auto stack = [](const NbtTag* item) { return item != nullptr ? stackFromNbt(savedItemStack(*item)) : ItemStack(); };
    const auto bare = [](std::string id) { return id.rfind("minecraft:", 0) == 0 ? id.substr(10) : id; };
    const std::string_view species = mob.species->id;
    if (const NbtTag* name = saved.get("CustomName")) mob.customName = name->type == NbtTag::Type::String ? name->text : name->getString("text");
    mob.persistent = mob.persistent || saved.getBool("PersistenceRequired", false) || !mob.customName.empty();
    if ((mob.species->traits & kMobCube) != 0 && saved.get("Size") != nullptr) setCubeSize(mob, static_cast<int>(saved.getInt("Size")) + 1);
    if (const int age = static_cast<int>(saved.getInt("Age", 0)); age != 0) setAge(mob.id, age);
    readEffects(mob, saved);
    // Brain.memories."minecraft:home": the bed a villager of a Minecraft world had claimed.
    if (const NbtTag* brain = saved.get("Brain")) {
        const NbtTag* memories = brain->get("memories");
        const NbtTag* home = memories != nullptr ? memories->get("minecraft:home") : nullptr;
        const NbtTag* value = home != nullptr ? home->get("value") : nullptr;
        if (const NbtTag* pos = value != nullptr ? value->get("pos") : nullptr; pos != nullptr && pos->numbers.size() == 3) {
            for (std::size_t i = 0; i < 3; ++i) mob.bed[i] = static_cast<int>(pos->numbers[i]);
        }
    }
    if (saved.get("Health") != nullptr) mob.health = std::min(mob.healthValue(), static_cast<float>(saved.getDouble("Health", mob.health)));
    if (species == "sheep") {
        mob.woolColor = std::clamp(static_cast<int>(saved.getInt("Color", mob.woolColor)), 0, 15);
        mob.sheared = saved.getBool("Sheared", false);
    }
    if (saved.get("Owner") != nullptr) {  // (the one player of this world)
        mob.tamed = true;
        mob.persistent = true;
        mob.sitting = saved.getBool("Sitting", false);
        mob.collarColor = std::clamp(static_cast<int>(saved.getInt("CollarColor", mob.collarColor)), 0, 15);
    }
    if (const NbtTag* equipment = saved.get("equipment")) {  // what it wears and holds, in place of what it was made with
        static constexpr std::pair<const char*, MobSlot> kSlots[] = {{"mainhand", kMobHand}, {"head", kMobHead}, {"chest", kMobChest}, {"legs", kMobLegs}, {"feet", kMobFeet}};
        for (const auto& [key, slot] : kSlots) mob.equipment[slot] = stack(equipment->get(key));
        mob.mount.saddled = equipment->get("saddle") != nullptr;
        mob.mount.bodyArmor = stack(equipment->get("body"));
    }
    if (!mob.trader) return;
    if (const NbtTag* data = saved.get("VillagerData")) {
        const std::string profession = bare(data->getString("profession"));
        mob.trader->profession = profession == "none" ? std::string() : profession;
        mob.trader->level = static_cast<int>(data->getInt("level", 1));
        const std::string type = bare(data->getString("type", "minecraft:plains"));
        for (int variant = 1; variant < 8; ++variant) {
            if (type == villagerTypeName(variant)) {
                mob.variant = variant;
                break;
            }
        }
    }
    mob.trader->xp = static_cast<int>(saved.getInt("Xp", 0));
    const NbtTag* offers = saved.get("Offers");
    const NbtTag* recipes = offers != nullptr ? offers->get("Recipes") : nullptr;
    if (recipes == nullptr) return;
    mob.trader->offers.clear();
    for (const NbtTag& o : recipes->items) {
        MerchantOffer offer;
        offer.costA = stack(o.get("buy"));
        offer.costB = stack(o.get("buyB"));
        offer.result = stack(o.get("sell"));
        if (offer.costA.isEmpty() || offer.result.isEmpty()) continue;
        offer.uses = static_cast<int>(o.getInt("uses", 0));
        offer.maxUses = static_cast<int>(o.getInt("maxUses", 4));
        offer.xp = static_cast<int>(o.getInt("xp", 1));
        offer.demand = static_cast<int>(o.getInt("demand", 0));
        offer.specialPriceDiff = static_cast<int>(o.getInt("specialPrice", 0));
        offer.priceMultiplier = static_cast<float>(o.getDouble("priceMultiplier", 0.0));
        offer.rewardExp = o.getBool("rewardExp", true);
        mob.trader->offers.push_back(std::move(offer));
    }
}

}  // namespace falcon
