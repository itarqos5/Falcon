#include "falcon/game/game_session.hpp"
#include "game_session_internal.hpp"

#include "falcon/util/log.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
// GameSession: the fishing rod cast into a world of this computer. FishingRodItem.use throws a bobber out from the eye (the game's
// FishingHook); it flies, lands on water and floats there, the water it waits in decides whether the fishing loot table may roll its
// treasure, and after a wait of a hundred to six hundred ticks a fish bites (the bobber dips and splashes) for a moment that a right
// click reels in: what it gives comes from the game's own loot tables (gameplay/fishing and the fish, junk and treasure tables under
// it), with one to six experience points and a point of wear on the rod.

namespace falcon {

using namespace session;

namespace {

// The little box of the bobber, where the world is asked whether a block is in the way (a 0.25 block ball, a quarter either side).
constexpr double kBobberHalf = 0.125;

// FishingHook's pitch for the throw and the retrieve: 0.4 / (0.8 + random * 0.4), a low whirr (the sound itself is pitched 2.4 in
// sounds.json on top of it).
float bobberSoundPitch(float unit) { return 0.4f / (0.8f + unit * 0.4f); }

}  // namespace

// What the bobber asks of the world: the water it floats on, what stops it, and the game's own open-water rule for the block under it.
FishingLevel GameSession::fishingLevel() {
    FishingLevel level;
    const Level& world = renderer_.level();
    level.water = [&world](double x, double y, double z, double& top) {
        return boatWaterSurfaceAt(world, static_cast<int>(std::floor(x)), static_cast<int>(std::floor(y)), static_cast<int>(std::floor(z)), top);
    };
    level.blocked = [this, &world](double x, double y, double z) {
        const int bx = static_cast<int>(std::floor(x)), by = static_cast<int>(std::floor(y)), bz = static_cast<int>(std::floor(z));
        if (by < kMinY) return true;  // (the floor of the world)
        if (by >= kMaxY) return false;  // (nothing above it)
        const Block block = world.block(bx, by, bz);
        if (registry_->isAir(block) || FluidSimulator::waterAt(block).water) return false;  // water is what it floats in, not a wall
        const VoxelShape shape = collisionShapes().shape(block);
        if (shape.empty()) return false;
        return shape.intersects({x - kBobberHalf, y - kBobberHalf, z - kBobberHalf, x + kBobberHalf, y + kBobberHalf, z + kBobberHalf}, bx, by, bz);
    };
    level.openWater = [this, &world](int bx, int by, int bz) {
        // FishingHook.getOpenWaterTypeForBlock: plain air is above the water, a source with nothing in it is inside it, and anything
        // else (a waterlogged slab, a lily pad, the sea floor) is not open water.
        return fishing::isOpenWater(bx, by, bz, [this, &world](int x, int y, int z) {
            const Block block = world.block(x, y, z);
            if (registry_->isAir(block) || registry_->type(block).name == "lily_pad") return fishing::WaterCell::Air;
            const FluidSimulator::Water water = FluidSimulator::waterAt(block);
            if (!water.water || !water.source) return fishing::WaterCell::Water;
            return collisionShapes().shape(block).empty() ? fishing::WaterCell::OpenSource : fishing::WaterCell::Water;
        });
    };
    // The weather over the bobber: the wait for a fish is shorter in the rain and longer with a roof over it (FishingHook.catchingFish).
    level.rainsHere = [this](int x, int y, int z) { return rainsAt(x, y, z); };
    level.seeSky = [this](int x, int y, int z) {
        int sky = 15, block = 0;
        renderer_.lightAt(x, y, z, sky, block);
        return sky >= 15;
    };
    return level;
}

// FishingRodItem.use: with a bobber out, a right click reels it in; without one, it throws a bobber out from the eye at 0.6 blocks a
// tick (the FishingHook constructor), a little off true each way.
bool GameSession::useFishingRod(ItemStack& stack) {
    if (remote_ || stack.isEmpty() || stack.type().name != "fishing_rod") return false;
    if (fishing_) {
        reelInFishingRod(stack);
        return true;
    }
    const auto look = Look{player_.yaw, player_.pitch}.forward();
    const std::array<double, 3> eye = player_.eyePosition(partialTick_);
    LocalFishing cast;
    cast.bobber.dimension = dimension_;
    cast.bobber.x = player_.x + look[0] * fishing::kCastReach;
    cast.bobber.y = eye[1];
    cast.bobber.z = player_.z + look[2] * fishing::kCastReach;
    cast.bobber.xo = cast.bobber.x;
    cast.bobber.yo = cast.bobber.y;
    cast.bobber.zo = cast.bobber.z;
    // (the game jitters each axis of the throw by a triangle(0.5, 0.01): a tenth of a percent either way)
    cast.bobber.vx = look[0] * fishing::kCastSpeed + (static_cast<double>(randomFloat()) - 0.5) * 0.01;
    cast.bobber.vy = look[1] * fishing::kCastSpeed + (static_cast<double>(randomFloat()) - 0.5) * 0.01;
    cast.bobber.vz = look[2] * fishing::kCastSpeed + (static_cast<double>(randomFloat()) - 0.5) * 0.01;
    fishing_ = cast;
    playWorldSound("entity.fishing_bobber.throw", SoundSource::Neutral, 0.5f, bobberSoundPitch(randomFloat()));
    addStat("used/fishing_rod");  // FishingRodItem.use: Stats.ITEM_USED for a cast (a reel in does not count)
    falcon::log::line("cast a fishing bobber at %.2f %.2f %.2f\n", cast.bobber.x, cast.bobber.y, cast.bobber.z);
    return true;
}

// FishingHook.checkCollision / canHitEntity: a bobber in flight catches hold of the first body or item lying about that its path crosses.
void GameSession::hookWithBobber() {
    FishingBobber& hook = fishing_->bobber;
    if (hook.state != FishingBobber::State::Flying || hook.onGround || hook.dimension != dimension_) return;
    constexpr int kSamples = 8;
    for (int i = 1; i <= kSamples; ++i) {
        const double t = static_cast<double>(i) / kSamples;
        const double x = hook.x + hook.vx * t, y = hook.y + hook.vy * t, z = hook.z + hook.vz * t;
        const Aabb at{x - kBobberHalf - 0.3, y - kBobberHalf - 0.3, z - kBobberHalf - 0.3, x + kBobberHalf + 0.3, y + kBobberHalf + 0.3, z + kBobberHalf + 0.3};
        if (mobSim_) {
            for (const Mob& m : mobSim_->mobs()) {
                if (m.dead() || !at.intersects(m.box())) continue;
                fishing_->hookedMob = m.id;
                return;
            }
        }
        for (const ItemEntity& item : itemEntities_.items()) {
            if (!at.intersects(item.box())) continue;
            fishing_->hookedItem = item.id;
            return;
        }
    }
}

// FishingHook.tick while hooked in: the bobber rides four fifths up what it holds, and comes free when that is gone.
bool GameSession::followHooked() {
    if (fishing_->hookedMob < 0 && fishing_->hookedItem < 0) return false;
    FishingBobber& hook = fishing_->bobber;
    hook.xo = hook.x;
    hook.yo = hook.y;
    hook.zo = hook.z;
    hook.vx = hook.vy = hook.vz = 0.0;
    if (fishing_->hookedMob >= 0 && mobSim_) {
        if (const Mob* m = mobSim_->find(fishing_->hookedMob); m != nullptr && !m->dead()) {
            hook.x = m->x;
            hook.y = m->y + static_cast<double>(m->height) * 0.8;
            hook.z = m->z;
            return true;
        }
    }
    for (const ItemEntity& item : itemEntities_.items()) {
        if (item.id != fishing_->hookedItem) continue;
        hook.x = item.x;
        hook.y = item.y + ItemEntity::kSize * 0.8;
        hook.z = item.z;
        return true;
    }
    fishing_->hookedMob = fishing_->hookedItem = -1;
    return false;
}

// FishingHook.retrieve: the bobber is gone. A fish that was biting is rolled from the game's fishing table (the open-water flag picks
// whether the treasure entries are in the draw at all), each thing it gives is thrown from the bobber at the player, and each one pays
// one to six experience points; the rod wears a point (two when a bobber was lifted off the ground, none otherwise).
void GameSession::reelInFishingRod(ItemStack& stack) {
    if (!fishing_) return;
    const FishingBobber hook = fishing_->bobber;
    const int hookedMob = fishing_->hookedMob, hookedItem = fishing_->hookedItem;
    fishing_.reset();
    int wear = 0;
    if (hookedMob >= 0 || hookedItem >= 0) {  // FishingHook.pullEntity: what is held is drawn a tenth of the way to the player
        const double dx = (player_.x - hook.x) * 0.1, dy = (player_.y - hook.y) * 0.1, dz = (player_.z - hook.z) * 0.1;
        if (Mob* m = hookedMob >= 0 && mobSim_ ? mobSim_->find(hookedMob) : nullptr) {
            m->vx += dx;
            m->vy += dy;
            m->vz += dz;
            wear = 5;
        }
        for (ItemEntity& item : itemEntities_.items()) {
            if (item.id != hookedItem) continue;
            item.vx += dx;
            item.vy += dy;
            item.vz += dz;
            wear = 3;
        }
    } else if (hook.biting()) {
        std::vector<ItemStack> caught;
        // Luck of the Sea (the data's fishing_luck_bonus, a level of luck a level of it): FishingHook.retrieve adds it to the loot's own
        // luck, which is what weighs the table's junk, fish and treasure entries by their quality.
        float luck = lootLuck();
        if (!stack.enchantments.empty()) {
            if (const EnchantmentRegistry* registry = enchantments()) luck += enchantmentEffectValue(stack, "fishing_luck_bonus", *registry);
        }
        if (loot_) loot_->setEnchantments(enchantments());
        if (loot_) caught = loot_->roll("gameplay/fishing", rng_, luck, hook.openWater, stack);
        const double dx = player_.x - hook.x, dy = player_.y - hook.y, dz = player_.z - hook.z;
        const double lift = std::sqrt(std::sqrt(dx * dx + dy * dy + dz * dz)) * 0.08;  // (the game's arc towards the player)
        for (const ItemStack& item : caught) {
            itemEntities_.spawn(item, hook.x, hook.y, hook.z, dx * 0.1, dy * 0.1 + lift, dz * 0.1, 10, randomFloat() * 6.2831855f);
            addExperience(fishing::nextInt(rng_, fishing::kMinCatchExperience, fishing::kMaxCatchExperience));
            falcon::log::line("caught %s x%d (%s water)\n", item.type().name.c_str(), item.count, hook.openWater ? "open" : "not open");
        }
        for (const ItemStack& item : caught) {
            const std::string& n = item.type().name;
            if (n == "cod" || n == "salmon" || n == "pufferfish" || n == "tropical_fish") addStat("custom/fish_caught");  // (the #fishes tag)
        }
        if (caught.empty()) falcon::log::line("caught nothing: the fishing table rolled no entry\n");
        wear = 1;
        for (const ItemStack& item : caught) advancementEvent("fishing_rod_hooked", {}, item.type().name);
    } else if (hook.onGround) {
        wear = 2;  // (the game's own: a bobber reeled in off the ground wears the rod twice)
    } else {
        falcon::log::line("reeled in the bobber with nothing biting\n");
    }
    playWorldSound("entity.fishing_bobber.retrieve", SoundSource::Neutral, 1.0f, bobberSoundPitch(randomFloat()));
    if (!creative() && wear > 0 && !stack.isEmpty() && stack.isDamageable()) {
        // FishingRodItem.use: hurtAndBreak(wear), so unbreaking takes its share of the points first.
        int points = 0;
        for (int i = 0; i < wear; ++i) points += wearSkipped(stack) ? 0 : 1;
        stack.damage += points;
        if (stack.damage >= stack.maxDamage()) {  // worn out: it breaks, with its sound
            breakItem(stack.type());  // worn out
            stack = ItemStack();
        }
    }
}

// One game tick of the bobber. It ends as FishingHook.shouldStopFishing ends one: the player put the rod away, died, went to another
// dimension, or left the bobber more than 32 blocks behind.
void GameSession::tickFishing() {
    if (!fishing_) return;
    const ItemStack& main = inventory_.selectedItem();
    const ItemStack& off = inventory_.offhand();
    const bool holding = (!main.isEmpty() && main.type().name == "fishing_rod") || (!off.isEmpty() && off.type().name == "fishing_rod");
    FishingBobber& hook = fishing_->bobber;
    const double dx = hook.x - player_.x, dy = hook.y - player_.y, dz = hook.z - player_.z;
    if (dead_ || !holding || hook.dimension != dimension_ ||
        dx * dx + dy * dy + dz * dz > static_cast<double>(fishing::kMaxDistance) * static_cast<double>(fishing::kMaxDistance)) {
        fishing_.reset();
        return;
    }
    // Lure (the data's fishing_time_reduction, five seconds a level): what the rod takes off the wait the bobber rolls for its next fish.
    const ItemStack& rod = !main.isEmpty() && main.type().name == "fishing_rod" ? main : off;
    float lureReduction = 0.0f;
    if (!rod.isEmpty() && !rod.enchantments.empty()) {
        if (const EnchantmentRegistry* registry = enchantments()) lureReduction = enchantmentEffectValue(rod, "fishing_time_reduction", *registry);
    }
    hook.timeReductionTicks = static_cast<int>(std::lround(lureReduction * 20.0f));
    hook.wake.clear();
    if (followHooked()) return;
    hookWithBobber();
    if (followHooked()) return;
    const bool bit = hook.tick(fishingLevel(), rng_);
    for (const auto& w : hook.wake) particles_.spawnNamed(w.name, w.x, w.y, w.z, w.vx, w.vy, w.vz);  // (the wake of FishingHook.catchingFish)
    if (bit) {  // the bite: the dip and the splash
        const std::array<double, 3> at = {hook.x, hook.y, hook.z};
        playWorldSound("entity.fishing_bobber.splash", SoundSource::Neutral, 0.25f, 1.0f + (randomFloat() - randomFloat()) * 0.4f, &at);
        falcon::log::line("a fish is biting the bobber at %.2f %.2f %.2f (%s water)\n", hook.x, hook.y, hook.z, hook.openWater ? "open" : "not open");
    }
    if (!fishing_->announced && (hook.floating() || hook.onGround)) {  // (a test aid says where the cast came down)
        fishing_->announced = true;
        falcon::log::line("the fishing bobber landed %s at %.2f %.2f %.2f\n", hook.floating() ? "on water" : "on the ground", hook.x, hook.y, hook.z);
    }
    // FALCON_TEST_FISHING: a bite a second after the bobber lands and a bite that lasts five seconds, instead of a wait of up to half a
    // minute and a window of one or two (a test aid, as FALCON_TEST_MOBS is: a scripted capture cannot reel in at the right moment).
    static const bool testBite = std::getenv("FALCON_TEST_FISHING") != nullptr;
    if (testBite) {
        if (hook.lureTicks > 2) hook.lureTicks = 2;
        if (hook.approachTicks > 2) hook.approachTicks = 2;
        if (hook.biteTicks > 0) hook.biteTicks = 100;
    }
    if (hook.wornOut()) {  // left lying on the ground a minute: the game discards it
        fishing_.reset();
        falcon::log::line("the fishing bobber was left on the ground too long\n");
    }
}

// The bobber and the line from the rod to it, drawn with the entities (the game draws the hook as a quarter-block ball, white above and
// red below, and the line as a thin white strand that sags between the rod's tip and the bobber).
void GameSession::renderFishingRod(const Camera& cam) {
    if (remote_ || !mobs_ || !fishing_) return;
    const FishingBobber& hook = fishing_->bobber;
    const std::array<double, 3> camPos = {cam.x, cam.y, cam.z};
    const int cx = chunkOf(static_cast<int>(std::floor(hook.x)));
    const int cz = chunkOf(static_cast<int>(std::floor(hook.z)));
    if (!renderer_.isChunkVisible(cx, cz)) return;
    const double t = partialTick_;
    std::array<double, 3> middle = {hook.xo + (hook.x - hook.xo) * t, hook.yo + (hook.y - hook.yo) * t, hook.zo + (hook.z - hook.zo) * t};
    if (hook.biting()) middle[1] -= 0.1;  // (the dip the renderer gives a biting bobber)
    int sky = 15, block = 0;
    renderer_.lightAtWithCarried(static_cast<int>(std::floor(middle[0])), static_cast<int>(std::floor(middle[1])), static_cast<int>(std::floor(middle[2])), sky, block);
    const std::array<float, 3> light = entityLightColor(sky, block, effectiveGamma());
    // Where the line hangs from: the tip of the rod in the hand that cast it (to the right of a right-handed player), a little below the eyes.
    const std::array<double, 3> eye = player_.eyePosition(t);
    const auto look = Look{player_.yaw, player_.pitch}.forward();
    const double yaw = static_cast<double>(player_.yaw) * 0.017453292519943295;
    const double side = services_.options.mainHandRight ? 1.0 : -1.0;
    const std::array<double, 3> tip = {eye[0] + look[0] * 0.55 - std::cos(yaw) * 0.3 * side, eye[1] + look[1] * 0.55 - 0.2,
                                       eye[2] + look[2] * 0.55 + std::sin(yaw) * 0.3 * side};
    mobs_->renderFishingHook(renderer_.viewProjection(), camPos, middle, tip, light);
}

}  // namespace falcon
