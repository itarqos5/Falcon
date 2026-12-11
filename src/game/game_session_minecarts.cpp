#include "falcon/game/game_session.hpp"
#include "game_session_internal.hpp"
#include "falcon/util/log.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>

// GameSession: minecarts put down in a world of this computer. MinecartItem.use puts a cart on the rail the player looks at; a right click
// boards it; it follows its rails with AbstractMinecart's own motion (src/world/minecart.cpp) and the player who sits in it steers nothing.
// A cart presses a detector rail and shows a powered one lit, and it is saved with the dimension it is in.

namespace falcon {

using namespace session;

namespace {

bool isMinecartItem(const std::string& name) {
    return name == "minecart" || (name.size() > 9 && name.compare(name.size() - 9, 9, "_minecart") == 0);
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

// MinecartItem.use: the cart goes on the rail that was clicked, at the middle of the block a sixteenth above it (the top of the rail). A
// block that is not a rail takes no cart, as in the game.
bool GameSession::placeMinecart(ItemStack& stack) {
    if (remote_ || stack.isEmpty() || !isMinecartItem(stack.type().name) || !target_) return false;
    const Level& level = renderer_.level();
    const Block clicked = level.block(target_->x, target_->y, target_->z);
    const std::optional<RailShape> shape = railShapeOf(*registry_, clicked);
    if (!shape.has_value()) return false;
    MinecartBody cart;
    cart.x = static_cast<double>(target_->x) + 0.5;
    cart.y = static_cast<double>(target_->y) + MinecartBody::kRailTop;
    cart.z = static_cast<double>(target_->z) + 0.5;
    // The cart points along its rail, the way of the two that the player looks along (a powered rail sends it that way).
    const auto look = Look{player_.yaw, 0.0f}.forward();
    if (railShapeRunsAlongZ(*shape)) {
        cart.yaw = look[2] >= 0.0 ? 90.0f : 270.0f;  // (a cart's own yaw: 0 is east, 90 south)
    } else {
        cart.yaw = look[0] >= 0.0 ? 0.0f : 180.0f;
    }
    if (cart.collides(level)) return false;
    LocalMinecart placed;
    placed.body = cart;
    placed.type = stack.type().name;
    placed.id = nextMinecartId_++;
    placed.xo = cart.x;
    placed.yo = cart.y;
    placed.zo = cart.z;
    placed.yawo = cart.yaw;
    localMinecarts_.push_back(placed);
    if (!creative()) {
        stack.shrink(1);
        if (stack.isEmpty()) stack = ItemStack();
    }
    return true;
}

int GameSession::localMinecartUnderCrosshair(const std::array<double, 3>& eye, const std::array<double, 3>& look, double maxDistance, double* distance) const {
    int best = -1;
    double bestDistance = maxDistance;
    for (const LocalMinecart& cart : localMinecarts_) {
        double hit = 0.0;
        if (rayEntersAabb(eye, look, cart.body.boundingBox(), maxDistance, hit) && hit < bestDistance) {
            bestDistance = hit;
            best = cart.id;
        }
    }
    if (best >= 0 && distance != nullptr) *distance = bestDistance;
    return best;
}

GameSession::LocalMinecart* GameSession::localMinecart(int id) {
    for (LocalMinecart& cart : localMinecarts_) {
        if (cart.id == id) return &cart;
    }
    return nullptr;
}

void GameSession::boardLocalMinecart(int id) {
    LocalMinecart* cart = localMinecart(id);
    if (cart == nullptr) return;
    stopUsingItem();
    if (usingSpyglass_) stopUsingSpyglass();
    ridingMinecartId_ = id;
    ridingBoatId_ = -1;
    ridingEntity_ = -1;
    const std::array<double, 3> seat = cart->body.seat();
    player_.setPosition(seat[0], seat[1], seat[2]);
    player_.xo = player_.x;
    player_.yo = player_.y;
    player_.zo = player_.z;
    player_.yawO = player_.yaw;
    player_.pitchO = player_.pitch;
    player_.vx = player_.vy = player_.vz = 0.0;
    player_.fallDistance = 0.0;
    if (physics_) physics_->reset();
    // (a cart turns nobody: unlike a boat it leaves the rider's own look alone, as AbstractMinecart.positionRider does)
}

void GameSession::dismountLocalMinecart() {
    LocalMinecart* cart = localMinecart(ridingMinecartId_);
    ridingMinecartId_ = -1;
    if (cart != nullptr) {
        // Entity.stopRiding puts the rider out where the cart is (a little above its floor).
        player_.setPosition(cart->body.x, cart->body.y + MinecartBody::kHeight, cart->body.z);
        player_.xo = player_.x;
        player_.yo = player_.y;
        player_.zo = player_.z;
    }
    player_.vx = player_.vy = player_.vz = 0.0;
    player_.fallDistance = 0.0;
    if (physics_) physics_->reset();
}

// Player.attack on a cart: the blow's damage counts ten times (VehicleEntity.hurtServer); past 40 the cart breaks into its item. A creative
// player's blow breaks it at once and nothing is dropped.
void GameSession::attackLocalMinecart(int id) {
    LocalMinecart* cart = localMinecart(id);
    if (cart == nullptr) return;
    const Blow blow = blowDamage();
    const bool strong = blow.strength > 0.9f;
    const std::string sound = blow.crit ? "entity.player.attack.crit" : strong ? (player_.sprinting ? "entity.player.attack.knockback" : "entity.player.attack.strong") : "entity.player.attack.weak";
    playWorldSound(sound, SoundSource::Players, 1.0f, 1.0f);
    causeExhaustion(0.1f);
    cart->body.hurt(blow.damage);
    if (creative()) {
        destroyLocalMinecart(id, false);
    } else if (cart->body.damage > 40.0f) {
        destroyLocalMinecart(id, true);
    }
}

void GameSession::destroyLocalMinecart(int id, bool dropItem) {
    for (auto it = localMinecarts_.begin(); it != localMinecarts_.end(); ++it) {
        if (it->id != id) continue;
        if (ridingMinecartId_ == id) dismountLocalMinecart();
        if (it->detector[1] >= 0) pressDetectorRail(it->detector[0], it->detector[1], it->detector[2], false);  // (the rail it was standing on lets go)
        if (dropItem && gameRuleOn("entity_drops")) {
            if (const auto item = itemRegistry().find(it->type); item && *item != Item::Air) {
                itemEntities_.spawn(ItemStack(*item, 1), it->body.x, it->body.y + MinecartBody::kHeight * 0.5, it->body.z, 0.0, 0.0, 0.0, 10, randomFloat() * 6.2831855f);
            }
        }
        localMinecarts_.erase(it);
        return;
    }
}

// PoweredRailBlock.isRailPowered: the strongest redstone signal reaching the block there, or 0 when this world has no redstone to ask.
int GameSession::railSignal(int x, int y, int z) const { return redstone_ ? redstone_->bestNeighborSignal(x, y, z) : 0; }

// DetectorRailBlock.checkPressed: the rail's own "powered" property is the cart's, and the redstone system reads it from there.
void GameSession::pressDetectorRail(int x, int y, int z, bool on) {
    if (remote_) return;
    const Block block = renderer_.level().block(x, y, z);
    if (!isDetectorRail(*registry_, block)) return;
    const bool lit = registry_->get(block, "powered") == "true";
    if (lit == on) return;
    setBlock(x, y, z, registry_->with(block, "powered", on ? "true" : "false"));
}

// Every cart in a loaded chunk ticks, as the game ticks the entities it has in them. A cart takes no keys: it follows its rails. What it does
// to the rails under it (a detector rail pressed, a powered rail shown lit) is done here, where the world can be changed.
void GameSession::tickLocalMinecarts() {
    if (localMinecarts_.empty()) return;
    const Level& level = renderer_.level();
    const RailSignal power = [this](int x, int y, int z) { return railSignal(x, y, z); };
    static const bool logTicks = std::getenv("FALCON_MINECART_LOG") != nullptr;
    for (LocalMinecart& cart : localMinecarts_) {
        const ChunkPos pos{chunkOf(static_cast<int>(std::floor(cart.body.x))), chunkOf(static_cast<int>(std::floor(cart.body.z)))};
        if (level.chunk(pos) == nullptr) continue;  // out of range: a cart that is not loaded does not move
        cart.xo = cart.body.x;
        cart.yo = cart.body.y;
        cart.zo = cart.body.z;
        cart.yawo = cart.body.yaw;
        cart.tilto = cart.body.tilt;
        cart.body.tick(level, power, cart.id == ridingMinecartId_);
        // DetectorRailBlock: the rail under a cart is pressed while it is there, and let go when it leaves (or breaks).
        const std::array<int, 3> over = cart.body.onDetectorRail ? cart.body.railCell : std::array<int, 3>{-1, -1, -1};
        if (over != cart.detector) {
            if (cart.detector[1] >= 0) pressDetectorRail(cart.detector[0], cart.detector[1], cart.detector[2], false);
            if (over[1] >= 0) pressDetectorRail(over[0], over[1], over[2], true);
            cart.detector = over;
        }
        // PoweredRailBlock keeps its own "powered" property up to date; here the cart that rides it does, so a rail that redstone lights is
        // drawn lit and one that loses its power goes out.
        if (cart.body.onPoweredRail) {
            const std::array<int, 3>& cell = cart.body.railCell;
            const Block rail = level.block(cell[0], cell[1], cell[2]);
            if (isPoweredRail(*registry_, rail)) {
                const bool lit = registry_->get(rail, "powered") == "true";
                if (lit != cart.body.poweredRailLit) setBlock(cell[0], cell[1], cell[2], registry_->with(rail, "powered", cart.body.poweredRailLit ? "true" : "false"));
            }
        }
        if (logTicks) {
            const double speed = railShapeRunsAlongZ(cart.body.railShape) ? cart.body.vz : cart.body.vx;
            falcon::log::line("FALCON_MINECART: #%d %s at %.3f %.3f %.3f speed %.3f %s%s%s\n", cart.id, cart.type.c_str(), cart.body.x, cart.body.y, cart.body.z, speed,
                              cart.body.onRails ? "on a rail" : "off its rail", cart.body.poweredRailLit ? ", powered" : "",
                              cart.body.onDetectorRail ? ", detector" : "");
        }
    }
}

void GameSession::renderLocalMinecarts(const std::array<double, 3>& camPos) {
    if (remote_ || !mobs_ || localMinecarts_.empty()) return;
    const Matrix4f viewProj = renderer_.viewProjection();
    const float partial = static_cast<float>(partialTick_);
    const double maxDist = static_cast<double>(renderDistance()) * 16.0;
    const double maxDistSq = maxDist * maxDist;
    const float fogEnd = static_cast<float>(renderDistance()) * 16.0f;
    const std::array<float, 3> fogColor = renderer_.fogColor();
    const std::array<float, 2> fogRange = renderer_.fogRange(fogEnd);
    const auto envFog = renderer_.envFog();
    for (const LocalMinecart& cart : localMinecarts_) {
        if (!MobRenderer::supports(cart.type)) continue;
        const int cx = chunkOf(static_cast<int>(std::floor(cart.body.x)));
        const int cz = chunkOf(static_cast<int>(std::floor(cart.body.z)));
        if (!renderer_.isChunkVisible(cx, cz)) continue;
        const double dx = cart.body.x - camPos[0], dz = cart.body.z - camPos[2];
        if (dx * dx + dz * dz > maxDistSq) continue;
        MobPose pose;
        pose.position = {cart.xo + (cart.body.x - cart.xo) * partialTick_, cart.yo + (cart.body.y - cart.yo) * partialTick_,
                         cart.zo + (cart.body.z - cart.zo) * partialTick_};
        pose.bodyYaw = cart.yawo + wrapYaw(cart.body.yaw - cart.yawo) * partial;  // (the way it runs along its rail)
        pose.headPitch = cart.tilto + (cart.body.tilt - cart.tilto) * partial;   // (the tilt of a slope, which AbstractMinecartRenderer turns it by)
        int sky = 15, block = 0;
        renderer_.lightAtWithCarried(static_cast<int>(std::floor(pose.position[0])), static_cast<int>(std::floor(pose.position[1] + 0.5)),
                                     static_cast<int>(std::floor(pose.position[2])), sky, block);
        pose.light = entityLightColor(sky, block, static_cast<float>(services_.options.gamma));
        mobs_->render(viewProj, camPos, cart.type, pose, fogColor, fogRange, envFog);
    }
}

std::vector<SavedMinecart> GameSession::savedMinecarts() const {
    std::vector<SavedMinecart> out;
    out.reserve(localMinecarts_.size());
    for (const LocalMinecart& cart : localMinecarts_) {
        SavedMinecart c;
        c.type = cart.type;
        c.x = cart.body.x;
        c.y = cart.body.y;
        c.z = cart.body.z;
        c.yaw = cart.body.yaw;
        c.vx = cart.body.vx;
        c.vy = cart.body.vy;
        c.vz = cart.body.vz;
        out.push_back(std::move(c));
    }
    return out;
}

void GameSession::loadMinecarts(const std::vector<SavedMinecart>& minecarts) {
    localMinecarts_.clear();
    ridingMinecartId_ = -1;
    nextMinecartId_ = 1;
    for (const SavedMinecart& saved : minecarts) {
        if (!isMinecartItem(saved.type)) continue;
        LocalMinecart cart;
        cart.body.x = saved.x;
        cart.body.y = saved.y;
        cart.body.z = saved.z;
        cart.body.yaw = saved.yaw;
        cart.body.vx = saved.vx;
        cart.body.vy = saved.vy;
        cart.body.vz = saved.vz;
        cart.type = saved.type;
        cart.id = nextMinecartId_++;
        cart.xo = cart.body.x;
        cart.yo = cart.body.y;
        cart.zo = cart.body.z;
        cart.yawo = cart.body.yaw;
        localMinecarts_.push_back(std::move(cart));
    }
}

// FALCON_TEST_RAILS=<length>: a straight line of powered rails with a block of redstone beside each, laid in front of the player at the level
// of the block they stand on, so a cart put on it is pushed the whole way (a test aid, as FALCON_TEST_BOATS is). How many rails were laid.
int GameSession::layTestRails(int length) {
    if (remote_ || !ready_ || length <= 0) return 0;
    const auto look = Look{player_.yaw, 0.0f}.forward();
    const int dirX = std::abs(look[0]) > std::abs(look[2]) ? (look[0] > 0.0 ? 1 : -1) : 0;
    const int dirZ = dirX == 0 ? (look[2] >= 0.0 ? 1 : -1) : 0;
    const std::string_view shape = dirX != 0 ? "east_west" : "north_south";
    const std::optional<Block> rail = registry_->find("powered_rail");
    const std::optional<Block> redstone = registry_->find("redstone_block");
    if (!rail || !redstone) return 0;
    const Block track = registry_->with(*rail, "shape", shape);
    const Block beside = *redstone;
    const int x0 = static_cast<int>(std::floor(player_.x)), y = static_cast<int>(std::floor(player_.y)), z0 = static_cast<int>(std::floor(player_.z));
    int laid = 0;
    for (int i = 1; i <= length; ++i) {
        const int x = x0 + dirX * i, z = z0 + dirZ * i;
        if (setBlock(x, y, z, track)) ++laid;
        setBlock(x - dirZ, y, z + dirX, beside);
    }
    falcon::log::line("FALCON_TEST_RAILS: %d rails from %d %d %d along %s\n", laid, x0, y, z0, dirX != 0 ? "x" : "z");
    return laid;
}

// FALCON_TEST_MINECART=minecart[,ride]: a cart put down on the first rail near the spot in front of the player (or on the ground there when
// there is none), for a scripted look at it (a test aid, as FALCON_TEST_BOATS is). `ride` boards it.
bool GameSession::spawnTestMinecart(const std::string& type, bool ride) {
    if (remote_ || !isMinecartItem(type)) return false;
    const Level& level = renderer_.level();
    const auto look = Look{player_.yaw, 0.0f}.forward();
    const double aheadX = player_.x + look[0] * 2.5, aheadZ = player_.z + look[2] * 2.5;
    const int bx = static_cast<int>(std::floor(aheadX)), bz = static_cast<int>(std::floor(aheadZ));
    LocalMinecart cart;
    cart.type = type;
    cart.body.x = aheadX;
    cart.body.z = aheadZ;
    cart.body.y = player_.y;
    // A rail is what a cart is put on: the first one within four blocks below the player's feet at the spot in front (a test aid may place
    // the cart above a rail it cannot reach with a click).
    for (int y = static_cast<int>(std::floor(player_.y)) + 1; y >= static_cast<int>(std::floor(player_.y)) - 4; --y) {
        const std::optional<RailShape> shape = railShapeOf(*registry_, level.block(bx, y, bz));
        if (!shape.has_value()) continue;
        cart.body.x = static_cast<double>(bx) + 0.5;
        cart.body.y = static_cast<double>(y) + MinecartBody::kRailTop;
        cart.body.z = static_cast<double>(bz) + 0.5;
        cart.body.yaw = railShapeRunsAlongZ(*shape) ? (look[2] >= 0.0 ? 90.0f : 270.0f) : (look[0] >= 0.0 ? 0.0f : 180.0f);
        break;
    }
    cart.id = nextMinecartId_++;
    cart.xo = cart.body.x;
    cart.yo = cart.body.y;
    cart.zo = cart.body.z;
    cart.yawo = cart.body.yaw;
    const int id = cart.id;
    localMinecarts_.push_back(cart);
    falcon::log::line("FALCON_TEST_MINECART: %s at %.2f %.2f %.2f\n", type.c_str(), cart.body.x, cart.body.y, cart.body.z);
    if (ride) boardLocalMinecart(id);
    return true;
}

}  // namespace falcon
