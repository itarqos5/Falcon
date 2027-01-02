#include "falcon/game/game_session.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

// GameSession: what a piston move does to the entities in its way (PistonMovingBlockEntity.moveCollidedEntities, moveEntityByPiston,
// moveStuckEntities and fixEntityWithinPistonBase). The game moves each moving block half a block a tick over two ticks; both halves are done here
// in one tick, with the blocks already at their places only in that the world is not yet written: the blocks that move are skipped when an entity is
// clipped, as the game's NOCLIP does for the moving block that pushes it.

namespace falcon {

namespace {

int axisOf(const std::array<int, 3>& unit) { return unit[0] != 0 ? 0 : (unit[1] != 0 ? 1 : 2); }

// PistonMath.getMovementArea: the slab a box sweeps when it moves `amount` along `unit`, from the face it leads with.
Aabb movementArea(const Aabb& box, const std::array<int, 3>& unit, double amount) {
    const int axis = axisOf(unit);
    const double step = static_cast<double>(unit[axis]);
    const double delta = amount * step;
    double lo[3] = {box.minX, box.minY, box.minZ};
    double hi[3] = {box.maxX, box.maxY, box.maxZ};
    const double leading = step > 0.0 ? hi[axis] : lo[axis];
    lo[axis] = leading + std::min(delta, 0.0);
    hi[axis] = leading + std::max(delta, 0.0);
    return {lo[0], lo[1], lo[2], hi[0], hi[1], hi[2]};
}

// PistonMovingBlockEntity.getMovement: how far along `unit` the entity has to go to be outside the area it is pushed from.
double pistonMovement(const Aabb& area, const std::array<int, 3>& unit, const Aabb& entity) {
    const int axis = axisOf(unit);
    return unit[axis] > 0 ? area.max(axis) - entity.min(axis) : entity.max(axis) - area.min(axis);
}

// Entity.move(MoverType.PISTON) for an axis-aligned move: how far the entity's box may go along `dir` (`amount` blocks, signed by dir) before a
// collision shape of the world stops it. The cells in `passing` are not tested: they are the blocks moving with the piston. Same test as collideAabb,
// for the one axis a piston moves along. Returns the signed distance it may go.
double clipPush(const Level& level, const Aabb& box, const std::array<int, 3>& dir, double amount, const std::set<std::array<int, 3>>& passing) {
    const int axis = axisOf(dir);
    double d = amount * static_cast<double>(dir[axis]);
    const double reachX = static_cast<double>(dir[0]) * d, reachY = static_cast<double>(dir[1]) * d, reachZ = static_cast<double>(dir[2]) * d;
    const Aabb reach = box.expandedTowards(reachX, reachY, reachZ);
    const int x0 = static_cast<int>(std::floor(reach.minX)) - 1, x1 = static_cast<int>(std::floor(reach.maxX)) + 1;
    const int y0 = static_cast<int>(std::floor(reach.minY)) - 1, y1 = static_cast<int>(std::floor(reach.maxY)) + 1;
    const int z0 = static_cast<int>(std::floor(reach.minZ)) - 1, z1 = static_cast<int>(std::floor(reach.maxZ)) + 1;
    for (int x = x0; x <= x1; ++x) {
        for (int y = y0; y <= y1; ++y) {
            for (int z = z0; z <= z1; ++z) {
                if (passing.count({x, y, z}) != 0) continue;
                const VoxelShape shape = collisionShapes().shape(level.block(x, y, z));
                if (shape.empty()) continue;
                d = shape.collide(axis, box, d, x, y, z);
                if (std::abs(d) < 1.0E-7) return 0.0;
            }
        }
    }
    return d;
}

// Entity.move(MoverType.PISTON) by `amount` along `dir` (PistonMovingBlockEntity.moveEntityByPiston).
void moveByPiston(const Level& level, const PushableEntity& t, const std::array<int, 3>& dir, double amount, const std::set<std::array<int, 3>>& passing) {
    const double d = clipPush(level, t.box(), dir, amount, passing);
    double* pos[3] = {t.x, t.y, t.z};
    *pos[axisOf(dir)] += d;
}

// Shulker.getProgressDeltaAabb for a box one block big: the space its lid sweeps going from progress `from` to `to` along `unit`, at the cell `at`
// (the box's bottom centre is the middle of the cell's bottom).
Aabb shulkerLidBox(const std::array<int, 3>& unit, double from, double to, const std::array<int, 3>& at) {
    const double maxMovement = std::max(from, to), minMovement = std::min(from, to);
    Aabb box = {-0.5, 0.0, -0.5, 0.5, 1.0, 0.5};
    box = box.expandedTowards(unit[0] * maxMovement, unit[1] * maxMovement, unit[2] * maxMovement);
    // AABB.contract with -unit * (1 + minMovement): a negative component takes the low side in, a positive one the high side.
    double lo[3] = {box.minX, box.minY, box.minZ};
    double hi[3] = {box.maxX, box.maxY, box.maxZ};
    for (int a = 0; a < 3; ++a) {
        const double c = -static_cast<double>(unit[a]) * (1.0 + minMovement);
        if (c < 0.0) lo[a] -= c;
        else if (c > 0.0) hi[a] -= c;
    }
    const double px = at[0] + 0.5, py = static_cast<double>(at[1]), pz = at[2] + 0.5;
    return {lo[0] + px, lo[1] + py, lo[2] + pz, hi[0] + px, hi[1] + py, hi[2] + pz};
}

// The unit vector a facing name points along (BlockState FACING of a shulker box: one of six).
std::array<int, 3> facingUnit(std::string_view facing) {
    if (facing == "up") return {0, 1, 0};
    if (facing == "down") return {0, -1, 0};
    if (facing == "north") return {0, 0, -1};
    if (facing == "south") return {0, 0, 1};
    if (facing == "east") return {1, 0, 0};
    return {-1, 0, 0};  // west
}

}  // namespace

std::vector<PushableEntity> GameSession::pushableEntities() {
    // Every body this world has that a piston can move (PUSH_PULL: nothing here overrides it, and the ones that do are not kept by Falcon).
    std::vector<PushableEntity> targets;
    Player* player = &player_;
    targets.push_back({[player] { return player->boundingBox(); }, &player->x, &player->y, &player->z, {&player->vx, &player->vy, &player->vz}, &player->onGround});
    targets.back().collides = info_.gameType != 3;
    for (ItemEntity& item : itemEntities_.items()) {
        if (item.stack.isEmpty()) continue;
        ItemEntity* e = &item;
        targets.push_back({[e] { return e->box(); }, &e->x, &e->y, &e->z, {&e->vx, &e->vy, &e->vz}, &e->onGround});
        targets.back().collides = false;
    }
    if (mobSim_ != nullptr) {
        for (Mob& mob : mobSim_->mobs()) {
            if (mob.dead()) continue;
            Mob* m = &mob;
            targets.push_back({[m] { return m->box(); }, &m->x, &m->y, &m->z, {&m->vx, &m->vy, &m->vz}, &m->onGround});
        }
    }
    for (LocalBoat& boat : localBoats_) {
        BoatBody* b = &boat.body;
        targets.push_back({[b] { return b->boundingBox(); }, &b->x, &b->y, &b->z, {&b->vx, &b->vy, &b->vz}, &b->onGround});
    }
    for (LocalMinecart& cart : localMinecarts_) {
        MinecartBody* c = &cart.body;
        targets.push_back({[c] { return c->boundingBox(); }, &c->x, &c->y, &c->z, {&c->vx, &c->vy, &c->vz}, &c->onGround});
    }
    return targets;
}

// ShulkerBoxBlockEntity.moveCollidedEntities: each body in the swept space is moved along the lid's way by the space's thickness (and 0.01 more), through
// Entity.move(MoverType.SHULKER_BOX): the world's shapes stop it, but nothing is passed over (no moving block is there to be skipped).
void GameSession::pushEntitiesForShulker(const std::array<int, 3>& at, float progressFrom, float progressTo) {
    const Level& level = renderer_.level();
    const std::array<int, 3> unit = facingUnit(registry_->get(level.block(at[0], at[1], at[2]), "facing"));
    const Aabb box = shulkerLidBox(unit, progressFrom, progressTo, at);
    const int axis = axisOf(unit);
    const double amount = (box.max(axis) - box.min(axis)) + 0.01;
    const std::set<std::array<int, 3>> none;
    for (const PushableEntity& t : pushableEntities()) {
        if (!t.box().intersects(box)) continue;
        moveByPiston(level, t, unit, amount, none);
    }
}

// ShulkerBoxBlock.canOpen: the lid's way up (progress 0 to a half) must be clear of block shapes and of bodies that collide; a player who is not a
// spectator, a living mob, a boat or a cart does.
bool GameSession::shulkerLidClear(const std::array<int, 3>& at) {
    const Level& level = renderer_.level();
    const std::array<int, 3> unit = facingUnit(registry_->get(level.block(at[0], at[1], at[2]), "facing"));
    const Aabb box = shulkerLidBox(unit, 0.0, 0.5, at).deflated(1.0E-6);
    if (aabbCollides(level, box)) return false;
    for (const PushableEntity& t : pushableEntities()) {
        if (t.collides && t.box().intersects(box)) return false;
    }
    return true;
}

void GameSession::startMovingBlocks(const PistonPush& push) {
    // PistonBaseBlock.moveBlocks: each moving block belongs to the cell it is on its way to (the game puts a moving_piston there).
    const auto start = [this](const MovingBlock& moving) {
        std::erase_if(movingBlocks_, [&](const MovingBlock& other) { return other.cell == moving.cell && other.base == moving.base; });
        movingBlocks_.push_back(moving);
        renderer_.setHidden(moving.cell, true);
    };
    for (const PistonMover& m : push.movers) {
        const std::array<int, 3> to = {m.from[0] + push.unit[0], m.from[1] + push.unit[1], m.from[2] + push.unit[2]};
        start({to, push.unit, m.block, m.head, false, 0});
        // A drawing-back piston is its own moving block: the extended base stays put while the head comes home over it (PistonHeadRenderer).
        if (m.head == PistonMover::Head::Retracting) {
            const Block base = registry_->with(renderer_.level().block(to[0], to[1], to[2]), "extended", "true");
            start({to, push.unit, base, PistonMover::Head::None, true, 0});
        }
    }
}

void GameSession::tickMovingBlocks() {
    // PistonMovingBlockEntity.tick: the progress goes up by half a block each tick, and the block is put down once it is whole.
    std::vector<std::array<int, 3>> landed;
    std::erase_if(movingBlocks_, [&](MovingBlock& moving) {
        if (++moving.age < 2) return false;
        landed.push_back(moving.cell);
        return true;
    });
    for (const std::array<int, 3>& cell : landed) {
        const bool stillMoving = std::any_of(movingBlocks_.begin(), movingBlocks_.end(), [&](const MovingBlock& m) { return m.cell == cell; });
        if (!stillMoving) renderer_.setHidden(cell, false);
    }
}

void GameSession::renderMovingBlocks(const std::array<double, 3>& camPos) {
    std::vector<HandRenderer::SlidingBlock> sliding;
    for (const MovingBlock& moving : movingBlocks_) {
        const float progress = std::min(1.0f, (static_cast<float>(moving.age) + static_cast<float>(partialTick_)) * 0.5f);
        Block state = moving.state;
        // PistonHeadRenderer.extractRenderState: the head going out is short for the first half of the way, the one coming home for the second.
        if (moving.head == PistonMover::Head::Extending) state = registry_->with(state, "short", progress <= 0.5f ? "true" : "false");
        if (moving.head == PistonMover::Head::Retracting) state = registry_->with(state, "short", progress >= 0.5f ? "true" : "false");
        const double behind = moving.base ? 0.0 : 1.0 - static_cast<double>(progress);  // (PistonMovingBlockEntity.getXOff)
        sliding.push_back({state, moving.cell, moving.cell[0] - moving.unit[0] * behind, moving.cell[1] - moving.unit[1] * behind,
                           moving.cell[2] - moving.unit[2] * behind});
    }
    if (!sliding.empty()) hand_.renderSlidingBlocks(renderer_, renderer_.viewProjection(), sliding, camPos);
}

void GameSession::pushEntitiesForPiston(const PistonPush& push) {
    startMovingBlocks(push);
    const Level& level = renderer_.level();
    const std::array<int, 3>& unit = push.unit;
    const int axis = axisOf(unit);

    std::vector<PushableEntity> targets = pushableEntities();

    // The blocks that move are not what stops an entity (NOCLIP): their cells, and the piston's own.
    std::set<std::array<int, 3>> passing = {push.piston};
    for (const PistonMover& m : push.movers) passing.insert(m.from);

    // PistonMovingBlockEntity.tick: the progress goes 0, then half a block more, for each moving block; the two halves are the two ticks.
    for (int half = 0; half < 2; ++half) {
        const double progress = 0.5 * half;
        const double deltaProgress = 0.5;  // the progress one tick adds
        for (const PistonMover& m : push.movers) {
            Block b = m.block;
            // PistonMovingBlockEntity.getCollisionRelatedBlockState: a retracting piston's head is short once its progress passes a quarter.
            if (m.head == PistonMover::Head::Retracting) b = registry_->with(b, "short", progress > 0.25 ? "true" : "false");
            const std::string name = std::string(registry_->type(b).name);
            const std::vector<Aabb> shapes = collisionShapes().boxes(b);
            // Where the block is now: it starts on its cell and moves `progress` of a block along the move.
            const double ox = static_cast<double>(m.from[0]) + progress * unit[0];
            const double oy = static_cast<double>(m.from[1]) + progress * unit[1];
            const double oz = static_cast<double>(m.from[2]) + progress * unit[2];
            std::vector<Aabb> moved;
            moved.reserve(shapes.size());
            for (const Aabb& s : shapes) moved.push_back(s.moved(ox, oy, oz));

            // PistonMovingBlockEntity.moveCollidedEntities: what stands in the slab a box sweeps is moved out of it.
            if (!moved.empty()) {
                Aabb bounds = moved[0];
                for (const Aabb& s : moved) {
                    bounds.minX = std::min(bounds.minX, s.minX);
                    bounds.minY = std::min(bounds.minY, s.minY);
                    bounds.minZ = std::min(bounds.minZ, s.minZ);
                    bounds.maxX = std::max(bounds.maxX, s.maxX);
                    bounds.maxY = std::max(bounds.maxY, s.maxY);
                    bounds.maxZ = std::max(bounds.maxZ, s.maxZ);
                }
                const Aabb reach = bounds.expandedTowards(unit[0] * deltaProgress, unit[1] * deltaProgress, unit[2] * deltaProgress);
                const bool slime = name == "slime_block";
                for (PushableEntity& t : targets) {
                    if (!t.box().intersects(reach)) continue;
                    // A slime block launches what it pushes: its velocity along the move is set to the move's step (causeBounce).
                    if (slime) *t.v[axis] = static_cast<double>(unit[axis]);
                    double delta = 0.0;
                    for (const Aabb& mb : moved) {
                        const Aabb slab = movementArea(mb, unit, deltaProgress);
                        const Aabb e = t.box();
                        if (!slab.intersects(e)) continue;
                        delta = std::max(delta, pistonMovement(slab, unit, e));
                        if (delta >= deltaProgress) break;
                    }
                    if (!(delta > 0.0)) continue;
                    delta = std::min(delta, deltaProgress) + 0.01;
                    moveByPiston(level, t, unit, delta, passing);
                    // PistonMovingBlockEntity.fixEntityWithinPistonBase: a body left inside the piston base as it draws back is moved out of it.
                    if (push.retracting) {
                        const double px = static_cast<double>(push.piston[0]), py = static_cast<double>(push.piston[1]), pz = static_cast<double>(push.piston[2]);
                        const Aabb cell = {px, py, pz, px + 1.0, py + 1.0, pz + 1.0};
                        const Aabb e = t.box();
                        if (e.intersects(cell)) {
                            const std::array<int, 3> back = {-unit[0], -unit[1], -unit[2]};
                            const Aabb inside = {std::max(e.minX, cell.minX), std::max(e.minY, cell.minY), std::max(e.minZ, cell.minZ),
                                                 std::min(e.maxX, cell.maxX), std::min(e.maxY, cell.maxY), std::min(e.maxZ, cell.maxZ)};
                            const double whole = pistonMovement(cell, back, e) + 0.01;
                            const double part = pistonMovement(cell, back, inside) + 0.01;
                            if (std::abs(whole - part) < 0.01) moveByPiston(level, t, back, std::min(whole, deltaProgress) + 0.01, passing);
                        }
                    }
                }
            }

            // PistonMovingBlockEntity.moveStuckEntities: honey takes what stands on it (and what is against it) along a horizontal move, half a block a tick.
            if (name == "honey_block" && unit[1] == 0 && !moved.empty()) {
                double top = 0.0;
                for (const Aabb& s : shapes) top = std::max(top, s.maxY);
                const Aabb stuck = Aabb{0.0, top, 0.0, 1.0, 1.5000010000000001, 1.0}.moved(ox, oy, oz);
                for (PushableEntity& t : targets) {
                    const Aabb e = t.box();
                    if (!e.intersects(stuck) || !*t.onGround) continue;
                    // Entity.isSupportedBy: standing on this block (its top is the entity's feet, and the entity is over it), or its centre is over it.
                    const bool supported = std::abs(e.minY - (oy + top)) < 0.01 && e.maxX > ox && e.minX < ox + 1.0 && e.maxZ > oz && e.minZ < oz + 1.0;
                    const bool over = *t.x >= stuck.minX && *t.x <= stuck.maxX && *t.z >= stuck.minZ && *t.z <= stuck.maxZ;
                    if (!supported && !over) continue;
                    moveByPiston(level, t, unit, deltaProgress, passing);
                }
            }
        }
    }
}

}  // namespace falcon
