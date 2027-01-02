#include "falcon/game/game_session.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <set>
#include <string>
#include <vector>

// GameSession: what a piston move does to the entities in its way (PistonMovingBlockEntity.moveCollidedEntities, moveEntityByPiston,
// moveStuckEntities and fixEntityWithinPistonBase). The game moves each moving block half a block a tick over two ticks; both halves are done here
// in one tick, with the blocks already at their places only in that the world is not yet written: the blocks that move are skipped when an entity is
// clipped, as the game's NOCLIP does for the moving block that pushes it.

namespace falcon {

namespace {

// One entity a piston can push: its box, and its own position and velocity fields (they are the entity's, so a move is seen at once).
struct PushTarget {
    std::function<Aabb()> box;
    double* x;
    double* y;
    double* z;
    double* v[3];  // vx, vy, vz
    bool* onGround;
};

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
void moveByPiston(const Level& level, const PushTarget& t, const std::array<int, 3>& dir, double amount, const std::set<std::array<int, 3>>& passing) {
    const double d = clipPush(level, t.box(), dir, amount, passing);
    double* pos[3] = {t.x, t.y, t.z};
    *pos[axisOf(dir)] += d;
}

}  // namespace

void GameSession::pushEntitiesForPiston(const PistonPush& push) {
    const Level& level = renderer_.level();
    const std::array<int, 3>& unit = push.unit;
    const int axis = axisOf(unit);

    // Every entity this world has that a piston can move (PUSH_PULL: nothing here overrides it, and the ones that do are not kept by Falcon).
    std::vector<PushTarget> targets;
    Player* player = &player_;
    targets.push_back({[player] { return player->boundingBox(); }, &player->x, &player->y, &player->z, {&player->vx, &player->vy, &player->vz}, &player->onGround});
    for (ItemEntity& item : itemEntities_.items()) {
        if (item.stack.isEmpty()) continue;
        ItemEntity* e = &item;
        targets.push_back({[e] { return e->box(); }, &e->x, &e->y, &e->z, {&e->vx, &e->vy, &e->vz}, &e->onGround});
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
                for (PushTarget& t : targets) {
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
                for (PushTarget& t : targets) {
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
