#include "falcon/world/mod_entity.hpp"

#include "falcon/world/item_registry.hpp"
#include "falcon/world/player.hpp"  // collideAabb

#include <algorithm>
#include <cmath>
#include <string>

// The mod entities (world/mod_entity.hpp): the list (spawn, find, remove), one game tick of each — the mod's own step, the lifetime, then the
// fall, the drag and the blocks in the way — the blows it takes, and the shape the save keeps it in. Nothing here draws: the session does (it has
// the renderer, the models and the pictures); nothing here knows of a session either, so a mod entity can be made and ticked in a test.
namespace falcon {
namespace {

int fl(double v) { return static_cast<int>(std::floor(v)); }

// One face of a box: four corners of {x, y, z} in 1/16 blocks, turned outwards, and where the face sits on the picture (u1, v1) top left to
// (u2, v2) bottom right, already 0..1.
void addFace(EntityPart& part, const std::array<std::array<float, 3>, 4>& corners, const std::array<float, 3>& normal, float u1, float v1, float u2, float v2) {
    EntityPolygon polygon;
    polygon.normal = normal;
    polygon.vertex[0] = {corners[0][0], corners[0][1], corners[0][2], u1, v1};
    polygon.vertex[1] = {corners[1][0], corners[1][1], corners[1][2], u2, v1};
    polygon.vertex[2] = {corners[2][0], corners[2][1], corners[2][2], u2, v2};
    polygon.vertex[3] = {corners[3][0], corners[3][1], corners[3][2], u1, v2};
    part.polygons.push_back(std::move(polygon));
}

// The key of a model in the session's cache of models ready to draw: everything that changes what is built from it (the boxes, the pictures and
// the tints). Two models that read the same are the same, and are built once.
void appendKey(std::string& key, const ModModelPart& part) {
    const auto number = [&key](float v) { key += std::to_string(v); key.push_back(','); };
    key += part.name;
    key.push_back('|');
    for (const float v : part.pivot) number(v);
    key.push_back('|');
    for (const float v : part.rotation) number(v);
    key.push_back('|');
    for (const float v : part.origin) number(v);
    key.push_back('|');
    for (const float v : part.size) number(v);
    key += part.texture;
    key.push_back('|');
    for (const float v : part.tint) number(v);
    key.push_back('|');
    for (const float v : part.uv) number(v);
    key.push_back('|');
    for (const float v : part.textureSize) number(v);
    key.push_back('\n');
}

}  // namespace

// A part of a mod's model as the game's own model parts are drawn. The box is cut into its six faces from the part's net on the picture, the layout
// ModelPart.Cube uses (the strips of the cube unwrap: the two squares of the top and the bottom, then the four sides round them); the picture's own
// space is top left to bottom right, so a face's v grows downwards with the model's y, which is the game's model space exactly.
EntityPart modEntityPart(const ModModelPart& part) {
    EntityPart out;
    out.name = part.name;
    out.offset = part.pivot;
    out.rotation = part.rotation;
    out.scale = {1.0f, 1.0f, 1.0f};
    const float x0 = part.origin[0], x1 = x0 + part.size[0];
    const float y0 = part.origin[1], y1 = y0 + part.size[1];  // (y grows downwards: y0 is the top of the box)
    const float z0 = part.origin[2], z1 = z0 + part.size[2];
    // The net, in 0..1 on the picture: `uv` is the corner the box's unwrap starts at, in pixels, and each strip is as long as the box's own side
    // along the picture's two axes (a picture wider than it is tall has different lengths for the same side in u and in v). A picture of no size
    // is a 64 by 64 one, which is the game's default skin.
    const float tw = part.textureSize[0] > 0.0f ? part.textureSize[0] : 64.0f;
    const float th = part.textureSize[1] > 0.0f ? part.textureSize[1] : 64.0f;
    const float u = part.uv[0] / tw, v = part.uv[1] / th;
    const float widthU = part.size[0] / tw;
    const float depthU = part.size[2] / tw;
    const float depthV = part.size[2] / th;
    const float heightV = part.size[1] / th;
    const float sideV = v + depthV, sideV2 = sideV + heightV;
    // Top (the face at y0, whose outward normal points to the model's -y): u runs along +x and v along +z, seen from above.
    addFace(out, {{{x0, y0, z0}, {x1, y0, z0}, {x1, y0, z1}, {x0, y0, z1}}}, {0.0f, -1.0f, 0.0f}, u + depthU, v, u + depthU + widthU, v + depthV);
    // Bottom (y1, +y): the same, on the second square of the net.
    addFace(out, {{{x1, y1, z0}, {x0, y1, z0}, {x0, y1, z1}, {x1, y1, z1}}}, {0.0f, 1.0f, 0.0f}, u + depthU + widthU, v, u + depthU + widthU + widthU, v + depthV);
    // East (x1, +x): seen from outside, the picture's u runs towards -z and its v towards the model's +y (down).
    addFace(out, {{{x1, y0, z1}, {x1, y0, z0}, {x1, y1, z0}, {x1, y1, z1}}}, {1.0f, 0.0f, 0.0f}, u, sideV, u + depthU, sideV2);
    // North (z0, -z): u runs towards -x.
    addFace(out, {{{x1, y0, z0}, {x0, y0, z0}, {x0, y1, z0}, {x1, y1, z0}}}, {0.0f, 0.0f, -1.0f}, u + depthU, sideV, u + depthU + widthU, sideV2);
    // West (x0, -x): u runs towards +z.
    addFace(out, {{{x0, y0, z0}, {x0, y0, z1}, {x0, y1, z1}, {x0, y1, z0}}}, {-1.0f, 0.0f, 0.0f}, u + depthU + widthU, sideV, u + depthU + widthU + depthU, sideV2);
    // South (z1, +z): u runs towards +x.
    addFace(out, {{{x0, y0, z1}, {x1, y0, z1}, {x1, y1, z1}, {x0, y1, z1}}}, {0.0f, 0.0f, 1.0f}, u + depthU + widthU + depthU, sideV, u + depthU + widthU + depthU + widthU, sideV2);
    return out;
}

std::string modEntityModelKey(const ModEntityModel& model) {
    std::string key = model.texture;
    key.push_back('\n');
    for (const ModModelPart& part : model.parts) appendKey(key, part);
    return key;
}

ModEntities::ModEntities(ModEntityHost host) : host_(std::move(host)) {}

ModEntity& ModEntities::spawn(ModEntity entity) {
    entity.id = nextId_++;
    entity.xo = entity.x;
    entity.yo = entity.y;
    entity.zo = entity.z;
    entity.yawo = entity.yaw;
    entities_.push_back(std::move(entity));
    return entities_.back();
}

ModEntity* ModEntities::find(int id) {
    for (ModEntity& entity : entities_) {
        if (entity.id == id) return &entity;
    }
    return nullptr;
}

const ModEntity* ModEntities::find(int id) const {
    for (const ModEntity& entity : entities_) {
        if (entity.id == id) return &entity;
    }
    return nullptr;
}

bool ModEntities::remove(int id) {
    for (auto it = entities_.begin(); it != entities_.end(); ++it) {
        if (it->id == id) {
            entities_.erase(it);
            return true;
        }
    }
    return false;
}

void ModEntities::clear() { entities_.clear(); }

bool ModEntities::anyAlive() const {
    return std::any_of(entities_.begin(), entities_.end(), [](const ModEntity& e) { return !e.dead(); });
}

// Entity.move for a mod entity, with maxUpStep 0: a plain Entity in the game climbs nothing by itself (the 0.6 a mob steps up belongs to its
// navigation). It is stopped by what is in the way, keeps the rest of the energy when it is not, and counts the distance it falls.
void ModEntities::moveEntity(ModEntity& entity, const Level& level, double dx, double dy, double dz) {
    if (entity.noCollision) {  // (it goes through everything, and nothing holds it up)
        entity.x += dx;
        entity.y += dy;
        entity.z += dz;
        entity.horizontalCollision = false;
        entity.onGround = false;
        return;
    }
    const std::array<double, 3> actual = collideAabb(level, entity.box(), dx, dy, dz);
    // (a difference under 1.0E-5 is no collision, Mth.equal, as in the mobs' own move: a leftover sideways speed of a billionth is rounded away
    // on the ground, and would otherwise read as a wall every step.)
    const bool hitX = std::abs(dx - actual[0]) > 1.0e-5, hitZ = std::abs(dz - actual[2]) > 1.0e-5;
    const bool hitY = std::abs(dy - actual[1]) > 1.0e-9;
    entity.x += actual[0];
    entity.y += actual[1];
    entity.z += actual[2];
    entity.horizontalCollision = hitX || hitZ;
    entity.onGround = hitY && dy < 0.0;
    if (hitX) entity.vx = 0.0;
    if (hitZ) entity.vz = 0.0;
    if (hitY) entity.vy = 0.0;
    if (!entity.onGround && actual[1] < 0.0) entity.fallDistance -= actual[1];
}

void ModEntities::die(ModEntity& entity, ModDamage killer) {
    entity.health = 0.0f;
    entity.deathTime = 0;
    if (host_.death) host_.death(entity, killer);
}

void ModEntities::tickEntity(ModEntity& entity, const Level& level) {
    const int id = entity.id;
    entity.xo = entity.x;
    entity.yo = entity.y;
    entity.zo = entity.z;
    entity.yawo = entity.yaw;
    ++entity.age;
    if (entity.hurtTime > 0) --entity.hurtTime;
    if (entity.invulnerable > 0) --entity.invulnerable;
    if (entity.dead()) {  // it lies where it fell for a second, then tick() takes it off the list
        ++entity.deathTime;
        return;
    }
    if (entity.lifetime >= 0 && entity.age >= entity.lifetime) {  // its time is up
        die(entity, ModDamage::Generic);
        return;
    }
    // The mod's own step, before the world moves it: what it does there (walk, turn, throw itself) is obeyed by the physics that follows.
    if (host_.tick) {
        host_.tick(entity);
        // (the callback may have summoned an entity, which may have moved this one in the list, or removed it outright: everything below finds it
        // again by its id.)
        ModEntity* again = find(id);
        if (again == nullptr || again->dead()) return;
    }
    ModEntity* e = find(id);
    if (e == nullptr) return;

    // ---- what it stands in ----
    const BlockRegistry& registry = blockRegistry();
    const Block atFeet = level.block(fl(e->x), fl(e->y + 0.1), fl(e->z));
    const Block atBody = level.block(fl(e->x), fl(e->y + static_cast<double>(e->height) * 0.5), fl(e->z));
    e->inWater = registry.state(atFeet).has(kStateWater);
    e->inLava = registry.state(atFeet).has(kStateLava) || registry.state(atBody).has(kStateLava);
    if (e->inLava && e->age % 10 == 0) {  // Entity.baseTick's lava: four points a half second
        hurt(id, 4.0f, ModDamage::Lava, e->x, e->z);
        if ((e = find(id)) == nullptr || e->dead()) return;
    }
    if (e->y < static_cast<double>(kMinY) - 64.0) {  // below the world: the void hurts what is alive
        hurt(id, 4.0f, ModDamage::Void, e->x, e->z);
        if ((e = find(id)) == nullptr || e->dead()) return;
    }

    // ---- the motion ----
    if (e->noGravity) {  // it is neither pulled down nor dragged: it goes exactly where the mod sends it (a projectile, a hologram, a lift)
        moveEntity(*e, level, e->vx, e->vy, e->vz);
        return;
    }
    const double gravity = static_cast<double>(e->gravity);
    if (e->inWater) {  // the water takes most of what it was moving and slows the fall, as LivingEntity.travel's water does
        moveEntity(*e, level, e->vx, e->vy, e->vz);
        e->vx *= 0.8;
        e->vz *= 0.8;
        e->vy = e->vy * 0.8 - gravity * 0.25;
        e->fallDistance = 0.0;  // (a fall into water is paid for by nothing)
    } else {
        const double blockFriction = e->onGround ? static_cast<double>(registry.state(level.block(fl(e->x), fl(e->y - 0.500001), fl(e->z))).friction) : 1.0;
        const double friction = blockFriction * static_cast<double>(e->drag);
        const bool wasGround = e->onGround;
        moveEntity(*e, level, e->vx, e->vy, e->vz);
        if (e->onGround && !wasGround) {  // it landed: the fall is paid for (Entity.checkFallDamage, three blocks are free)
            const float fall = static_cast<float>(e->fallDistance);
            if (fall > 3.0f) {
                hurt(id, std::ceil(fall - 3.0f), ModDamage::Fall, e->x, e->z);
                if ((e = find(id)) == nullptr || e->dead()) return;
            }
            e->fallDistance = 0.0;
        }
        e->vy = (e->vy - gravity) * 0.98;
        e->vx *= friction;
        e->vz *= friction;
    }
}

void ModEntities::tick(const Level& level) {
    // The list is walked by id: a mod's own step may summon another entity (which is not ticked until the next game tick) or remove one.
    std::vector<int> ticking;
    ticking.reserve(entities_.size());
    for (const ModEntity& entity : entities_) ticking.push_back(entity.id);
    for (const int id : ticking) {
        ModEntity* entity = find(id);
        if (entity == nullptr) continue;
        tickEntity(*entity, level);
    }
    // The ones that died have lain where they fell: they are gone a second later.
    entities_.erase(std::remove_if(entities_.begin(), entities_.end(), [](const ModEntity& e) { return e.dead() && e.deathTime > 20; }), entities_.end());
}

bool ModEntities::applyHurt(ModEntity& entity, float amount, ModDamage source, double fromX, double fromZ) {
    float applied = amount;
    if (entity.invulnerable > 10) {  // in the half second after a hit only a stronger one counts, and only for the difference
        if (amount <= entity.lastHurt) return false;
        applied = amount - entity.lastHurt;
        entity.lastHurt = amount;
    } else {
        entity.lastHurt = amount;
        entity.invulnerable = 20;
        entity.hurtTime = 10;
    }
    entity.health -= applied;
    // LivingEntity.knockback: half of what it was moving is kept and it is pushed away from the blow, and up off the ground a little. A fall, the
    // lava and the void do not push (they are not a blow from a side).
    if (source == ModDamage::Player || source == ModDamage::Generic) {
        const double dx = fromX - entity.x, dz = fromZ - entity.z;
        const double length = std::sqrt(dx * dx + dz * dz);
        if (length > 1.0e-4) {
            constexpr double kPush = 0.4;
            entity.vx = entity.vx / 2.0 - dx / length * kPush;
            entity.vz = entity.vz / 2.0 - dz / length * kPush;
            if (entity.onGround) entity.vy = std::min(0.4, entity.vy / 2.0 + kPush);
        }
    }
    if (entity.health <= 0.0f) die(entity, source);  // (the death event may remove it, or summon another: the caller holds no reference after this)
    return true;
}

bool ModEntities::hurt(int id, float amount, ModDamage source, double fromX, double fromZ) {
    ModEntity* entity = find(id);
    if (entity == nullptr || entity->dead() || amount <= 0.0f) return false;
    // The half second after a hit takes only a stronger blow: a mod is not told of one that would not land at all.
    if (entity->invulnerable > 10 && amount <= entity->lastHurt) return false;
    if (host_.hurt) {
        host_.hurt(*entity, amount, source);
        entity = find(id);
        if (entity == nullptr || entity->dead() || amount <= 0.0f) return false;  // (the mod removed it, or took the blow to nothing)
    }
    return applyHurt(*entity, amount, source, fromX, fromZ);
}

bool ModEntities::attack(int id, float amount, double fromX, double fromZ) {
    ModEntity* entity = find(id);
    if (entity == nullptr || entity->dead()) return false;
    if (host_.attacked) {
        host_.attacked(*entity, amount);
        if (find(id) == nullptr) return false;
        if (amount <= 0.0f) return false;  // (the mod refused the blow: an armored one, a friendly one)
    }
    return hurt(id, amount, ModDamage::Player, fromX, fromZ);
}

int ModEntities::pick(const std::array<double, 3>& eye, const std::array<double, 3>& look, double maxDistance, double* distance) const {
    int found = -1;
    double best = maxDistance;
    for (const ModEntity& entity : entities_) {
        if (entity.dead()) continue;
        const Aabb b = entity.box();
        const double lo[3] = {b.minX, b.minY, b.minZ}, hi[3] = {b.maxX, b.maxY, b.maxZ};
        double tNear = 0.0, tFar = best;
        bool hit = true;
        for (int axis = 0; axis < 3 && hit; ++axis) {
            const std::size_t a = static_cast<std::size_t>(axis);
            if (std::abs(look[a]) < 1.0e-9) {
                if (eye[a] < lo[axis] || eye[a] > hi[axis]) hit = false;
                continue;
            }
            double t0 = (lo[axis] - eye[a]) / look[a], t1 = (hi[axis] - eye[a]) / look[a];
            if (t0 > t1) std::swap(t0, t1);
            tNear = std::max(tNear, t0);
            tFar = std::min(tFar, t1);
            if (tNear > tFar) hit = false;
        }
        if (hit && tNear < best) {
            best = tNear;
            found = entity.id;
        }
    }
    if (found >= 0 && distance != nullptr) *distance = best;
    return found;
}

// ---------------------------------------------------------------------------------------------------------------
// The save

std::vector<SavedModEntity> ModEntities::saved() const {
    std::vector<SavedModEntity> out;
    const BlockRegistry& registry = blockRegistry();
    for (const ModEntity& entity : entities_) {
        if (!entity.persistent) continue;  // (a mod entity is the mod's own until it asks for it to be kept)
        SavedModEntity saved;
        saved.modId = entity.modId;
        saved.type = entity.type;
        saved.tag = entity.tag;
        saved.x = entity.x;
        saved.y = entity.y;
        saved.z = entity.z;
        saved.vx = entity.vx;
        saved.vy = entity.vy;
        saved.vz = entity.vz;
        saved.yaw = entity.yaw;
        saved.pitch = entity.pitch;
        saved.width = entity.width;
        saved.height = entity.height;
        saved.scale = entity.scale;
        saved.gravity = entity.gravity;
        saved.drag = entity.drag;
        saved.health = entity.health;
        saved.maxHealth = entity.maxHealth;
        saved.age = entity.age;
        saved.lifetime = entity.lifetime;
        saved.glowing = entity.glowing;
        saved.noGravity = entity.noGravity;
        saved.noCollision = entity.noCollision;
        saved.modelKind = entity.modelKind;
        switch (entity.modelKind) {  // (the model's own name: a saved block or item is a number in the tables of the run that made it)
            case ModEntityModelKind::Block:
                if (entity.block != Block::Air) saved.modelName = registry.type(entity.block).name;
                break;
            case ModEntityModelKind::Item:
                if (!entity.stack.isEmpty()) saved.modelName = entity.stack.type().name;
                break;
            case ModEntityModelKind::Custom: saved.model = entity.model; break;
            case ModEntityModelKind::None: break;
        }
        saved.state = entity.state;
        out.push_back(std::move(saved));
    }
    return out;
}

void ModEntities::loadSaved(const std::vector<SavedModEntity>& saved) {
    entities_.clear();
    nextId_ = 1;
    const BlockRegistry& registry = blockRegistry();
    for (const SavedModEntity& in : saved) {
        ModEntity entity;
        entity.modId = in.modId;
        entity.type = in.type;
        entity.tag = in.tag;
        entity.x = entity.xo = in.x;
        entity.y = entity.yo = in.y;
        entity.z = entity.zo = in.z;
        entity.vx = in.vx;
        entity.vy = in.vy;
        entity.vz = in.vz;
        entity.yaw = entity.yawo = in.yaw;
        entity.pitch = in.pitch;
        entity.width = in.width;
        entity.height = in.height;
        entity.scale = in.scale;
        entity.gravity = in.gravity;
        entity.drag = in.drag;
        entity.maxHealth = in.maxHealth > 0.0f ? in.maxHealth : 20.0f;
        entity.health = std::clamp(in.health, 0.0f, entity.maxHealth);
        entity.age = in.age;
        entity.lifetime = in.lifetime;
        entity.glowing = in.glowing;
        entity.noGravity = in.noGravity;
        entity.noCollision = in.noCollision;
        entity.persistent = true;  // (it was asked to be kept, or it would not have been written)
        entity.state = in.state;
        // The picture it had: an item or a block is looked up again by its name (a world reopened with game files that no longer have it comes
        // back without a model rather than with the wrong one), and a mod's own boxes are as they were.
        entity.modelKind = in.modelKind;
        switch (in.modelKind) {
            case ModEntityModelKind::Block: {
                const auto block = registry.find(in.modelName);
                if (!block || *block == Block::Air) { entity.modelKind = ModEntityModelKind::None; break; }
                entity.block = *block;
                break;
            }
            case ModEntityModelKind::Item: {
                const auto item = itemRegistry().find(in.modelName);
                if (!item) { entity.modelKind = ModEntityModelKind::None; break; }
                entity.stack = ItemStack(*item, 1);
                break;
            }
            case ModEntityModelKind::Custom: entity.model = in.model; break;
            case ModEntityModelKind::None: break;
        }
        if (entity.dead()) entity.health = entity.maxHealth;  // (one that died just before the world was left comes back whole)
        spawn(std::move(entity));
    }
}

}  // namespace falcon
