#pragma once

// A mod entity: a real entity a mod summons into the world — a hitbox, health, physics and a save of its own — unlike a Display
// (world/display.hpp), which is a model and a transformation that the mod itself has to move every tick. Nothing here draws, and nothing here
// knows about the session: the physics asks the loaded chunks for their blocks (Level), the drawing is the session's (game_session_mod_entities.cpp),
// and what the mod hears of its own entity — its step, the blows it takes, its death — comes through the callbacks of ModEntityHost, filled in once
// by the session the way MobsHost is for the mobs.
//
// What an entity shows is one of four things: nothing, an item, a block state, or the mod's own boxes. The last is a list of cuboids in the game's
// own model space (1/16 of a block to the unit, y downwards, the feet at y = 24), so a model written for the game — or a box someone measured off
// one — goes in as it is: entity_draw poses it exactly as it poses a mob's parts.
#include "falcon/assets/nbt.hpp"
#include "falcon/render/entity_model.hpp"
#include "falcon/world/block_registry.hpp"
#include "falcon/world/chunk.hpp"
#include "falcon/world/collision_shapes.hpp"
#include "falcon/world/item_stack.hpp"

#include <array>
#include <cstdint>
#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace falcon {

// What an entity shows: nothing, an item (ItemStack), a block state, or the mod's own boxes (ModEntityModel). An item and a block are the models
// a display would use, so a mod gets a picture or a shape without writing a model at all.
enum class ModEntityModelKind : std::uint8_t { None, Item, Block, Custom };

// One box of a mod's own model, in the game's model space: a ModelPart.Cube (world/render's entity-models.json has the same fields). The box is
// grown from `origin` against the part's `pivot`, and the whole part is turned about the pivot by `rotation` (x, then y, then z, in radians) —
// exactly what a part of a mob's model does.
struct ModModelPart {
    std::string name;                     // "head": only for a mod's own bookkeeping, and for a test to find a part by
    std::array<float, 3> pivot{0.0f, 0.0f, 0.0f};      // where the part turns, 1/16 blocks, from the entity's feet (y = 24 is the ground)
    std::array<float, 3> rotation{0.0f, 0.0f, 0.0f};   // radians about x, then y, then z
    std::array<float, 3> origin{-2.0f, 0.0f, -2.0f};   // the box's low corner against the pivot, 1/16 blocks
    std::array<float, 3> size{4.0f, 24.0f, 4.0f};      // the box's size, 1/16 blocks (this one is a quarter-block post a block and a half tall)
    std::string texture;                  // "examplemod:textures/entity/blob.png", or "" for the model's own picture
    std::array<float, 3> tint{1.0f, 1.0f, 1.0f};       // a colour multiplied into that picture (the game's RenderType tint)
    std::array<float, 2> uv{0.0f, 0.0f};               // where the box's net starts on the picture, in pixels
    std::array<float, 2> textureSize{64.0f, 64.0f};    // the picture's size in pixels
};

// A mod's own model: its picture, and its boxes. An empty list of parts draws nothing (an untidy model is not an error: it is a mod's to see).
struct ModEntityModel {
    std::string texture;                 // the picture of every part that names none of its own
    std::vector<ModModelPart> parts;     // the boxes; they are independent (each about its own pivot), not a tree
};

// A mod entity. Positions are the feet, in the middle of the box, as a mob's are; the box is width across and height up from there. The physics is
// LivingEntity.travel's, cut down to what a thing with no brain does: gravity, the drag of the air or of the block under it, the blocks in the
// way, the water and the lava it stands in, and the fall it pays for on landing.
struct ModEntity {
    int id = 0;         // given by ModEntities::spawn
    std::string modId;  // the mod that owns it ("examplemod"): every event names it, so a host can find the mod without a lookup
    std::string type;   // the mod's own name for what it is ("blob"), for its own use and for the save
    int tag = 0;        // the mod's own number, handed back in every event (as a display's tag is in kEventModEntityTick)

    double x = 0.0, y = 0.0, z = 0.0;      // the feet
    double xo = 0.0, yo = 0.0, zo = 0.0;   // a tick ago, so a frame between ticks draws it where it is going
    double vx = 0.0, vy = 0.0, vz = 0.0;   // blocks a tick
    float yaw = 0.0f, yawo = 0.0f;         // the body, degrees (0 faces south, +z), and where it was a tick ago
    float pitch = 0.0f;                    // degrees, positive looks down

    float width = 0.6f, height = 1.8f;  // the hitbox: across the middle of the feet, and up from them
    float scale = 1.0f;                 // how big the model is drawn (the hitbox does not follow it: set width and height for that)

    float health = 20.0f, maxHealth = 20.0f;
    int hurtTime = 0;       // ticks of the red flash left after a blow (10 at a hit, as LivingEntity.hurtTime)
    int invulnerable = 0;   // ticks left of the protection after a hit (20 at a hit; only a stronger blow counts above 10)
    int deathTime = 0;      // ticks since it died (it is gone 20 ticks after)
    float lastHurt = 0.0f;  // the damage of the blow that is protecting it

    bool onGround = false, inWater = false, inLava = false, horizontalCollision = false;
    double fallDistance = 0.0;  // how far it has fallen since it last stood on something
    int age = 0;                // ticks it has lived
    int lifetime = -1;          // ticks it lives for, then it dies; -1 for ever

    // The flags a mod sets.
    bool glowing = false;      // the game's glowing outline: kept for the mod's own use and for a later pass (nothing draws the outline yet)
    bool noGravity = false;    // it hangs where it is put and keeps whatever velocity it was given (a projectile, a floating hologram, a lift)
    bool noCollision = false;  // the blocks do not stop it or hold it up (it goes through them)
    bool persistent = false;   // it is saved with the world (a mod entity that is not asked to be is gone when the world is closed)

    // What it shows.
    ModEntityModelKind modelKind = ModEntityModelKind::None;
    ItemStack stack;              // an item model
    Block block = Block::Air;     // a block model
    ModEntityModel model;         // the mod's own boxes

    // The mod's own state: written with the world and read back as it was (Falcon does not look inside).
    NbtTag state;

    // The two numbers of the physics a mod may want to change: the pull down a tick (LivingEntity's 0.08) and what the ground takes off the
    // sideways speed a tick (the game's 0.91, times the block's own friction).
    float gravity = 0.08f;
    float drag = 0.91f;

    // What it does by itself (wasm::kEntityAiGoal and on); not saved: the mod says it again.
    int aiGoal = 0, aiCooldown = 0;
    float aiSpeed = 0.1f, attackDamage = 0.0f;
    float projectileDamage = -1.0f;  // (negative: not a projectile)

    [[nodiscard]] bool dead() const { return health <= 0.0f; }
    [[nodiscard]] Aabb box() const {
        const double h = static_cast<double>(width) / 2.0;
        return {x - h, y, z - h, x + h, y + static_cast<double>(height), z + h};
    }
    [[nodiscard]] double eyeY() const { return y + static_cast<double>(height) * 0.85; }
};

// A mod entity as the world's save keeps it (only one whose `persistent` is set): whose it is, what it shows, where it stands, how hurt it is, the
// numbers of its physics, and the mod's own state blob.
struct SavedModEntity {
    std::string modId;
    std::string type;
    int tag = 0;
    double x = 0.0, y = 0.0, z = 0.0;
    double vx = 0.0, vy = 0.0, vz = 0.0;
    float yaw = 0.0f, pitch = 0.0f;
    float width = 0.6f, height = 1.8f, scale = 1.0f;
    float gravity = 0.08f, drag = 0.91f;
    float health = 20.0f, maxHealth = 20.0f;
    int age = 0;
    int lifetime = -1;
    bool glowing = false, noGravity = false, noCollision = false;
    ModEntityModelKind modelKind = ModEntityModelKind::None;
    std::string modelName;   // the item or block id ("minecraft:diamond"); empty for the other kinds
    ModEntityModel model;    // the mod's own boxes
    NbtTag state;            // the mod's own state, kept as it was given
};

// Where a hurt came from: the game's DamageSource, cut down to the ones a mod acts on. `Player` is this client's own player; a mod's entity hurt by
// another mod's entity is reported as Generic (the ABI will carry the attacker when there is one).
enum class ModDamage : std::uint8_t { Generic, Player, Fall, Lava, Void };

// What a mod hears of its entities. The session fills this in once (as it fills MobsHost for the mobs) and leaves the entries a mod does not want
// empty. Each one may change the entity in place: a blow's amount is passed by reference, so a mod may take it down (an armored one) or to nothing
// (immune), and one that changes an entity's position or velocity in its step is obeyed by the physics that runs afterwards.
struct ModEntityHost {
    // Its own step, once a game tick, before the physics: where a mod walks its entity, turns it, or sets its velocity. An entity that the callback
    // removes (by its id, through the session) is not ticked further this tick.
    std::function<void(ModEntity& entity)> tick;
    // It was hurt: `amount` may be changed (0: nothing gets through), `source` says from what.
    std::function<void(ModEntity& entity, float& amount, ModDamage source)> hurt;
    // The player hit it: `amount` is what the blow would do, and may be changed before it lands.
    std::function<void(ModEntity& entity, float& amount)> attacked;
    // It died. `killer` says what did it (Player: the player's blow was the last one).
    std::function<void(ModEntity& entity, ModDamage killer)> death;
};

// The mod entities of the world being played: ticked like the mobs and the orbs (one game tick each), saved with a dimension if they ask to be.
class ModEntities {
public:
    explicit ModEntities(ModEntityHost host = {});
    void setHost(ModEntityHost host) { host_ = std::move(host); }
    [[nodiscard]] const ModEntityHost& host() const { return host_; }

    // Puts an entity in the world; its id is assigned here (the one passed in is replaced). The reference is to the list's own copy and is to
    // nothing after the next spawn or removal.
    ModEntity& spawn(ModEntity entity);
    [[nodiscard]] ModEntity* find(int id);
    [[nodiscard]] const ModEntity* find(int id) const;
    bool remove(int id);
    void clear();
    [[nodiscard]] std::size_t size() const { return entities_.size(); }
    [[nodiscard]] std::vector<ModEntity>& all() { return entities_; }
    [[nodiscard]] const std::vector<ModEntity>& all() const { return entities_; }
    // Whether any of them is alive and drawn at all (a cheap question for the player's click, which asks it every frame).
    [[nodiscard]] bool anyAlive() const;

    // One game tick: the mod's own step, then the lifetime, then the fall, the drag and the blocks in the way (and the hurt they do to it).
    // Spawning or removing an entity from inside the step is safe (the list is walked by id), but a new one is not ticked until the next tick.
    void tick(const Level& level);

    // Player.attack on an entity: the mod hears of it first (it may take the blow down or refuse it), then it lands as ModDamage::Player. True
    // when it counted.
    bool attack(int id, float amount, double fromX, double fromZ);
    // A blow from anywhere else (a fall, lava, the void, another mod). The mod hears of it before it lands. True when it counted.
    bool hurt(int id, float amount, ModDamage source, double fromX, double fromZ);

    // The nearest live entity whose box the line from `eye` along `look` meets within `maxDistance` (its id, or -1).
    [[nodiscard]] int pick(const std::array<double, 3>& eye, const std::array<double, 3>& look, double maxDistance, double* distance = nullptr) const;

    // ---- the save ----
    // The entities that asked to be saved (the dimension's own list).
    [[nodiscard]] std::vector<SavedModEntity> saved() const;
    // Puts entities back as the save kept them (their ids are given again, from 1).
    void loadSaved(const std::vector<SavedModEntity>& saved);

private:
    // Entity.move for a mod entity: the way it may go, and where it ended, stopped by the blocks unless `noCollision`.
    void moveEntity(ModEntity& entity, const Level& level, double dx, double dy, double dz);
    void tickEntity(ModEntity& entity, const Level& level);
    void die(ModEntity& entity, ModDamage killer);
    // LivingEntity.hurt's own clock and the damage that gets through (the half second after a hit takes only a stronger blow, for the
    // difference); it dies here too, and the mod hears of it. True when the blow counted.
    bool applyHurt(ModEntity& entity, float amount, ModDamage source, double fromX, double fromZ);

    ModEntityHost host_;
    std::vector<ModEntity> entities_;
    int nextId_ = 1;
};

// The box of one part of a mod's own model as entity_draw wants it (the game's EntityPart), with the box's six faces cut out of the part's net on
// the picture exactly as the game's box unwrap cuts them (ModelPart.Cube's cube_uv). Its `offset` is the pivot and its `rotation` the part's, so a
// model part is posed by the same code that poses a mob's.
[[nodiscard]] EntityPart modEntityPart(const ModModelPart& part);

// A key that says what a mod's model is made of (every part, its box, its picture and its tints): the session keeps a model for each one it has
// made ready to draw, so a model is not built again every frame.
[[nodiscard]] std::string modEntityModelKey(const ModEntityModel& model);

}  // namespace falcon
