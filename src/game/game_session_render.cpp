#include "falcon/render/banner_art.hpp"
#include "falcon/game/game_session.hpp"
#include "game_session_internal.hpp"

#include "falcon/game/block_placement.hpp"
#include "falcon/world/block_outlines.hpp"
#include "falcon/game/creative_tabs.hpp"
#include "falcon/game/item_names.hpp"
#include "falcon/game/item_render.hpp"
#include "falcon/game/menu_background.hpp"
#include "falcon/version.hpp"
#include "falcon/platform/memory.hpp"
#include "falcon/util/text_util.hpp"
#include "falcon/world/powder_snow.hpp"
#include "falcon/world/recipes.hpp"
#include "falcon/render/item_icons.hpp"
#include "falcon/world/water_fog.hpp"
#include "falcon/world/projectile_rules.hpp"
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

#include <GLFW/glfw3.h>

// GameSession: drawing the world, the HUD, the debug screen and the loading screen.

namespace falcon {

// Illusioner.getIllusionOffsets: the four images' offsets at a partial tick, eased from where they moved from to where they moved to over the move's three ticks.
namespace {
std::array<std::array<double, 3>, 4> illusionOffsets(const Mob& m, float partial) {
    if (m.illusionTicks <= 0) return m.illusionTo;
    const double scale = std::pow((static_cast<double>(m.illusionTicks) - partial) / 3.0, 0.25);
    std::array<std::array<double, 3>, 4> out{};
    for (std::size_t i = 0; i < 4; ++i) {
        for (std::size_t c = 0; c < 3; ++c) out[i][c] = m.illusionTo[i][c] * (1.0 - scale) + m.illusionFrom[i][c] * scale;
    }
    return out;
}
}  // namespace

// The entity frustum cull for this frame. Every entity gets a conservative bounding sphere (larger than the model, its armour and anything it
// holds) centred on the pose the frame draws it at; the spheres are tested on the culling worker while the frame thread submits the terrain,
// and the result is taken back in finishEntityCull before the entities are drawn. A sphere wholly outside the view frustum cannot put a
// pixel on the screen, so skipping it leaves the picture the same. The same checks run on the frame thread when the worker is off.
void GameSession::beginEntityCull(const Matrix4f& viewProj, const std::array<double, 3>& camPos) {
    if (entityCullPending_) {
        entityCullWorker_.wait();
        entityCullPending_ = false;
    }
    entityCullSpheres_.clear();
    entityCullFlags_.clear();
    entityCullProjectileBegin_ = 0;
    entityCullRemoteBegin_ = 0;
    if (!ready_) return;
    static const bool enabled = std::getenv("FALCON_NO_ENTITY_CULL") == nullptr;
    if (!enabled) return;
    const auto add = [&](double x, double y, double z, float radius) {
        entityCullSpheres_.push_back({static_cast<float>(x - camPos[0]), static_cast<float>(y - camPos[1]), static_cast<float>(z - camPos[2]), radius});
    };
    const double t = std::clamp(partialTick_, 0.0, 1.0);
    if (mobSim_ && mobs_ && !remote_) {
        for (const Mob& m : mobSim_->mobs()) {
            add(m.xo + (m.x - m.xo) * t, m.yo + (m.y - m.yo) * t + static_cast<double>(m.height) * 0.5, m.zo + (m.z - m.zo) * t, std::max(m.width, m.height) + 2.0f);
        }
        entityCullProjectileBegin_ = entityCullSpheres_.size();
        for (const Projectile& p : mobSim_->projectiles()) add(p.xo + (p.x - p.xo) * t, p.yo + (p.y - p.yo) * t + 0.3, p.zo + (p.z - p.zo) * t, 2.0f);
    } else if (remote_) {
        for (const auto& [id, p] : remote_->players()) {
            (void)id;
            add(p.xo + (p.x - p.xo) * t, p.yo + (p.y - p.yo) * t + 1.0, p.zo + (p.z - p.zo) * t, 5.0f);  // (item frames, paintings, players and mobs are all in the same list; a painting is up to four blocks square)
        }
    }
    if (entityCullSpheres_.empty()) return;
    entityCullFlags_.assign(entityCullSpheres_.size(), 1);
    const Frustum frustum = pushedOutFrustum(extractFrustum(viewProj), 0.0f);
    static const bool async = std::getenv("FALCON_NO_ASYNC_CULL") == nullptr;
    if (async && entityCullWorker_.start([this, frustum] { runEntityCull(frustum); })) {
        entityCullPending_ = true;
    } else {
        runEntityCull(frustum);
    }
}

void GameSession::runEntityCull(const Frustum& frustum) {
    for (std::size_t i = 0; i < entityCullSpheres_.size() && i < entityCullFlags_.size(); ++i) {
        const EntityCullSphere& s = entityCullSpheres_[i];
        entityCullFlags_[i] = frustumContainsSphere(frustum, s.x, s.y, s.z, s.r) ? 1 : 0;
    }
}

void GameSession::finishEntityCull() {
    if (!entityCullPending_) return;
    entityCullWorker_.wait();
    entityCullPending_ = false;
}

bool GameSession::entityCullAllows(std::size_t index) const {
    return index >= entityCullFlags_.size() || entityCullFlags_[index] != 0;
}

// The mobs of a singleplayer world and what they shoot, drawn from where they were a tick ago to where they are.
void GameSession::renderLocalMobs(const std::array<double, 3>& camPos) {
    if (!mobSim_ || !mobs_ || remote_) return;
    const float partial = static_cast<float>(partialTick_);
    const auto wrap = [](float d) {
        d = std::fmod(d, 360.0f);
        if (d >= 180.0f) d -= 360.0f;
        if (d < -180.0f) d += 360.0f;
        return d;
    };
    const Matrix4f viewProj = renderer_.viewProjection();
    const double maxDist = static_cast<double>(renderDistance()) * 16.0;
    const double maxDistSq = maxDist * maxDist;
    const auto envFog = renderer_.envFog();
    const float fogEnd = static_cast<float>(renderDistance()) * 16.0f;
    // The game fogs everything by the camera and not by what is being drawn (FogRenderer.setupFog is once a frame): a mob fades into
    // the sky's horizon at the render distance, or into the water's colour when the player's eyes are under water, wherever the mob
    // itself stands. Painting the fog black and the range as the dimension's fog left every mob out at the horizon black.
    const std::array<float, 3> mobFogColor = renderer_.fogColor();
    const std::array<float, 2> mobFogRange = renderer_.fogRange(fogEnd);
    const std::vector<Mob>& mobList = mobSim_->mobs();
    for (std::size_t mobIndex = 0; mobIndex < mobList.size(); ++mobIndex) {
        const Mob& m = mobList[mobIndex];
        if (!entityCullAllows(mobIndex)) continue;
        const bool dragon = (m.species->traits & kMobDragon) != 0;
        if ((m.dead() && m.deathTime >= (dragon ? 200 : 20)) || !MobRenderer::supports(m.species->id)) continue;  // (a mob's fall is a second; the dragon dies over ten)
        const int cx = chunkOf(static_cast<int>(std::floor(m.x)));
        const int cz = chunkOf(static_cast<int>(std::floor(m.z)));
        if (!renderer_.isChunkVisible(cx, cz)) continue;
        const double dx = m.x - camPos[0], dz = m.z - camPos[2];
        if (dx * dx + dz * dz > maxDistSq) continue;
        // Entity.isInvisible: the invisibility effect. An invisible mob has no shadow (EntityRenderer.submit: !state.isInvisible).
        bool invisible = false;
        for (const Mob::Effect& effect : m.effects) {
            if (effect.id == "invisibility") invisible = true;
        }
        MobPose pose;
        pose.invisible = invisible;
        pose.invisibleToViewer = invisible && hiddenFromViewer("");  // (a mob is on no team here: only a spectator sees it)
        pose.position = {m.xo + (m.x - m.xo) * partialTick_, m.yo + (m.y - m.yo) * partialTick_, m.zo + (m.z - m.zo) * partialTick_};
        if (services_.options.entityShadows && !invisible) renderer_.addEntityShadow(pose.position[0], pose.position[1], pose.position[2], 0.45);
        // Enderman.getRenderOffset (EndermanRenderer): an angry enderman shakes a little in x and z every frame, a Gaussian of 0.02 times its scale.
        // The renderer's own generator, not the game's: a picture must not change what the world does.
        if (std::string_view(m.species->id) == "enderman" && m.target != 0) {
            static std::mt19937 shakeRandom{std::random_device{}()};
            std::normal_distribution<double> unit(0.0, 1.0);
            const double d = 0.02 * static_cast<double>(m.renderScale());
            pose.position[0] += unit(shakeRandom) * d;
            pose.position[2] += unit(shakeRandom) * d;
        }
        pose.bodyYaw = m.yawo + wrap(m.yaw - m.yawo) * partial;
        pose.headYaw = m.headYaw;
        pose.headPitch = m.headPitch;
        // LivingEntityRenderer.extractRenderState: a mob named Dinnerbone or Grumm is turned upside down, and its head's turns are negated with it.
        if (m.customName == "Dinnerbone" || m.customName == "Grumm") {
            pose.upsideDown = true;
            pose.headYaw = -pose.headYaw;
            pose.headPitch = -pose.headPitch;
        }
        pose.walkPosition = m.limbPos - m.limbSpeed * (1.0f - partial);
        pose.walkSpeed = std::min(1.0f, m.limbSpeedO + (m.limbSpeed - m.limbSpeedO) * partial);
        pose.ageTicks = static_cast<double>(m.age) + partialTick_;
        // An animal that has not grown up is drawn at half the size, from the game's own baby model and picture; a shorn sheep has no fleece and a
        // dyed one's is its dye (AgeableMob's scale, Sheep's color).
        pose.baby = m.baby();
        pose.scale = m.renderScale();
        // A villager's variant is its biome type (1..7, set where it first stands), not a different base picture.
        const bool villagerKind = std::string_view(m.species->id) == "villager" || std::string_view(m.species->id) == "zombie_villager";
        // A copper golem's picture is its weathering stage (CopperGolemOxidationLevels: copper, exposed, weathered, oxidized).
        pose.variant = villagerKind ? 0 : std::string_view(m.species->id) == "copper_golem" ? m.copperStage : m.variant;
        pose.toast = std::string_view(m.species->id) == "rabbit" && m.customName == "Toast";  // (RabbitRenderer: a rabbit named Toast has its own picture)
        if (std::string_view(m.species->id) == "mannequin") mannequinSkin(m, pose);
        if (std::string_view(m.species->id) == "cushion") pose.bodyYaw += 180.0f;  // (its model is turned the other way about from a living one's)
        if (villagerKind) {
            static constexpr std::array<const char*, 8> kTypes = {"plains", "desert", "jungle", "plains", "savanna", "snow", "swamp", "taiga"};
            pose.villagerType = kTypes[static_cast<std::size_t>(std::clamp(m.variant, 0, 7))];
            if (m.trader) {
                pose.profession = m.trader->profession;
                pose.professionLevel = m.trader->level;
            }
        }
        pose.aggressive = m.target != 0 && !m.dead();
        pose.angry = m.angry > 0 && !m.dead();
        pose.carrying = m.carried != Block::Air || (std::string_view(m.species->id) == "copper_golem" && !m.equipment[kMobHand].isEmpty());
        pose.creepy = m.target != 0 && std::string_view(m.species->id) == "enderman";  // Enderman.isCreepy: it has a target
        for (const Mob::Effect& effect : m.effects) {  // Entity.isCurrentlyGlowing: the glowing effect (a potion, or a spectral arrow's hit) draws the outline
            if (effect.id == "glowing") pose.glowing = true;
        }
        // A zombie villager being cured shivers (ZombieVillager.isConverting: Mob.conversion counts its cure down). A strider that is not over lava
        // shivers from the cold too (StriderRenderer.isShaking: isSuffocating, which is the cold picture's condition). Any body that is fully frozen
        // shivers (LivingEntityRenderer.isShaking: isFullyFrozen), but a skeleton's picture only shivers while it turns to a stray (AbstractSkeletonRenderer).
        const std::string_view shakingKind = m.species->id;
        const bool skeletonKind = shakingKind == "skeleton" || shakingKind == "stray" || shakingKind == "bogged" || shakingKind == "parched" || shakingKind == "wither_skeleton";
        // A zombie or a husk held under water shivers once its drowning has begun (AbstractZombieRenderer.isShaking: isConverting, which the
        // ConversionTracker sets after 600 ticks of water, for the 300 that make it a drowned zombie). Mob.conversion counts those ticks.
        const bool drowningShake = (shakingKind == "zombie" || shakingKind == "husk") && m.conversion >= 600;
        pose.shaking = (shakingKind == "zombie_villager" && m.conversion > 0) || (shakingKind == "strider" && m.mount.cold) || drowningShake ||
                       (!skeletonKind && powdersnow::frozen(m.freezeTime));
        pose.dancing = m.dancing && std::string_view(m.species->id) == "allay";  // Allay.isDancing: a jukebox it hears is playing
        pose.healthFraction = m.health / std::max(1.0f, m.healthValue());
        pose.casting = pose.aggressive && std::string_view(m.species->id) == "evoker" && (m.stateTicks > 240 || m.shootCooldown > 60);  // (the summon, or fangs just cast)
        pose.tamed = m.tamed || m.mount.cold;  // (a cold strider has a picture of its own, as a tamed wolf does)
        pose.sheared = m.sheared;
        pose.saddled = m.mount.saddled;
        pose.coat = coatPicture(m.species->id, m.mount.variant);
        pose.markings = markingsPicture(m.species->id, m.mount.variant);
        pose.ridden = m.mount.ridden;
        // The body slot's picture: a horse's armour by its material, a wolf armour by its equippable asset (armadillo_scute), a llama's carpet by its dye.
        const std::string wornName = m.mount.bodyArmor.isEmpty() ? std::string() : m.mount.bodyArmor.type().name;
        std::string bodyPicture = horseArmorMaterial(wornName);
        if (wornName == "wolf_armor") bodyPicture = "armadillo_scute";
        else if (bodyPicture.empty()) bodyPicture = nautilusArmorMaterial(wornName);  // (a nautilus armour's picture folder: nautilus_body)
        if (bodyPicture.empty()) bodyPicture = llamaCarpetMaterial(wornName);
        if (bodyPicture.empty() && wornName.ends_with("_harness")) bodyPicture = wornName;  // (a happy ghast's harness: its picture is named for the item)
        pose.bodyArmor = bodyPicture;
        if (wornName == "wolf_armor") pose.armorCracks = wolfArmorCracks(m.mount.bodyArmor.damage, m.mount.bodyArmor.maxDamage());  // (WolfArmorLayer.maybeRenderCracks)
        // RopesLayer: a happy ghast in a harness, with something on a lead to it (the lead is the mob's leashed flag here).
        pose.ghastRopes = m.leashed && !m.mount.bodyArmor.isEmpty() && std::string_view(m.species->id) == "happy_ghast";
        // A sheep named jeb_ cycles through the dyes (SheepRenderState.isJebSheep), and its undercoat is drawn whatever its colour (SheepWoolUndercoatLayer).
        const bool jebSheep = m.customName == "jeb_";
        const int dye = std::clamp(m.woolColor, 0, static_cast<int>(kAnimalDyes.size()) - 1);
        pose.woolColor = sheepWoolTint(dye, jebSheep, pose.ageTicks);
        pose.woolUndercoat = jebSheep || dye != kSheepWoolWhite;
        pose.collarColor = kAnimalDyes[static_cast<std::size_t>(std::clamp(m.collarColor, 0, static_cast<int>(kAnimalDyes.size()) - 1))].color;
        // What it wears: the item's name per armour slot, head first (the renderer draws them as the mob model's own armour layers).
        for (std::size_t piece = 0; piece < 4; ++piece) {
            const ItemStack& armor = m.equipment[static_cast<std::size_t>(kMobHead) + piece];
            pose.armor[piece] = armor.isEmpty() ? std::string() : armor.type().name;
            pose.armorTint[piece] = armor.isEmpty() ? -1 : armor.tintColor;  // (dyed leather: its dye, HumanoidArmorLayer)
            pose.armorTrim[piece] = armor.isEmpty() ? std::string() : ItemIcons::armorTrimKey(armor);  // (HumanoidArmorLayer: the trim over the piece)
            pose.armorGlint[piece] = !armor.isEmpty() && (!armor.enchantments.empty() || armor.type().glint);  // (ItemStack.hasFoil: enchanted, or a glint override)
        }
        pose.glintStrength = static_cast<float>(services_.options.glintStrength);
        pose.glintSpeed = services_.options.glintSpeed;
        pose.hurt = m.hurtTime > 0 || (m.dead() && !dragon) ? (static_cast<float>(m.hurtTime) - partial) / 10.0f : 0.0f;
        if (m.dead() && !dragon) pose.hurt = 1.0f;
        if (std::string_view(m.species->id) == "wolf") {  // Wolf.getShakeAnim, and getWetShade (a wet wolf's body goes grey, down to 0.75 at the start of a shake)
            pose.shakeAnim = m.shakeAnimO + (m.shakeAnim - m.shakeAnimO) * partial;
            pose.wetShade = m.wolfWet ? std::min(0.75f + pose.shakeAnim / 2.0f * 0.25f, 1.0f) : 1.0f;
            // Wolf.getHeadRollAngle: the interest lerped over the partial tick, times 0.15 pi
            pose.headRoll = (m.interestedAngleO + (m.interestedAngle - m.interestedAngleO) * partial) * 0.15f * 3.14159265f;
        }
        if (std::string_view(m.species->id) == "warden") {  // Warden.getTendrilAnimation / getHeartAnimation: lerped over the partial tick, out of 10
            pose.tendril = (static_cast<float>(m.tendrilOld) + (static_cast<float>(m.tendril) - static_cast<float>(m.tendrilOld)) * partial) / 10.0f;
            pose.heart = (static_cast<float>(m.heartOld) + (static_cast<float>(m.heart) - static_cast<float>(m.heartOld)) * partial) / 10.0f;
        }
        pose.death = m.dead() ? static_cast<float>(m.deathTime) + partial + 1.0f : 0.0f;
        pose.action = m.action;
        pose.animStart = m.animStart;
        pose.swimming = m.inWater;
        pose.flapTime = m.oFlapTime + (m.flapTime - m.oFlapTime) * partial;
        pose.crystalHidesBase = m.crystalHidesBase;
        if (dragon && m.dragonState) {
            pose.flight = &m.dragonState->history;
            pose.flightPartial = m.dead() ? 0.0f : partial;
            pose.dragonSitting = dragonSits(m.dragonPhase);
            pose.dragonLanding = m.dragonPhase == kDragonLanding || m.dragonPhase == kDragonTakeoff;
            const double eggY = static_cast<double>(exitPortalY_ >= 0 ? exitPortalY_ + 4 : 68) + 0.5;
            const double ex = 0.5 - m.x, ey = eggY - m.y, ez = 0.5 - m.z;
            pose.eggDistanceSq = ex * ex + ey * ey + ez * ez;
            pose.dragonDeathTime = m.dead() && m.deathTime > 0 ? static_cast<float>(m.deathTime) + partial : 0.0f;
        }
        pose.chickenFlap = m.oFlap + (m.flap - m.oFlap) * partial;
        pose.chickenFlapSpeed = m.oFlapSpeed + (m.flapSpeed - m.oFlapSpeed) * partial;
        pose.eatTick = m.eatAnimTick;
        pose.eatPartial = partial;
        pose.entityId = m.id;
        pose.onGround = m.onGround;
        pose.sitting = m.sitting;
        pose.lieDown = m.lieDownO + (m.lieDown - m.lieDownO) * partial;  // Cat.getLieDownAmount: Mth.lerp(partial, last tick, this tick)
        pose.lieDownTail = m.lieDownTailO + (m.lieDownTail - m.lieDownTailO) * partial;
        pose.relaxOne = m.relaxOneO + (m.relaxOne - m.relaxOneO) * partial;
        pose.charged = m.charged;
        // Ghast.isCharging: the fireball's wind-up, which the goal sets while its charge is past 10 ticks (Falcon's shootCooldown counts it).
        pose.shooting = std::string_view(m.species->id) == "ghast" && m.shootCooldown > 10 && !m.dead();
        // Creaking.isActive (its eyes glow): set once a player looks at it close by and kept while one stays near. Falcon's hunting state
        // (a player in range and in sight) stands in for it; the game's activation and flicker while torn down are not modelled.
        pose.eyesGlowing = std::string_view(m.species->id) == "creaking" && m.target != 0 && !m.dead();
        // Villager SleepInBed: a villager that has come to its bed (within a block of its middle) lies on it, turned by the way the bed faces
        // (LivingEntityRenderer.sleepDirectionToRotation, the same mapping as the player's bed).
        if (std::string_view(m.species->id) == "villager" && m.bed[1] >= 0 && !m.dead()) {
            const double bedX = m.bed[0] + 0.5 - m.x, bedZ = m.bed[2] + 0.5 - m.z;
            if (bedX * bedX + bedZ * bedZ < 1.0) {
                const std::string facing(registry_->get(renderer_.level().block(m.bed[0], m.bed[1], m.bed[2]), "facing"));
                const int headX = facing == "east" ? 1 : facing == "west" ? -1 : 0;
                const int headZ = facing == "south" ? 1 : facing == "north" ? -1 : 0;
                if (headX != 0 || headZ != 0) {
                    pose.sleeping = true;
                    pose.bedStepX = headX;
                    pose.bedStepZ = headZ;
                    pose.sleepYaw = headZ > 0 ? 90.0f : headX < 0 ? 0.0f : headZ < 0 ? 270.0f : 180.0f;
                }
            }
        }
        pose.swell = m.fuse > 0 ? (static_cast<float>(m.fuse) + (m.fuseDir > 0 ? partial : -partial)) / 28.0f : 0.0f;
        int sky = 15, block = 0;
        renderer_.lightAtWithCarried(static_cast<int>(std::floor(pose.position[0])), static_cast<int>(std::floor(pose.position[1] + 1.0)), static_cast<int>(std::floor(pose.position[2])), sky, block);
        pose.light = entityLightColor(sky, block, effectiveGamma());
        pose.skyLight = sky;
        pose.blockLight = block;
        const ItemStack& held = m.equipment[kMobHand];
        // A fox or a panda holds its item in its mouth (FoxHeldItemLayer, PandaHoldsItemLayer), not in a hand: it is not swung or drawn in a hand. A
        // panda's eating moves that item (Panda.isEating).
        const bool mouth = std::string_view(m.species->id) == "fox" || std::string_view(m.species->id) == "panda";
        pose.eating = m.pandaEat > 0;
        pose.mainHand = held.isEmpty() || mouth ? std::string() : held.type().name;
        pose.flowerOffered = m.offerFlowerTick > 0;
        // IllusionerRenderer.submit: an invisible illusioner is drawn as its four mirror images, each at its offset (eased over the move) with a small bob, and
        // each carries what the illusioner holds. The illusioner's own item shows only while it is casting or attacking (its ItemInHandLayer override).
        const bool illusions = invisible && std::string_view(m.species->id) == "illusioner";
        const bool showsHeld = !illusions || pose.aggressive || pose.casting;
        const auto offsets = illusions ? illusionOffsets(m, partial) : std::array<std::array<double, 3>, 4>{};
        for (int image = 0; image < (illusions ? 4 : 1); ++image) {
            MobPose drawn = pose;
            if (illusions) {
                const std::size_t k = static_cast<std::size_t>(image);
                const double age = pose.ageTicks;
                drawn.position[0] += offsets[k][0] + std::cos(image + age * 0.5) * 0.025;
                drawn.position[1] += offsets[k][1] + std::cos(image + age * 0.75) * 0.0125;
                drawn.position[2] += offsets[k][2] + std::cos(image + age * 0.7) * 0.025;
            }
            MobHands mobHands;
            mobs_->render(viewProj, camPos, m.species->id, drawn, mobFogColor, mobFogRange, envFog, &mobHands);
            if (m.carried != Block::Air) hand_.renderCarriedBlock(renderer_, viewProj, m.carried, mobHands.carried, sky, block);
            if (showsHeld && mobHands.valid && !held.isEmpty() && !mouth) hand_.renderItemInHand(renderer_, viewProj, held, mobHands.right, false, sky, block);  // (ItemInHandLayer)
            if (mouth && mobHands.mouthValid && !held.isEmpty()) hand_.renderItemAt(renderer_, viewProj, held, mobHands.mouth, sky, block);  // (FoxHeldItemLayer)
            if (mobHands.flowerValid) {  // (IronGolemFlowerLayer: the poppy's block)
                if (const auto poppy = blockRegistry().find("poppy")) hand_.renderCarriedBlock(renderer_, viewProj, *poppy, mobHands.flower, sky, block);
            }
        }
        // A mob that is on fire wears the game's flames (EntityRenderDispatcher draws them for every entity that is burning, whatever set it alight: the sun, lava or a blow).
        if (m.burn > 0 && !m.dead()) {
            mobs_->renderFlame(viewProj, camPos, pose.position, m.width, m.height, static_cast<long long>(playerAgeTicks_ + partialTick_), mobFogColor, mobFogRange, envFog);
        }
    }
    std::vector<ItemEntity> fireballs;  // (a fireball is drawn as the item of the fire charge, a sprite: the game has a model of its own)
    const std::vector<Projectile>& projectileList = mobSim_->projectiles();
    for (std::size_t projectileIndex = 0; projectileIndex < projectileList.size(); ++projectileIndex) {
        const Projectile& p = projectileList[projectileIndex];
        if (!entityCullAllows(entityCullProjectileBegin_ + projectileIndex)) continue;
        const int cx = chunkOf(static_cast<int>(std::floor(p.x)));
        const int cz = chunkOf(static_cast<int>(std::floor(p.z)));
        if (!renderer_.isChunkVisible(cx, cz)) continue;
        const double dx = p.x - camPos[0], dz = p.z - camPos[2];
        if (dx * dx + dz * dz > maxDistSq) continue;
        if (p.kind == Projectile::Kind::Arrow) {
            MobPose pose;
            pose.position = {p.xo + (p.x - p.xo) * partialTick_, p.yo + (p.y - p.yo) * partialTick_, p.zo + (p.z - p.zo) * partialTick_};
            const std::array<double, 3> way = p.stuck > 0 ? p.flight : std::array<double, 3>{p.vx, p.vy, p.vz};  // (in a block, as it struck)
            const double horizontal = std::sqrt(way[0] * way[0] + way[2] * way[2]);
            pose.bodyYaw = static_cast<float>(std::atan2(way[0], way[2]) * 180.0 / 3.14159265358979);
            pose.headPitch = static_cast<float>(std::atan2(way[1], horizontal) * 180.0 / 3.14159265358979);
            int sky = 15, block = 0;
            renderer_.lightAtWithCarried(static_cast<int>(std::floor(pose.position[0])), static_cast<int>(std::floor(pose.position[1])), static_cast<int>(std::floor(pose.position[2])), sky, block);
            pose.light = entityLightColor(sky, block, effectiveGamma());
            mobs_->render(viewProj, camPos, p.spectral ? "spectral_arrow" : "arrow", pose, mobFogColor, mobFogRange, envFog);
        } else if (p.kind == Projectile::Kind::ShulkerBullet || p.kind == Projectile::Kind::WitherSkull) {
            MobPose pose;
            pose.bodyYaw = static_cast<float>(std::atan2(-p.vx, p.vz) * 180.0 / 3.14159265358979);
            pose.position = {p.xo + (p.x - p.xo) * partialTick_, p.yo + (p.y - p.yo) * partialTick_, p.zo + (p.z - p.zo) * partialTick_};
            pose.ageTicks = static_cast<double>(p.age) + partialTick_;
            pose.light = entityLightColor(15, 15, effectiveGamma());
            mobs_->render(viewProj, camPos, p.kind == Projectile::Kind::WitherSkull ? "wither_skull" : "shulker_bullet", pose, mobFogColor, mobFogRange, envFog);
        } else if (p.kind == Projectile::Kind::Fangs) {  // an evoker's fang, standing where it was raised (it does not move)
            MobPose pose;
            pose.position = {p.x, p.y, p.z};
            int sky = 15, block = 0;
            renderer_.lightAtWithCarried(static_cast<int>(std::floor(p.x)), static_cast<int>(std::floor(p.y + 0.5)), static_cast<int>(std::floor(p.z)), sky, block);
            pose.light = entityLightColor(sky, block, effectiveGamma());
            if (p.age < p.warmup + 20) mobs_->render(viewProj, camPos, "evoker_fangs", pose, mobFogColor, mobFogRange, envFog);
        } else if (p.kind == Projectile::Kind::Spit) {  // LlamaSpitRenderer: turned to its flight as an arrow is, and lifted a little
            MobPose pose;
            pose.position = {p.xo + (p.x - p.xo) * partialTick_, p.yo + (p.y - p.yo) * partialTick_, p.zo + (p.z - p.zo) * partialTick_};
            const double horizontal = std::sqrt(p.vx * p.vx + p.vz * p.vz);
            pose.bodyYaw = static_cast<float>(std::atan2(p.vx, p.vz) * 180.0 / 3.14159265358979);
            pose.headPitch = static_cast<float>(std::atan2(p.vy, horizontal) * 180.0 / 3.14159265358979);
            int sky = 15, block = 0;
            renderer_.lightAtWithCarried(static_cast<int>(std::floor(pose.position[0])), static_cast<int>(std::floor(pose.position[1])), static_cast<int>(std::floor(pose.position[2])), sky, block);
            pose.light = entityLightColor(sky, block, effectiveGamma());
            mobs_->render(viewProj, camPos, "llama_spit", pose, mobFogColor, mobFogRange, envFog);
        } else {  // (the spit's own picture is drawn above)
            const auto charge = itemRegistry().find(p.kind == Projectile::Kind::DragonFireball ? "dragon_breath" : p.kind == Projectile::Kind::WindCharge ? "wind_charge" : p.kind == Projectile::Kind::Snowball ? "snowball" : p.kind == Projectile::Kind::Potion ? "splash_potion" : p.kind == Projectile::Kind::Trident ? "trident" : "fire_charge");
            if (!charge) continue;
            ItemEntity e;
            e.stack = ItemStack(*charge, 1);
            e.x = p.x;
            e.y = p.y - 0.12;
            e.z = p.z;
            e.xo = p.xo;
            e.yo = p.yo - 0.12;
            e.zo = p.zo;
            e.age = p.age;
            e.pickupDelay = ItemEntity::kNeverPickUp;
            fireballs.push_back(std::move(e));
        }
    }
    if (!fireballs.empty()) hand_.renderGroundItems(renderer_, viewProj, camPos, fireballs, partialTick_);
    renderDragonBeams(camPos);
}

void GameSession::renderWorld(int framebufferWidth, int framebufferHeight) {
    const Camera cam = camera();
    if (framebufferWidth > 0 && framebufferHeight > 0) lastAspect_ = static_cast<float>(framebufferWidth) / static_cast<float>(framebufferHeight);
    // What the player is doing with the item in their hand, for every icon the GUI draws this frame: the game's own GUI hands
    // the local player to the item model resolver for each item it draws, so a bow drawn on the hotbar (or in a container's
    // slots, or a raised shield) is the same picture here as in the hand.
    itemIcons_.setUseState(itemUseState());
    itemIcons_.setGlint(services_.options.glintSpeed, services_.options.glintStrength);
    if (ready_) {  // start culling the entities and particles on the workers while the terrain is prepared and drawn
        const float aspect = framebufferWidth > 0 && framebufferHeight > 0 ? static_cast<float>(framebufferWidth) / static_cast<float>(framebufferHeight) : lastAspect_;
        const float farPlane = renderer_.sharedFarPlane(renderer_.drawRadius(renderDistance()), cam.y);
        const float nearPlane = cam.y > 256.0 ? std::clamp(farPlane / 4096.0f, 0.05f, 0.25f) : 0.05f;
        const Matrix4f frameViewProj = falcon::perspective(cam.fov, aspect, nearPlane, farPlane) * cameraView(cam);
        const std::array<double, 3> frameCamPos = {cam.x, cam.y, cam.z};
        beginEntityCull(frameViewProj, frameCamPos);
        particles_.beginFrame(frameViewProj, frameCamPos, static_cast<float>(partialTick_));
    }
    // A torch (or any light-giving block) in the hand lights the blocks round the player while it is held.
    // (the main hand or the offhand: either one lights the way)
    const int carried = ready_ && info_.gameType != 3 ? std::max(carriedLightLevel(inventory_.selectedItem()), carriedLightLevel(inventory_.offhand())) : 0;
    renderer_.setCarriedLight(static_cast<int>(std::floor(cam.x)), static_cast<int>(std::floor(cam.y)), static_cast<int>(std::floor(cam.z)), carried);
    // Under water the sky is gone and the world fades into the biome's water fog (see water_fog.hpp).
    const bool eyesInWater = ready_ && player_.isUnderWater();
    if (eyesInWater) {
        const std::string_view biome = activeGenerator() ? activeGenerator()->biomeNameAt(static_cast<int>(std::floor(cam.x)), static_cast<int>(std::floor(cam.y)), static_cast<int>(std::floor(cam.z)))
                                                  : std::string_view();
        const WaterFog& fog = waterFogs_.forBiome(biome);
        const float vision = waterVision(waterVisionTicks_, true);
        std::array<float, 3> color = underwaterFogColor(fog.color, vision);
        for (float& c : color) c *= fogBrightness(cam);
        renderer_.setUnderwater(true, color, kWaterFogStart, underwaterFogEnd(fog.endFactor, vision));
    } else {
        // LavaFogEnvironment and PowderedSnowFogEnvironment: with the eyes inside, nothing but their own fog, a block or two deep.
        const int ex = static_cast<int>(std::floor(cam.x)), ey = static_cast<int>(std::floor(cam.y)), ez = static_cast<int>(std::floor(cam.z));
        std::string_view inside;
        if (ready_) {
            const Block at = renderer_.level().block(ex, ey, ez);
            inside = registry_->type(at).name;
            if (inside == "lava" && registry_->type(renderer_.level().block(ex, ey + 1, ez)).name != "lava") {
                const int level = registry_->state(at).fluidLevel;
                if (cam.y - ey > (level >= 8 ? 1.0 : (8 - level) / 9.0)) inside = {};  // (above its surface)
            }
        }
        if (inside == "lava" || inside == "powder_snow") {
            const bool lava = inside == "lava";
            const std::array<float, 3> color = lava ? std::array<float, 3>{0.6f, 0.098f, 0.0f} : std::array<float, 3>{0.624f, 0.733f, 0.784f};
            float start = lava ? 0.25f : 0.0f, end = lava ? 1.0f : 2.0f;
            if (info_.gameType == 3) {
                start = -8.0f;
                end = static_cast<float>(renderDistance()) * 8.0f;
            } else if (lava && hasEffect("fire_resistance")) {
                start = 0.0f;
                end = 5.0f;
            }
            renderer_.setUnderwater(true, color, start, end);
        } else {
            renderer_.setUnderwater(false);
        }
    }
    // The sky of the time of day (a tick and the part of it that has passed, while the clock runs), with the weather over it: a storm dims it
    // and a bolt turns it white for the ticks of its flash.
    const double skyTime = static_cast<double>(dayTime_) + (timeFrozen_ || timePaused_ || !gameRuleOn("advance_time") ? 0.0 : partialTick_ * timeRate_);
    daycycle::Sky skyNow = dimension_ != 0 ? dimensionSky(cam) : timeline_ ? timeline_->sky(skyTime) : daycycle::sky(skyTime);
    if (dimension_ == 0) weather::applyToSky(skyNow, weather_);
    applyAtmosphere(skyNow, cam);
    // The fog of the dimension, and the one blindness and darkness pull in to a few blocks (FogRenderer.setupFog gives blindness a fog from 5 blocks out; darkness
    // is close behind it). Whichever ends first is the one the world fades into, so this is set as the dimension's own fog.
    float fogStart = dimension_ == 1 ? 10.0f : 1.0e9f, fogEnd = dimension_ == 1 ? 96.0f : 2.0e9f;
    if (dimension_ == 0) {
        // The atmosphere's own fog, 0 to 1024 blocks, which rain draws in (AtmosphericFogEnvironment.setupFog). Not over the LODs, which it would swallow.
        const int x = static_cast<int>(std::floor(cam.x)), y = static_cast<int>(std::floor(cam.y)), z = static_cast<int>(std::floor(cam.z));
        const auto now = std::chrono::steady_clock::now();
        const float ticks = std::min(20.0f, std::chrono::duration<float>(now - rainFogAt_).count() * 20.0f);
        rainFogAt_ = now;
        // (the game reads the sky light at the camera; here: nothing overhead)
        bool open = ready_;
        for (int up = 1; open && weather_.rainLevel > 0.0f && up <= 32; ++up) open = registry_->isAir(renderer_.level().block(x, y + up, z));
        const float target = open ? weather_.rainLevel * (precipitationAt(x, y, z) == weather::Precipitation::None ? 0.5f : 1.0f) : 0.0f;
        rainFog_ += (target - rainFog_) * std::min(1.0f, ticks * 0.2f);
        if (!services_.options.lodsEnabled) {
            fogStart = -160.0f * rainFog_;
            fogEnd = 1024.0f - 256.0f * rainFog_;
        }
    } else if (dimension_ == 2 && mobSim_ != nullptr && !services_.options.lodsEnabled) {
        // The dragon's boss bar makes the world foggy while the fight is on (BossEvent.shouldCreateWorldFog); not with LODs, which it would hide.
        for (const Mob& m : mobSim_->mobs()) {
            if (!m.dead() && std::string_view(m.species->id) == "ender_dragon") {
                fogStart = 10.0f;
                fogEnd = 96.0f;
            }
        }
    }
    // BossHealthOverlay.shouldCreateWorldFog (AtmosphericFogEnvironment.setupFog): a boss bar with the fog flag clamps the fog to 10 and 96 blocks. Not with
    // LODs, as the dragon's fog above (which this covers too, on a server).
    if (overlays_.bossBars().anyCreateFog() && !services_.options.lodsEnabled) {
        fogStart = std::min(fogStart, 10.0f);
        fogEnd = std::min(fogEnd, 96.0f);
    }
    if (hasEffect("blindness")) {
        fogStart = 1.0f;
        fogEnd = 5.0f;
    } else if (hasEffect("darkness")) {  // DarknessFogEnvironment: out to 15 blocks, from three quarters of that
        fogStart = 15.0f * 0.75f;
        fogEnd = 15.0f;
    }
    renderer_.setEnvironmentFog(fogStart, fogEnd);
    renderer_.setSky(skyNow);
    if (remote_) renderer_.setFlatWorld(remote_->flatWorld());
    renderer_.setGameTime(skyTime);
    renderer_.setLevelGameTime(static_cast<double>(gameTime_));
    {
        // The clock's needle (ItemIcons): the sun's turn, from the sky the daylight detectors read (0 at noon), and the dimension.
        const daycycle::Sky over = timeline_ ? timeline_->sky(static_cast<double>(dayTime_)) : daycycle::sky(static_cast<double>(dayTime_));
        double angle = std::atan2(-static_cast<double>(over.sunDir[0]), static_cast<double>(over.sunDir[1]));
        if (angle < 0.0) angle += 6.283185307179586;
        ItemIcons::setWorldContext(gameTime_, static_cast<float>(angle / 6.283185307179586), dimension_);
    }
    renderer_.setSkyElements(services_.options.skyEnabled, services_.options.sunEnabled, services_.options.moonEnabled, services_.options.starsEnabled);
    // (the Nether and the End have no sky to hang clouds in: the game draws them only under an open Overworld sky)
    renderer_.setClouds(dimension_ == 0 && services_.options.cloudStatus != CloudStatus::Off, services_.options.cloudStatus == CloudStatus::Fancy, services_.options.cloudRange);
    // The rain (or the snow, where the biome under the camera is below the snow line): as strong as the level the weather has eased to, and none at all
    // where the biome has no precipitation (a desert is dry while it rains elsewhere: Level.getPrecipitationAt decides per place).
    const weather::Precipitation falling = precipitationAt(static_cast<int>(std::floor(cam.x)), static_cast<int>(std::floor(cam.y)), static_cast<int>(std::floor(cam.z)));
    renderer_.setWeather(falling == weather::Precipitation::None ? 0.0f : weather_.rainLevel, falling == weather::Precipitation::Snow, services_.options.weatherRadius);
    renderer_.setBlockTextureMipmaps(services_.options.mipmapLevels);
    renderer_.setChunkFade(services_.options.chunkSectionFadeInTime);
    setEntitySkyLight(skyNow.skyLightFactor, skyNow.skyLightColor, skyNow.ambient);
    // The one fog of this frame: the water's when the eyes are under water, otherwise the sky's horizon out to the render distance.
    // The hand and the body of a third-person view fade into it like the world does (renderLocalMobs takes the same fog).
    const std::array<float, 3> cameraFogColor = renderer_.fogColor();
    const std::array<float, 2> cameraFogRange = renderer_.fogRange(static_cast<float>(renderDistance()) * 16.0f);
    hand_.setFog(cameraFogColor, cameraFogRange, renderer_.envFog());
    // The pack whose gbuffers_entities program draws the mobs and the body seen from outside (null
    // until one is loaded; the renderers fall back to their own shader).
    if (mobs_) mobs_->setPack(renderer_.iris());
    if (perspective_ != 0 || remote_) ensurePlayerBody();  // (F5 and the players of a server: made when first looked at)
    if (body_) body_->setPack(renderer_.iris());
    // With a pack that draws the world, the hand goes in with the opaque things, before the deferred passes, as Iris draws it: drawn after
    // them it was missing from depthtex1, and the pack's later passes took it for glass or water and drew the world through it.
    const bool handWithWorld = renderer_.iris() != nullptr && renderer_.iris()->geometryActive();
    const auto drawHand = [&] {
        if (ready_ && perspective_ == 0 && !hudHidden_ && info_.gameType != 3 && !usingSpyglass_ && !dead_) {  // the hand (F1 hides it, and spectators have none; spyglass view hides hand; a dead player has none either)
            HandFrame frame;
            frame.width = framebufferWidth;
            frame.height = framebufferHeight;
            frame.partialTick = partialTick_;
            frame.yaw = viewYaw();
            frame.pitch = player_.pitch;
            frame.player = {player_.x, player_.y, player_.z};
            frame.spawn = worldSpawn_;  // (a compass with no lodestone points at the world's spawn, not at the player's bed: CompassAngleState)
            frame.lastDeath = lastDeath_;
            frame.dimension = dimension_;
            frame.rightHanded = services_.options.mainHandRight;
            frame.underwater = eyesInWater;
            frame.sleeve = services_.options.modelParts[frame.rightHanded ? 3 : 2];  // right_sleeve, left_sleeve
            frame.brightness = effectiveGamma();
            frame.preserveDepth = services_.shaderActive && services_.shaderActive();
            renderer_.lightAt(static_cast<int>(std::floor(cam.x)), static_cast<int>(std::floor(cam.y)), static_cast<int>(std::floor(cam.z)), frame.sky, frame.block);
            frame.block = std::max(frame.block, carried);  // the hand holding the torch is lit by it
            if (cam.bobX != 0.0f || cam.bobY != 0.0f || cam.bobRollDegrees != 0.0f || cam.bobPitchDegrees != 0.0f) {
                frame.bob = bobTransform(cam.bobX, cam.bobY, cam.bobRollDegrees, cam.bobPitchDegrees);
            }
            // A filled map is drawn as the map itself in the hand, not as the flat parchment its item model is (ItemInHandRenderer
            // takes a stack carrying a map_id out of the item's own model): the picture the world has filled in, which
            // GameSession::mapTexture already keeps for the frame and the cartography window.
            const ItemStack& mapHeld = inventory_.selectedItem();
            const ItemStack& mapOff = inventory_.offhand();
            if (!mapHeld.isEmpty() && mapHeld.type().name == "filled_map" && mapHeld.mapId >= 0) frame.mapMain = mapTexture(mapHeld.mapId);
            if (!mapOff.isEmpty() && mapOff.type().name == "filled_map" && mapOff.mapId >= 0) frame.mapOff = mapTexture(mapOff.mapId);
            if (usingItem_ && useDuration_ > 0) {
                frame.useDuration = useDuration_;
                frame.useRemaining = static_cast<float>(useTicksLeft_) - static_cast<float>(partialTick_) + 1.0f;
                frame.useOffhand = usedOffhand_;
            }
            // FishingHookRenderer.getHoldingArm: the rod in the main hand is the holding one, else the off hand's.
            if (fishing_) {
                frame.fishingOut = true;
                frame.fishingOffhand = inventory_.selectedItem().type().name != "fishing_rod";
            }
            // The hand is at the camera, so fog never reaches it: it fades into the same colour and span as the world anyway, as the
            // game's own shader fog does, rather than into black.
            frame.fogRange = cameraFogRange;
            frame.fogColor = cameraFogColor;
            frame.envFog = renderer_.envFog();
            hand_.render(renderer_, frame);
        }
    };
    // The game draws the entities after the solid and cutout terrain and before the translucent terrain: water then blends over a mob
    // that is in it instead of the mob being painted on top of the water (and through it, from outside).
    const auto drawEntities = [&] {
        if (!ready_) return;
        finishEntityCull();
        const std::array<double, 3> camPos = {cam.x, cam.y, cam.z};
        hand_.renderGroundItems(renderer_, renderer_.viewProjection(), camPos, itemEntities_.items(), partialTick_, pickups_);
        renderChestLids(camPos);
        if (mobs_ != nullptr) mobs_->renderExperienceOrbs(renderer_.viewProjection(), camPos, xpOrbs_.orbs(), partialTick_, cameraFogColor, cameraFogRange, renderer_.envFog());
        renderRemotePlayers(camPos);
        renderLocalMobs(camPos);
        if (services_.options.entityShadows && info_.gameType != 3) {
            const auto feet = player_.position(partialTick_);
            renderer_.addEntityShadow(feet[0], feet[1], feet[2], 0.45);
        }
        renderLocalBoats(camPos);
        renderLocalMinecarts(camPos);
        renderLocalHangings(camPos);
        renderLocalStands(camPos);
        renderCampfireFood(camPos);
        renderBrushedItems(camPos);  // the item of each brushed block, coming out of the face it was brushed from
        renderShelfItems(camPos);  // the items on the shelves of this world, on the front of each
        // VaultRenderer: the item a vault shows turns above its cage (translate 0.5, 0.4, 0.5 and a turn about Y), drawn as one copy of the item on the
        // ground. VaultBlockEntity.Client.tick turns it ten degrees a tick, and the frame's partial tick is read between two of them (rotLerp).
        if (!remote_ && storages_.size() != 0) {
            const Matrix4f viewProj = renderer_.viewProjection();
            for (const auto& [pos, storage] : storages_.all()) {
                if (storage->kind != StorageKind::Vault || storage->vault.display.isEmpty()) continue;
                if (!renderer_.isChunkVisible(chunkOf(pos[0]), chunkOf(pos[2]))) continue;
                const double dx = pos[0] + 0.5 - camPos[0], dy = pos[1] + 0.5 - camPos[1], dz = pos[2] + 0.5 - camPos[2];
                if (dx * dx + dy * dy + dz * dz > 64.0 * 64.0) continue;  // (BlockEntityRenderer.getViewDistance)
                const double spin = std::fmod((static_cast<double>(gameTime_) + partialTick_) * 10.0, 360.0);
                const double radians = spin * 3.14159265358979323846 / 180.0;
                const double c = std::cos(radians), s = std::sin(radians);
                const double px = pos[0] + 0.5 - camPos[0], py = pos[1] + 0.4 - camPos[1], pz = pos[2] + 0.5 - camPos[2];
                // The place, column-major: the turn about Y (as HandRenderer's rotY) and then the move to the item's place.
                const std::array<double, 16> place{c, 0.0, -s, 0.0, 0.0, 1.0, 0.0, 0.0, s, 0.0, c, 0.0, px, py, pz, 1.0};
                int sky = 15, blockLight = 0;
                renderer_.lightAtWithCarried(pos[0], pos[1], pos[2], sky, blockLight);
                hand_.renderItemAt(renderer_, viewProj, storage->vault.display, place, sky, blockLight);
            }
        }
        renderSpawnerMobs(camPos);  // (the mob of each spawner, turning in its block)
        renderWorldBorder(camPos);
        renderLeads(camPos);
        renderLecternBooks(camPos);  // the book lying open on each lectern of this world, drawn the way LecternRenderer does

        renderFishingRod(cam);
        renderPotions(camPos);
        renderTestMobs(camPos);
        renderSigns(camPos);
        renderDisplays(camPos);  // the block, item and text displays, and the entities a mod spawned
        renderModEntities(camPos);  // the entities a mod summoned, which the world moves: a block, an item or the mod's own boxes
        // (a pack can turn the beams off in shaders.properties: "beacon=off")
        if (renderer_.iris() == nullptr || renderer_.iris()->packSwitch("beacon")) renderBeaconBeams(camPos);  // the columns of light of the beacons of this world, under the terrain drawn after them
        renderGatewayBeams(camPos);  // the beams of the End's gateways while they spawn or are dark
        if (physics_) hand_.renderBlockEntities(renderer_, renderer_.viewProjection(), physics_->fallingBlocks(), physics_->primedTnt(), camPos, partialTick_);
        renderMovingBlocks(camPos);  // the blocks pistons are sliding (PistonHeadRenderer)
        std::vector<HandRenderer::BellSwing> swinging;  // the bells being rung: their body leans in the block entity pass (BellRenderer)
        for (const BellRing& bell : bells_) {
            if (bell.shaking) swinging.push_back({bell.x, bell.y, bell.z, bell.face, bell.ticks});
        }
        if (!hand_.bannerArt) {
            hand_.bannerArt = [this](int x, int y, int z, const std::string& block) {
                const BlockStorage* storage = storages_.find({x, y, z});
                if (storage == nullptr || storage->kind != StorageKind::Banner || storage->banner.empty()) return std::string();
                // (a wall banner is the same design as the standing one it is the item of)
                std::string item = block;
                if (const std::size_t wall = item.find("_wall_banner"); wall != std::string::npos) item.erase(wall, 5);
                return banner_art::pathFor(item, storage->banner);
            };
        }
        hand_.renderWorldBlockEntities(renderer_, renderer_.viewProjection(), camPos, partialTick_, openStoragePos_ ? &*openStoragePos_ : nullptr, cam.look.yaw, cam.look.pitch, &swinging);
        if (perspective_ != 0 && body_ && info_.gameType != 3) {  // F5: the player seen from outside
            const float t = static_cast<float>(partialTick_);
            const auto wrap = [](float degrees) {
                float d = std::fmod(degrees, 360.0f);
                if (d >= 180.0f) d -= 360.0f;
                if (d < -180.0f) d += 360.0f;
                return d;
            };
            BodyPose pose;
            pose.position = player_.position(partialTick_);
            // On a boat the body faces the way the boat does (AbstractBoat.clampRotation sets the rider's body yaw to the boat's), and only the
            // head turns with the look.
            const LocalBoat* riding = ridingLocalBoat() ? localBoat(ridingBoatId_) : nullptr;
            pose.bodyYaw = riding != nullptr ? riding->yawo + wrap(riding->body.yaw - riding->yawo) * t : bodyYawOld_ + wrap(bodyYaw_ - bodyYawOld_) * t;
            if (const Mob* mount = ridingMobId_ >= 0 && mobSim_ ? mobSim_->find(ridingMobId_) : nullptr; mount != nullptr) {
                pose.bodyYaw = mount->yawo + wrap(mount->yaw - mount->yawo) * t;
            }
            pose.headYaw = wrap(viewYaw() - pose.bodyYaw);
            pose.headPitch = player_.pitch;
            pose.walkPosition = walkPosition_ - walkSpeed_ * (1.0f - t);
            pose.walkSpeed = std::min(1.0f, walkSpeedOld_ + (walkSpeed_ - walkSpeedOld_) * t);
            pose.attackProgress = hand_.swingProgress(partialTick_, hand_.swingOffHand());
            pose.swingOffHand = hand_.swingOffHand();
            pose.crouching = player_.sneaking;
            pose.autoSpin = spinTicks_ > 0;  // LivingEntity.isAutoSpinAttack: a riptide spin is on (spinTicks_ counts it down)
            if (sleeping_) {  // laid out along the bed, turned by the way it faces (LivingEntityRenderer.sleepDirectionToRotation)
                int dx = 0, dz = 0;
                float facingYaw = 0.0f;
                if (bedFacing(registry_->get(renderer_.level().block(sleepBed_[0], sleepBed_[1], sleepBed_[2]), "facing"), dx, dz, facingYaw)) {
                    pose.sleeping = pose.hasBed = true;
                    pose.crouching = false;
                    pose.sleepYaw = dz > 0 ? 90.0f : dx < 0 ? 0.0f : dz < 0 ? 270.0f : 180.0f;
                    pose.bedStepX = dx;
                    pose.bedStepZ = dz;
                    pose.headYaw = pose.headPitch = 0.0f;
                }
            }
            // Entity.isInvisible and Entity.isInvisibleTo: no body for an invisible player (its armour and what it holds are still drawn), and a
            // spectator or a teammate who sees friendly invisibles sees the body translucent.
            pose.invisible = hasEffect("invisibility");
            pose.invisibleToViewer = pose.invisible && hiddenFromViewer(services_.playerName);
            pose.glowing = hasEffect("glowing");  // Entity.isCurrentlyGlowing: the outline
            pose.riding = ridingLocalBoat() || ridingLocalMinecart() || ridingMobId_ >= 0;  // (sitting on the boat or in the cart: the legs go forward)
            pose.ageTicks = playerAgeTicks_ + partialTick_;
            pose.parts = services_.options.modelParts;
            if (const char* skin = std::getenv("FALCON_BODY_SKIN")) pose.skin = std::atoi(skin);  // (tests: one of the default skins, 0-17)
            if (!localSkinHash_.empty()) {  // the account's own skin
                if (const auto texture = skinTextures_.find(localSkinHash_); texture != skinTextures_.end()) {
                    pose.customSkin = texture->second.get();
                    pose.customSlim = skinSlim_[localSkinHash_];
                }
            }
            pose.swimAmount = swimAmountOld_ + (swimAmount_ - swimAmountOld_) * t;
            pose.visuallySwimming = player_.isVisuallySwimming();
            if (player_.fallFlying) poseGliding(pose, static_cast<float>(player_.fallFlyTicks) + t, player_.yaw, player_.pitch, player_.vx, player_.vy, player_.vz);
            pose.cape = capeFor(localCapeHash_);
            if (pose.cape != nullptr) {
                const float flown = static_cast<float>(player_.fallFlyTicks) + t;
                const CapeAngles angles = capeAngles(cloak_, t, player_.xo, player_.x, player_.yo, player_.y, player_.zo, player_.z, bodyYawOld_, bodyYaw_, player_.fallFlying ? std::clamp(flown * flown / 100.0f, 0.0f, 1.0f) : 0.0f);
                pose.capeFlap = angles.flap;
                pose.capeLean = angles.lean;
                pose.capeLean2 = angles.lean2;
            }
            pose.elytra = !inventory_.item(Inventory::kChest).isEmpty() && inventory_.item(Inventory::kChest).type().name == "elytra";
            pose.elytraX = elytraXO_ + (elytraX_ - elytraXO_) * t;
            pose.elytraY = elytraYO_ + (elytraY_ - elytraYO_) * t;
            pose.elytraZ = elytraZO_ + (elytraZ_ - elytraZO_) * t;
            pose.inWater = player_.inWater;
            for (std::size_t i = 0; i < 4; ++i) {  // head, chest, legs, feet
                static constexpr int kSlots[4] = {Inventory::kHead, Inventory::kChest, Inventory::kLegs, Inventory::kFeet};
                const ItemStack& worn = inventory_.item(kSlots[i]);
                if (!worn.isEmpty() && worn.type().armorSlot != EquipSlot::None) {
                    pose.armor[i] = worn.type().name;
                    pose.armorTint[i] = worn.tintColor;  // (dyed leather)
                    pose.armorTrim[i] = ItemIcons::armorTrimKey(worn);
                    pose.armorGlint[i] = !worn.enchantments.empty() || worn.type().glint;  // (ItemStack.hasFoil)
                }
            }
            pose.glintStrength = static_cast<float>(services_.options.glintStrength);
            pose.glintSpeed = services_.options.glintSpeed;
            advanceStuckArrows();
            pose.arrowCount = playerArrows_;
            int sky = 15, block = 0;
            renderer_.lightAtWithCarried(static_cast<int>(std::floor(pose.position[0])), static_cast<int>(std::floor(pose.position[1] + 1.0)), static_cast<int>(std::floor(pose.position[2])), sky, block);
            pose.light = entityLightColor(sky, block, effectiveGamma());
            pose.skyLight = sky;
            pose.blockLight = block;
            pose.leftHanded = !services_.options.mainHandRight;  // the attack swing, and the main arm, follow the option
            // How each arm is held: AvatarRenderer.getArmPose. A hand holds its item forward (ITEM), a loaded crossbow is held up
            // (CROSSBOW_HOLD), and a hand that is using its item takes the pose of what it is doing — a shield up (BLOCK), a bow
            // drawn (BOW_AND_ARROW), a crossbow winding up (CROSSBOW_CHARGE), a trident raised (THROW_TRIDENT), a meal to the
            // mouth. A two-handed pose (the drawn bow, the crossbow either way) leaves the other hand holding its item plainly,
            // because the game has the body pose both arms from the one that is drawing.
            const bool mainRight = services_.options.mainHandRight;
            const auto poseOf = [&](const ItemStack& stack, bool offhand) {
                if (stack.isEmpty()) return ArmPose::Empty;
                if (!hand_.swinging() && stack.type().name == "crossbow" && stack.charged) return ArmPose::CrossbowHold;
                if (usingItem_ && usedOffhand_ == offhand && useTicksLeft_ > 0) {
                    const ItemType& type = stack.type();
                    if (type.name == "shield") return ArmPose::Block;
                    if (type.name == "bow") return ArmPose::BowAndArrow;
                    if (type.name == "trident") return ArmPose::ThrowTrident;
                    if (type.name == "crossbow") return ArmPose::CrossbowCharge;
                    if (type.consumable) return type.consumeAnimation == "drink" ? ArmPose::Drinking : ArmPose::Eating;
                }
                return ArmPose::Item;
            };
            const ArmPose mainPose = poseOf(inventory_.selectedItem(), false);
            ArmPose offPose = poseOf(inventory_.offhand(), true);
            const auto twoHanded = [](ArmPose a) { return a == ArmPose::BowAndArrow || a == ArmPose::CrossbowHold || a == ArmPose::CrossbowCharge; };
            if (twoHanded(mainPose)) offPose = inventory_.offhand().isEmpty() ? ArmPose::Empty : ArmPose::Item;
            pose.rightArmPose = mainRight ? mainPose : offPose;
            pose.leftArmPose = mainRight ? offPose : mainPose;
            // Elbow angles of a crossbow being wound up: AnimationUtils.animateCrossbowCharge reads how many ticks it has been
            // drawn against how many it takes (CrossbowItem.getChargeDuration, five less a level of quick charge).
            const ItemStack& wound = usedOffhand_ ? inventory_.offhand() : inventory_.selectedItem();
            pose.crossbowMax = static_cast<float>(projectiles::crossbowChargeTicks(enchantmentLevel(wound, "minecraft:quick_charge")));
            pose.crossbowTicks = static_cast<float>(useDuration_ - useTicksLeft_) + t;
            if (usingSpyglass_) {  // the spyglass is its own use state in the game too (Player.isScoping): the arm holding it comes up
                if (mainRight) {
                    pose.rightArmPose = ArmPose::Spyglass;
                    pose.leftArmPose = inventory_.offhand().isEmpty() ? ArmPose::Empty : ArmPose::Item;
                } else {
                    pose.leftArmPose = ArmPose::Spyglass;
                    pose.rightArmPose = inventory_.selectedItem().isEmpty() ? ArmPose::Empty : ArmPose::Item;
                }
            }
            BodyHands hands;
            body_->setFog(cameraFogColor, cameraFogRange, renderer_.envFog());
            body_->render(renderer_.viewProjection(), camPos, pose, &hands);
            // ParrotOnShoulderLayer: a parrot on each shoulder, the left one first. Its feet are 1.5 blocks up (1.3 crouching) and 0.4 to the side of the
            // middle, and it turns with the body. It is drawn as a parrot standing there: the game's perched pose is not modelled.
            if (mobs_ != nullptr && mobSim_ && info_.gameType != 3 && !pose.invisible) {
                const std::array<int, 2> shoulders = mobSim_->shoulderParrots();
                const double yaw = pose.bodyYaw * 3.14159265358979323846 / 180.0;
                const double leftX = std::cos(yaw), leftZ = std::sin(yaw);  // the player's left hand side (a body facing south has it to the east)
                const double up = player_.sneaking ? 1.3 : 1.5;
                for (int side = 0; side < 2; ++side) {
                    if (shoulders[static_cast<std::size_t>(side)] < 0) continue;
                    const double across = side == 0 ? 0.4 : -0.4;
                    MobPose parrot;
                    parrot.position = {pose.position[0] + leftX * across, pose.position[1] + up, pose.position[2] + leftZ * across};
                    parrot.bodyYaw = pose.bodyYaw;
                    parrot.ageTicks = playerAgeTicks_ + partialTick_;
                    parrot.variant = shoulders[static_cast<std::size_t>(side)];
                    mobs_->render(renderer_.viewProjection(), camPos, "parrot", parrot, renderer_.fogColor(), renderer_.fogRange(static_cast<float>(renderDistance()) * 16.0f),
                                  renderer_.envFog());
                }
            }
            if (burnTicks_ > 0 && mobs_ != nullptr && info_.gameType != 3) {  // the flames any burning entity wears (seen from outside)
                mobs_->renderFlame(renderer_.viewProjection(), camPos, pose.position, static_cast<float>(Player::kWidth), static_cast<float>(Player::kHeight),
                                   static_cast<long long>(playerAgeTicks_ + partialTick_), cameraFogColor, cameraFogRange, renderer_.envFog());
            }
            if (hands.valid) {
                // The selected item goes in the main arm (Main Hand option) and the offhand in the other, each with its own
                // side's display transform and its own use state: a bow being drawn is drawn pulled in the body's hand as well.
                hand_.renderItemInHand(renderer_, renderer_.viewProjection(), inventory_.selectedItem(), mainRight ? hands.right : hands.left, !mainRight, sky, block,
                                       heldItemProperties(false));
                hand_.renderItemInHand(renderer_, renderer_.viewProjection(), inventory_.offhand(), mainRight ? hands.left : hands.right, mainRight, sky, block,
                                       heldItemProperties(true));
            }
        }
        // depthtex2: the opaque depth before the hand (the hand is the pixels where depthtex0 is nearer
        // than this, so a pack tells its first-person hand from the world by depth).
        if (renderer_.iris() != nullptr) renderer_.iris()->snapshotDepthBeforeHand();
        if (handWithWorld) drawHand();
    };
    renderer_.render(cam, framebufferWidth, framebufferHeight, renderDistance(), drawEntities);
    // The particles over the finished world and under the hand, where the game draws its ParticleEngine: the frame is drawn between the tick it is on and the
    // next one (partialTick_), sorted back to front and blended over the water and glass as well as the stone (they are drawn after every layer of the world).
    if (ready_) {
        particles_.setBrightness(effectiveGamma());
        const std::array<double, 3> camPos = {cam.x, cam.y, cam.z};
        particles_.render(renderer_.viewProjection(), camPos, cameraFogColor, cameraFogRange, models_.pictures(), renderer_.lightmapTexture(), static_cast<float>(partialTick_));
    }
    if (ready_ && target_) renderer_.drawSelection(cam, framebufferWidth, framebufferHeight, target_->x, target_->y, target_->z);
    if (ready_ && digPos_ && destroyStage(digProgress_) >= 0) renderer_.drawBreakOverlay(cam, framebufferWidth, framebufferHeight, (*digPos_)[0], (*digPos_)[1], (*digPos_)[2], destroyStage(digProgress_));
    if (ready_ && (showHitboxes_ || showChunkBorders_ || structureOutlinesVisible())) renderer_.drawDebugLines(cam, framebufferWidth, framebufferHeight, debugGizmos());  // (after the entities: the lines are not drawn into the depth)
    if (ready_) renderModLevel(cam, framebufferWidth, framebufferHeight);  // what the mods draw in the level
    // What a mod draws in the world itself (render/mod_world_draw.hpp): after the world's own geometry is finished and before the hand, so a mod's marker is in
    // the world it marks and not over the HUD. It is fogged like the world (fogRange has the water, blindness and darkness in it) and lit by the light of the
    // block each primitive stands in. The drawing empties the list, so nothing a mod added survives into the next frame - and with nothing in it there is no
    // pass at all, no program compiled and no GL state touched, which keeps the world of a player with no mods the frame it was.
    if (ready_) {
        if (modWorldDrawTestAid()) {  // FALCON_TEST_MOD_WORLD_DRAW: one of every kind, in a row in front of the player
            addTestModWorldDraw(modWorldDraw_, {cam.x, cam.y, cam.z}, viewYaw(), player_.pitch);
        }
        if (!modWorldDraw_.empty()) {
            ModWorldDrawFrame modFrame;
            modFrame.viewProj = renderer_.viewProjection();
            modFrame.cameraPosition = {cam.x, cam.y, cam.z};
            modFrame.fogColor = cameraFogColor;
            modFrame.fogRange = cameraFogRange;
            modFrame.lightmap = renderer_.lightmapTexture();
            // (what a pixel is at one block from the eyes: a line's width is pixels, as the game's own debug lines are)
            modFrame.pixelSize = 2.0f * std::tan(cam.fov * 0.5f * 0.017453292f) / static_cast<float>(std::max(1, framebufferHeight));
            modFrame.brightness = effectiveGamma();
            modWorldDraw_.render(modFrame);
        }
    }
    if (!handWithWorld) drawHand();
    if (activationTicks_ > 0) {
        hand_.renderItemActivation(renderer_, activationItem_, static_cast<float>(40 - activationTicks_ + partialTick_), activationOffX_, activationOffY_,
                                   static_cast<float>(lastGuiWidth_), static_cast<float>(lastGuiHeight_));
    }
    if (ready_ && !postEffectIds_.empty() && services_.graphicsApi == GraphicsApi::OpenGL && !gl::glesMode()) {  // (GameRenderer: over the level and the hand, under the HUD)
        if (!postEffects_) postEffects_ = std::make_unique<PostEffects>(resources_);
        postEffects_->apply(postEffectIds_, framebufferWidth, framebufferHeight, services_.options.menuBackgroundBlurriness);
    }
    renderer_.endFrame();
}

void GameSession::renderLoading(GuiGraphics& g, int guiWidth, int guiHeight, float deltaTicks) {
    // A world opened on this PC is usually ready in a fraction of a second: the terrain streaming in is the feedback (it is drawn
    // behind this already), so the screen only comes up when the wait would be noticed, or when the game asked for it (a server, a
    // portal, a teleport, --hold-loading). This is why opening a world goes straight to the world.
    if (!remote_ && !loadingScreenShown_ && minLoadSeconds_ <= 0.0 && loadElapsed_ < 0.4) return;
    // LevelLoadingScreen, as the game draws it when a world opens (the "other" reason: not a portal): the panorama blurred by the
    // Menu Background Blur option with the menu tint on top; then, centred, a map of the chunks around the spawn with the text
    // above it and a 200 x 2 progress bar under the text.
    renderMenuBackground(g, services_.panorama, services_.options, guiWidth, guiHeight, deltaTicks);

    constexpr int kCell = 2;            // one chunk is a 2 x 2 square
    constexpr int kMapRadius = 5 + 11 + 1;  // max(5, 3) + ChunkLevel.RADIUS_AROUND_FULL_CHUNK (11) + 1: chunks either side of the middle
    constexpr int kMapCells = kMapRadius * 2 + 1;
    constexpr int kMapSize = kMapCells * kCell;
    constexpr int kLineHeight = 9;
    constexpr int kBarWidth = 200;
    const int cx = guiWidth / 2, cy = guiHeight / 2;

    // ConnectScreen: while the server is still answering, the game says where the connection is, centred fifty units above the middle
    // ("Connecting to the server...", "Encrypting...", "Joining world..."); only once it has let the player in does the level's own
    // screen ("Loading terrain..." and the chunk map) take over.
    if (const char* statusKey = remoteConnectStatus(); statusKey[0] != '\0') {
        const std::string status = services_.language.get(statusKey);
        g.text(status, static_cast<float>(cx - g.textWidth(status) / 2), static_cast<float>(cy - 50), kWhite);
        return;
    }

    // The chunk map: the colour of each chunk's status. Where nothing has been asked for yet it is black, like an unknown status.
    // (The game's colours for EMPTY, FEATURES, LIGHT and FULL: our chunks are made, lit and drawn in that order.)
    const auto stateColor = [](ChunkLoadState state) -> std::uint32_t {
        switch (state) {
            case ChunkLoadState::Queued: return 0xFF000000u | 5526612u;       // EMPTY
            case ChunkLoadState::Generated: return 0xFF000000u | 2213376u;    // FEATURES
            case ChunkLoadState::Lit: return 0xFF000000u | 16769184u;         // LIGHT
            case ChunkLoadState::Ready: return 0xFF000000u | 16777215u;       // FULL
            case ChunkLoadState::None: break;
        }
        return 0xFF000000u;
    };
    const int centerChunkX = chunkOf(static_cast<int>(std::floor(player_.x)));
    const int centerChunkZ = chunkOf(static_cast<int>(std::floor(player_.z)));
    const int left = cx - kMapSize / 2, top = cy - kMapSize / 2;
    for (int mx = 0; mx < kMapCells; ++mx) {
        for (int mz = 0; mz < kMapCells; ++mz) {
            const ChunkLoadState state = renderer_.chunkLoadState({centerChunkX + mx - kMapRadius, centerChunkZ + mz - kMapRadius});
            const int px = left + mx * kCell, py = top + mz * kCell;
            g.fill(px, py, px + kCell, py + kCell, stateColor(state));
        }
    }

    // The text sits above the map (map radius * 2 + three lines up from the middle); the bar right under the text.
    const std::string text = services_.language.get("multiplayer.downloadingTerrain");
    const int textY = cy - kMapRadius * 2 - kLineHeight * 3;
    g.text(text, static_cast<float>(cx - g.textWidth(text) / 2), static_cast<float>(textY), kWhite);
    const int barX = cx - kBarWidth / 2, barY = textY + kLineHeight + 3;
    g.fill(barX, barY, barX + kBarWidth, barY + 2, 0xFF000000u);
    g.fill(barX, barY, barX + static_cast<int>(std::lround(std::clamp(smoothedProgress_, 0.0f, 1.0f) * static_cast<float>(kBarWidth))), barY + 2, 0xFF00FF00u);
}

void GameSession::renderHud(GuiGraphics& g, int guiWidth, int guiHeight, bool chatFocused) {
    lastGuiWidth_ = guiWidth;
    lastGuiHeight_ = guiHeight;
    chatFont_ = &g.font();  // so a sent message can be word-wrapped
    if (!ready_) return;  // the loading screen (renderLoading) takes the place of the HUD until the world is ready

    // Gui.extractCameraOverlays: a carved pumpkin worn on the head (its equippable camera_overlay, misc/pumpkinblur) covers the first person view.
    if (perspective_ == 0 && info_.gameType != 3 && !inventory_.item(Inventory::kHead).isEmpty() && inventory_.item(Inventory::kHead).type().name == "carved_pumpkin" &&
        resources_.readBytes(TextureManager::locationOf("misc/pumpkinblur.png"))) {
        const Texture2D& blur = g.textures().get("misc/pumpkinblur.png");
        g.blit(blur, 0, 0, 0.0f, 0.0f, guiWidth, guiHeight, blur.width(), blur.height(), blur.width(), blur.height());
    }
    // ScreenEffectRenderer.renderWater: with the eyes under water a faint picture of it drifts over the view as the head turns, lit as the
    // spot is. The game's quad shows the tile about five sevenths of the screen's height wide, moved by a 64th of a tile a degree.
    if (perspective_ == 0 && info_.gameType != 3 && player_.isUnderWater() && resources_.readBytes(TextureManager::locationOf("misc/underwater.png"))) {
        const Texture2D& water = g.textures().get("misc/underwater.png");
        int sky = 15, block = 0;
        renderer_.lightAt(static_cast<int>(std::floor(player_.x)), static_cast<int>(std::floor(player_.y + player_.eyeHeight())), static_cast<int>(std::floor(player_.z)), sky, block);
        const std::array<float, 3> light = entityLightColor(sky, block, effectiveGamma());
        std::uint32_t color = 26u << 24;  // (alpha 0.1)
        for (int i = 0; i < 3; ++i) color |= static_cast<std::uint32_t>(std::clamp(light[static_cast<std::size_t>(i)], 0.0f, 1.0f) * 255.0f) << (16 - 8 * i);
        const int tile = std::max(1, guiHeight * 5 / 7);
        const auto shift = [tile](float degrees) {
            const float turns = std::fmod(-degrees / 64.0f, 1.0f);
            return static_cast<int>((turns < 0.0f ? turns + 1.0f : turns) * static_cast<float>(tile));
        };
        for (int y = shift(player_.pitch) - tile; y < guiHeight; y += tile) {
            for (int x = shift(player_.yaw) - tile; x < guiWidth; x += tile) {
                g.blit(water, x, y, 0.0f, 0.0f, tile, tile, water.width(), water.height(), water.width(), water.height(), color);
            }
        }
    }
    drawFireOverlay(g, guiWidth, guiHeight);
    drawPortalOverlay(g, guiWidth, guiHeight);
    drawNauseaOverlay(g, guiWidth, guiHeight);  // (the game shows nausea only while no portal's purple is on the screen: Hud.extractCameraOverlays)
    drawSpyglassOverlay(g, guiWidth, guiHeight);
    // Gui.extractCameraOverlays: the frost creeps in from the edges as the cold of powder snow builds (Entity.getPercentFrozen).
    if (player_.freezeTime > 0 && resources_.readBytes(TextureManager::locationOf("misc/powder_snow_outline.png"))) {
        const Texture2D& frost = g.textures().get("misc/powder_snow_outline.png");
        const auto alpha = static_cast<std::uint32_t>(std::min(1.0f, static_cast<float>(player_.freezeTime) / 140.0f) * 255.0f);
        g.blit(frost, 0, 0, 0.0f, 0.0f, guiWidth, guiHeight, frost.width(), frost.height(), frost.width(), frost.height(), (alpha << 24) | 0xFFFFFFu);
    }
    drawBossBars(g, guiWidth, guiHeight);

    // F1 hides the crosshair and the hotbar (the debug screen stays, which is what people take screenshots with).
    // (the spyglass does not hide it: Hud.extractRenderState draws the crosshair and the hotbar over the scope's black, and only F1 hides them)
    if (!hudHidden_) {
        // Crosshair: 15x15 in the middle (only in first person), with the attack indicator under it while the attack is still charging.
        // Gui.extractCrosshair: a spectator sees the crosshair only on a block it can open or go through (canRenderCrosshairForSpectator: a block with a
        // menu, or a portal). Nothing else is a spectator's: the entity picks are not menus here.
        bool spectatorCanUse = false;
        if (info_.gameType == 3 && target_) {
            static const char* const kMenuBlocks[] = {"chest", "trapped_chest", "ender_chest", "barrel", "furnace", "blast_furnace", "smoker", "hopper", "dispenser",
                                                      "dropper", "crafter", "brewing_stand", "crafting_table", "anvil", "chipped_anvil", "damaged_anvil",
                                                      "enchanting_table", "grindstone", "loom", "smithing_table", "stonecutter", "cartography_table", "lectern",
                                                      "beacon", "nether_portal", "end_portal", "end_gateway"};
            const std::string& name = registry_->type(renderer_.level().block(target_->x, target_->y, target_->z)).name;
            spectatorCanUse = name.ends_with("shulker_box") || std::find(std::begin(kMenuBlocks), std::end(kMenuBlocks), name) != std::end(kMenuBlocks);
        }
        if (perspective_ == 0 && (info_.gameType != 3 || spectatorCanUse)) {
            g.blitSprite("hud/crosshair", (guiWidth - 15) / 2, (guiHeight - 15) / 2, 15, 15);
            if (services_.options.attackIndicator == AttackIndicator::Crosshair) {
                // Hud.extractCrosshair: the charge is read at partial tick 0, and the full picture shows over a living thing when the charge is done and the
                // delay is more than five ticks (a bare hand's is exactly five, so it never gets it).
                const float strength = hudAttackStrength(0.0f);
                if (strength >= 1.0f && attackDelayTicks() > 5.0f && crosshairLivingTarget()) {
                    g.blitSprite("hud/crosshair_attack_indicator_full", guiWidth / 2 - 8, guiHeight / 2 - 7 + 16, 16, 16);
                } else if (strength < 1.0f) {
                    const int x = guiWidth / 2 - 8, y = guiHeight / 2 - 7 + 16;
                    const int filled = std::min(16, static_cast<int>(strength * 17.0f));
                    g.blitSprite("hud/crosshair_attack_indicator_background", x, y, 16, 4);
                    if (filled > 0) g.blitSpriteRegion("hud/crosshair_attack_indicator_progress", 0, 0, filled, 4, x, y, filled, 4);
                }
            }
        }
        if (info_.gameType != 3) drawHotbar(g, guiWidth, guiHeight);
        else drawSpectatorHotbar(g, guiWidth, guiHeight);  // (a spectator's hotbar is its menu, drawn only while it is open: SpectatorGui.extractHotbar)
        drawActionBar(g, guiWidth, guiHeight);  // the server's or a mod's line just over the hotbar
        if (survivalBars()) drawSurvivalBars(g, guiWidth, guiHeight);
        else if (showsJumpBar()) drawJumpBar(g, guiWidth, guiHeight);
        drawEffectIcons(g, guiWidth);
        drawNameTags(g, guiWidth, guiHeight, camera());
        renderModHud(g, guiWidth, guiHeight);
    }
    drawScoreboard(g, guiWidth, guiHeight);
    drawPlayerList(g, guiWidth);
    drawTitles(g, guiWidth, guiHeight);
    drawSavingIndicator(g, guiWidth, guiHeight);

    drawDebugScreen(g, guiWidth, guiHeight);

    // The chat: faded on the HUD, full and scrollable when its screen is open (F1 hides it unless it is open).
    if (!hudHidden_ || chatFocused) chat_.render(g, guiWidth, guiHeight, services_.options, chatFocused);
    // The closed captions come after the chat (SubtitleOverlay is extracted after the tab list), and with the HUD hidden only the chat's own screen shows them.
    if (!hudHidden_ || chatFocused) drawSubtitles(g, guiWidth, guiHeight);

    if (sleepCounter_ > 0) {  // Hud.extractSleepOverlay: down over five seconds, and up again in half a second
        const float ticks = static_cast<float>(sleepCounter_);
        const float amount = ticks <= 100.0f ? ticks / 100.0f : 1.0f - (ticks - 100.0f) / 10.0f;
        const auto alpha = static_cast<std::uint32_t>(220.0f * std::clamp(amount, 0.0f, 1.0f));
        if (alpha > 0) g.fill(0, 0, guiWidth, guiHeight, alpha << 24 | 0x101020u);
    }

    // ToastManager: the advancement cards move on every frame, the HUD hidden or not (its sounds come with them), and F1 hides the cards as it hides
    // the rest of the HUD (ToastManager.extractRenderState returns early while Hud.isHidden).
    const double nowMillis = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
    for (const std::string& sound : advancementToasts_.update(nowMillis, services_.options.notificationDisplayTime)) {
        services_.sounds.play(sound, SoundSource::Ui);
    }
    if (!hudHidden_) advancementToasts_.draw(g, itemIcons_, guiWidth);
}

// Player.getCurrentItemAttackStrengthDelay: 1 / attack speed, in ticks (a bare hand has 4, so 5 ticks; the haste and mining fatigue of the effects count).
float GameSession::attackDelayTicks() {
    const ItemStack& held = inventory_.selectedItem();
    const float speed = (held.isEmpty() ? 4.0f : held.attackSpeed()) * effectAttackSpeedMultiplier(effectAmplifier("haste"), effectAmplifier("mining_fatigue"));
    return 20.0f / speed;
}

// LivingEntity.getAttackStrengthScale(partialTick): the ticks since the last attack plus the part of this tick, over the delay, at most one.
float GameSession::hudAttackStrength(float partialTick) {
    return std::clamp((static_cast<float>(sinceAttack_) + partialTick) / attackDelayTicks(), 0.0f, 1.0f);
}

// Minecraft.crosshairPickEntity for the attack indicator: the mob or player the crosshair is on, within the reach of what is held (the block it meets
// first stops it, as in pickBlockOrEntity). A living thing only: a boat or a painting does not get the full indicator.
bool GameSession::crosshairLivingTarget() {
    const std::array<double, 3> eye = player_.eyePosition(partialTick_);
    const auto look = Look{player_.yaw, player_.pitch}.forward();
    const std::string& heldName = inventory_.selectedItem().type().name;
    const bool spear = heldName.size() > 6 && heldName.compare(heldName.size() - 6, 6, "_spear") == 0;
    const double reach = spear ? 4.0 : 3.0;
    const double distance = target_ ? std::min(reach, target_->distance) : reach;
    if (remote_) return entityUnderCrosshair(eye, look, distance) >= 0;
    if (!mobSim_) return false;
    const int id = mobSim_->pick(eye, look, distance);
    const Mob* mob = id >= 0 ? mobSim_->find(id) : nullptr;
    return mob != nullptr && !mob->dead();
}

void GameSession::drawSpyglassOverlay(GuiGraphics& g, int guiWidth, int guiHeight) {
    if (!usingSpyglass_ || perspective_ != 0 || info_.gameType == 3 || guiHeight <= 0 || guiWidth <= 0) return;

    // Hud.extractSpyglassOverlay: the picture is the short side times the scope scale (it grows past the screen's edges, so the borders drop out).
    const int scopeSize = static_cast<int>(std::floor(static_cast<float>(std::min(guiWidth, guiHeight)) * scopeScale_));
    const int x0 = (guiWidth - scopeSize) / 2;
    const int y0 = (guiHeight - scopeSize) / 2;
    const int x1 = x0 + scopeSize;
    const int y1 = y0 + scopeSize;

    // Solid black outer borders covering pillarboxes / letterboxes
    if (x0 > 0) {
        g.fill(0, 0, x0, guiHeight, 0xFF000000u);
        g.fill(x1, 0, guiWidth, guiHeight, 0xFF000000u);
    }
    if (y0 > 0) {
        g.fill(0, 0, guiWidth, y0, 0xFF000000u);
        g.fill(0, y1, guiWidth, guiHeight, 0xFF000000u);
    }

    static bool checked = false;
    static bool hasTexture = false;
    if (!checked) {
        checked = true;
        hasTexture = resources_.readBytes(TextureManager::locationOf("misc/spyglass_scope.png")).has_value();
    }

    if (hasTexture) {
        const Texture2D& scope = g.textures().get("misc/spyglass_scope.png");
        g.blit(scope, x0, y0, 0.0f, 0.0f, scopeSize, scopeSize, scope.width(), scope.height(), scope.width(), scope.height(), 0xFFFFFFFFu);
    } else {
        // Fallback: draw circular aperture vignette
        const double cx = static_cast<double>(guiWidth) * 0.5;
        const double cy = static_cast<double>(guiHeight) * 0.5;
        const double radius = static_cast<double>(scopeSize) * 0.5;
        const double r2 = radius * radius;
        for (int y = y0; y < y1; ++y) {
            const double dy = static_cast<double>(y) + 0.5 - cy;
            const double dy2 = dy * dy;
            if (dy2 >= r2) {
                g.fill(x0, y, x1, y + 1, 0xFF000000u);
            } else {
                const double dx = std::sqrt(r2 - dy2);
                const int left = static_cast<int>(std::round(cx - dx));
                const int right = static_cast<int>(std::round(cx + dx));
                if (left > x0) g.fill(x0, y, left, y + 1, 0xFF000000u);
                if (right < x1) g.fill(right, y, x1, y + 1, 0xFF000000u);
            }
        }
    }
}

// ScreenEffectRenderer.renderFire: while the player burns, two quads of the fire picture (block/fire_1, its frames played one a tick) stand half a block in front
// of the eyes, 0.3 below the middle and 0.24 either side, turned 10 degrees outwards, so the flames fill the lower part of the screen. They are put on the screen
// here by projecting the corners with the view's field of view; not seen in first person only when the camera is behind the player (F5).
void GameSession::drawFireOverlay(GuiGraphics& g, int guiWidth, int guiHeight) {
    if (burnTicks_ <= 0 || perspective_ != 0 || info_.gameType == 3 || guiHeight <= 0) return;
    const Texture2D& fire = g.textures().get("block/fire_1.png");
    if (fire.width() <= 0 || fire.height() < fire.width()) return;
    const int frames = fire.height() / fire.width();
    const int frame = static_cast<int>(static_cast<long long>(playerAgeTicks_ + partialTick_)) % frames;
    const double tanHalf = std::tan(static_cast<double>(services_.options.fov) * fovModifier_ * 0.5 * 3.14159265358979 / 180.0);
    const double aspect = static_cast<double>(guiWidth) / static_cast<double>(guiHeight);
    for (int i = 0; i < 2; ++i) {
        const double side = i * 2 - 1, angle = side * 10.0 * 3.14159265358979 / 180.0;
        const auto corner = [&](double x, double y, double& sx, double& sy) {  // (x, y) of the quad, z = -0.5, then turned and moved
            const double vx = x * std::cos(angle) - 0.5 * std::sin(angle) - side * 0.24;
            const double depth = std::max(0.05, x * std::sin(angle) + 0.5 * std::cos(angle));
            sx = (vx / (depth * tanHalf * aspect) * 0.5 + 0.5) * guiWidth;
            sy = (0.5 - (y - 0.3) / (depth * tanHalf) * 0.5) * guiHeight;
        };
        double left = 0, top = 0, right = 0, bottom = 0, unused = 0;
        corner(-0.5, 0.5, left, top);
        corner(0.5, -0.5, right, bottom);
        corner(0.5, 0.5, unused, top);
        if (right <= left || bottom <= top) continue;
        g.blit(fire, static_cast<int>(left), static_cast<int>(top), 0.0f, static_cast<float>(frame * fire.width()), static_cast<int>(right - left), static_cast<int>(bottom - top),
               fire.width(), fire.width(), fire.width(), fire.height(), 0xE5FFFFFFu);
    }
}

// The 182x22 bar at the bottom middle with the nine hotbar stacks, the selected
// slot ringed, the offhand stack in its own little frame to the left, and the fading name of the held item above.
void GameSession::drawHotbar(GuiGraphics& g, int guiWidth, int guiHeight) {
    // The offhand sits on the side opposite the main hand (Hud.extractItemHotbar: offhandArm = mainArm.getOpposite()).
    const bool offhandRight = !services_.options.mainHandRight;
    const HotbarLayout layout = computeHotbarLayout(guiWidth, guiHeight, survivalBars(), offhandRight);  // (the name sits higher where the bars are)
    g.blitSprite("hud/hotbar", layout.left, layout.top, 182, 22);
    // The attack indicator beside the hotbar: a bar that fills from the bottom, 18 pixels tall, while the attack is charging. It goes on the main hand's
    // side, the offhand taking the other one (Hud.extractItemHotbar's HOTBAR_ATTACK_INDICATOR code).
    if (services_.options.attackIndicator == AttackIndicator::Hotbar) {
        const float strength = hudAttackStrength(0.0f);  // (the HUD reads the charge at partial tick 0)
        if (strength < 1.0f) {
            const int x = offhandRight ? guiWidth / 2 - 91 - 22 : guiWidth / 2 + 91 + 6, y = guiHeight - 20;
            const int filled = std::min(18, static_cast<int>(strength * 19.0f));
            g.blitSprite("hud/hotbar_attack_indicator_background", x, y, 18, 18);
            if (filled > 0) g.blitSpriteRegion("hud/hotbar_attack_indicator_progress", 0, 18 - filled, 18, filled, x, y + 18 - filled, 18, filled);
        }
    }
    g.blitSprite("hud/hotbar_selection", layout.selectionX(inventory_.selected), layout.selectionY(), 24, 23);
    // Hud.renderSlot: only the picture stretches. The count and durability bar stay in place.
    const auto drawItemAt = [&](const ItemStack& stack, int x, int y) {
        const float pop = static_cast<float>(stack.popTime - partialTick_);
        if (pop <= 0.0f) return drawItemStack(g, itemIcons_, stack, x, y);
        const float squeeze = 1.0f + pop / 5.0f;
        const float cx = static_cast<float>(x + 8), cy = static_cast<float>(y + 12);
        g.pushPose();
        g.pose().translate(cx, cy).scale(1.0f / squeeze, (squeeze + 1.0f) * 0.5f).translate(-cx, -cy);
        drawItem(g, itemIcons_, stack, x, y);
        g.popPose();
        drawItemDecorations(g, stack, x, y);
    };
    // GuiGraphics.renderItemCooldown: a half-white shade over the part of the slot still to wait, from the bottom up.
    const auto drawSlot = [&](const ItemStack& stack, int x, int y) {
        drawItemAt(stack, x, y);
        const float wait = cooldownFraction(stack);
        if (wait <= 0.0f) return;
        const int top = y + static_cast<int>(std::floor(16.0f * (1.0f - wait)));
        g.fill(x, top, x + 16, top + static_cast<int>(std::ceil(16.0f * wait)), 0x7FFFFFFFu);
    };
    const ItemStack& offhand = inventory_.offhand();
    if (!offhand.isEmpty()) {
        g.blitSprite(offhandRight ? "hud/hotbar_offhand_right" : "hud/hotbar_offhand_left", layout.offhandSpriteX, layout.offhandSpriteY, 29, 24);
        drawSlot(offhand, layout.offhandItemX, layout.offhandItemY);
    }
    for (int slot = 0; slot < Inventory::kHotbarSize; ++slot) drawSlot(inventory_.item(slot), layout.slotX(slot), layout.slotY());

    const int alpha = highlight_.alpha();
    if (alpha > 0) {
        const ItemStack& stack = highlight_.stack();
        // An item with a name of its own (an anvil name) shows it in italics.
        // The name as styled text: a server's custom name keeps its own colours (and the game's italics), and no formatting
        // code is ever drawn as characters.
        const StyledText name = itemNameStyled(stack, services_.language, rarityColor(stack.type().rarity));
        int width = 0;
        for (const TextSpan& span : name) width += g.textWidth(span.text, span.bold);
        const int x = (guiWidth - width) / 2;
        // textWithBackdrop: the box behind the text is the background colour of the "text background" option, which only reaches the HUD when it is set to
        // "Everywhere" (by default it is for the chat alone, and the name stands on the world without a box); it fades with the name.
        if (!services_.options.backgroundForChatOnly) {
            const int background = static_cast<int>(static_cast<float>(services_.options.textBackgroundOpacity) * 255.0f);
            if (background > 0) g.fill(x - 2, layout.nameY - 2, x + width + 2, layout.nameY + Font::kLineHeight + 2, static_cast<std::uint32_t>(background * alpha / 255) << 24);
        }
        float pen = static_cast<float>(x);
        for (const TextSpan& span : name) {
            const std::uint32_t rgb = span.hasColor ? span.rgb : rarityColor(stack.type().rarity);
            g.text(span.text, pen, static_cast<float>(layout.nameY), (static_cast<std::uint32_t>(alpha) << 24) | (rgb & 0xFFFFFFu));
            pen += static_cast<float>(g.textWidth(span.text, span.bold));
        }
    }
}

// Hud.extractPlayerHealth (hearts and food, 9x9 sprites) and ExperienceBar (the 182x5 strip, the level in green with a black outline above it).
void GameSession::drawSurvivalBars(GuiGraphics& g, int guiWidth, int guiHeight) {
    const long long tick = static_cast<long long>(playerAgeTicks_);
    const bool hardcore = info_.hardcore;
    // The hearts blink after a hit or a heal, and the hearts just lost stay white for a moment (the game's own bookkeeping in extractPlayerHealth).
    const int health = static_cast<int>(std::ceil(vitals_.health));
    const bool blink = healthBlinkTime_ > tick && ((healthBlinkTime_ - tick) / 3) % 2 == 1;
    const double now = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
    if (health < lastHealthShown_ && invulnerableTime_ > 0) {
        lastHealthMillis_ = now;
        healthBlinkTime_ = tick + 20;
    } else if (health > lastHealthShown_ && invulnerableTime_ > 0) {
        lastHealthMillis_ = now;
        healthBlinkTime_ = tick + 10;
    }
    if (now - lastHealthMillis_ > 1000.0) {
        displayHealth_ = health;
        lastHealthMillis_ = now;
    }
    lastHealthShown_ = health;
    // The absorption the player is carrying (a golden apple's shield) is drawn as its own hearts after the health ones: Hud.extractHearts counts the
    // health up to the larger of the attribute and what is shown, adds ceil(absorption / 2) hearts onto the end and fills those from the absorption left.
    const float absorption = absorption_;
    const int absorptionPoints = static_cast<int>(std::ceil(absorption));
    const float maxHealthF = std::max(vitals_.maxHealth, static_cast<float>(std::max(displayHealth_, health)));
    const int rows = static_cast<int>(std::ceil((maxHealthF + static_cast<float>(absorptionPoints)) / 2.0f / 10.0f));
    const SurvivalLayout l = computeSurvivalLayoutRows(guiWidth, guiHeight, rows);
    const int maxHearts = static_cast<int>(std::ceil(maxHealthF / 2.0f));
    const int absorptionHearts = static_cast<int>(std::ceil(absorption / 2.0f));
    // Regeneration makes the heart that is being refilled jump up two pixels (Hud.extractPlayerHealth's `k`).
    const int regenerating = hasEffect("regeneration") ? static_cast<int>(tick % static_cast<long long>(std::ceil(maxHealthF + 5.0f))) : -1;
    // Hud.HeartType.forPlayer: poisoned, else withered, else frozen (Entity.isFullyFrozen), else red; the sprites are "<type>_[hardcore_]<fill>".
    const char* const heartType = hasEffect("poison") ? "poisoned_" : hasEffect("wither") ? "withered_" : player_.freezeTime >= 140 ? "frozen_" : "";
    const char* const absorptionType = hasEffect("wither") ? "withered_" : "absorbing_";
    const auto heartSprite = [hardcore](const char* type, const char* fill, bool blinking) {
        return std::string("hud/heart/") + type + (hardcore ? "hardcore_" : "") + fill + (blinking ? "_blinking" : "");
    };
    // The armor bar above the hearts: ten icons, each two points, only while something is worn.
    if (const int armor = static_cast<int>(armorPoints()); armor > 0) {
        const int armorY = l.rowY - (rows - 1) * l.rowHeight - 10;
        for (int i = 0; i < 10; ++i) {
            const int x = l.left + i * 8;
            const int k = i * 2 + 1;
            g.blitSprite(k < armor ? "hud/armor_full" : k == armor ? "hud/armor_half" : "hud/armor_empty", x, armorY, 9, 9);
        }
    }
    for (int heart = maxHearts + absorptionHearts - 1; heart >= 0; --heart) {
        int y = l.heartY(heart);
        if (health + absorptionPoints <= 4) y += tickJitter(tick, heart, 2);
        if (heart < maxHearts && heart == regenerating) y -= 2;
        const int x = l.heartX(heart);
        g.blitSprite(std::string("hud/heart/container") + (hardcore ? "_hardcore" : "") + (blink ? "_blinking" : ""), x, y, 9, 9);
        const int points = heart * 2;  // the health this heart starts at, so the last heart of the bar covers points+1
        if (heart >= maxHearts) {
            const int absorbed = points - maxHearts * 2;  // the absorption this heart covers, out of all of it
            if (absorbed < absorptionPoints) g.blitSprite(heartSprite(absorptionType, absorbed + 1 == absorptionPoints ? "half" : "full", false), x, y, 9, 9);
        }
        if (blink && points < displayHealth_) g.blitSprite(heartSprite(heartType, points + 1 == displayHealth_ ? "half" : "full", true), x, y, 9, 9);
        if (points < health) g.blitSprite(heartSprite(heartType, points + 1 == health ? "half" : "full", false), x, y, 9, 9);
    }
    // Hud.getVehicleMaxHearts: a ridden living thing has its maximum health in hearts (half of it, rounded, at most 30) in the food's place.
    const Mob* ridden = ridingMobId_ >= 0 && mobSim_ ? mobSim_->find(ridingMobId_) : nullptr;
    const int vehicleHearts = ridden != nullptr ? std::min(30, static_cast<int>(ridden->healthValue() + 0.5f) / 2) : 0;
    if (vehicleHearts == 0) {
        for (int icon = 0; icon < 10; ++icon) {
            int y = l.rowY;
            if (foodShakes(vitals_.saturation, vitals_.food, tick)) y += tickJitter(tick, icon, 3) - 1;
            const int x = l.foodX(icon);
            // Hud.extractFood: the Hunger effect turns the icons green.
            const std::string rotten = hasEffect("hunger") ? "_hunger" : "";
            g.blitSprite("hud/food_empty" + rotten, x, y, 9, 9);
            const BarFill fill = foodFill(icon, vitals_.food);
            if (fill != BarFill::Empty) g.blitSprite((fill == BarFill::Full ? "hud/food_full" : "hud/food_half") + rotten, x, y, 9, 9);
        }
    } else {
        // Hud.extractVehicleHealth: the mount's hearts, ten to a row going up from the food's row, each two points of its health.
        const int current = static_cast<int>(std::ceil(ridden->health));
        int yo = l.rowY;
        for (int base = 0, left = vehicleHearts; left > 0; base += 20, yo -= 10) {
            const int rowHearts = std::min(left, 10);
            left -= rowHearts;
            for (int i = 0; i < rowHearts; ++i) {
                const int x = l.right - i * 8 - 9;
                g.blitSprite("hud/heart/vehicle_container", x, yo, 9, 9);
                if (i * 2 + 1 + base < current) g.blitSprite("hud/heart/vehicle_full", x, yo, 9, 9);
                if (i * 2 + 1 + base == current) g.blitSprite("hud/heart/vehicle_half", x, yo, 9, 9);
            }
        }
    }
    // The air bubbles above the food bar: shown under water and while the breath is coming back; a bubble that has just gone pops.
    // (FALCON_TEST_AIR=<0..300> shows that much breath whatever the player is doing: a pinned camera, --cam, has no ticks to use any up.)
    // With a mount's hearts in the food's place the bubbles stand above them, a row higher for every ten (Hud.getAirBubbleYLine).
    const int airRow = l.rowY - 10 - (vehicleHearts == 0 ? 0 : (vehicleHearts + 9) / 10 - 1) * 10;
    static const char* const testAir = std::getenv("FALCON_TEST_AIR");
    const int shownAir = testAir != nullptr ? std::clamp(std::atoi(testAir), -20, 300) : airSupply_;
    // Hud.extractAirBubbles: ten bubbles; the full ones are those the breath less two covers, one bubble pops (only under water) where the breath runs out
    // of its last one, and the rest are empty (the empty ones wobble every other tick when all ten are). A pop sound is made once per bubble, louder and
    // higher the more are gone (Hud.playAirBubblePoppedSound).
    if (const int maxAir = 300; player_.isUnderWater() || shownAir < maxAir) {
        const bool underWater = player_.isUnderWater();
        const int air = std::clamp(shownAir, 0, maxAir);
        const auto bubbleAt = [air, maxAir](int offset) { return static_cast<int>(std::ceil(static_cast<float>((air + offset) * 10) / static_cast<float>(maxAir))); };
        const int full = bubbleAt(-2);
        const int popPosition = bubbleAt(0);
        const int empty = 10 - bubbleAt(air != 0 && underWater ? 1 : 0);
        const bool popping = full != popPosition;
        if (!underWater) lastBubblePop_ = 0;
        for (int bubble = 1; bubble <= 10; ++bubble) {
            const int x = l.foodX(bubble - 1);
            if (bubble <= full) {
                g.blitSprite("hud/air", x, airRow, 9, 9);
            } else if (popping && bubble == popPosition && underWater) {
                g.blitSprite("hud/air_bursting", x, airRow, 9, 9);
                if (lastBubblePop_ != bubble) {
                    const float volume = 0.5f + 0.1f * static_cast<float>(std::max(0, empty - 3 + 1));
                    const float pitch = 1.0f + 0.1f * static_cast<float>(std::max(0, empty - 5 + 1));
                    playWorldSound("ui.hud.bubble_pop", SoundSource::Players, volume, pitch);
                    lastBubblePop_ = bubble;
                }
            } else if (bubble > 10 - empty) {
                const int wobble = empty == 10 && tick % 2 == 0 ? tickJitter(tick, bubble, 2) : 0;
                g.blitSprite("hud/air_empty", x, airRow + wobble, 9, 9);
            }
        }
    }
    // The experience strip: the sprite is 182 wide and only the filled part of it is drawn.
    // Gui.nextContextualInfoState: one bar in this place. A saddled horse's jump bar stands where the experience does, except that with waypoints in range
    // (the locator) it yields to them unless the jump is charging or cooling (Gui.willPrioritizeJumpInfo); otherwise the locator shows while there are
    // waypoints in range, and the experience bar when there are none.
    bool waypointsNear = false;
    if (mobSim_ != nullptr && gameRuleOn("locator_bar")) {
        const auto eye = player_.eye();
        for (const Mob& m : mobSim_->mobs()) {
            if (m.dead() || m.waypointRange <= 0.0) continue;
            const double dx = m.x - eye[0], dy = m.y - eye[1], dz = m.z - eye[2];
            if (std::sqrt(dx * dx + dy * dy + dz * dz) < m.waypointRange) {
                waypointsNear = true;
                break;
            }
        }
    }
    const bool jumpPrioritized = jumpRidingScale_ > 0.0f || jumpRidingTicks_ < 0;  // (LocalPlayer.getJumpRidingScale, and the mount's cooldown)
    if (showsJumpBar() && (!waypointsNear || jumpPrioritized)) {
        drawJumpBar(g, guiWidth, guiHeight);
    } else if (waypointsNear && playerAgeTicks_ >= xpGainedAt_ + 100.0) {  // (Gui.willPrioritizeExperienceInfo: a gain is shown for 100 ticks, over the locator)
        drawLocatorBar(g, guiWidth, l.xpLeft, l.xpTop);
    } else {
        g.blitSprite("hud/experience_bar_background", l.xpLeft, l.xpTop, 182, 5);
        if (const int filled = experienceFillWidth(vitals_.progress); filled > 0) {
            g.pushScissor(l.xpLeft, l.xpTop, l.xpLeft + filled, l.xpTop + 5);
            g.blitSprite("hud/experience_bar_progress", l.xpLeft, l.xpTop, 182, 5);
            g.popScissor();
        }
    }
    if (vitals_.level > 0) {
        const std::string level = std::to_string(vitals_.level);
        const float x = static_cast<float>((guiWidth - g.textWidth(level)) / 2);
        const float y = static_cast<float>(l.levelBaselineY);
        for (const auto& [dx, dy] : {std::pair{1.0f, 0.0f}, std::pair{-1.0f, 0.0f}, std::pair{0.0f, 1.0f}, std::pair{0.0f, -1.0f}}) g.text(level, x + dx, y + dy, 0xFF000000u, false);
        g.text(level, x, y, 0xFF80FF20u, false);
    }
}

bool GameSession::drawLocatorBar(GuiGraphics& g, int guiWidth, int left, int top) {
    if (mobSim_ == nullptr || !gameRuleOn("locator_bar")) return false;
    bool any = false;
    const auto eye = player_.eye();
    const double halfFov = static_cast<double>(services_.options.fov) * fovModifier_ * 0.5;
    for (const Mob& m : mobSim_->mobs()) {
        if (m.dead() || m.waypointRange <= 0.0) continue;
        const double dx = m.x - eye[0], dy = m.y - eye[1], dz = m.z - eye[2];
        const double distance = std::sqrt(dx * dx + dy * dy + dz * dz);
        if (distance >= m.waypointRange) continue;
        if (!any) g.blitSprite("hud/locator_bar_background", left, top, 182, 5);
        any = true;
        double angle = std::fmod(std::atan2(-dx, dz) * 180.0 / 3.14159265358979 - static_cast<double>(player_.yaw), 360.0);
        if (angle >= 180.0) angle -= 360.0;
        if (angle < -180.0) angle += 360.0;
        if (angle <= -60.0 || angle > 60.0) continue;
        // WaypointStyle.sprite: by distance, from the first dot at 128 blocks to the last at 332.
        const int dot = distance < 128.0 ? 0 : distance >= 332.0 ? 3 : 1 + static_cast<int>((distance - 128.0) / (332.0 - 128.0) * 2.0);
        const std::string sprite = m.waypointStyle.find("bowtie") != std::string::npos ? "hud/locator_bar_dot/bowtie" : "hud/locator_bar_dot/default_" + std::to_string(dot);
        std::uint32_t colour = m.waypointColor.value_or(static_cast<std::uint32_t>(m.id) * 0x9E3779B1u >> 8);
        if (!m.waypointColor) {  // ARGB.setBrightness(..., 0.9)
            const int high = std::max({static_cast<int>(colour >> 16 & 255), static_cast<int>(colour >> 8 & 255), static_cast<int>(colour & 255), 1});
            std::uint32_t bright = 0;
            for (const int shift : {16, 8, 0}) bright |= static_cast<std::uint32_t>(static_cast<int>(colour >> shift & 255) * 229 / high) << shift;
            colour = bright;
        }
        const int x = (guiWidth - 9 + 1) / 2 + static_cast<int>(std::floor(angle * 173.0 / 2.0 / 60.0));
        g.blitSprite(sprite, x, top - 2, 9, 9, 0xFF000000u | colour);
        const double rise = std::atan2(dy, std::hypot(dx, dz)) * 180.0 / 3.14159265358979 + static_cast<double>(player_.pitch);
        if (rise > halfFov) g.blitSprite("hud/locator_bar_arrow_up", x + 1, top - 6, 7, 5);
        else if (rise < -halfFov) g.blitSprite("hud/locator_bar_arrow_down", x + 1, top + 6, 7, 5);
    }
    return any;
}

// Hud.extractEffects: the effect icons in the top right corner, the beneficial ones in one column and everything else 26 lower in a second, 25 apart across and
// each a 24x24 background (ambient effects, which a beacon gives, get the one with the blue edge) with the effect's own 18x18 picture inside. An effect that is
// nearly over blinks, the way the game draws it out of its own ticks left.
void GameSession::drawEffectIcons(GuiGraphics& g, int guiWidth) {
    if (effects_.empty()) return;
    std::vector<const ActiveEffect*> shown;
    for (const ActiveEffect& e : effects_) {
        if (e.showIcon) shown.push_back(&e);
    }
    // MobEffectInstance.compareTo (reversed, as Hud.extractEffects sorts): an ambient effect after the others, else the one that lasts longest first; the game breaks
    // the tie with the effect's colour, which is not carried here, so the id does.
    std::sort(shown.begin(), shown.end(), [](const ActiveEffect* a, const ActiveEffect* b) {
        if (a->ambient != b->ambient) return a->ambient;
        if (a->duration != b->duration) return a->duration > b->duration;
        return a->id > b->id;
    });
    int beneficial = 0, harmful = 0;
    for (const ActiveEffect* e : shown) {
        int x = guiWidth;
        int y = 1;
        if (isBeneficialEffect(e->id)) {
            x -= 25 * ++beneficial;
        } else {
            x -= 25 * ++harmful;
            y += 26;
        }
        float alpha = 1.0f;
        if (e->ambient) {
            g.blitSprite("hud/effect_background_ambient", x, y, 24, 24);
        } else {
            g.blitSprite("hud/effect_background", x, y, 24, 24);
            if (e->duration < 200) {  // MobEffectInstance.endsWithin(200): the blink that says it is running out
                const int duration = e->duration;
                const int pulses = 10 - duration / 20;
                alpha = std::clamp(static_cast<float>(duration) / 10.0f / 5.0f * 0.5f, 0.0f, 0.5f) +
                        std::clamp(std::cos(static_cast<float>(duration) * 3.1415927f / 5.0f) * static_cast<float>(pulses) / 10.0f * 0.25f, 0.0f, 0.25f);
                alpha = std::clamp(alpha, 0.0f, 1.0f);
            }
        }
        const auto tint = (static_cast<std::uint32_t>(std::lround(alpha * 255.0f)) << 24) | 0xFFFFFFu;
        // The effect's own picture is a plain texture (textures/mob_effect/<id>.png: the game's own MobEffectTextureManager, not the GUI sprites), and an effect a
        // mod added may have no picture at all: that one is simply left out.
        try {
            const Texture2D& icon = g.textures().get("mob_effect/" + e->id + ".png");
            g.blit(icon, x + 3, y + 3, 0.0f, 0.0f, 18, 18, icon.width(), icon.height(), tint);
        } catch (const std::exception&) {
        }
    }
}

// Hud.extractSavingIndicator: "Saving level..." in the bottom right corner, five pixels in from the edges, faded in while the world is being written and
// out again after it (the option "autosave indicator" turns it off). The game draws it on a box of the text background; Falcon draws just the text.
void GameSession::drawSavingIndicator(GuiGraphics& g, int guiWidth, int guiHeight) {
    if (!services_.options.showAutosaveIndicator) return;
    const float partial = static_cast<float>(partialTick_);
    const float value = savingIndicatorO_ + (savingIndicator_ - savingIndicatorO_) * partial;
    const auto alpha = static_cast<std::uint32_t>(std::clamp(value, 0.0f, 1.0f) * 255.0f);  // (Mth.floor(255 * value))
    if (alpha == 0) return;
    const std::string text = services_.language.get("menu.savingLevel");
    const int width = g.textWidth(text);
    g.text(text, static_cast<float>(guiWidth - width - 5), static_cast<float>(guiHeight - 9 - 5), (alpha << 24) | 0xFFFFFFu, true);
}

}  // namespace falcon
