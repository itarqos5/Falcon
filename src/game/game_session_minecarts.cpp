#include "falcon/game/game_session.hpp"
#include "game_session_internal.hpp"
#include "falcon/util/log.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>

// GameSession: minecarts put down in a world of this computer. MinecartItem.use puts a cart on the rail the player looks at; a right click
// boards it; it follows its rails with AbstractMinecart's own motion (src/world/minecart.cpp), and the player who sits in it only pushes it
// when it stands still (OldMinecartBehavior).
// A cart presses a detector rail and shows a powered one lit, and it is saved with the dimension it is in.

namespace falcon {

using namespace session;

namespace {

// How many slots a cart's container has (MinecartChest.getContainerSize 27, MinecartHopper.getContainerSize 5); none for the other carts.
int cartStorageSize(const std::string& type) {
    if (type == "chest_minecart") return 27;
    if (type == "hopper_minecart") return 5;
    return 0;
}

// One item of `from` into the first slot of `to` that takes it: a stack of its own kind with room, or an empty slot (HopperBlockEntity.addItem).
bool putOneCartItem(ItemStack& from, Container& to) {
    for (int slot = 0; slot < to.size(); ++slot) {
        ItemStack& into = to.item(slot);
        if (into.isEmpty()) {
            into = from.copyWithCount(1);
        } else if (isSameItemSameComponents(into, from) && into.count < into.maxStackSize()) {
            into.grow(1);
        } else {
            continue;
        }
        from.shrink(1);
        if (from.isEmpty()) from = ItemStack();
        to.setChanged();
        return true;
    }
    return false;
}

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

namespace {

// Column-major 4x4 matrices, as HandRenderer's place is (M4 in hand_renderer.cpp uses the same layout and turns the same way).
using Mat = std::array<double, 16>;

Mat mulMat(const Mat& a, const Mat& b) {
    Mat out{};
    for (int c = 0; c < 4; ++c) {
        for (int r = 0; r < 4; ++r) {
            double sum = 0.0;
            for (int k = 0; k < 4; ++k) sum += a[static_cast<std::size_t>(k * 4 + r)] * b[static_cast<std::size_t>(c * 4 + k)];
            out[static_cast<std::size_t>(c * 4 + r)] = sum;
        }
    }
    return out;
}

Mat translateMat(double x, double y, double z) {
    return {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, x, y, z, 1};
}

Mat uniformScaleMat(double s) {
    return {s, 0, 0, 0, 0, s, 0, 0, 0, 0, s, 0, 0, 0, 0, 1};
}

// Turns about +Y by `degrees` (the same turn as M4's rotY).
Mat rotateYMat(double degrees) {
    const double radians = degrees * 3.14159265358979323846 / 180.0;
    const double c = std::cos(radians), s = std::sin(radians);
    return {c, 0, -s, 0, 0, 1, 0, 0, s, 0, c, 0, 0, 0, 0, 1};
}

// AbstractMinecart.getDefaultDisplayOffset (6; a chest cart 8, a hopper cart 1) and the block each variant shows in its body
// (MinecartChest, MinecartFurnace, MinecartTNT, MinecartHopper, MinecartCommandBlock). A spawner cart shows a mob, not a block: not drawn.
struct MinecartDisplay {
    const char* block = "";
    int offset = 6;
};

bool minecartDisplay(const std::string& type, MinecartDisplay& out) {
    if (type == "chest_minecart") out = {"chest", 8};
    else if (type == "furnace_minecart") out = {"furnace", 6};
    else if (type == "tnt_minecart") out = {"tnt", 6};
    else if (type == "hopper_minecart") out = {"hopper", 1};
    else if (type == "command_block_minecart") out = {"command_block", 6};
    else return false;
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
    // Entity.startRiding: GameEvent.ENTITY_MOUNT at the cart's position (frequency 6), which a sculk sensor in range hears.
    if (redstone_ && !remote_) {
        redstone_->vibrate(static_cast<int>(std::floor(cart->body.x)), static_cast<int>(std::floor(cart->body.y)), static_cast<int>(std::floor(cart->body.z)),
                           vibration::entityMount);
    }
    // (and a warden hears it: its listener tag has entity_mount, and the rider is the one who did it)
    if (mobSim_ && !remote_) mobSim_->hearVibration(cart->body.x, cart->body.y, cart->body.z, true, survivalBars(), false);
}

void GameSession::dismountLocalMinecart() {
    LocalMinecart* cart = localMinecart(ridingMinecartId_);
    ridingMinecartId_ = -1;
    if (cart != nullptr) {
        // Entity.removeVehicle: GameEvent.ENTITY_DISMOUNT at the cart's position (frequency 5), which a sculk sensor in range hears.
        if (redstone_ && !remote_) {
            redstone_->vibrate(static_cast<int>(std::floor(cart->body.x)), static_cast<int>(std::floor(cart->body.y)), static_cast<int>(std::floor(cart->body.z)),
                               vibration::entityDismount);
        }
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
// player's blow breaks it at once and nothing is dropped. The rest of the swing is Player.attack's, as for a boat: sprint knockback
// sound, the non-living push straight along the look (0.1 up), a sword sweep, the visual effects, post-attack enchantments (Wind
// Burst bursts) and exhaustion; no mace bounce/shockwave/fall reset and no wear on a target that is not a LivingEntity.
void GameSession::attackLocalMinecart(int id) {
    LocalMinecart* cart = localMinecart(id);
    if (cart == nullptr) return;
    const ItemStack& held = inventory_.selectedItem();
    const EnchantmentRegistry* registry = held.enchantments.empty() ? nullptr : enchantments();
    const MeleeResult result = blowDamage(false);
    if (result.skipped) return;  // Player.attack returns before any sound, hurt or wear when the charged base and enchantment bonus are not positive
    if (result.sprintKnockback) playWorldSound("entity.player.attack.knockback", SoundSource::Players, 1.0f, 1.0f);
    const float radians = player_.yaw * 0.017453292f;
    const double sinYaw = static_cast<double>(static_cast<float>(std::sin(static_cast<double>(radians))));
    const double cosYaw = static_cast<double>(static_cast<float>(std::cos(static_cast<double>(radians))));
    const Aabb cartBox = cart->body.boundingBox();
    cart->body.hurt(result.damage);
    if (creative()) {
        destroyLocalMinecart(id, false);
    } else if (cart->body.damage > 40.0f) {
        destroyLocalMinecart(id, true);
    }
    // causeExtraKnockback for a non-living target: push(-sin*amount, 0.1, cos*amount) adds to the velocity.
    const float knockbackBonus = registry != nullptr ? meleeKnockbackBonus(enchantmentEffectValue(held, "minecraft:knockback", *registry)) : 0.0f;
    const float extraKnockback = meleeExtraKnockback(knockbackBonus, result.sprintKnockback);
    if (extraKnockback > 0.0f) {
        if (LocalMinecart* still = localMinecart(id); still != nullptr) {
            still->body.vx += -sinYaw * static_cast<double>(extraKnockback);
            still->body.vy += 0.1;
            still->body.vz += cosYaw * static_cast<double>(extraKnockback);
        }
        player_.vx *= 0.6;
        player_.vz *= 0.6;
        player_.sprinting = false;
    }
    if (result.sweep) sweepAttack(result, held, registry, cartBox, -1);
    const MeleeVisualEffects visuals = meleeVisualEffects(result);
    if (!visuals.sound.empty()) playWorldSound(std::string(visuals.sound), SoundSource::Players, 1.0f, 1.0f);
    if (visuals.crit || visuals.magicCrit) {
        const double cx = (cartBox.minX + cartBox.maxX) * 0.5, cz = (cartBox.minZ + cartBox.maxZ) * 0.5;
        const double width = cartBox.maxX - cartBox.minX, height = cartBox.maxY - cartBox.minY;
        if (visuals.crit) particles_.spawnAttack(cx, cartBox.minY, cz, width, height, false);
        if (visuals.magicCrit) particles_.spawnAttack(cx, cartBox.minY, cz, width, height, true);
    }
    applyPostAttackEffects(held, -1);
    causeExhaustion(0.1f);
}

// MinecartChest.interact / MinecartHopper.interact: the container of the cart opens for the player, who stays on their feet.
void GameSession::openLocalContainerCart(int id) {
    LocalMinecart* cart = localMinecart(id);
    if (cart == nullptr || remote_) return;
    const auto text = [this](const std::string& key) { return services_.language.get(key); };
    if (cart->type == "hopper_minecart") openLocalMenu(RemoteMenuKind::Hopper, 0, &cart->items, false, text("entity.minecraft.hopper_minecart"), StorageKind::None, nullptr);
    else openLocalMenu(RemoteMenuKind::Chest, 3, &cart->items, false, text("entity.minecraft.chest_minecart"), StorageKind::None, nullptr);
}

// MinecartHopper.suckInItems: one item from the container on the block above the cart (the middle of the cart, plus one), else the items lying in
// the cart's box grown 0.25 sideways, a stack at a time. The game runs it each tick the cart is enabled.
void GameSession::tryHopperCart(LocalMinecart& cart) {
    if (remote_ || !cart.hopperEnabled) return;
    const int bx = static_cast<int>(std::floor(cart.body.x));
    const int by = static_cast<int>(std::floor(cart.body.y + 0.5));
    const int bz = static_cast<int>(std::floor(cart.body.z));
    if (hopperPull(bx, by, bz, cart.items)) return;
    const double x = cart.body.x, y = cart.body.y, z = cart.body.z;
    const Aabb box{x - 0.49 - 0.25, y, z - 0.49 - 0.25, x + 0.49 + 0.25, y + MinecartBody::kHeight, z + 0.49 + 0.25};
    for (ItemEntity& entity : itemEntities_.items()) {
        if (entity.stack.isEmpty() || !entity.box().intersects(box)) continue;
        bool took = false;
        while (!entity.stack.isEmpty() && putOneCartItem(entity.stack, cart.items)) took = true;
        if (took) return;
    }
}

// MinecartFurnace.addFuel: coal or charcoal adds 3600 ticks of fuel while there is room for them (32000 at most), and the cart is pushed along the
// horizontal from the player through the cart. The item is used up unless the player is in creative.
bool GameSession::fuelLocalFurnaceCart(int id, ItemStack& stack) {
    LocalMinecart* cart = localMinecart(id);
    if (cart == nullptr || remote_ || cart->type != "furnace_minecart") return false;
    const std::string& name = stack.type().name;
    if (name != "coal" && name != "charcoal") return false;
    if (cart->fuel + 3600 > 32000) return false;
    cart->fuel += 3600;
    cart->body.pushX = cart->body.x - player_.x;
    cart->body.pushZ = cart->body.z - player_.z;
    if (!creative()) stack.shrink(1);
    return true;
}

// MinecartCommandBlock.interact: an operator (or a session with commands allowed) is let in to write the cart's command; anyone else is not.
void GameSession::openCommandCart(int id) {
    if (remote_ || localMinecart(id) == nullptr || !(info_.allowCommands || permissionLevel_ >= 2)) return;
    commandEditCart_ = id;
    commandEditRequested_ = true;
}

// The screen closes when the cart is gone or the player has walked more than six blocks from it.
bool GameSession::commandEditValid() const {
    for (const LocalMinecart& cart : localMinecarts_) {
        if (cart.id != commandEditCart_) continue;
        const double dx = cart.body.x - player_.x, dy = cart.body.y - player_.y, dz = cart.body.z - player_.z;
        return dx * dx + dy * dy + dz * dz <= 36.0;
    }
    return false;
}

std::string GameSession::commandEditText() const {
    for (const LocalMinecart& cart : localMinecarts_) {
        if (cart.id == commandEditCart_) return cart.command;
    }
    return std::string();
}

void GameSession::finishCommandEdit(const std::string& command) {
    for (LocalMinecart& cart : localMinecarts_) {
        if (cart.id != commandEditCart_) continue;
        cart.command = command;
        break;
    }
    commandEditCart_ = -1;
}

void GameSession::destroyLocalMinecart(int id, bool dropItem) {
    for (auto it = localMinecarts_.begin(); it != localMinecarts_.end(); ++it) {
        if (it->id != id) continue;
        // MinecartTNT.destroy: a moving TNT cart, or a lit one, does not drop as an item: it goes off with a fuse of 0 to 38 ticks instead.
        const double speedSq = it->body.vx * it->body.vx + it->body.vz * it->body.vz;
        if (dropItem && it->type == "tnt_minecart" && it->fuse < 0 && speedSq >= 0.01 && physics_ && physics_->tntExplodes()) {
            it->fuse = static_cast<int>(randomFloat() * 20.0f) + static_cast<int>(randomFloat() * 20.0f);
            return;
        }
        if (ridingMinecartId_ == id) dismountLocalMinecart();
        if (it->detector[1] >= 0) pressDetectorRail(it->detector[0], it->detector[1], it->detector[2], false);  // (the rail it was standing on lets go)
        if (dropItem && gameRuleOn("entity_drops")) {
            if (const auto item = itemRegistry().find(it->type); item && *item != Item::Air) {
                itemEntities_.spawn(ItemStack(*item, 1), it->body.x, it->body.y + MinecartBody::kHeight * 0.5, it->body.z, 0.0, 0.0, 0.0, 10, randomFloat() * 6.2831855f);
            }
            // MinecartContainer.destroy: what was in the chest comes out with the cart (Containers.dropContents).
            for (int slot = 0; slot < it->items.size(); ++slot) {
                const ItemStack stack = it->items.item(slot);
                if (stack.isEmpty()) continue;
                itemEntities_.spawn(stack, it->body.x, it->body.y + MinecartBody::kHeight * 0.5, it->body.z, (randomFloat() - 0.5) * 0.2, 0.2, (randomFloat() - 0.5) * 0.2, 10, randomFloat() * 6.2831855f);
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
// AbstractArrow.onHitEntity on a minecart: the arrow is used up. A burning one lights a TNT cart, which blows up from the arrow's speed
// (MinecartTNT.hurtServer: the explosion is at once); any other takes the arrow's damage as a hit does (VehicleEntity.hurtServer), and breaks at more than 40.
void GameSession::arrowsHitCarts() {
    if (remote_ || mobSim_ == nullptr) return;
    for (Projectile& shot : mobSim_->projectiles()) {
        if (shot.kind != Projectile::Kind::Arrow || shot.stuck != 0 || shot.age >= 10000) continue;
        for (LocalMinecart& cart : localMinecarts_) {
            const Aabb box = cart.body.boundingBox();
            if (shot.x < box.minX || shot.x > box.maxX || shot.y < box.minY || shot.y > box.maxY || shot.z < box.minZ || shot.z > box.maxZ) continue;
            const double speed = std::sqrt(shot.vx * shot.vx + shot.vy * shot.vy + shot.vz * shot.vz);
            const int id = cart.id;
            shot.age = 100000;
            if (cart.type == "tnt_minecart" && shot.flame && physics_ != nullptr && physics_->tntExplodes()) {
                const float power = static_cast<float>(4.0 + 1.0 * static_cast<double>(randomFloat()) * 1.5 * std::min(speed, 5.0));
                const double x = cart.body.x, y = cart.body.y, z = cart.body.z;
                destroyLocalMinecart(id, false);
                physics_->explode(x, y, z, power, false);
            } else {
                cart.body.hurt(static_cast<float>(std::ceil(speed * static_cast<double>(shot.damage))));
                if (cart.body.damage > 40.0f) destroyLocalMinecart(id, true);
            }
            break;  // (the cart list may have changed: the arrow is used up)
        }
    }
}

void GameSession::tickLocalMinecarts() {
    if (localMinecarts_.empty()) return;
    arrowsHitCarts();
    const Level& level = renderer_.level();
    const RailSignal power = [this](int x, int y, int z) { return railSignal(x, y, z); };
    static const bool logTicks = std::getenv("FALCON_MINECART_LOG") != nullptr;
    std::vector<std::pair<int, double>> blasts;  // TNT carts that go off at the end of this tick: the id, and the speed squared they had
    std::vector<std::pair<int, std::string>> commandRuns;  // command block carts that run their command at the end of this tick: the id, and the command
    for (LocalMinecart& cart : localMinecarts_) {
        const ChunkPos pos{chunkOf(static_cast<int>(std::floor(cart.body.x))), chunkOf(static_cast<int>(std::floor(cart.body.z)))};
        if (level.chunk(pos) == nullptr) continue;  // out of range: a cart that is not loaded does not move
        cart.xo = cart.body.x;
        cart.yo = cart.body.y;
        cart.zo = cart.body.z;
        cart.yawo = cart.body.yaw;
        cart.tilto = cart.body.tilt;
        cart.body.furnace = cart.type == "furnace_minecart";
        cart.body.inWater = registry_->state(renderer_.level().block(static_cast<int>(std::floor(cart.body.x)), static_cast<int>(std::floor(cart.body.y + 0.5)),
                                                                   static_cast<int>(std::floor(cart.body.z)))).has(kStateWater);
        // NewMinecartBehavior.getMaxSpeed: the rule is blocks a second, the body moves in ticks.
        cart.body.maxSpeed = std::atoi(gameRuleValue("max_minecart_speed").c_str()) / 20.0;
        // ServerPlayer.getLastClientMoveIntent, for the rider: the keys held (a step each way, none when both or neither), brought to a length of one
        // on a diagonal and turned with the rider's yaw as Entity.getInputVector turns it. A screen that has the keys gives none.
        double riderX = 0.0, riderZ = 0.0;
        if (cart.id == ridingMinecartId_ && steeringThisTick_) {
            const PlayerInput keys = sampleInput();
            const double left = keys.left == keys.right ? 0.0 : keys.left ? 1.0 : -1.0;
            const double forward = keys.forward == keys.backward ? 0.0 : keys.forward ? 1.0 : -1.0;
            if (left != 0.0 || forward != 0.0) {
                const double len = std::sqrt(left * left + forward * forward);
                const double lx = left / len, lz = forward / len;
                const double yaw = static_cast<double>(player_.yaw) * 0.017453292519943295;
                riderX = lx * std::cos(yaw) - lz * std::sin(yaw);
                riderZ = lz * std::cos(yaw) + lx * std::sin(yaw);
            }
        }
        cart.body.tick(level, power, cart.id == ridingMinecartId_, riderX, riderZ);
        // MinecartTNT.causeFallDamage: a TNT cart that lands from three blocks or more goes off, its blast taken from the fall over ten, squared
        // (the speed squared explode() is given).
        if (cart.type == "tnt_minecart" && cart.body.landedFall >= 3.0f) {
            const double fallBlast = cart.body.landedFall / 10.0;
            blasts.emplace_back(cart.id, fallBlast * fallBlast);
        }
        // MinecartFurnace.tick: the fuel burns a tick at a time, and with none left the push is gone.
        if (cart.body.furnace) {
            if (cart.fuel > 0) --cart.fuel;
            if (cart.fuel <= 0) cart.body.pushX = cart.body.pushZ = 0.0;
            // MinecartFurnace.tick: while it burns, a furnace cart gives out a large smoke puff one time in four.
            if (cart.fuel > 0 && randomInt(4) == 0) particles_.spawnNamed("large_smoke", cart.body.x, cart.body.y + 0.8, cart.body.z, 0.0, 0.0, 0.0);
        }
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
        // Blocks.ACTIVATOR_RAIL: NewMinecartBehavior calls AbstractMinecart.activateMinecart every tick a cart is on one, with the rail's POWERED
        // state. A powered rail does none of that; it only pushes the cart along.
        const bool onActivator = cart.body.onRails && registry_->type(level.block(cart.body.railCell[0], cart.body.railCell[1], cart.body.railCell[2])).name == "activator_rail";
        const bool activatorLit = onActivator && registry_->get(level.block(cart.body.railCell[0], cart.body.railCell[1], cart.body.railCell[2]), "powered") == "true";
        // MinecartHopper.activateMinecart: the hopper cart is enabled while its rail is not powered.
        if (onActivator) cart.hopperEnabled = !activatorLit;
        // Minecart.activateMinecart (the plain cart): a lit activator rail throws off whoever rides it, and hits the cart -- it shakes, and its damage is
        // set to 50 (not added to, and only when it is not shaking already). That damage heals a point a tick and breaks the cart only when a blow lands
        // past 40, so the cart survives the rail.
        if (onActivator && activatorLit && cart.type == "minecart") {
            if (ridingMinecartId_ == cart.id) dismountLocalMinecart();
            if (cart.body.hurtTime == 0) {
                cart.body.hurtDir = -cart.body.hurtDir;
                cart.body.hurtTime = 10;
                cart.body.damage = 50.0f;
            }
        }
        if (cart.type == "hopper_minecart") tryHopperCart(cart);
        // MinecartCommandBlock.activateMinecart: a lit activator rail runs the command, and not again for four ticks (command_blocks_work turns it off).
        if (cart.type == "command_block_minecart" && activatorLit && !cart.command.empty() && gameRuleOn("command_blocks_work") &&
            gameTime() - cart.lastActivated >= 4) {
            cart.lastActivated = gameTime();
            commandRuns.emplace_back(cart.id, cart.command);
        }
        // MinecartTNT.tick and activateMinecart: a lit rail primes a TNT cart; a primed one counts its fuse down, and blows up when it reaches 0 or when it
        // runs into a wall at a speed of 0.1 or more.
        if (cart.type == "tnt_minecart") {
            const double speedSq = cart.body.vx * cart.body.vx + cart.body.vz * cart.body.vz;
            // MinecartTNT.activateMinecart: a lit activator rail primes it (primeFuse sets the fuse to 80); a powered rail only pushes it.
            // (primeFuse also plays entity.tnt.primed where the cart is, unless it is silent.)
            if (activatorLit && cart.fuse < 0 && physics_ && physics_->tntExplodes()) {
                cart.fuse = 80;
                const std::array<double, 3> at = {cart.body.x, cart.body.y, cart.body.z};
                playWorldSound("entity.tnt.primed", SoundSource::Blocks, 1.0f, 1.0f, &at);
            }
            if (cart.fuse > 0) {
                --cart.fuse;
                // MinecartTNT.tick: a lit cart puts out a smoke puff at its middle as the fuse burns.
                particles_.spawnNamed("smoke", cart.body.x, cart.body.y + 0.5, cart.body.z, 0.0, 0.0, 0.0);
            } else if (cart.fuse == 0) {
                blasts.emplace_back(cart.id, speedSq);
            }
            if (cart.body.horizontalCollision && speedSq >= 0.01) blasts.emplace_back(cart.id, speedSq);
        }
        if (logTicks) {
            const double speed = std::hypot(cart.body.vx, cart.body.vz);
            falcon::log::line("FALCON_MINECART: #%d %s at %.3f %.3f %.3f speed %.3f %s%s%s\n", cart.id, cart.type.c_str(), cart.body.x, cart.body.y, cart.body.z, speed,
                              cart.body.onRails ? "on a rail" : "off its rail", cart.body.poweredRailLit ? ", powered" : "",
                              cart.body.onDetectorRail ? ", detector" : "");
        }
    }
    // CommandRunner: a command block cart's command runs from where the cart is, and its @s is nobody the world has (no mob, no player).
    for (const auto& [id, command] : commandRuns) {
        const LocalMinecart* cart = localMinecart(id);
        if (cart == nullptr) continue;
        commandBlockRun_ = true;
        runCommandAs(command, false, -1, CommandOrigin{cart->body.x, cart->body.y, cart->body.z, 0.0f, 0.0f}, 0);
        commandBlockRun_ = false;
    }
    // MinecartTNT.explode: the blast is 4, and grows with the speed the cart had (up to 5 of it); the cart is gone when it goes off. Done after the loop,
    // since a blast removes blocks and carts.
    for (const auto& [id, speedSq] : blasts) {
        LocalMinecart* cart = localMinecart(id);
        if (cart == nullptr || physics_ == nullptr || !physics_->tntExplodes()) continue;
        const double speed = std::min(std::sqrt(speedSq), 5.0);
        const float power = static_cast<float>(4.0 + 1.0 * static_cast<double>(randomFloat()) * 1.5 * speed);
        const double x = cart->body.x, y = cart->body.y, z = cart->body.z;
        destroyLocalMinecart(id, false);
        physics_->explode(x, y, z, power, false);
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
        // AbstractMinecartRenderer.submit: the block in the body is drawn inside the cart's own place (lifted 0.375, turned with it), turned a
        // quarter, moved to the middle of the cart and scaled to three quarters, before the cart's model is mirrored (so it is not mirrored).
        MinecartDisplay display;
        if (minecartDisplay(cart.type, display)) {
            const Block shown = registry_->parse(std::string(display.block)).value_or(Block::Air);
            if (shown != Block::Air) {
                const Mat cartPlace = mulMat(translateMat(pose.position[0], pose.position[1], pose.position[2]),
                                             mulMat(rotateYMat(180.0 - static_cast<double>(pose.bodyYaw)), translateMat(0.0, 0.375, 0.0)));
                const Mat contents = mulMat(uniformScaleMat(0.75), mulMat(translateMat(-0.5, display.offset / 16.0, 0.5), rotateYMat(90.0)));
                const Mat place = mulMat(translateMat(-camPos[0], -camPos[1], -camPos[2]), mulMat(cartPlace, contents));
                hand_.renderCarriedBlock(renderer_, viewProj, shown, place, sky, block);
            }
        }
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
        for (int slot = 0; slot < cart.items.size(); ++slot) c.items.push_back(static_cast<const Container&>(cart.items).item(slot));
        c.fuel = cart.fuel;
        c.fuse = cart.fuse;
        c.command = cart.command;
        c.hopperEnabled = cart.hopperEnabled;
        c.pushX = cart.body.pushX;
        c.pushZ = cart.body.pushZ;
        c.portalCooldown = cart.portalCooldown;
        c.portalArrival = cart.portalArrival;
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
        cart.items = SimpleContainer(cartStorageSize(cart.type));
        cart.fuel = saved.fuel;
        cart.fuse = saved.fuse;
        cart.command = saved.command;
        cart.hopperEnabled = saved.hopperEnabled;
        cart.body.pushX = saved.pushX;
        cart.body.pushZ = saved.pushZ;
        cart.portalCooldown = saved.portalCooldown;
        cart.portalArrival = saved.portalArrival;
        for (std::size_t slot = 0; slot < saved.items.size() && slot < static_cast<std::size_t>(cart.items.size()); ++slot) cart.items.setItem(static_cast<int>(slot), saved.items[slot]);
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
    cart.items = SimpleContainer(cartStorageSize(type));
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
