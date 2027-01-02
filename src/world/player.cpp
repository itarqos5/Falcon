#include "falcon/world/player.hpp"
#include "player_internal.hpp"

#include "falcon/world/fluids.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <string>

// The local player's physics, tick by tick: the keys, sprint, flight,
// LivingEntity.aiStep (jump, travel), Entity.move / collide (blocks, step-up), the fluids and the pose. Float and
// double are used exactly where the game uses them: positions, velocities and fall distance are doubles; input, speed,
// friction, drag, rotation and the attribute casts are floats. Section numbers in comments refer to the research
// notes this was written from.

namespace falcon {

// ---------------------------------------------------------------------------------------------------------------
// Blocks and the world

Block Player::blockAt(int bx, int by, int bz) const { return level_->block(bx, by, bz); }

Block Player::blockAtFeet() const { return blockAt(mthFloor(x), mthFloor(y), mthFloor(z)); }

// The block at the feet, looked up once per tick.
Block Player::inBlockState() {
    if (!inBlockValid_ && level_ != nullptr) {
        inBlock_ = blockAtFeet();
        inBlockValid_ = true;
    }
    return inBlock_;
}

Aabb Player::boundingBox() const { return makeBox(x, y, z, dimensionsOf(pose_)); }

void Player::collectColliders(const Aabb& box, std::vector<Collider>& out) const {
    // (a player in the boots that walk on powder snow stands on that block instead of sinking into it: PowderSnowBlock.getCollisionShape;
    // one falling more than 2.5 blocks lands on it whatever the boots, FALLING_COLLISION_SHAPE)
    VoxelShape (*shapeOf)(Block) = fallDistance > 2.5 ? &fallingSnowShape : powderSnowBoots ? &powderSnowWalkableShape : &walkShape;
    forEachCollider<Collider>(
        *level_, box,
        [&](const Collider& c) {
            const bool scaffold = (traitsOf(blockRegistry(), blockAt(c.x, c.y, c.z)) & kScaffolding) != 0;
            if (!scaffold || (!keys_.shift && y >= c.y + 1.0 - 1.0E-5)) out.push_back(c);
            return false;
        },
        shapeOf);
}

bool Player::noCollision(const Aabb& box) const {
    return !forEachCollider<Collider>(*level_, box, [](const Collider&) { return true; }, &throughScaffoldingShape);
}

bool Player::collides(const Level& level, double px, double py, double pz) {
    return forEachCollider<Collider>(level, makeBox(px, py, pz, dimensionsOf(PlayerPose::Standing)).deflated(1.0E-7), [](const Collider&) { return true; });
}

bool Player::isFree(double dx, double dy, double dz) const {
    const Aabb box = boundingBox().moved(dx, dy, dz);
    if (!noCollision(box)) return false;
    // Level.containsAnyLiquid
    const BlockRegistry& registry = blockRegistry();
    for (int bz = mthFloor(box.minZ); bz < mthCeil(box.maxZ); ++bz) {
        for (int by = mthFloor(box.minY); by < mthCeil(box.maxY); ++by) {
            for (int bx = mthFloor(box.minX); bx < mthCeil(box.maxX); ++bx) {
                const StateInfo& s = registry.state(blockAt(bx, by, bz));
                if (s.has(kStateWater) || s.has(kStateLava)) return false;
            }
        }
    }
    return true;
}

bool Player::canFitIn(PlayerPose p) const { return noCollision(makeBox(x, y, z, dimensionsOf(p)).deflated(1.0E-7)); }

// Of the blocks the probe touches, the one whose middle is closest to the player; a tie goes
// to the one with the larger (y, z, x).
std::optional<Player::BlockPos> Player::findSupportingBlock(const Aabb& probe) const {
    std::optional<BlockPos> best;
    double bestDistance = 1.7976931348623157e308;
    forEachCollider<Collider>(*level_, probe, [&](const Collider& c) {
        const double dx = static_cast<double>(c.x) + 0.5 - x;
        const double dy = static_cast<double>(c.y) + 0.5 - y;
        const double dz = static_cast<double>(c.z) + 0.5 - z;
        const double d = dx * dx + dy * dy + dz * dz;
        bool better = d < bestDistance;
        if (!better && d == bestDistance && best) {
            better = best->y != c.y ? best->y < c.y : best->z != c.z ? best->z < c.z : best->x < c.x;
        }
        if (better) {
            best = BlockPos{c.x, c.y, c.z};
            bestDistance = d;
        }
        return false;
    });
    return best;
}

void Player::checkSupportingBlock(bool ground, const Vec3* movement) {
    if (ground) {
        const Aabb box = boundingBox();
        const Aabb probe{box.minX, box.minY - 1.0E-6, box.minZ, box.maxX, box.minY, box.maxZ};
        auto found = findSupportingBlock(probe);
        if (found || onGroundNoBlocks_) {
            supporting_ = found;
        } else if (movement != nullptr) {
            found = findSupportingBlock(probe.moved(-movement->x, 0.0, -movement->z));
            supporting_ = found;
        }
        onGroundNoBlocks_ = !found.has_value();
    } else {
        onGroundNoBlocks_ = false;
        supporting_.reset();
    }
}

// The block under the feet that counts for friction and the like.
Player::BlockPos Player::getOnPos(float offset) const {
    if (supporting_) {
        const BlockPos p = *supporting_;
        if (offset > 1.0E-5f) {
            const std::uint32_t t = traitsOf(blockRegistry(), blockAt(p.x, p.y, p.z));
            if ((static_cast<double>(offset) <= 0.5 && (t & kFence) != 0) || (t & kWall) != 0 || (t & kFenceGate) != 0) return p;
            return {p.x, mthFloor(y - static_cast<double>(offset)), p.z};
        }
        return p;
    }
    return {mthFloor(x), mthFloor(y - static_cast<double>(offset)), mthFloor(z)};
}

// ---------------------------------------------------------------------------------------------------------------
// Collision

Player::Vec3 Player::collideWithShapes(Vec3 v, const Aabb& box, const std::vector<Collider>& shapes) const {
    if (shapes.empty() && solidBoxes.empty()) return v;
    Vec3 allowed;
    const bool zFirst = std::abs(v.x) < std::abs(v.z);
    const int order[3] = {1, zFirst ? 2 : 0, zFirst ? 0 : 2};  // Direction.axisStepOrder: Y first, then the longer of X and Z
    for (const int axis : order) {
        double d = v.get(axis);
        if (d == 0.0) continue;
        const Aabb moved = box.moved(allowed.x, allowed.y, allowed.z);
        for (const Collider& c : shapes) {
            if (std::abs(d) < 1.0E-7) {
                d = 0.0;
                break;
            }
            d = c.shape.collide(axis, moved, d, c.x, c.y, c.z);
        }
        for (const Aabb& solid : solidBoxes) {
            const int a = (axis + 1) % 3, b = (axis + 2) % 3;
            if (moved.max(a) <= solid.min(a) + 1.0E-7 || moved.min(a) >= solid.max(a) - 1.0E-7 || moved.max(b) <= solid.min(b) + 1.0E-7 || moved.min(b) >= solid.max(b) - 1.0E-7) continue;
            if (d > 0.0 && moved.max(axis) <= solid.min(axis) + 1.0E-7) d = std::min(d, solid.min(axis) - moved.max(axis));
            if (d < 0.0 && moved.min(axis) >= solid.max(axis) - 1.0E-7) d = std::max(d, solid.max(axis) - moved.min(axis));
        }
        allowed.set(axis, d);
    }
    return allowed;
}

// The move the blocks allow, and a step up onto a ledge of up to the step height.
Player::Vec3 Player::collide(Vec3 delta) const {
    const Aabb box = boundingBox();
    std::vector<Collider> shapes;
    Vec3 r = delta;
    if (delta.lengthSqr() != 0.0) {
        collectColliders(box.expandedTowards(delta.x, delta.y, delta.z), shapes);
        r = collideWithShapes(delta, box, shapes);
    }
    const bool xBlocked = delta.x != r.x;
    const bool yBlocked = delta.y != r.y;
    const bool zBlocked = delta.z != r.z;
    const bool landing = yBlocked && delta.y < 0.0;
    const float maxUp = static_cast<float>(attributes.stepHeight);
    if (maxUp > 0.0f && (landing || onGround) && (xBlocked || zBlocked)) {
        const Aabb base = landing ? box.moved(0.0, r.y, 0.0) : box;
        Aabb sweep = base.expandedTowards(delta.x, static_cast<double>(maxUp), delta.z);
        if (!landing) sweep = sweep.expandedTowards(0.0, -9.999999747378752E-6, 0.0);
        std::vector<Collider> around;
        collectColliders(sweep, around);
        // collectCandidateStepUpHeights: the heights of the shapes' grid lines above the feet, up to the step height.
        const float ry = static_cast<float>(r.y);
        std::vector<float> heights;
        for (const Collider& c : around) {
            for (int i = 0; i <= c.shape.cells(1); ++i) {
                const float h = static_cast<float>((c.shape.coord(1, i) + static_cast<double>(c.y)) - base.minY);
                if (h < 0.0f) continue;
                if (h == ry) continue;
                if (h > maxUp) break;
                heights.push_back(h);
            }
        }
        std::sort(heights.begin(), heights.end());
        heights.erase(std::unique(heights.begin(), heights.end()), heights.end());
        for (const float h : heights) {
            const Vec3 stepped = collideWithShapes({delta.x, static_cast<double>(h), delta.z}, base, around);
            if (stepped.horizontalDistanceSqr() > r.horizontalDistanceSqr()) {
                const double dropBack = box.minY - base.minY;
                return {stepped.x, stepped.y - dropBack, stepped.z};
            }
        }
    }
    return r;
}

bool Player::canFallAtLeast(double dx, double dz, double h) const {
    const Aabb box = boundingBox();
    return noCollision({box.minX + 1.0E-7 + dx, box.minY - h - 1.0E-7, box.minZ + 1.0E-7 + dz, box.maxX - 1.0E-7 + dx, box.minY, box.maxZ - 1.0E-7 + dz});
}

// Sneaking never walks off a ledge higher than the step height.
Player::Vec3 Player::maybeBackOffFromEdge(Vec3 delta) const {
    const float step = static_cast<float>(attributes.stepHeight);
    if (flying || delta.y > 0.0 || !keys_.shift) return delta;
    const bool aboveGround = onGround || (fallDistance < static_cast<double>(step) && !canFallAtLeast(0.0, 0.0, static_cast<double>(step) - fallDistance));
    if (!aboveGround) return delta;
    double dx = delta.x;
    double dz = delta.z;
    const double sx = signum(dx) * 0.05;
    const double sz = signum(dz) * 0.05;
    const double h = static_cast<double>(step);
    while (dx != 0.0 && canFallAtLeast(dx, 0.0, h)) {
        if (std::abs(dx) <= 0.05) {
            dx = 0.0;
            break;
        }
        dx -= sx;
    }
    while (dz != 0.0 && canFallAtLeast(0.0, dz, h)) {
        if (std::abs(dz) <= 0.05) {
            dz = 0.0;
            break;
        }
        dz -= sz;
    }
    while (dx != 0.0 && dz != 0.0 && canFallAtLeast(dx, dz, h)) {
        dx = std::abs(dx) <= 0.05 ? 0.0 : dx - sx;
        dz = std::abs(dz) <= 0.05 ? 0.0 : dz - sz;
    }
    return {dx, delta.y, dz};
}

// A minor collision: a bump that still leaves the player moving (within 8 degrees) along the
// direction of the keys does not stop a sprint.
bool Player::isHorizontalCollisionMinor(const Vec3& actual) const {
    const float s = mthSin(yaw * kDegToRad);
    const float c = mthCos(yaw * kDegToRad);
    const float inX = xxa_ * c - zza_ * s;
    const float inZ = zza_ * c + xxa_ * s;
    const float inLen2 = inX * inX + inZ * inZ;
    const float ax = static_cast<float>(actual.x);
    const float az = static_cast<float>(actual.z);
    const float aLen2 = ax * ax + az * az;
    if (inLen2 < 1.0E-5f || aLen2 < 1.0E-5f) return false;
    const double angle = std::acos(static_cast<double>((inX * ax + inZ * az) / std::sqrt(inLen2 * aLen2)));
    return angle < 0.13962633907794952;
}

// Entity.getBlockSpeedFactor (soul sand, honey) as the player sees it.
float Player::blockSpeedFactor() {
    if (flying || fallFlying) return 1.0f;  // 
    const BlockRegistry& registry = blockRegistry();
    const Block here = blockAtFeet();
    float f = registry.state(here).speedFactor;
    const bool inWaterBlock = (traitsOf(registry, here) & (kWaterBlock | kBubbleColumn)) != 0;
    if (!inWaterBlock && static_cast<double>(f) == 1.0) {
        const BlockPos below = getOnPos(0.500001f);
        f = registry.state(blockAt(below.x, below.y, below.z)).speedFactor;
    }
    const float efficiency = static_cast<float>(attributes.movementEfficiency);
    return f + efficiency * (1.0f - f);
}

// Collide, set the position and the flags, land, and slow down on soul sand.
void Player::moveSelf(Vec3 delta) {
    const double x0 = x;
    const double z0 = z;
    if (spectator) {  // noPhysics: no collision at all
        setPos(x + delta.x, y + delta.y, z + delta.z);
        horizontalCollision = verticalCollision = verticalCollisionBelow_ = minorHorizontalCollision_ = false;
        bounced = false;
    } else {
        if (stuck_.lengthSqr() > 1.0E-7) {  // cobweb, berries: the next move is squeezed and the velocity is lost
            delta = {delta.x * stuck_.x, delta.y * stuck_.y, delta.z * stuck_.z};
            stuck_ = {};
            vx = vy = vz = 0.0;
        }
        delta = maybeBackOffFromEdge(delta);
        const Vec3 actual = collide(delta);
        const double actualLen2 = actual.lengthSqr();
        if (actualLen2 > 1.0E-7 || delta.lengthSqr() - actualLen2 < 1.0E-7) setPos(x + actual.x, y + actual.y, z + actual.z);
        const bool xCol = !mthEqual(delta.x, actual.x);
        const bool zCol = !mthEqual(delta.z, actual.z);
        horizontalCollision = xCol || zCol;
        const bool yMoved = std::abs(delta.y) > 0.0;
        verticalCollision = delta.y != actual.y;
        verticalCollisionBelow_ = verticalCollision && delta.y < 0.0;
        onGround = verticalCollisionBelow_;
        checkSupportingBlock(onGround, horizontalCollision ? &actual : nullptr);
        minorHorizontalCollision_ = horizontalCollision ? isHorizontalCollisionMinor(actual) : false;
        const BlockPos onPos = getOnPos(0.2f);
        const Block landedOn = blockAt(onPos.x, onPos.y, onPos.z);
        checkFallDamage(actual.y, landedOn);
        bounced = false;
        if ((yMoved && verticalCollision) || horizontalCollision) restituteMovementAfterCollisions(landedOn, xCol, zCol, actual);
        if (onGround && (traitsOf(blockRegistry(), landedOn) & kSlime) != 0) {  // SlimeBlock.stepOn: a slow walk on slime
            const double d = std::abs(vy);
            if (d < 0.1 && !keys_.shift) {
                const double e = 0.4 + d * 0.2;
                vx *= e;
                vz *= e;
            }
        }
        const float f = blockSpeedFactor();
        vx *= static_cast<double>(f);
        vz *= static_cast<double>(f);
    }
    // LocalPlayer.move: the auto jump looks at the walk that was just made.
    updateAutoJump(static_cast<float>(x - x0), static_cast<float>(z - z0));
    // The distance walked, for the view bob.
    const float dxf = static_cast<float>(x - x0);
    const float dzf = static_cast<float>(z - z0);
    walkDist_ += std::sqrt(dxf * dxf + dzf * dzf) * 0.6f;
}

// ---------------------------------------------------------------------------------------------------------------
// Auto jump: LocalPlayer.canAutoJump and updateAutoJump (26.3), which run after every move of the local player. Walking into a step of up to
// a block, or over a low wall, jumps by itself (the Auto Jump option). Ported from the bytecode: the two cells above the feet must be open,
// then the first collision box that the walk's two lines cross gives the height, looked for in the cells above it.
bool Player::canAutoJump() {
    // (Entity.isPassenger: the body is never a passenger; isStayingOnGroundSurface is the sneak key; isMoving: the move vector is not zero.)
    return keys_.autoJump && autoJumpTime_ <= 0 && onGround && !keys_.shift && moveX_ * moveX_ + moveY_ * moveY_ > 0.0f && blockJumpFactor() >= 1.0f;
}

void Player::updateAutoJump(float xa, float za) {
    if (!canAutoJump()) return;
    const Vec3 start{x, y, z};
    const Vec3 next{x + static_cast<double>(xa), y, z + static_cast<double>(za)};
    const float speed = movementSpeed();  // LivingEntity.getSpeed: the movement attribute, set by Player.aiStep
    Vec3 step{static_cast<double>(xa), 0.0, static_cast<double>(za)};
    float lenSq = static_cast<float>(step.lengthSqr());
    if (lenSq <= 0.001f) {  // the move was too short to say where it goes: the keys do
        const float mx = speed * moveX_, my = speed * moveY_;
        const float sinYaw = mthSin(static_cast<double>(yaw * kDegToRad)), cosYaw = mthCos(static_cast<double>(yaw * kDegToRad));
        step = {static_cast<double>(mx * cosYaw - my * sinYaw), step.y, static_cast<double>(my * cosYaw + mx * sinYaw)};
        lenSq = static_cast<float>(step.lengthSqr());
        if (lenSq <= 0.001f) return;
    }
    const float invLen = 1.0f / std::sqrt(lenSq);  // Mth.invSqrt
    const double inv = static_cast<double>(invLen);
    const Vec3 dir{step.x * inv, step.y * inv, step.z * inv};
    const auto look = lookVector();  // Entity.getForward: the look vector, pitch included
    const float dot = static_cast<float>(look[0] * dir.x + look[2] * dir.z);
    if (dot < -0.15f) return;  // not ahead of the player

    // The two cells the body would stand in after the step: open at the feet and above them.
    const auto open = [this](int bx, int by, int bz) { return walkShape(blockAt(bx, by, bz)).empty(); };
    const BlockPos feet{mthFloor(x), mthFloor(boundingBox().maxY), mthFloor(z)};
    if (!open(feet.x, feet.y, feet.z)) return;
    BlockPos head{feet.x, feet.y + 1, feet.z};
    if (!open(head.x, head.y, head.z)) return;

    // The height a jump may clear: 1.2 blocks, 0.75 more for each level of Jump Boost.
    float limit = 1.2f;
    if (keys_.jumpBoost >= 0) limit += static_cast<float>(keys_.jumpBoost + 1) * 0.75f;
    const float probe = std::max(speed * 7.0f, 1.0f / invLen);
    Vec3 from = start;
    Vec3 to = {next.x + dir.x * static_cast<double>(probe), next.y + dir.y * static_cast<double>(probe), next.z + dir.z * static_cast<double>(probe)};

    // The probe: the body's width (both ways along the walk's sides), from its feet half a block up to its head.
    const float width = dimensionsOf(pose_).width, height = dimensionsOf(pose_).height;
    const Vec3 headTop{to.x, to.y + static_cast<double>(height), to.z};
    Aabb probeBox{std::min(from.x, headTop.x), std::min(from.y, headTop.y), std::min(from.z, headTop.z), std::max(from.x, headTop.x),
                  std::max(from.y, headTop.y), std::max(from.z, headTop.z)};
    probeBox.minX -= width;  // AABB.inflate(width, 0, width)
    probeBox.maxX += width;
    probeBox.minZ -= width;
    probeBox.maxZ += width;
    from.y += 0.51;
    to.y += 0.51;
    const Vec3 side{-dir.z, 0.0, dir.x};  // Vec3.cross with up
    const double halfWidth = static_cast<double>(width * 0.5f);
    const Vec3 offset{side.x * halfWidth, 0.0, side.z * halfWidth};
    const auto onSegment = [](const Aabb& b, const Vec3& p, const Vec3& q) {  // AABB.intersects(Vec3, Vec3)
        return b.minX < std::max(p.x, q.x) && b.maxX > std::min(p.x, q.x) && b.minY < std::max(p.y, q.y) && b.maxY > std::min(p.y, q.y) &&
               b.minZ < std::max(p.z, q.z) && b.maxZ > std::min(p.z, q.z);
    };
    const Vec3 a1{from.x - offset.x, from.y, from.z - offset.z}, a2{to.x - offset.x, to.y, to.z - offset.z};
    const Vec3 b1{from.x + offset.x, from.y, from.z + offset.z}, b2{to.x + offset.x, to.y, to.z + offset.z};

    // The first box the two lines cross is the ledge; its top, or a taller block above it, is the height.
    std::vector<Collider> shapes;
    collectColliders(probeBox, shapes);
    bool found = false;
    float top = 0.0f;
    for (const Collider& c : shapes) {
        if (found) break;
        std::vector<Aabb> boxes;
        c.shape.boxes(boxes);
        for (Aabb box : boxes) {
            box = box.moved(c.x, c.y, c.z);
            if (!onSegment(box, a1, a2) && !onSegment(box, b1, b2)) continue;
            found = true;
            top = static_cast<float>(box.maxY);
            const BlockPos cell{mthFloor((box.minX + box.maxX) * 0.5), mthFloor((box.minY + box.maxY) * 0.5), mthFloor((box.minZ + box.maxZ) * 0.5)};
            for (int k = 1; static_cast<float>(k) < limit; ++k) {
                const BlockPos above{cell.x, cell.y + k, cell.z};
                const VoxelShape shape = walkShape(blockAt(above.x, above.y, above.z));
                if (!shape.empty()) {
                    top = static_cast<float>(shape.bounds().maxY) + static_cast<float>(above.y);
                    if (static_cast<double>(top) - y > static_cast<double>(limit)) return;  // too tall to climb
                }
                if (k > 1) {  // the body needs the cells above the block too
                    ++head.y;
                    if (!open(head.x, head.y, head.z)) return;
                }
            }
            break;
        }
    }
    if (!found) return;
    const float rise = static_cast<float>(static_cast<double>(top) - y);
    if (rise <= 0.5f || rise > limit) return;  // a step of half a block or less is walked, anything taller is not climbed
    autoJumpTime_ = 1;
}

// ---------------------------------------------------------------------------------------------------------------
// Falling and landing

void Player::setIgnoreFallDamageFromCurrentImpulse(bool ignore, double impactX, double impactY, double impactZ) {
    if (ignore) {
        // applyPostImpulseGraceTime(40): Math.max with the current grace time.
        impulseGraceTime_ = std::max(impulseGraceTime_, 40);
        impulseImpactPos_ = Vec3{impactX, impactY, impactZ};
    } else {
        impulseGraceTime_ = 0;
    }
}

void Player::resetCurrentImpulseContext() {
    impulseGraceTime_ = 0;
    impulseImpactPos_.reset();
}

void Player::tryResetCurrentImpulseContext() {
    if (impulseGraceTime_ == 0) resetCurrentImpulseContext();
}

std::array<double, 3> Player::smashImpactPosition() const {
    // MaceItem.calculateImpactPosition: iff an anchor exists at or below the feet its position is kept, else the feet.
    if (impulseImpactPos_ && impulseImpactPos_->y <= y) return {impulseImpactPos_->x, impulseImpactPos_->y, impulseImpactPos_->z};
    return {x, y, z};
}

void Player::checkFallDamage(double movedY, Block landedOn) {
    if (!inWater) updateFluidInteraction();  // landing in water resets the fall before it can hurt
    if (!inWater && movedY < 0.0) fallDistance -= static_cast<double>(static_cast<float>(movedY));
    if (onGround && fallDistance > 0.0) {
        // Block.fallOn and its overrides: beds soften by their reduction, hay and honey take 20%, slime none (unless sneaking).
        const BlockRegistry& registry = blockRegistry();
        const std::uint32_t t = traitsOf(registry, landedOn);
        double distance = fallDistance;
        float multiplier = 1.0f;
        bool hurts = true;
        // PointedDripstoneBlock.fallOn: a tip that points up counts two and a half blocks more, and twice over.
        lastFallStalagmite = registry.type(landedOn).name == "pointed_dripstone" && registry.get(landedOn, "tip_direction") == "up" &&
                             registry.get(landedOn, "thickness") == "tip";
        if (lastFallStalagmite) {
            distance = fallDistance + 2.5;
            multiplier = 2.0f;
        } else if ((t & kPowderSnow) != 0) {
            hurts = false;  // PowderSnowBlock.fallOn never calls causeFallDamage
            // ... and from four blocks or more it plays the entity's small fall sound (under seven) or its big one instead.
            if (!(fallDistance < 4.0)) lastFallSound = fallDistance < 7.0 ? 1 : 2;
        } else if ((t & (kHay | kHoney)) != 0) {
            multiplier = 0.2f;
        } else if ((t & kSlime) != 0) {
            // SlimeBlock.fallOn returns early while the entity suppresses bounces (shift): no causeFallDamage at all.
            if (keys_.shift) hurts = false;
            else multiplier = 0.0f;
        } else {
            distance = fallDistance * static_cast<double>(1.0f - collisionShapes().fallDistanceReduction(landedOn));
        }
        if (hurts && !canFly) {
            // LivingEntity.causeFallDamage: cap the block's distance at the current impulse anchor, then clear on zero.
            double d = distance;
            if (isIgnoringFallDamageFromCurrentImpulse()) {
                d = std::min(d, impulseImpactPos_->y - y);
                if (d <= 0.0) resetCurrentImpulseContext();
                else tryResetCurrentImpulseContext();
            }
            // Player.causeFallDamage returns before LivingEntity.causeFallDamage when abilities.mayfly (creative, spectator). Slow falling
            // and levitation take none either: the fall distance never builds up under the one (gravity is 0.01) and is thrown away under
            // the other, so the game never hurts for a landing while they run.
            if (!slowFalling && levitation < 0) {
                const int damage = mthFloor((d + 1.0E-6 - attributes.safeFallDistance) * static_cast<double>(multiplier) * attributes.fallDamageMultiplier);
                if (damage > 0) {
                    lastFallDamage = damage;
                    resetCurrentImpulseContext();
                }
            }
        }
    }
    if (onGround) resetFallDistance();
}

// What a collision does to the velocity (0 on the blocked axes, or a bounce).
void Player::restituteMovementAfterCollisions(Block landedOn, bool xCol, bool zCol, const Vec3& actual) {
    const bool suppress = keys_.shift;
    double bounce = suppress ? 0.0 : attributes.bounciness;
    // Entity.move: a bounce on the sides counts with the restitution the move started with, and any bounce at all is a bounce.
    bool bouncedNow = bounce > 0.0 && (xCol || zCol);
    const Vec3 v{vx, vy, vz};
    Vec3 nv = v;
    if (xCol) nv.x = -v.x * bounce;
    if (zCol) nv.z = -v.z * bounce;
    const double gravity = attributes.gravity;
    if (verticalCollision) {
        if (verticalCollisionBelow_) {
            const bool honey = (traitsOf(blockRegistry(), landedOn) & kHoney) != 0;
            bounce = (-v.y <= gravity || suppress || honey) ? 0.0 : std::max(bounce, static_cast<double>(collisionShapes().bounceRestitution(landedOn) * 1.0f));
        }
        double newY = 0.0;
        double drag = 1.0;
        if (bounce > 0.0) {
            bouncedNow = true;
            const double ratio = actual.y / v.y;
            newY = ratio * gravity;
            const double airDrag = static_cast<double>(computeModifiedFriction(0.98f, static_cast<float>(attributes.airDragModifier)));
            drag = 1.0 + ratio * (airDrag - 1.0);
        }
        nv.y = (newY - v.y) * drag * bounce;
    }
    vx = nv.x;
    vy = nv.y;
    vz = nv.z;
    bounced = bouncedNow;
}

// Cobweb, sweet berry bushes and powder snow squeeze whoever is inside them (not while flying).
void Player::applyEffectsFromBlocks() {
    insidePowderSnow = false;
    if (flying || spectator) return;
    const BlockRegistry& registry = blockRegistry();
    const Aabb box = boundingBox();
    const int x0 = mthFloor(box.minX + 1.0E-7), x1 = mthFloor(box.maxX - 1.0E-7);
    const int y0 = mthFloor(box.minY + 1.0E-7), y1 = mthFloor(box.maxY - 1.0E-7);
    const int z0 = mthFloor(box.minZ + 1.0E-7), z1 = mthFloor(box.maxZ - 1.0E-7);
    const Block here = inBlockState();
    for (int bz = z0; bz <= z1; ++bz) {
        for (int by = y0; by <= y1; ++by) {
            for (int bx = x0; bx <= x1; ++bx) {
                const std::uint32_t t = traitsOf(registry, blockAt(bx, by, bz));
                if ((t & kCobweb) != 0) {
                    resetFallDistance();
                    // WebBlock.entityInside: a weaving body goes through the web at half the squeeze (0.5, 0.25, 0.5).
                    stuck_ = weaving ? Vec3{0.5, 0.25, 0.5} : Vec3{0.25, 0.05000000074505806, 0.25};
                    tryResetCurrentImpulseContext();  // Player.makeStuckInBlock
                } else if ((t & kSweetBerry) != 0) {
                    resetFallDistance();
                    stuck_ = {0.800000011920929, 0.75, 0.800000011920929};
                    tryResetCurrentImpulseContext();
                } else if ((t & kPowderSnow) != 0 && (traitsOf(registry, here) & kPowderSnow) != 0) {
                    resetFallDistance();
                    stuck_ = {0.8999999761581421, 1.5, 0.8999999761581421};
                    tryResetCurrentImpulseContext();
                    insidePowderSnow = true;
                }
                if ((t & kBubbleColumn) != 0) {
                    // Entity.onInsideBubbleColumn / onAboveBubbleColumn: soul sand pushes up, magma (drag) pulls down, harder at the surface.
                    const bool drag = registry.get(blockAt(bx, by, bz), "drag") == "true";
                    if (registry.isAir(blockAt(bx, by + 1, bz))) {
                        vy = drag ? std::max(-0.9, vy - 0.03) : std::min(1.8, vy + 0.1);
                    } else {
                        vy = drag ? std::max(-0.3, vy - 0.03) : std::min(0.7, vy + 0.06);
                        resetFallDistance();
                    }
                }
                if ((t & kHoney) != 0 && !onGround && y <= static_cast<double>(by) + 0.9375 - 1.0E-7) {
                    // HoneyBlock.isSlidingDown / doSlideMovement: against the side of honey, a fall is slowed to a crawl and forgotten.
                    const double fell = vy / 0.9800000190734863 + 0.08;
                    const double edge = 0.4375 + kWidth / 2.0;
                    if (fell < -0.08 && (std::abs(bx + 0.5 - x) + 1.0E-7 > edge || std::abs(bz + 0.5 - z) + 1.0E-7 > edge)) {
                        const double slid = (-0.05 - 0.08) * 0.9800000190734863;
                        if (fell < -0.13) {
                            const double kept = -0.05 / fell;
                            vx *= kept;
                            vz *= kept;
                        }
                        vy = slid;
                        resetFallDistance();
                        slidingDown = true;
                    }
                }
            }
        }
    }
}

// ---------------------------------------------------------------------------------------------------------------
// Fluids

namespace {
// FlowingFluid.getHeight: a full block under another of the same fluid, else the fluid's own level (8/9 for a source).
}  // namespace

// EntityFluidInteraction.update: how deep the body is in water and in lava, and whether the eyes are in water.
// (The pushing of currents is not part of this port.)
void Player::updateFluidInteraction() {
    const Level& lvl = *level_;
    const BlockRegistry& registry = blockRegistry();
    const Aabb body = boundingBox();
    const Aabb box = body.deflated(0.001);
    FluidTrack water;
    FluidTrack lava;
    currentSum_ = {};
    currentCount_ = 0;
    double currentHeight = 0.0;  // the deepest the water has been so far among the blocks looked at (the game's accumulator height)
    const double eyeLevel = eyeY();
    const int feetX = mthFloor(x);
    const int feetZ = mthFloor(z);
    for (int bz = mthFloor(box.minZ); bz <= mthCeil(box.maxZ) - 1; ++bz) {
        for (int by = mthFloor(box.minY); by <= mthCeil(box.maxY) - 1; ++by) {
            for (int bx = mthFloor(box.minX); bx <= mthCeil(box.maxX) - 1; ++bx) {
                const StateInfo& s = registry.state(lvl.block(bx, by, bz));
                const bool isLava = s.has(kStateLava);
                if (!isLava && !s.has(kStateWater)) continue;
                const float h = fluidHeightAt(lvl, registry, bx, by, bz, s, isLava);
                const double surface = static_cast<double>(by) + static_cast<double>(h);
                if (surface < box.minY) continue;
                FluidTrack& t = isLava ? lava : water;
                if (bx == feetX && bz == feetZ && eyeLevel >= static_cast<double>(by) && eyeLevel <= static_cast<double>(by) + static_cast<double>(h)) t.eyesInside = true;
                t.height = std::max(t.height, surface - body.minY);
                if (!isLava) {  // the water's current: this block's flow, counted for less where the water is shallow (EntityFluidInteraction)
                    currentHeight = std::max(t.height, currentHeight);
                    std::array<double, 3> flow = FluidSimulator::flowAt(lvl, bx, by, bz);
                    if (currentHeight < 0.4) {
                        for (double& c : flow) c *= currentHeight;
                    }
                    for (std::size_t i = 0; i < 3; ++i) currentSum_[i] += flow[i];
                    ++currentCount_;
                }
            }
        }
    }
    waterHeight_ = water.height;
    lavaHeight_ = lava.height;
    eyesInWater_ = water.eyesInside;
    eyesInLava_ = lava.eyesInside;
    const bool touching = waterHeight_ > 0.0;
    if (touching) resetFallDistance();
    inWater = touching;
}

// EntityFluidInteraction.CurrentAccumulator.applyTo for a player: the average flow of the water they are in, times 0.014, is added to
// their motion - and a player at rest in a current too weak to notice is still given a nudge of 0.0045, so they drift.
void Player::applyWaterCurrent() {
    if (currentCount_ == 0) return;
    const double lengthSquared = currentSum_[0] * currentSum_[0] + currentSum_[1] * currentSum_[1] + currentSum_[2] * currentSum_[2];
    if (lengthSquared < 9.999999747378752e-6) return;
    constexpr double kWaterPush = 0.014;
    std::array<double, 3> push{};
    for (std::size_t i = 0; i < 3; ++i) push[i] = currentSum_[i] * (1.0 / static_cast<double>(currentCount_)) * kWaterPush;
    const double length = std::sqrt(push[0] * push[0] + push[1] * push[1] + push[2] * push[2]);
    if (std::abs(vx) < 0.003 && std::abs(vz) < 0.003 && length < 0.0045000000000000005 && length > 0.0) {
        for (double& c : push) c = c / length * 0.0045000000000000005;
    }
    vx += push[0];
    vy += push[1];
    vz += push[2];
}

// Sprinting in water swims (the body lies down); it ends when the water does.
void Player::updateSwimming() {
    if (flying) {
        swimming_ = false;
        return;
    }
    if (isSwimming()) {
        swimming_ = sprinting && inWater;
    } else {
        const bool inWaterBlock = blockRegistry().state(blockAtFeet()).has(kStateWater);
        swimming_ = sprinting && isUnderWater() && inWaterBlock;
    }
}

void Player::baseTick() {
    inBlockValid_ = false;
    updateFluidInteraction();
    applyWaterCurrent();
    updateSwimming();
    if (isInLava()) fallDistance *= 0.5;
    firstTick_ = false;
}

// ---------------------------------------------------------------------------------------------------------------
// Pose

void Player::setPose(PlayerPose p) {
    if (p == pose_) return;
    pose_ = p;
    eyeHeight_ = dimensionsOf(p).eye;  // refreshDimensions: the body changes at once; the camera eases
}

// Crouch while shift is held (or while there is no room to stand), swim when swimming, and
// crawl where even a crouch does not fit.
void Player::updatePlayerPose() {
    if (!canFitIn(PlayerPose::Swimming)) return;
    PlayerPose want = PlayerPose::Standing;
    if (isSwimming()) {
        want = PlayerPose::Swimming;
    } else if (fallFlying) {
        want = PlayerPose::FallFlying;
    } else if (keys_.shift && !flying) {
        want = PlayerPose::Crouching;
    }
    PlayerPose chosen = want;
    if (!spectator && !canFitIn(want)) chosen = canFitIn(PlayerPose::Crouching) ? PlayerPose::Crouching : PlayerPose::Swimming;
    setPose(chosen);
}

// ---------------------------------------------------------------------------------------------------------------
// Input and the tick

void Player::tick(const PlayerInput& input, const Level& level) {
    level_ = &level;
    // Camera.tick: the camera's eye height eases halfway to the body's every tick.
    cameraEyeHeightOld_ = cameraEyeHeight_;
    cameraEyeHeight_ += (eyeHeight_ - cameraEyeHeight_) * 0.5f;
    // Remember where we were.
    xo = x;
    yo = y;
    zo = z;
    yawO = yaw;
    pitchO = pitch;
    walkDistO_ = walkDist_;
    // Player.tick
    if (spectator) {
        canFly = true;
        onGround = false;
    }
    if (!canFly) flying = false;
    wasUnderwater_ = eyesInWater_;
    baseTick();
    aiStep(input);
    // Creative flight and an elytra glide are exclusive (Player.updatePlayerAbilities stops gliding
    // when flight is turned on): otherwise holding jump flew up while the wings were still spread.
    if (flying) {
        fallFlying = false;
        fallFlyTicks = 0;
    }
    fallFlyTicks = fallFlying ? fallFlyTicks + 1 : 0;  // LivingEntity.tick
    if (fallFlying && rocketBoostTicks > 0) {          // A rocket attached to a glider pushes it toward where it looks
        const auto look = lookVector();
        vx += look[0] * 0.1 + (look[0] * 1.5 - vx) * 0.5;
        vy += look[1] * 0.1 + (look[1] * 1.5 - vy) * 0.5;
        vz += look[2] * 0.1 + (look[2] * 1.5 - vz) * 0.5;
        --rocketBoostTicks;
    } else if (!fallFlying) {
        rocketBoostTicks = 0;
    }
    updatePlayerPose();
    sneaking = pose_ == PlayerPose::Crouching;
    // LivingEntity.tick: the post-impulse grace time runs down at the very end of the tick.
    if (impulseGraceTime_ > 0) --impulseGraceTime_;
    // The game's statistics ask onClimbable() after the tick, when the world is no longer at hand: look now if nothing in the tick did.
    (void)inBlockState();
    level_ = nullptr;
}

void Player::turn(double deltaYaw, double deltaPitch) {
    const float dp = static_cast<float>(deltaPitch) * 0.15f;
    const float dy = static_cast<float>(deltaYaw) * 0.15f;
    pitch = std::clamp(pitch + dp, -90.0f, 90.0f);
    yaw += dy;
    pitchO = std::clamp(pitchO + dp, -90.0f, 90.0f);
    yawO += dy;
}

void Player::setPosition(double newX, double newY, double newZ) {
    x = xo = newX;
    y = yo = newY;
    z = zo = newZ;
}

void Player::setSleeping(bool sleeping) {
    setPose(sleeping ? PlayerPose::Sleeping : PlayerPose::Standing);
}

void Player::toggleFlying() {
    if (!canFly) return;
    flying = !flying;
    if (flying) {
        fallFlying = false;
        fallFlyTicks = 0;
        rocketBoostTicks = 0;
    }
}

// ---------------------------------------------------------------------------------------------------------------
// Between ticks

std::array<double, 3> Player::position(double partial) const {
    return {xo + partial * (x - xo), yo + partial * (y - yo), zo + partial * (z - zo)};
}

std::array<double, 3> Player::eyePosition(double partial) const {
    const auto p = position(partial);
    return {p[0], p[1] + static_cast<double>(eyeHeight_), p[2]};
}

std::array<double, 3> Player::cameraPosition(double partial) const {
    const auto p = position(partial);
    const float t = static_cast<float>(partial);
    const float easedEye = cameraEyeHeightOld_ + t * (cameraEyeHeight_ - cameraEyeHeightOld_);
    return {p[0], p[1] + static_cast<double>(easedEye), p[2]};
}

// GameRenderer.bobView.
ViewBob Player::viewBob(double partial) const {
    const float t = static_cast<float>(partial);
    constexpr float kPi = 3.1415927f;
    const float walk = -(walkDist_ + (walkDist_ - walkDistO_) * t);
    const float strength = bobO_ + t * (bob_ - bobO_);
    ViewBob b;
    b.x = mthSin(walk * kPi) * strength * 0.5f;
    b.y = -std::abs(mthCos(walk * kPi) * strength);
    b.rollDegrees = mthSin(walk * kPi) * strength * 3.0f;
    b.pitchDegrees = std::abs(mthCos(walk * kPi - 0.2f) * strength) * 5.0f;
    return b;
}

}  // namespace falcon

namespace falcon {

// Entity.collide for a box that is not the player: Y first, then the longer of X and Z, each stopped by the shapes in its way.
std::array<double, 3> collideAabb(const Level& level, const Aabb& box, double dx, double dy, double dz) {
    struct Hit {
        VoxelShape shape;
        int x, y, z;
    };
    std::vector<Hit> shapes;
    forEachCollider<Hit>(level, box.expandedTowards(dx, dy, dz), [&](const Hit& h) {
        shapes.push_back(h);
        return false;
    });
    std::array<double, 3> want = {dx, dy, dz}, allowed = {0.0, 0.0, 0.0};
    if (shapes.empty()) return want;
    const bool zFirst = std::abs(dx) < std::abs(dz);
    const int order[3] = {1, zFirst ? 2 : 0, zFirst ? 0 : 2};
    for (const int axis : order) {
        double d = want[static_cast<std::size_t>(axis)];
        if (d == 0.0) continue;
        const Aabb moved = box.moved(allowed[0], allowed[1], allowed[2]);
        for (const Hit& h : shapes) {
            if (std::abs(d) < 1.0E-7) {
                d = 0.0;
                break;
            }
            d = h.shape.collide(axis, moved, d, h.x, h.y, h.z);
        }
        allowed[static_cast<std::size_t>(axis)] = d;
    }
    return allowed;
}

}  // namespace falcon

namespace falcon {

bool aabbCollides(const Level& level, const Aabb& box) {
    struct Hit {
        VoxelShape shape;
        int x, y, z;
    };
    return forEachCollider<Hit>(level, box, [](const Hit&) { return true; });
}

}  // namespace falcon
