#include "falcon/game/game_session.hpp"
#include "game_session_internal.hpp"

#include "falcon/world/bundle.hpp"
#include "falcon/world/components.hpp"
#include "falcon/world/potions.hpp"
#include "falcon/world/projectile_rules.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>

// GameSession: using an item that takes time: the use starts with the click and ends when the key is let go, the hotbar slot is
// changed or the time runs out (starting, updating and finishing the use of an item, with what each item can be used for). A meal is
// eaten by completeUsingItem; a bow, a crossbow, a trident and a shield are the same use state (Item.getUseAnimation), and what they do
// when the key is let go is releaseUsingItem: the bow shoots (game_session_projectiles.cpp), the trident is thrown or launches its
// thrower, and the shield simply comes down.

namespace falcon {

using namespace session;

namespace {

// Item.getUseDuration and Item.getUseAnimation, for the items whose use is not a meal. A bow, a crossbow, a trident and a shield are
// held for as long as the key is (projectiles::kLongUseTicks): what matters is the charge the use has gathered, which the hand pose and
// the shot read from useTicksLeft_. Everything else that can be used takes its consumable's time (a meal, a potion, milk).
enum class UseKind : std::uint8_t { None, Consume, Draw, Dump, Brush };

UseKind useKindOf(const ItemType& type) {
    if (type.consumable) return UseKind::Consume;
    const std::string& name = type.name;
    if (name == "bow" || name == "crossbow" || name == "trident" || name == "shield" || name.ends_with("_spear")) return UseKind::Draw;
    if (name == "bundle" || name.ends_with("_bundle")) return UseKind::Dump;
    if (name == "brush") return UseKind::Brush;
    return UseKind::None;
}

}  // namespace

// Food only when the player is hungry (or the food can always be eaten, or it is creative mode); anything else (a potion, milk) always.
bool GameSession::canConsume(const ItemStack& stack) const {
    if (stack.isEmpty() || !stack.type().consumable) return false;
    if (const auto food = stack.foodInfo()) return creative() || food->canAlwaysEat || vitals_.food < 20;
    return true;
}

// LivingEntity.startUsingItem for the four kinds of use Falcon has: a meal (a potion, milk), a drawn bow, a wound crossbow, a raised
// trident and a raised shield. The game's own switch is Item.getUseAnimation on what the hand holds; what a shield or a weapon does
// with the state is the item's own business (BowItem.releaseUsing and the rest).
void GameSession::startUsingItem(bool offhand) {
    ItemStack& held = offhand ? inventory_.offhand() : inventory_.selectedItem();
    if (held.isEmpty()) return;
    const ItemType& type = held.type();
    const UseKind kind = useKindOf(type);
    if (kind == UseKind::None) return;
    // Player.disableShield: an axe has taken the shield out for five seconds, and it cannot be raised until they are over.
    if (type.name == "shield" && shieldDisabled_ > 0) return;
    if (coolingDown(held.cooldownKey())) return;  // (MultiPlayerGameMode.useItem answers PASS for an item that is cooling down)
    const int ticks = kind == UseKind::Consume ? std::max(static_cast<int>(held.consumeSeconds() * 20.0f), 1)
                      : kind == UseKind::Dump || kind == UseKind::Brush ? 200  // (BundleItem and BrushItem.getUseDuration)
                                               : projectiles::kLongUseTicks;
    usedSlot_ = offhand ? Inventory::kOffhand : inventory_.selected;
    usedOffhand_ = offhand;
    useTicksLeft_ = useDuration_ = ticks;
    usingItem_ = true;
    swingArm(offhand);
    // Falcon's own mods: kEventItemUsed, for the item the player started using (the game's own definition of "using" an item: a bow
    // drawn, food being eaten).
    if (wasm::ModHost* wasmHost = wasmMods()) wasmHost->itemUsed(type.name);
}

// LivingEntity.releaseUsingItem: the use was let go (or a slot changed, or the player died), and the item does what it has gathered. A
// bow shoots an arrow with the power of its draw (BowItem.releaseUsing), a trident is thrown once ten ticks of wind-up are past
// (TridentItem.releaseUsing); a shield and a crossbow that has not finished loading do nothing at all.
void GameSession::releaseUsingItem() {
    if (!usingItem_) return;
    if (remote_ && usingRemote_) {
        remote_->sendAction(net::kActionReleaseUse);
        usingRemote_ = false;
    }
    const int used = useDuration_ - useTicksLeft_;  // (Item.getUseDuration less the ticks the use has left)
    ItemStack& held = inventory_.item(usedSlot_);
    const bool stillThere = !held.isEmpty() && (usedOffhand_ ? usedSlot_ == Inventory::kOffhand : inventory_.selected == usedSlot_);
    if (stillThere) {
        const std::string& name = held.type().name;
        if (name == "bow") {
            fireBow(held, usedOffhand_);
        } else if (name == "trident") {
            releaseTrident(held, usedOffhand_, used);
        }
    }
    stopUsingItem();
}

void GameSession::stopUsingItem() {
    usingItem_ = false;
    usingRemote_ = false;
    useTicksLeft_ = 0;
    useDuration_ = 0;
    usedSlot_ = -1;
    usedOffhand_ = false;
}

// The use-state item properties of the stack in a hand: IsUsingItem.get (the owner is using this very stack), UseDuration.get
// (Item.getUseDuration less getUseItemRemainingTicks, the number the hand pose and the shot both read), CrossbowPull.get (the
// wind-up over the ticks the crossbow takes) and the stack's own Broken / Damaged / Charge. Everything Falcon cannot answer
// stays at its "not being used" default, which is the game's answer for a stack with no owner.
ItemModelProperties GameSession::heldItemProperties(bool offhand) const {
    ItemModelProperties properties;
    const ItemStack& stack = offhand ? inventory_.offhand() : inventory_.item(inventory_.selected);
    if (stack.isEmpty()) return properties;
    properties.charged = stack.charged;
    properties.broken = stack.isDamageable() && stack.damage >= stack.maxDamage() - 1;
    properties.damaged = stack.isDamaged();
    // FishingRodCast.get: a bobber out and this is the rod in the holding hand (FishingHookRenderer.getHoldingArm).
    if (fishing_ && stack.type().name == "fishing_rod" && offhand == (inventory_.item(inventory_.selected).type().name != "fishing_rod")) properties.fishingCast = true;
    if (usingItem_ && usedOffhand_ == offhand && useTicksLeft_ > 0) {
        const float elapsed = static_cast<float>(useDuration_ - useTicksLeft_) + static_cast<float>(partialTick_);
        properties.usingItem = true;
        properties.useDuration = elapsed;
        properties.useRemaining = static_cast<float>(useTicksLeft_) - static_cast<float>(partialTick_) + 1.0f;
        if (stack.type().name == "crossbow" && !stack.charged) {
            const int chargeTicks = projectiles::crossbowChargeTicks(enchantmentLevel(stack, "minecraft:quick_charge"));
            properties.crossbowPull = chargeTicks > 0 ? std::clamp(elapsed / static_cast<float>(chargeTicks), 0.0f, 1.0f) : 0.0f;
        }
    }
    return properties;
}

ItemUseState GameSession::itemUseState() const {
    ItemUseState state;
    if (!usingItem_ || useTicksLeft_ <= 0) return state;
    state.used = inventory_.item(usedSlot_);
    if (state.used.isEmpty()) return state;
    state.elapsed = static_cast<float>(useDuration_ - useTicksLeft_) + static_cast<float>(partialTick_);
    state.remaining = static_cast<float>(useTicksLeft_) - static_cast<float>(partialTick_) + 1.0f;
    if (state.used.type().name == "crossbow" && !state.used.charged) {
        const int chargeTicks = projectiles::crossbowChargeTicks(enchantmentLevel(state.used, "minecraft:quick_charge"));
        state.pull = chargeTicks > 0 ? std::clamp(state.elapsed / static_cast<float>(chargeTicks), 0.0f, 1.0f) : 0.0f;
    }
    return state;
}

// A bite is quiet or loud by chance with a pitch around 1, a sip is quiet with a pitch of 0.9 to 1. Crumbs fly from a bite.
void GameSession::emitUseEffects(const ItemType& type) {
    const bool drink = type.consumeAnimation == "drink";
    const float volume = drink ? 0.5f : (randomFloat() < 0.5f ? 0.5f : 1.0f);
    const float pitch = drink ? 0.9f + randomFloat() * 0.1f : 1.0f + (randomFloat() - randomFloat()) * 0.2f;
    playWorldSound(type.consumeSound, SoundSource::Players, volume, pitch);
    if (!drink) spawnEatingCrumbs(type, 5);
}

// LivingEntity.updatingUsingItem for the item that is used: a bite is heard every fourth tick once the first third of a meal is over; when
// the time is up it is eaten. A drawn bow or trident only counts its charge; a crossbow takes an arrow out of the inventory when its
// wind-up is over (CrossbowItem.onUseTick), and the use then ends with the bow loaded.
void GameSession::tickUsingItem() {
    if (!usingItem_) return;
    ItemStack& held = inventory_.item(usedSlot_);
    const bool letGo = !useHeld_ || dead_ || info_.gameType == 3 || (!usedOffhand_ && inventory_.selected != usedSlot_) || held.isEmpty();
    if (letGo) {
        releaseUsingItem();  // (a drawn bow shoots where it was: the game lets go of the use the same way)
        return;
    }
    const ItemType& type = held.type();
    if (useKindOf(type) == UseKind::None) {
        stopUsingItem();
        return;
    }
    if (useKindOf(type) == UseKind::Brush) {
        tickBrush(held);
        return;
    }
    // BundleItem.onUseTick: a stack at once, then after half a second one every other tick.
    if (useKindOf(type) == UseKind::Dump) {
        const int used = useDuration_ - useTicksLeft_;
        if (!remote_ && (used == 0 || (used >= 10 && used % 2 == 0))) {
            if (const ItemStack out = bundle::takeOne(held); !out.isEmpty()) {
                addStat("used/" + type.name);  // BundleItem.dropContent: Stats.ITEM_USED for the bundle each time something comes out of it
                dropFromPlayer(out);
                playWorldSound("item.bundle.drop_contents", SoundSource::Players, 0.8f, 0.8f + randomFloat() * 0.4f);
            }
        }
        if (--useTicksLeft_ <= 0 || held.contents.empty()) stopUsingItem();
        return;
    }
    if (type.consumable) {
        const int consumeTicks = static_cast<int>(held.consumeSeconds() * 20.0f);
        const int elapsed = consumeTicks - useTicksLeft_;
        if (elapsed > static_cast<int>(static_cast<float>(consumeTicks) * 0.21875f) && useTicksLeft_ % 4 == 0) emitUseEffects(type);
        if (--useTicksLeft_ > 0) return;
        if (remote_) {  // (on a server what was eaten is the server's to say)
            stopUsingItem();
            return;
        }
        completeUsingItem();
        return;
    }
    // A draw: the charge is useDuration_ - useTicksLeft_ (the hand pose reads the same number), and a crossbow winds itself up.
    if (type.name == "crossbow" && !held.charged && !remote_) {
        const int chargeTicks = projectiles::crossbowChargeTicks(arrowHooks(held).quickCharge);
        // CrossbowItem.onUseTick: the start sound is heard once the wind-up is a fifth done, the middle one at half. The tick that crosses
        // each mark plays it (the previous tick had not reached it), at volume 0.5 and pitch 1.
        const int elapsedTicks = useDuration_ - useTicksLeft_;
        const float percent = static_cast<float>(elapsedTicks) / static_cast<float>(chargeTicks);
        const float previous = static_cast<float>(elapsedTicks - 1) / static_cast<float>(chargeTicks);
        // quick_charge.json's crossbow_charging_sounds (the highest level's): its start is quick_charge_<level> and it has no mid sound, so a
        // charged crossbow with quick charge is silent at the half way mark. Without it, the defaults (CrossbowItem.DEFAULT_SOUNDS).
        const int quickCharge = arrowHooks(held).quickCharge;
        if (percent >= 0.2f && previous < 0.2f) {
            const std::string start = quickCharge > 0 ? "item.crossbow.quick_charge_" + std::to_string(std::min(quickCharge, 3)) : "item.crossbow.loading_start";
            playWorldSound(start, SoundSource::Players, 0.5f, 1.0f);
        }
        if (quickCharge == 0 && percent >= 0.5f && previous < 0.5f) playWorldSound("item.crossbow.loading_middle", SoundSource::Players, 0.5f, 1.0f);
        if (elapsedTicks >= chargeTicks && loadCrossbow(held)) {
            stopUsingItem();
            useHoldOff_ = true;  // the click that wound it does not also shoot it: the key is let go and pressed again
            useLatched_ = false;
            return;
        }
    }
    if (type.name.ends_with("_spear") && !remote_) tickSpearCharge(held);
    if (--useTicksLeft_ <= 0) releaseUsingItem();  // (a draw lasts 72000 ticks: this is the belt to that brace)
}

// KineticWeapon.damageEntities: a spear held out hurts what it is run into, by how fast the two close along the look. The numbers are
// each spear's kinetic_weapon component (26.3 items.json).
void GameSession::tickSpearCharge(ItemStack& spear) {
    struct Numbers {
        const char* name;
        int delay;
        double multiplier;
        int damageTicks, knockbackTicks;
        int dismountTicks;      // dismount_conditions.max_duration_ticks
        double dismountSpeed;   // dismount_conditions.min_speed (blocks a second along the look)
    };
    static constexpr Numbers kSpears[] = {{"wooden_spear", 15, 0.7, 300, 200, 100, 14.0},   {"stone_spear", 14, 0.82, 275, 180, 90, 13.0},
                                          {"copper_spear", 13, 0.82, 250, 165, 80, 12.0},   {"iron_spear", 12, 0.95, 225, 135, 50, 11.0},
                                          {"golden_spear", 14, 0.7, 275, 170, 70, 13.0},    {"diamond_spear", 10, 1.075, 200, 130, 60, 10.0},
                                          {"netherite_spear", 8, 1.2, 175, 110, 50, 9.0}};
    if (mobSim_ == nullptr || spear.isEmpty()) return;
    const Numbers* numbers = nullptr;
    for (const Numbers& n : kSpears) {
        if (spear.type().name == n.name) numbers = &n;
    }
    for (auto it = spearHit_.begin(); it != spearHit_.end();) {  // (the ten ticks before the same body can be met again)
        it = --it->second <= 0 ? spearHit_.erase(it) : std::next(it);
    }
    const int ticks = useDuration_ - useTicksLeft_ - (numbers != nullptr ? numbers->delay : 0);
    if (ticks < 0) spearStabbed_.clear();  // (a new charge: LivingEntity.recentKineticEnemies starts empty)
    if (numbers == nullptr || ticks < 0) return;
    const std::array<double, 3> look = Look{player_.yaw, player_.pitch}.forward();
    const std::array<double, 3> eye = player_.eyePosition(1.0);
    double distance = 0.0;
    const int id = mobSim_->pick(eye, look, std::min(4.5, target_ ? target_->distance : 4.5), &distance);
    if (id < 0 || spearHit_.count(id) != 0) return;
    const Mob* mob = mobSim_->find(id);
    if (mob == nullptr || mob->dead()) return;
    const std::array<double, 3> from = player_.position(0.0), to = player_.position(1.0);  // (the last tick's own movement)
    double speed = 0.0;
    for (int i = 0; i < 3; ++i) speed += look[i] * (to[i] - from[i]) * 20.0;  // blocks a second, along the look
    const double closing = std::max(0.0, speed - (look[0] * mob->vx + look[1] * mob->vy + look[2] * mob->vz) * 20.0);
    // KineticWeapon.damageEntities: each condition is its own test (Condition.test: the age, the attacker's speed, the relative speed).
    const bool damages = ticks <= numbers->damageTicks && closing >= 4.6;
    const bool knocks = ticks <= numbers->knockbackTicks && speed >= 5.1;
    const bool dismounts = ticks <= numbers->dismountTicks && speed >= numbers->dismountSpeed;
    if (!damages && !knocks && !dismounts) return;
    const std::string species = mob->species != nullptr ? mob->species->id : std::string();  // (read now: a hurt can change the mob list)
    const bool rides = mob->vehicle != 0;
    // (KineticWeapon.damageEntities: the player's base attack damage, 1, without the spear's own modifier; then the closing speed times its multiplier)
    float amount = 1.0f + static_cast<float>(std::floor(closing * numbers->multiplier));
    if (const EnchantmentRegistry* registry = enchantments(); registry != nullptr && !spear.enchantments.empty()) {
        amount += enchantmentAttackBonus(spear, mob->species != nullptr ? mob->species->id : std::string(), *registry);
    }
    spearHit_[id] = 10;
    const std::array<double, 3> where = {mob->x, mob->y, mob->z};
    // LivingEntity.stabAttack: the damage is dealt only when the damage condition passed. The knockback is its own 0.4 push (causeExtraKnockback)
    // and the player is slowed by it; the knockback condition alone gives that push without any damage.
    bool affected = false;
    if (damages) {
        // (the hurt's own knockback: LivingEntity.dealDefaultKnockback's 0.4, whether or not the knockback condition passed)
        if (mobSim_->hurt(id, amount, player_.x, player_.z, 0.4f, true)) {
            // The hit sound is the spear's material's: Item.Properties.spear gives a wooden spear SPEAR_WOOD_HIT, the others SPEAR_HIT.
            playWorldSound(spear.type().name == "wooden_spear" ? "item.spear_wood.hit" : "item.spear.hit", SoundSource::Players, 1.0f, 1.0f, &where);
            affected = true;
        }
    }
    if (knocks) {
        // causeExtraKnockback: LivingEntity.knockback(0.4, sin(yaw), -cos(yaw)), cut by the body's resistance; the player's own
        // horizontal speed is multiplied by 0.6 after it.
        const double yawRad = static_cast<double>(player_.yaw) * 0.017453292519943295;
        mobSim_->push(id, 0.4f * (1.0f - meleeKnockbackResistance(species)), std::sin(yawRad), -std::cos(yawRad));
        player_.vx *= 0.6;
        player_.vz *= 0.6;
        affected = true;
    }
    // LivingEntity.stabAttack: a dismount is a stop riding for a body that rides something (CANNOT_BE_DISMOUNTED_BY_ITEM_USAGE is not in Falcon's data).
    if (dismounts && rides) {
        if (Mob* rider = mobSim_->find(id); rider != nullptr) rider->vehicle = 0;
        affected = true;
    }
    if (!affected) return;
    spearStabbed_.insert(id);  // (KineticWeapon.damageEntities: SpearMobsTrigger with LivingEntity.stabbedEntities)
    if (!remote_) advancementEvent("spear_mobs", {}, {}, {}, {}, {}, {}, static_cast<int>(spearStabbed_.size()));
    wearTool(spear, 1);  // (weaponItem.hurtEnemy: the spear wears on every stab that counts)
}

// The last bite, the food (and the sound of it), the burp, and one of the stack is gone (a potion leaves its bottle, a stew its
// bowl); creative mode uses nothing up. What the food or the potion carries with it (the effects of its consumable component: a golden apple's regeneration and
// absorption, a pufferfish's poison) is applied here too.
void GameSession::completeUsingItem() {
    ItemStack& held = inventory_.item(usedSlot_);
    const ItemStack before = held;
    const ItemType& type = before.type();
    emitUseEffects(type);
    advancementEvent("consume_item", {}, type.name);
    addStat("used/" + type.name);  // Consumable.onConsume: Stats.ITEM_USED for the food or drink, next to the consume_item trigger
    if (const auto food = before.foodInfo()) {  // (the stack's food component, else its item's)
        playWorldSound(type.consumeSound, SoundSource::Neutral, 1.0f, 1.0f + (randomFloat() - randomFloat()) * 0.4f);
        vitals_.food = std::min(20, vitals_.food + food->nutrition);
        vitals_.saturation = std::clamp(vitals_.saturation + food->saturation, 0.0f, static_cast<float>(vitals_.food));
        playWorldSound("entity.player.burp", SoundSource::Players, 0.5f, 0.9f + randomFloat() * 0.1f);
    }
    consumeEffectsOf(type);
    // OminousBottleAmplifier.onConsume: Bad Omen for an hour and forty minutes, as strong as the bottle says.
    if (type.name == "ominous_bottle") {
        const std::string amplifier(componentValue(before.components, "ominous_bottle_amplifier"));
        addEffect("bad_omen", 120000, static_cast<int>(std::clamp(std::strtol(amplifier.c_str(), nullptr, 10), 0L, 4L)), true);
    }
    // SuspiciousStewEffects.onConsume: what the flower in the pot put in it.
    for (const std::string_view effect : compoundsOf(componentValue(before.components, "suspicious_stew_effects"))) {
        std::string_view id = compoundField(effect, "id");
        if (id.size() >= 2 && id.front() == '"') id = id.substr(1, id.size() - 2);
        if (id.starts_with("minecraft:")) id.remove_prefix(10);
        const std::string_view length = compoundField(effect, "duration");
        const int ticks = length.empty() ? 160 : static_cast<int>(std::strtol(std::string(length).c_str(), nullptr, 10));
        if (!id.empty() && ticks > 0) addEffect(std::string(id), ticks, 0, true);
    }
    // The other two on_consume_effects a drink has: milk is clear_all_effects, honey is remove_effects of poison.
    if (type.name == "milk_bucket") {
        while (!effects_.empty()) removeEffect(std::string(effects_.front().id));  // (a copy: the entry goes away)
    } else if (type.name == "honey_bottle") {
        removeEffect("poison");
    }
    // (the use_cooldown component: its seconds, for its group; a chorus fruit has one second in its data)
    if (before.useCooldownSeconds) startCooldown(before.cooldownKey(), static_cast<int>(*before.useCooldownSeconds * 20.0f));
    else if (type.name == "chorus_fruit") startCooldown(type.name, 20);
    // A potion carries its effects in the bottle rather than in the item's data (the potion_contents component): PotionContents.forEachEffect,
    // which is what a sip of a brewed potion applies — whatever its kind (a mundane one does nothing, it has no effects).
    const PotionContents potion = potionOfStack(before);
    if (!potion.isEmpty()) applyPotionEffects(potion);
    // A chorus fruit does not fill the player up so much as take them somewhere else: sixteen tries, each up to eight blocks away in
    // every direction, and the first place where the body fits (two blocks of room, ground within reach, chunks that are there) wins.
    if (!remote_ && type.name == "chorus_fruit" && teleportLikeChorusFruit()) {
        playWorldSound("item.chorus_fruit.teleport", SoundSource::Players, 1.0f, 0.9f + randomFloat() * 0.2f);
    }
    if (!creative()) {
        held.shrink(1);
        // (the stack's use_remainder component, else its item's own)
        std::optional<Item> remainder = before.useRemainderComponent;
        if (!remainder && !type.useRemainder.empty()) remainder = itemRegistry().find(type.useRemainder);
        if (held.isEmpty()) {
            held = remainder && *remainder != Item::Air ? ItemStack(*remainder, 1) : ItemStack();
        } else if (remainder && *remainder != Item::Air) {
            ItemStack left(*remainder, 1);
            inventory_.placeItemBack(left, [this](const ItemStack& s) { dropFromPlayer(s); });
        }
    }
    stopUsingItem();
}

// CompassItem.useOn: a compass clicked on a lodestone is bound to it, keeping the whole stack in creative (infinite materials) or
// when it holds one; with more, one compass is turned into the bound one and the rest stay plain.
void GameSession::useCompassOnLodestone(ItemStack& stack, int x, int y, int z) {
    playWorldSound("item.lodestone_compass.lock", SoundSource::Players, 1.0f, 1.0f);
    LodestoneTracker tracker;
    tracker.present = true;
    tracker.dimension = dimension_;
    tracker.x = x;
    tracker.y = y;
    tracker.z = z;
    if (creative() || stack.count == 1) {
        stack.lodestone = tracker;
        return;
    }
    ItemStack bound = stack.copyWithCount(1);  // (ItemStack.transmuteCopy: its name and components go with it)
    bound.lodestone = tracker;
    stack.shrink(1);
    inventory_.placeItemBack(std::move(bound), [this](const ItemStack& s) { dropFromPlayer(s); });
}

void GameSession::startCooldown(const std::string& item, int ticks) {
    if (ticks > 0) cooldowns_[item] = {ticks, ticks};
}

float GameSession::cooldownFraction(const ItemStack& stack) const {
    if (stack.isEmpty() || cooldowns_.empty()) return 0.0f;
    const auto it = cooldowns_.find(stack.cooldownKey());
    if (it == cooldowns_.end()) return 0.0f;
    return std::clamp((static_cast<float>(it->second.left) - static_cast<float>(partialTick_)) / static_cast<float>(it->second.total), 0.0f, 1.0f);
}

bool GameSession::teleportLikeChorusFruit() {
    const auto solid = [this](int x, int y, int z) { return registry_->state(renderer_.level().block(x, y, z)).has(kStateFullCollision); };
    for (int i = 0; i < 16; ++i) {
        const double tx = player_.x + (randomFloat() * 2.0 - 1.0) * 8.0;
        const double ty = player_.y + (randomFloat() * 2.0 - 1.0) * 8.0;
        const double tz = player_.z + (randomFloat() * 2.0 - 1.0) * 8.0;
        const int bx = static_cast<int>(std::floor(tx)), by = static_cast<int>(std::floor(ty)), bz = static_cast<int>(std::floor(tz));
        // Only into chunks that are already made, with room for the two blocks of the body and a block to stand on: a jump into the
        // End's void or into rock would be a way to die that the fruit is not supposed to offer.
        if (!renderer_.sectionReady(bx, by, bz) || !renderer_.sectionReady(bx, by + 1, bz)) continue;
        if (solid(bx, by, bz) || solid(bx, by + 1, bz) || !solid(bx, by - 1, bz)) continue;
        // TeleportRandomlyConsumeEffect: level event 2017 from where the player stood to where it is now (its directional particles), which
        // LevelEventHandler.singleBlockTeleportationParticles draws as 128 portal bits along the line between the two blocks, a block's jitter across it.
        const double fromX = std::floor(player_.x), fromY = std::floor(player_.y), fromZ = std::floor(player_.z);
        for (int particle = 0; particle < 128; ++particle) {
            const double along = static_cast<double>(randomFloat());  // (randomDistance, nextDouble)
            const float vx = (randomFloat() - 0.5f) * 0.2f, vy = (randomFloat() - 0.5f) * 0.2f, vz = (randomFloat() - 0.5f) * 0.2f;
            const double px = bx + (fromX - bx) * along + (static_cast<double>(randomFloat()) - 0.5) + 0.5;
            const double py = by + (fromY - by) * along + static_cast<double>(randomFloat()) - 0.5;
            const double pz = bz + (fromZ - bz) * along + (static_cast<double>(randomFloat()) - 0.5) + 0.5;
            particles_.spawnNamed("portal", px, py, pz, vx, vy, vz);
        }
        player_.setPosition(tx, ty, tz);
        player_.vx = player_.vy = player_.vz = 0.0;
        player_.fallDistance = 0.0;
        if (physics_) physics_->reset();
        return true;
    }
    return false;
}

}  // namespace falcon
