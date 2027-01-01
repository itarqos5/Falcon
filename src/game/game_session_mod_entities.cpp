#include "falcon/game/game_session.hpp"
#include "game_session_internal.hpp"

#include "falcon/assets/image.hpp"
#include "falcon/assets/resource_manager.hpp"
#include "falcon/gfx/gl.hpp"
#include "falcon/util/log.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// GameSession: the mod entities (world/mod_entity.hpp) — a real entity a mod summons, with a hitbox, health and physics, which is not a display
// (world/display.hpp): a display is a model and a transformation the mod has to move itself, and this one falls, is stopped by a block, is hit, and
// is saved with the world when it asks to be. The list itself is world/mod_entity.cpp; here the session gives it the world (one game tick each), the
// player's blow, the drawing after the terrain and before the see-through blocks, and the dimension's save.
namespace falcon {
namespace {

constexpr double kDeg = 3.14159265358979323846 / 180.0;

// A turn about the vertical axis, as the rotation the display code builds from a quaternion (world/display.cpp's rotationY).
Matrix4f yawMatrix(float degrees) {
    const float half = degrees * 0.5f * static_cast<float>(kDeg);
    return quaternionMatrix(Quat{0.0f, std::sin(half), 0.0f, std::cos(half)});
}

}  // namespace

// Player.attack on a mod entity. The blow is the one a mob takes (the held item's, the attack cooldown's, a crit's, the enchantments' against what
// is hit), with its sound and the arm's exhaustion; then the mod hears of it (ModEntities::attack, through its own event) and the blow lands as
// ModDamage::Player, which pushes the entity away from where the player stands. True when it counted.
bool GameSession::attackModEntity(int id) {
    const ModEntity* target = modEntities_.find(id);
    if (target == nullptr || target->dead()) return false;
    const ItemStack& held = inventory_.selectedItem();
    // A mod entity is no species a smite or a bane of arthropods knows: only sharpness adds. It counts as a living target for the crit
    // and the mace smash.
    const MeleeResult result = blowDamage(true, std::string_view{});
    if (result.skipped) return false;
    if (result.sprintKnockback) playWorldSound("entity.player.attack.knockback", SoundSource::Players, 1.0f, 1.0f);
    const Aabb box = target->box();
    const float healthBefore = target->health;
    const bool counted = modEntities_.attack(id, result.damage, player_.x, player_.z);
    if (!counted) {  // the blow did not land (the mod refused it, or it was gone): Player.attack's nodamage sound only
        playWorldSound("entity.player.attack.nodamage", SoundSource::Players, 1.0f, 1.0f);
        return false;
    }
    // attackVisualEffects: the crit, strong or weak sound on the server-side channel, the crit stars and the magic crit stars.
    const MeleeVisualEffects visuals = meleeVisualEffects(result);
    if (!visuals.sound.empty()) playWorldSound(std::string(visuals.sound), SoundSource::Players, 1.0f, 1.0f);
    if (visuals.crit || visuals.magicCrit) {
        const double cx = (box.minX + box.maxX) * 0.5, cz = (box.minZ + box.maxZ) * 0.5;
        const double width = box.maxX - box.minX, height = box.maxY - box.minY;
        if (visuals.crit) particles_.spawnAttack(cx, box.minY, cz, width, height, false);
        if (visuals.magicCrit) particles_.spawnAttack(cx, box.minY, cz, width, height, true);
    }
    // itemAttackInteraction's hurtEnemy: on a smash the attacker bounces, gets the fall-damage grace at the impact anchor, and the
    // smash sound plays (MaceItem.hurtEnemy; a mod entity counts as a living target). The level event 2013 fires at the victim's
    // supporting block as in attackMob.
    if (result.smash) {
        player_.vy = 0.01;
        const std::array<double, 3> impact = player_.smashImpactPosition();
        player_.setIgnoreFallDamageFromCurrentImpulse(true, impact[0], impact[1], impact[2]);
        playWorldSound(std::string(maceSmashSound(target->onGround, player_.fallDistance)), SoundSource::Players, 1.0f, 1.0f);
        levelEventParticles(2013, static_cast<int>(std::floor(target->x)), static_cast<int>(std::floor(target->y - 1.0e-5)),
                            static_cast<int>(std::floor(target->z)), 750);
    }
    // itemAttackInteraction: the post-attack enchantments (Wind Burst centred on the player; fire aspect has no mob to burn), then the
    // WEAPON component's wear and the mace's postHurtEnemy (a smash attack uses up the fall after Wind Burst has read it).
    applyPostAttackEffects(held, -1);
    if (result.smash) player_.fallDistance = 0.0;
    if (!held.isEmpty() && held.type().weapon) {
        addStat("used/" + held.type().name);
        if (!creative()) damageHeldTool(held.type().weaponDamagePerAttack);
    }
    // damageStatsAndHearts: the statistic counts what health the blow really took.
    const ModEntity* after = modEntities_.find(id);
    const float healthLost = after != nullptr ? healthBefore - after->health : healthBefore;
    stats_["custom/damage_dealt"] += meleeDamageDealtStat(healthLost);
    causeExhaustion(0.1f);
    return counted;
}

int GameSession::modEntityUnderCrosshair(const std::array<double, 3>& eye, const std::array<double, 3>& look, double maxDistance, double* distance) const {
    return modEntities_.pick(eye, look, maxDistance, distance);
}

// What a mod hears of its own entities: its step, the blows they take, the player's blow and their death. The list carries no callback of the mod's - every
// one of these is a call into the mod host, which finds the one mod the entity belongs to (ModEntity::modId) and fires the event there. A mod that is not
// loaded, or that did not ask for the `entities` group, hears nothing and the world behaves as it would without it.
void GameSession::wireModEntityHost() {
    ModEntityHost host;
    host.tick = [this](ModEntity& entity) {
        driveModEntity(entity);  // (before the mod's own say, which has the last word)
        if (wasm::ModHost* wasmHost = wasmMods()) wasmHost->entityTick(entity.modId, entity.id, entity.tag);
    };
    host.hurt = [this](ModEntity& entity, float& amount, ModDamage source) {
        if (wasm::ModHost* wasmHost = wasmMods()) amount = wasmHost->entityHurt(entity.modId, entity.id, entity.tag, amount, static_cast<int>(source));
    };
    host.attacked = [this](ModEntity& entity, float& amount) {
        if (wasm::ModHost* wasmHost = wasmMods()) amount = wasmHost->entityAttacked(entity.modId, entity.id, entity.tag, amount);
    };
    host.death = [this](ModEntity& entity, ModDamage killer) {
        if (wasm::ModHost* wasmHost = wasmMods()) wasmHost->entityDeath(entity.modId, entity.id, entity.tag, static_cast<int>(killer));
    };
    modEntities_.setHost(std::move(host));
}

void GameSession::tickModEntities() {
    if (modEntities_.size() != 0) modEntities_.tick(renderer_.level());  // (its own step first, then the world's physics)
    for (const int id : std::exchange(spentProjectiles_, {})) modEntities_.remove(id);
}

// The mod entity's own behaviour: going after the player, fleeing or wandering, and a projectile's strike.
void GameSession::driveModEntity(ModEntity& entity) {
    if (entity.dead()) return;
    if (entity.projectileDamage >= 0.0f) {
        const Aabb box = entity.box();
        std::string hit;
        if (entity.age > 0 && (entity.onGround || entity.horizontalCollision)) hit = "block";
        if (hit.empty() && mobSim_) {
            for (const Mob& mob : mobSim_->mobs()) {
                if (mob.dead() || !box.intersects(mob.box())) continue;
                hit = mob.species->id;
                (void)mobSim_->hurt(mob.id, entity.projectileDamage, entity.x - entity.vx, entity.z - entity.vz, 0.4f, true);
                break;
            }
        }
        // (the player only after it has had five ticks to leave whoever threw it)
        if (hit.empty() && entity.age > 5 && box.intersects(player_.boundingBox())) {
            hit = "player";
            if (entity.projectileDamage > 0.0f) mobHitsPlayer(entity.projectileDamage, entity.x - entity.vx, entity.z - entity.vz, 0.4f);
        }
        if (hit.empty()) return;
        entity.projectileDamage = -1.0f;  // (once)
        spentProjectiles_.push_back(entity.id);
        const std::string owner = entity.modId;
        const int id = entity.id;
        const double x = entity.x, y = entity.y, z = entity.z;
        if (wasm::ModHost* host = wasmMods()) host->entityImpact(owner, id, x, y, z, hit);
        return;
    }
    if (entity.aiCooldown > 0) --entity.aiCooldown;
    if (entity.aiGoal == 0) return;
    const double dx = player_.x - entity.x, dz = player_.z - entity.z;
    const double away = std::hypot(dx, dz);
    const bool sees = !creative() && !dead_ && away < 32.0;
    float heading = entity.yaw;
    double speed = entity.aiSpeed;
    if (entity.aiGoal == 3 || !sees) {  // wander: a new way every few seconds
        if (entity.aiCooldown == 0) {
            entity.yaw = randomFloat() * 360.0f;
            entity.aiCooldown = 60 + static_cast<int>(randomFloat() * 100.0f);
        }
        heading = entity.yaw;
        speed *= entity.aiCooldown > 40 ? 0.5 : 0.0;
    } else {
        heading = static_cast<float>(std::atan2(-dx, dz) * 180.0 / 3.14159265358979) + (entity.aiGoal == 2 ? 180.0f : 0.0f);
        entity.yaw = heading;
        const double reach = static_cast<double>(entity.width) / 2.0 + 1.0;
        if (entity.aiGoal == 1 && away < reach && std::abs(player_.y - entity.y) < 2.0) {
            speed = 0.0;
            if (entity.attackDamage > 0.0f && entity.aiCooldown == 0) {
                entity.aiCooldown = 20;
                mobHitsPlayer(entity.attackDamage, entity.x, entity.z, 0.4f);
            }
        }
    }
    if (entity.hurtTime > 0) return;  // (knocked back: let it fly)
    const double radians = static_cast<double>(heading) * 3.14159265358979 / 180.0;
    entity.vx = -std::sin(radians) * speed;
    entity.vz = std::cos(radians) * speed;
    if (speed > 0.0 && entity.horizontalCollision && entity.onGround) entity.vy = 0.42;  // (a step up)
}

// A picture a mod's model names. The packs are asked first — a mod brings its assets as a resource pack (<mods>/<modid>/pack.mcmeta and assets/), and
// the client lists the mods folder as a pack folder — and then the mod's own folder, so that a mod's model has its picture whether or not the player
// turned that pack on in Resource Packs. A picture that is not there is looked for once and then forgotten (a missing picture is not the crash of a
// frame loop).
const Texture2D* GameSession::modEntityTexture(const std::string& location) {
    if (location.empty()) return nullptr;
    if (const auto found = modEntityTextures_.find(location); found != modEntityTextures_.end()) return found->second.get();
    if (modEntityTexturesMissing_.count(location) != 0) return nullptr;
    const ResourceLocation where = ResourceLocation::parse(location);
    std::optional<std::vector<unsigned char>> bytes = resources_.readBytes(where);
    if ((!bytes || bytes->empty()) && !services_.modsDir.empty()) {
        std::ifstream file(services_.modsDir / where.ns / "assets" / where.ns / where.path, std::ios::binary);
        if (file) bytes = std::vector<unsigned char>(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
    }
    if (bytes && !bytes->empty()) {
        if (auto image = decodePng(*bytes); image && !image->empty()) {
            auto texture = std::make_unique<Texture2D>(*image, FilterMode::Nearest);
            const Texture2D* raw = texture.get();
            modEntityTextures_.emplace(location, std::move(texture));
            return raw;
        }
    }
    modEntityTexturesMissing_.insert(location);
    falcon::log::line("mod entity: no picture '%s' (the mod's own folder, <mods>/%s/assets/%s/%s, has none)\n", location.c_str(), where.ns.c_str(), where.ns.c_str(),
                      where.path.c_str());
    return nullptr;
}

// A mod's own model, cut into the faces entity_draw draws once (modEntityPart), with the picture and the tint each box is drawn with. A model is
// known by what it is made of (modEntityModelKey), so two entities of the same kind share one.
const std::vector<GameSession::ModEntityPartDraw>& GameSession::modEntityModel(const ModEntityModel& model) {
    const std::string key = modEntityModelKey(model);
    if (const auto found = modEntityModels_.find(key); found != modEntityModels_.end()) return found->second;
    // A mod that turns a part every tick makes a new model every tick: the cache is dropped when it grows past this rather than growing without end (the
    // models still in use are built again on the next frame).
    if (modEntityModels_.size() > 256) modEntityModels_.clear();
    std::vector<ModEntityPartDraw> made;
    made.reserve(model.parts.size());
    for (const ModModelPart& part : model.parts) {
        ModEntityPartDraw draw;
        draw.part = modEntityPart(part);
        draw.texture = modEntityTexture(part.texture.empty() ? model.texture : part.texture);
        draw.tint = part.tint;
        made.push_back(std::move(draw));
    }
    return modEntityModels_.emplace(key, std::move(made)).first->second;
}

// The mod entities of this frame, drawn where the game draws entities: after the solid and cutout terrain and before the see-through blocks, so that
// water and glass blend over one that is in them. A block state or an item is its own model, placed by the entity's yaw and scale (the same two
// matrices a mod display's model is placed by); a mod's own model is its boxes, posed by the same code that poses a mob's parts.
void GameSession::renderModEntities(const std::array<double, 3>& camPos) {
    if (modEntities_.size() == 0) return;
    const Matrix4f viewProj = renderer_.viewProjection();
    const double renderBlocks = static_cast<double>(renderDistance()) * 16.0;
    const double maxDistSq = renderBlocks * renderBlocks;
    const std::array<float, 3> fogColor = renderer_.fogColor();
    const std::array<float, 2> fogRange = renderer_.fogRange(static_cast<float>(renderBlocks));
    const std::array<float, 2> envFog = renderer_.envFog();
    const double partial = partialTick_;
    const float partialF = static_cast<float>(partial);
    for (const ModEntity& entity : modEntities_.all()) {
        if (entity.dead() && entity.deathTime >= 20) continue;  // (a dead one lies there for a second, as a mob does)
        const int cx = chunkOf(static_cast<int>(std::floor(entity.x)));
        const int cz = chunkOf(static_cast<int>(std::floor(entity.z)));
        if (!renderer_.isChunkVisible(cx, cz)) continue;
        const double px = entity.xo + (entity.x - entity.xo) * partial;
        const double py = entity.yo + (entity.y - entity.yo) * partial;
        const double pz = entity.zo + (entity.z - entity.zo) * partial;
        const double dx = px - camPos[0], dy = py - camPos[1], dz = pz - camPos[2];
        if (dx * dx + dy * dy + dz * dz > maxDistSq) continue;
        if (entity.modelKind == ModEntityModelKind::None) continue;
        const float yaw = entity.yawo + wrapDegrees(entity.yaw - entity.yawo) * partialF;
        int sky = 15, block = 0;
        renderer_.lightAtWithCarried(static_cast<int>(std::floor(px)), static_cast<int>(std::floor(py + 1.0)), static_cast<int>(std::floor(pz)), sky, block);
        const std::array<float, 3> light = entityLightColor(sky, block, effectiveGamma());
        // The game's red over one that was hit (OverlayTexture: 30% red while its hurt time runs, and while it lies dead).
        const float hurt = entity.dead() ? 1.0f : entity.hurtTime > 0 ? std::max(0.0f, (static_cast<float>(entity.hurtTime) - partialF) / 10.0f) : 0.0f;
        if (services_.options.entityShadows) {
            renderer_.addEntityShadow(px, py, pz, 0.45 * static_cast<double>(std::max(entity.scale, 0.1f)));
        }
        if (entity.modelKind == ModEntityModelKind::Custom) {
            if (mobs_ == nullptr) continue;  // (the mob shader is what draws a model of boxes: without it there is nothing to draw with)
            for (const ModEntityPartDraw& draw : modEntityModel(entity.model)) {
                if (draw.texture == nullptr) continue;  // (a picture the mod did not bring: its box is not drawn)
                mobs_->renderModPart(viewProj, camPos, draw.part, *draw.texture, {px, py, pz}, yaw, entity.scale, draw.tint, light, hurt, fogColor, fogRange, envFog);
            }
            continue;
        }
        // A block state's model, or an item's as a display stands it up, about the middle of the entity's own 0..1 space.
        HandRenderer::DisplayModel model;
        if (entity.modelKind == ModEntityModelKind::Block) {
            // (the biome's tint is read where the block stands in the world, not where it is on the screen)
            model = hand_.blockDisplayModel(entity.block, static_cast<int>(std::floor(entity.x)), static_cast<int>(std::floor(entity.y)), static_cast<int>(std::floor(entity.z)));
        } else {
            model = hand_.displayModel(entity.stack, "fixed");
            model.transform = DisplayTransform{};  // (a mod entity's model is drawn as it is: its yaw and scale are its own)
        }
        if (model.empty) continue;
        for (MeshVertex& vertex : model.vertices) {
            vertex.sky = static_cast<std::uint8_t>(sky * 17);
            vertex.block = static_cast<std::uint8_t>(block * 17);
        }
        const Matrix4f base = translationMatrix(dx, dy, dz) * yawMatrix(yaw) * scaleMatrix(entity.scale, entity.scale, entity.scale);
        const Matrix4f place = entity.modelKind == ModEntityModelKind::Item ? itemTransformMatrix(model.transform) : Matrix4f::identity();
        renderer_.drawHeld(viewProj * (base * place * translationMatrix(-0.5, -0.5, -0.5)), base * place * translationMatrix(-0.5, -0.5, -0.5), IrisObject::Entities, model.vertices, fogColor, fogRange, envFog, model.texture, model.sheet);
    }
}

// FALCON_TEST_MOD_ENTITIES=1 (or "all"), or a comma list of "block", "item", "custom" and "faller": those in a row three blocks in front of the
// player once the world is ready — a block state standing on the ground, a half-size item hanging where it was put (no gravity), a model of the
// mod's own boxes cut out of a picture the game already has, and one dropped from six blocks up so that its fall, its landing and the shot the ground
// gives it are in a capture. Nothing in a scripted run can summon one yet, so this is how the pass is looked at (a test aid, as FALCON_TEST_DISPLAYS
// is).
void GameSession::spawnTestModEntities() {
    static const char* const setting = std::getenv("FALCON_TEST_MOD_ENTITIES");
    static bool done = false;
    if (setting == nullptr || setting[0] == '\0' || done || !ready_ || remote_) return;
    done = true;
    const std::string asked = setting;
    const bool all = asked == "1" || asked == "all";
    const auto wants = [&](const char* kind) { return all || asked.find(kind) != std::string::npos; };
    const double yaw = static_cast<double>(player_.yaw) * kDeg;
    const double fx = -std::sin(yaw), fz = std::cos(yaw);
    const double sx = fz, sz = -fx;  // across the way the player looks: the row's own direction
    const double x = player_.x + fx * 3.0, y = player_.y + 1.0, z = player_.z + fz * 3.0;
    const auto spawn = [&](ModEntity entity, const char* what) {
        entity.modId = "falcon_test";
        const int id = spawnModEntity(std::move(entity));
        const ModEntity* made = findModEntity(id);
        if (made != nullptr) {
            falcon::log::line("FALCON_TEST_MOD_ENTITIES: %s #%d at %.1f %.1f %.1f (%s %.1f/%.1f)\n", what, id, made->x, made->y, made->z, made->type.c_str(),
                              static_cast<double>(made->health), static_cast<double>(made->maxHealth));
        }
    };

    if (wants("block")) {
        ModEntity entity;
        entity.type = "block test";
        entity.modelKind = ModEntityModelKind::Block;
        entity.block = blockRegistry().find("oak_log").value_or(Block::Air);
        entity.width = 1.0f;
        entity.height = 1.0f;
        entity.scale = 1.0f;
        entity.x = x - sx * 2.4;
        entity.y = y + 1.0;  // (in the air: it falls onto the ground and stays there)
        entity.z = z - sz * 2.4;
        spawn(std::move(entity), "block");
    }
    if (wants("item")) {
        ModEntity entity;
        entity.type = "item test";
        entity.modelKind = ModEntityModelKind::Item;
        if (const auto gem = itemRegistry().find("diamond")) entity.stack = ItemStack(*gem, 1);
        entity.width = 0.5f;
        entity.height = 0.5f;
        entity.scale = 0.5f;
        entity.noGravity = true;  // (a hologram: it hangs where it was put)
        entity.noCollision = true;
        entity.x = x - sx * 0.8;
        entity.y = y + 1.0;
        entity.z = z - sz * 0.8;
        spawn(std::move(entity), "item");
    }
    if (wants("custom")) {
        // The mod's own boxes: a two-block post and a head, cut out of a picture the game already has (a mod brings its own in its pack folder; a
        // test aid cannot), with the head tinted a little so both the picture and the tint are in the shot.
        ModEntity entity;
        entity.type = "custom test";
        entity.modelKind = ModEntityModelKind::Custom;
        entity.width = 0.8f;
        entity.height = 1.8f;
        entity.model.texture = "minecraft:textures/block/quartz_block_side.png";
        ModModelPart post;
        post.name = "post";
        post.pivot = {0.0f, 24.0f, 0.0f};
        post.rotation = {0.0f, 0.7853982f, 0.0f};  // (an eighth of a turn, so a square post shows it is turned at all)
        post.origin = {-4.0f, -24.0f, -4.0f};
        post.size = {8.0f, 24.0f, 8.0f};
        post.uv = {0.0f, 0.0f};
        post.textureSize = {16.0f, 16.0f};
        ModModelPart head;
        head.name = "head";
        head.pivot = {0.0f, 24.0f, 0.0f};
        head.origin = {-6.0f, -36.0f, -6.0f};
        head.size = {12.0f, 12.0f, 12.0f};
        head.uv = {0.0f, 0.0f};
        head.textureSize = {16.0f, 16.0f};
        head.tint = {1.0f, 0.7f, 0.4f};  // (an orange head over a white post: the tint is per part)
        entity.model.parts = {post, head};
        entity.x = x + sx * 0.8;
        entity.y = y;
        entity.z = z + sz * 0.8;
        spawn(std::move(entity), "custom");
    }
    if (wants("faller")) {
        ModEntity entity;
        entity.type = "faller test";
        entity.modelKind = ModEntityModelKind::Block;
        entity.block = blockRegistry().find("stone").value_or(Block::Air);
        entity.width = 0.9f;
        entity.height = 0.9f;
        entity.scale = 0.9f;
        entity.lifetime = 600;  // (thirty seconds: long enough for any capture, and it goes by itself)
        entity.persistent = true;  // (a test aid that is also the save: FALCON_SAVE=1 keeps it)
        entity.x = x + sx * 2.4;
        entity.y = y + 6.0;
        entity.z = z + sz * 2.4;
        entity.state = NbtTag::compound().put("note", NbtTag::ofString("dropped by the test aid"));
        spawn(std::move(entity), "faller");
    }
}

}  // namespace falcon
