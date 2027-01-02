#include "falcon/game/game_session.hpp"
#include "game_session_internal.hpp"
#include "falcon/util/log.hpp"

#include <algorithm>
#include <cmath>
#include <set>
#include <string_view>

// GameSession: boats put down in a world of this computer. BoatItem.use puts one on the water, ice or ground the player looks
// at; a right click on one boards it; the first rider (the player) steers it with AbstractBoat's own motion (src/world/boat.cpp),
// including the slide a boat keeps on ice; and it is saved with the dimension it is in.

namespace falcon {

using namespace session;

namespace {

bool isBoatItem(const std::string& name) {
    return name.size() > 5 && (name.compare(name.size() - 5, 5, "_boat") == 0 || name.compare(name.size() - 5, 5, "_raft") == 0);
}

bool isRaft(const std::string& name) { return name.size() >= 5 && name.compare(name.size() - 5, 5, "_raft") == 0; }

// The species whose class extends Animal in the game (directly, or through TamableAnimal, AbstractHorse, AbstractCow, AbstractChestedHorse
// or AbstractNautilus). AbstractBoat.getPassengerAttachmentPoint and calculatePassengerBodyYRot seat and turn these differently.
bool isAnimalSpecies(std::string_view id) {
    static const std::set<std::string_view> animals = {
        "armadillo", "axolotl", "bee", "camel", "camel_husk", "cat", "chicken", "cow", "mooshroom", "donkey", "horse", "llama", "mule",
        "skeleton_horse", "trader_llama", "zombie_horse", "fox", "frog", "goat", "happy_ghast", "hoglin", "nautilus", "zombie_nautilus",
        "ocelot", "panda", "parrot", "pig", "polar_bear", "rabbit", "sheep", "sniffer", "strider", "turtle", "wolf",
    };
    return animals.count(id) != 0;
}

float wrapYaw(float degrees) {
    float d = std::fmod(degrees, 360.0f);
    if (d >= 180.0f) d -= 360.0f;
    if (d < -180.0f) d += 360.0f;
    return d;
}

// Where the line from `origin` along `direction` first enters `box`, within `reach` (a slab test). False when it misses.
bool rayEntersAabb(const std::array<double, 3>& origin, const std::array<double, 3>& direction, const Aabb& box, double reach, double& distance) {
    double tMin = 0.0, tMax = reach;
    for (int a = 0; a < 3; ++a) {
        const double o = origin[static_cast<std::size_t>(a)], d = direction[static_cast<std::size_t>(a)];
        const double lo = box.min(a), hi = box.max(a);
        if (std::abs(d) < 1.0e-12) {
            if (o < lo || o > hi) return false;
            continue;
        }
        double t1 = (lo - o) / d, t2 = (hi - o) / d;
        if (t1 > t2) std::swap(t1, t2);
        tMin = std::max(tMin, t1);
        tMax = std::min(tMax, t2);
        if (tMin > tMax) return false;
    }
    if (tMin < 0.0 || tMin > reach) return false;
    distance = tMin;
    return true;
}

}  // namespace

// BoatItem.use: the place the player looks at, on the surface of water (ClipContext.Fluid.ANY stops there) or the face of a block.
bool GameSession::placeBoat(ItemStack& stack) {
    if (remote_ || stack.isEmpty() || !isBoatItem(stack.type().name)) return false;
    const auto look = Look{player_.yaw, player_.pitch}.forward();
    const std::array<double, 3> eye = player_.eyePosition(partialTick_);
    const double reach = kReach;
    const double blockDistance = target_ ? target_->distance : 1.0e9;
    double hitX = 0.0, hitY = 0.0, hitZ = 0.0;
    bool found = false;
    // Water stops the ray too, at the fluid's surface. (The block ray ignores liquids, so this walks the same line up to the block.)
    const double to = std::min(reach, blockDistance);
    for (double t = 0.0; t <= to; t += 0.02) {
        const double px = eye[0] + look[0] * t, py = eye[1] + look[1] * t, pz = eye[2] + look[2] * t;
        const int bx = static_cast<int>(std::floor(px)), by = static_cast<int>(std::floor(py)), bz = static_cast<int>(std::floor(pz));
        double surface = 0.0;
        if (boatWaterSurfaceAt(renderer_.level(), bx, by, bz, surface)) {
            hitX = px;
            hitY = surface;
            hitZ = pz;
            found = true;
            break;
        }
    }
    if (!found) {
        if (!target_) return false;
        hitX = eye[0] + look[0] * target_->distance;
        hitY = eye[1] + look[1] * target_->distance;
        hitZ = eye[2] + look[2] * target_->distance;
        if (target_->face == kUp) hitY = static_cast<double>(target_->y) + 1.0;  // standing on the top of the block it was aimed at
    }
    BoatBody boat;
    boat.x = hitX;
    boat.y = hitY;
    boat.z = hitZ;
    boat.yaw = player_.yaw;
    if (boat.collides(renderer_.level())) return false;
    LocalBoat placed;
    placed.body = boat;
    placed.type = stack.type().name;
    placed.id = nextBoatId_++;
    placed.xo = boat.x;
    placed.yo = boat.y;
    placed.zo = boat.z;
    placed.yawo = boat.yaw;
    if (placed.type.find("_chest_") != std::string::npos) placed.chest = std::make_shared<SimpleContainer>(27);
    localBoats_.push_back(placed);
    if (!creative()) {
        stack.shrink(1);
        if (stack.isEmpty()) stack = ItemStack();
    }
    return true;
}

int GameSession::localBoatUnderCrosshair(const std::array<double, 3>& eye, const std::array<double, 3>& look, double maxDistance, double* distance) const {
    int best = -1;
    double bestDistance = maxDistance;
    for (const LocalBoat& boat : localBoats_) {
        double hit = 0.0;
        if (rayEntersAabb(eye, look, boat.body.boundingBox(), maxDistance, hit) && hit < bestDistance) {
            bestDistance = hit;
            best = boat.id;
        }
    }
    if (best >= 0 && distance != nullptr) *distance = bestDistance;
    return best;
}

GameSession::LocalBoat* GameSession::localBoat(int id) {
    for (LocalBoat& boat : localBoats_) {
        if (boat.id == id) return &boat;
    }
    return nullptr;
}

void GameSession::boardLocalBoat(int id) {
    LocalBoat* boat = localBoat(id);
    if (boat == nullptr) return;
    // AbstractBoat.interact and AbstractChestBoat.interact: sneaking, or with no seat left, a chest boat opens its chest.
    const bool full = static_cast<int>(boat->mobs.size()) >= boatSeats(*boat);
    if (boat->chest && (full || isDown("key.sneak"))) {
        openBoatChest(*boat);
        return;
    }
    if (full || isDown("key.sneak") || boat->body.underwaterTicks >= 60) return;
    stopUsingItem();
    if (usingSpyglass_) stopUsingSpyglass();
    ridingBoatId_ = id;
    ridingEntity_ = -1;
    player_.yaw = player_.yawO = boat->body.yaw;
    const int index = static_cast<int>(boat->mobs.size());  // (behind whoever got in first, who steers: the player then only sits)
    const std::array<double, 3> seat = boat->body.seat(isRaft(boat->type), index, index + 1, boat->chest != nullptr);
    player_.setPosition(seat[0], seat[1], seat[2]);
    player_.xo = player_.x;
    player_.yo = player_.y;
    player_.zo = player_.z;
    player_.yawO = player_.yaw;
    player_.pitchO = player_.pitch;
    player_.vx = player_.vy = player_.vz = 0.0;
    player_.fallDistance = 0.0;
    if (physics_) physics_->reset();
    // Entity.startRiding: GameEvent.ENTITY_MOUNT at the boat's position (frequency 6), which a sculk sensor in range hears.
    if (redstone_ && !remote_) {
        redstone_->vibrate(static_cast<int>(std::floor(boat->body.x)), static_cast<int>(std::floor(boat->body.y)), static_cast<int>(std::floor(boat->body.z)),
                           vibration::entityMount);
    }
    // (and a warden hears it: its listener tag has entity_mount, and the rider is the one who did it)
    if (mobSim_ && !remote_) mobSim_->hearVibration(boat->body.x, boat->body.y, boat->body.z, true, survivalBars(), false);
    // Entity.startRiding: START_RIDING_TRIGGER for the player, with the boat's passengers as the vehicle's own (a goat that got in first, for
    // ride_a_boat_with_a_goat: the predicate's vehicle passenger, as the fact "passenger=goat").
    std::set<std::string> passengers;
    for (const int aboardId : boat->mobs) {
        if (const Mob* aboard = mobSim_ ? mobSim_->find(aboardId) : nullptr; aboard != nullptr) passengers.insert("passenger=" + std::string(aboard->species->id));
    }
    advancementEvent("started_riding", boat->type, {}, {}, {}, {}, {}, -1, -1.0, passengers);
}

void GameSession::dismountLocalBoat() {
    LocalBoat* boat = localBoat(ridingBoatId_);
    ridingBoatId_ = -1;
    handsBusy_ = false;
    if (boat != nullptr) {
        // Entity.removeVehicle: GameEvent.ENTITY_DISMOUNT at the boat's position (frequency 5), which a sculk sensor in range hears.
        if (redstone_ && !remote_) {
            redstone_->vibrate(static_cast<int>(std::floor(boat->body.x)), static_cast<int>(std::floor(boat->body.y)), static_cast<int>(std::floor(boat->body.z)),
                               vibration::entityDismount);
        }
        // AbstractBoat.getDismountLocationForPassenger: beside the boat, the way the rider faces, where there is a floor out of the water;
        // else on top of the boat.
        std::array<double, 3> out = {boat->body.x, boat->body.y + static_cast<double>(BoatBody::kHeight), boat->body.z};
        const double reach = (BoatBody::kWidth * std::sqrt(2.0) + 0.6 + 1.0e-5) / 2.0;
        const float radians = player_.yaw * 0.017453292f;
        const double fx = -std::sin(radians), fz = std::cos(radians);
        const double scale = reach / std::max(std::abs(fx), std::abs(fz));
        const double tx = boat->body.x + fx * scale, tz = boat->body.z + fz * scale;
        const int bx = static_cast<int>(std::floor(tx)), bz = static_cast<int>(std::floor(tz));
        const int by = static_cast<int>(std::floor(boat->body.boundingBox().maxY));
        double water = 0.0;
        if (!boatWaterSurfaceAt(renderer_.level(), bx, by - 1, bz, water)) {
            for (int y = by; y >= by - 1; --y) {
                // DismountHelper: the floor of this cell is the top of its shape, or of the one under it.
                double floor = -1.0;
                for (double probe = 0.999; probe >= -0.001; probe -= 0.0625) {
                    if (aabbCollides(renderer_.level(), {tx - 0.01, y + probe - 0.01, tz - 0.01, tx + 0.01, y + probe, tz + 0.01})) {
                        floor = std::max(0.0, probe);
                        break;
                    }
                }
                if (floor < 0.0) continue;
                const double at = y + floor + 1.0e-3;
                if (aabbCollides(renderer_.level(), {tx - 0.3, at, tz - 0.3, tx + 0.3, at + 1.8, tz + 0.3})) continue;
                out = {tx, at, tz};
                break;
            }
        }
        player_.setPosition(out[0], out[1], out[2]);
        player_.xo = player_.x;
        player_.yo = player_.y;
        player_.zo = player_.z;
    }
    player_.vx = player_.vy = player_.vz = 0.0;
    player_.fallDistance = 0.0;
    if (physics_) physics_->reset();
}

// Player.attack on a boat: the blow's damage counts ten times (VehicleEntity.hurtServer); past 40 the boat breaks. A creative
// player's blow breaks it at once, and the broken boat puts itself down as an item (VehicleEntity.destroy). The rest of the swing
// follows Player.attack: sprint knockback sound, the hit's knockback push (a non-living target is pushed straight along the look and
// up 0.1), a sword sweep, the visual effects, post-attack enchantments (Wind Burst bursts; fire aspect needs a mob) and exhaustion.
// A boat is no LivingEntity: hurtEnemy/postHurtEnemy do not run on it, so no mace bounce, shockwave or fall reset, and no wear.
void GameSession::attackLocalBoat(int id) {
    LocalBoat* boat = localBoat(id);
    if (boat == nullptr) return;
    const ItemStack& held = inventory_.selectedItem();
    const EnchantmentRegistry* registry = held.enchantments.empty() ? nullptr : enchantments();
    const MeleeResult result = blowDamage(false);
    if (result.skipped) return;  // Player.attack returns before any sound, hurt or wear when the charged base and enchantment bonus are not positive
    if (result.sprintKnockback) playWorldSound("entity.player.attack.knockback", SoundSource::Players, 1.0f, 1.0f);
    const float radians = player_.yaw * 0.017453292f;
    const double sinYaw = static_cast<double>(static_cast<float>(std::sin(static_cast<double>(radians))));
    const double cosYaw = static_cast<double>(static_cast<float>(std::cos(static_cast<double>(radians))));
    const Aabb boatBox = boat->body.boundingBox();
    boat->body.hurt(result.damage);
    if (creative()) {
        destroyLocalBoat(id, false);  // (an instabuild blow discards it: no drop)
    } else if (boat->body.damage > 40.0f) {
        destroyLocalBoat(id, true);
    }
    // causeExtraKnockback for a target that is not a living body: target.push(-sin*amount, 0.1, cos*amount) adds to the motion, and
    // only an amount over zero slows the attacker and ends their sprint.
    const float knockbackBonus = registry != nullptr ? meleeKnockbackBonus(enchantmentEffectValue(held, "minecraft:knockback", *registry)) : 0.0f;
    const float extraKnockback = meleeExtraKnockback(knockbackBonus, result.sprintKnockback);
    if (extraKnockback > 0.0f) {
        if (LocalBoat* still = localBoat(id); still != nullptr) {
            still->body.vx += -sinYaw * static_cast<double>(extraKnockback);
            still->body.vy += 0.1;
            still->body.vz += cosYaw * static_cast<double>(extraKnockback);
        }
        player_.vx *= 0.6;
        player_.vz *= 0.6;
        player_.sprinting = false;
    }
    if (result.sweep) sweepAttack(result, held, registry, boatBox, -1);
    const MeleeVisualEffects visuals = meleeVisualEffects(result);
    if (!visuals.sound.empty()) playWorldSound(std::string(visuals.sound), SoundSource::Players, 1.0f, 1.0f);
    if (visuals.crit || visuals.magicCrit) {
        const double cx = (boatBox.minX + boatBox.maxX) * 0.5, cz = (boatBox.minZ + boatBox.maxZ) * 0.5;
        const double width = boatBox.maxX - boatBox.minX, height = boatBox.maxY - boatBox.minY;
        if (visuals.crit) particles_.spawnAttack(cx, boatBox.minY, cz, width, height, false);
        if (visuals.magicCrit) particles_.spawnAttack(cx, boatBox.minY, cz, width, height, true);
    }
    applyPostAttackEffects(held, -1);
    causeExhaustion(0.1f);
}

void GameSession::destroyLocalBoat(int id, bool dropItem) {
    for (auto it = localBoats_.begin(); it != localBoats_.end(); ++it) {
        if (it->id != id) continue;
        if (ridingBoatId_ == id) dismountLocalBoat();
        if (openBoatChestId_ == id) containerCloseRequested_ = true;
        if (it->chest && gameRuleOn("entity_drops")) {  // (Containers.dropContents: whatever broke it, the chest spills)
            for (int slot = 0; slot < it->chest->size(); ++slot) {
                if (!it->chest->item(slot).isEmpty()) itemEntities_.spawn(it->chest->item(slot), it->body.x, it->body.y + 0.3, it->body.z, 0.0, 0.1, 0.0, 10, randomFloat() * 6.2831855f);
            }
            it->chest->clearContent();
        }
        if (dropItem && gameRuleOn("entity_drops")) {
            if (const auto item = itemRegistry().find(it->type); item && *item != Item::Air) {
                itemEntities_.spawn(ItemStack(*item, 1), it->body.x, it->body.y + static_cast<double>(BoatBody::kHeight) * 0.5, it->body.z, 0.0, 0.0, 0.0, 10,
                                    randomFloat() * 6.2831855f);
            }
        }
        localBoats_.erase(it);
        return;
    }
}

// /summon of a boat or a raft: it appears where it was asked for, facing south as a summoned entity does.
bool GameSession::summonBoat(const std::string& type, double x, double y, double z) {
    if (remote_ || !isBoatItem(type)) return false;
    LocalBoat placed;
    placed.type = type;
    placed.body.x = x;
    placed.body.y = y;
    placed.body.z = z;
    placed.id = nextBoatId_++;
    placed.xo = x;
    placed.yo = y;
    placed.zo = z;
    if (type.find("_chest_") != std::string::npos) placed.chest = std::make_shared<SimpleContainer>(27);
    localBoats_.push_back(placed);
    return true;
}

// FALCON_TEST_BOATS: a boat put down in front of the player, for a scripted look at it (a test aid, as FALCON_TEST_MOBS is).
bool GameSession::spawnTestBoat(const std::string& type) {
    if (remote_ || !isBoatItem(type)) return false;
    const auto look = Look{player_.yaw, 0.0f}.forward();
    LocalBoat placed;
    placed.type = type;
    placed.body.x = player_.x + look[0] * 2.5;
    placed.body.y = player_.y;
    placed.body.z = player_.z + look[2] * 2.5;
    placed.body.yaw = player_.yaw;
    placed.id = nextBoatId_++;
    placed.xo = placed.body.x;
    placed.yo = placed.body.y;
    placed.zo = placed.body.z;
    placed.yawo = placed.body.yaw;
    if (placed.type.find("_chest_") != std::string::npos) placed.chest = std::make_shared<SimpleContainer>(27);
    localBoats_.push_back(placed);
    falcon::log::line("FALCON_TEST_BOATS: %s at %.1f %.1f %.1f\n", type.c_str(), placed.body.x, placed.body.y, placed.body.z);  // (a test aid says where it put it)
    return true;
}

// Every boat in a loaded chunk ticks, as the game ticks the entities it has in them; the one the player steers takes their keys.
void GameSession::tickLocalBoats(const BoatInput& ridden, bool steering) {
    if (localBoats_.empty()) return;
    const Level& level = renderer_.level();
    for (LocalBoat& boat : localBoats_) {
        const ChunkPos pos{chunkOf(static_cast<int>(std::floor(boat.body.x))), chunkOf(static_cast<int>(std::floor(boat.body.z)))};
        if (level.chunk(pos) == nullptr) continue;  // out of range: a boat that is not loaded does not move
        boat.xo = boat.body.x;
        boat.yo = boat.body.y;
        boat.zo = boat.body.z;
        boat.yawo = boat.body.yaw;
        const bool aboard = boat.id == ridingBoatId_;
        const bool driven = steering && aboard && boat.mobs.empty();  // (the first one in steers)
        boat.body.playerAboard = aboard;
        boat.body.tick(level, driven ? ridden : BoatInput{});
        if (aboard) handsBusy_ = driven && (ridden.left || ridden.right || ridden.up || ridden.down);
        // AbstractBoat.getPaddleSound, from the side the paddle is on; nothing in the air.
        for (int i = 0; i < 2; ++i) {
            if (!boat.body.stroke(i) || boat.body.status() == BoatStatus::InAir) continue;
            const float radians = boat.body.yaw * 0.017453292f;
            const double vx = -std::sin(radians), vz = std::cos(radians);
            const std::array<double, 3> at = {boat.body.x + (i == 1 ? -vz : vz), boat.body.y, boat.body.z + (i == 1 ? vx : -vx)};
            playWorldSound(boat.body.status() == BoatStatus::OnLand ? "entity.boat.paddle_land" : "entity.boat.paddle_water", SoundSource::Neutral, 1.0f,
                           0.8f + 0.4f * randomFloat(), &at);
        }
        if (boat.body.underwaterTicks >= 60 || boat.body.ejectRiders) {
            boat.mobs.clear();
            if (aboard) dismountLocalBoat();
        }
    }
    pushLocalBoats();
}

void GameSession::openBoatChest(LocalBoat& boat) {
    openBoatChestId_ = boat.id;
    openLocalMenu(RemoteMenuKind::Chest, 3, boat.chest.get(), false, services_.language.get("entity.minecraft." + boat.type), StorageKind::None, nullptr);
    // (the window keeps the chest alive if the boat breaks under it)
    remoteMenu_->onRemoved = [this, before = remoteMenu_->onRemoved, keep = boat.chest] {
        before();
        openBoatChestId_ = -1;
    };
}

// AbstractBoat.tick's end and Entity.push: lily pads break, whatever touches the sides shoves and is shoved, and a creature that fits gets in
// while there is a seat and no player steering.
void GameSession::pushLocalBoats() {
    // Entity.push: apart along the line between them, a twentieth of a block a tick at most.
    const auto shove = [](double ax, double az, double bx, double bz, double& px, double& pz) {
        double dx = bx - ax, dz = bz - az;
        double most = std::max(std::abs(dx), std::abs(dz));
        if (most < 0.01) return false;
        most = std::sqrt(most);
        dx /= most;
        dz /= most;
        const double scale = std::min(1.0, 1.0 / most) * 0.05;
        px = dx * scale;
        pz = dz * scale;
        return true;
    };
    for (LocalBoat& boat : localBoats_) {
        const Aabb box = boat.body.boundingBox();
        for (int x = static_cast<int>(std::floor(box.minX)); x <= static_cast<int>(std::floor(box.maxX)); ++x) {
            for (int z = static_cast<int>(std::floor(box.minZ)); z <= static_cast<int>(std::floor(box.maxZ)); ++z) {
                const int y = static_cast<int>(std::floor(box.minY));
                if (!isBlockNamed(renderer_.level().block(x, y, z), "lily_pad")) continue;
                setBlock(x, y, z, Block::Air);
                if (const auto pad = itemRegistry().find("lily_pad")) itemEntities_.spawn(ItemStack(*pad, 1), x + 0.5, y + 0.2, z + 0.5, 0.0, 0.0, 0.0, 10, randomFloat() * 6.2831855f);
            }
        }
        const Aabb around{box.minX - 0.2, box.minY + 0.01, box.minZ - 0.2, box.maxX + 0.2, box.maxY - 0.01, box.maxZ + 0.2};
        const bool ridden = boat.id == ridingBoatId_ || !boat.mobs.empty();
        double px = 0.0, pz = 0.0;
        if (boat.id != ridingBoatId_ && info_.gameType != 3 && !riding() && around.intersects(player_.boundingBox()) && player_.y <= boat.body.y &&
            shove(boat.body.x, boat.body.z, player_.x, player_.z, px, pz)) {
            player_.vx += px;
            player_.vz += pz;
            if (!ridden) {
                boat.body.vx -= px;
                boat.body.vz -= pz;
            }
        }
        for (LocalBoat& other : localBoats_) {
            if (&other == &boat || !around.intersects(other.body.boundingBox()) || !shove(boat.body.x, boat.body.z, other.body.x, other.body.z, px, pz)) continue;
            if (!ridden) {
                boat.body.vx -= px;
                boat.body.vz -= pz;
            }
        }
        if (mobSim_ == nullptr || boat.id == ridingBoatId_) continue;
        const EnchantmentRegistry* tags = enchantments();  // (where the game's entity type tags are read: the same files as the enchantments')
        for (const Mob& m : mobSim_->mobs()) {
            if (static_cast<int>(boat.mobs.size()) >= boatSeats(boat)) break;
            if (m.dead() || m.width >= static_cast<float>(BoatBody::kWidth) || !around.intersects(m.box())) continue;
            // AbstractBoat.tick: a living thing gets in unless it is in the cannot_be_pushed_onto_boats entity tag. The tag is read from the
            // game's data, not written here.
            bool taken = tags != nullptr && tags->entityTag("cannot_be_pushed_onto_boats", m.species->id);
            for (const LocalBoat& other : localBoats_) taken = taken || std::find(other.mobs.begin(), other.mobs.end(), m.id) != other.mobs.end();
            if (!taken) boat.mobs.push_back(m.id);
        }
    }
}

void GameSession::seatBoatMobs() {
    if (mobSim_ == nullptr) return;
    for (LocalBoat& boat : localBoats_) {
        const int aboard = static_cast<int>(boat.mobs.size()) + (boat.id == ridingBoatId_ ? 1 : 0);
        int index = 0;
        std::erase_if(boat.mobs, [&](int id) {
            Mob* m = mobSim_->find(id);
            if (m == nullptr || m->dead()) return true;
            const bool animal = isAnimalSpecies(m->species->id);
            const std::array<double, 3> seat = boat.body.seat(isRaft(boat.type), index++, aboard, boat.chest != nullptr, animal);
            m->x = seat[0];
            m->y = seat[1] + 0.6;  // (the seat allows for the player's own attachment, which a creature has not)
            m->z = seat[2];
            m->xo = m->x - (boat.body.x - boat.xo);
            m->yo = m->y - (boat.body.y - boat.yo);
            m->zo = m->z - (boat.body.z - boat.zo);
            m->vx = m->vy = m->vz = 0.0;
            m->fallDistance = 0.0;
            m->yawo = boat.yawo;
            // AbstractBoat.calculatePassengerBodyYRot: an Animal in a full boat faces a quarter turn off the boat's way, to the left or the
            // right by its id's parity (the game's getId() % 2).
            const bool full = aboard >= boatSeats(boat);
            m->yaw = boat.body.yaw + (animal && full ? (m->id % 2 == 0 ? 90.0f : 270.0f) : 0.0f);
            return false;
        });
    }
}

void GameSession::renderLocalBoats(const std::array<double, 3>& camPos) {
    if (remote_ || !mobs_ || localBoats_.empty()) return;
    const Matrix4f viewProj = renderer_.viewProjection();
    const float partial = static_cast<float>(partialTick_);
    const double maxDist = static_cast<double>(renderDistance()) * 16.0;
    const double maxDistSq = maxDist * maxDist;
    const float fogEnd = static_cast<float>(renderDistance()) * 16.0f;
    const std::array<float, 3> fogColor = renderer_.fogColor();
    const std::array<float, 2> fogRange = renderer_.fogRange(fogEnd);
    const auto envFog = renderer_.envFog();
    for (const LocalBoat& boat : localBoats_) {
        if (!MobRenderer::supports(boat.type)) continue;
        const int cx = chunkOf(static_cast<int>(std::floor(boat.body.x)));
        const int cz = chunkOf(static_cast<int>(std::floor(boat.body.z)));
        if (!renderer_.isChunkVisible(cx, cz)) continue;
        const double dx = boat.body.x - camPos[0], dz = boat.body.z - camPos[2];
        if (dx * dx + dz * dz > maxDistSq) continue;
        MobPose pose;
        pose.position = {boat.xo + (boat.body.x - boat.xo) * partialTick_, boat.yo + (boat.body.y - boat.yo) * partialTick_,
                         boat.zo + (boat.body.z - boat.zo) * partialTick_};
        pose.bodyYaw = boat.yawo + wrapYaw(boat.body.yaw - boat.yawo) * partial;
        pose.paddleRowing[0] = boat.body.rowingTime(0, partial);
        pose.paddleRowing[1] = boat.body.rowingTime(1, partial);
        pose.boatUnderwater = boat.body.status() == BoatStatus::UnderWater || boat.body.status() == BoatStatus::UnderFlowingWater;
        // AbstractBoatRenderer: while a blow's shake lasts the boat rocks about its length, a little more the more damage it has taken.
        const float hurt = static_cast<float>(boat.body.hurtTime) - partial;
        const float damageTime = std::max(boat.body.damage - partial, 0.0f);
        pose.boatShake = hurt > 0.0f ? std::sin(hurt) * hurt * damageTime / 10.0f * static_cast<float>(boat.body.hurtDir) : 0.0f;
        int sky = 15, block = 0;
        renderer_.lightAtWithCarried(static_cast<int>(std::floor(pose.position[0])), static_cast<int>(std::floor(pose.position[1] + 0.5)),
                                     static_cast<int>(std::floor(pose.position[2])), sky, block);
        pose.light = entityLightColor(sky, block, static_cast<float>(services_.options.gamma));
        mobs_->render(viewProj, camPos, boat.type, pose, fogColor, fogRange, envFog);
    }
}

std::vector<SavedBoat> GameSession::savedBoats() const {
    std::vector<SavedBoat> out;
    out.reserve(localBoats_.size());
    for (const LocalBoat& boat : localBoats_) {
        SavedBoat b;
        b.type = boat.type;
        b.x = boat.body.x;
        b.y = boat.body.y;
        b.z = boat.body.z;
        b.yaw = boat.body.yaw;
        b.vx = boat.body.vx;
        b.vy = boat.body.vy;
        b.vz = boat.body.vz;
        b.deltaRotation = boat.body.deltaRotation;
        b.portalCooldown = boat.portalCooldown;
        b.portalArrival = boat.portalArrival;
        if (boat.chest) {
            for (int slot = 0; slot < boat.chest->size(); ++slot) {
                if (!boat.chest->item(slot).isEmpty()) b.items.emplace_back(slot, boat.chest->item(slot));
            }
        }
        out.push_back(std::move(b));
    }
    return out;
}

void GameSession::loadBoats(const std::vector<SavedBoat>& boats) {
    localBoats_.clear();
    ridingBoatId_ = -1;
    nextBoatId_ = 1;
    for (const SavedBoat& saved : boats) {
        if (!isBoatItem(saved.type)) continue;
        LocalBoat boat;
        boat.body.x = saved.x;
        boat.body.y = saved.y;
        boat.body.z = saved.z;
        boat.body.yaw = saved.yaw;
        boat.body.vx = saved.vx;
        boat.body.vy = saved.vy;
        boat.body.vz = saved.vz;
        boat.body.deltaRotation = saved.deltaRotation;
        boat.type = saved.type;
        boat.portalCooldown = saved.portalCooldown;
        boat.portalArrival = saved.portalArrival;
        boat.id = nextBoatId_++;
        boat.xo = boat.body.x;
        boat.yo = boat.body.y;
        boat.zo = boat.body.z;
        boat.yawo = boat.body.yaw;
        if (boat.type.find("_chest_") != std::string::npos) {
            boat.chest = std::make_shared<SimpleContainer>(27);
            for (const auto& [slot, stack] : saved.items) boat.chest->item(slot) = stack;
        }
        localBoats_.push_back(std::move(boat));
    }
}

}  // namespace falcon
