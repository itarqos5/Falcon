#include "falcon/world/dispenser.hpp"

#include "falcon/world/item_registry.hpp"

#include <cmath>
#include <optional>
#include <string>

// Dispensers and droppers, the decision half: the game's DispenseItemBehavior registry (DispenserBlock.registerBehavior),
// the slot a firing takes from (DispenserBlockEntity.getRandomSlot) and the rising edge that starts it
// (DispenserBlock.neighborChanged). The world half -- the item entities, the shots, the bottles, the blocks and the sounds --
// is GameSession's (src/game/game_session_dispensers.cpp), which carries out the plan this file returns.

namespace falcon {

namespace {

// The six directions, in the Face order world/redstone.cpp uses.
constexpr int kDx[6] = {1, -1, 0, 0, 0, 0};
constexpr int kDy[6] = {0, 0, 1, -1, 0, 0};
constexpr int kDz[6] = {0, 0, 0, 0, 1, -1};

// AbstractProjectileDispenseBehavior: a shot leaves at 1.1 blocks a tick, its direction scattered by up to six degrees
// (Projectile.shoot's `inaccuracy`: 0.0172275 of a radian a degree, and the game gives a dispenser 6).
constexpr double kShotSpeed = 1.1;
constexpr double kShotScatter = 0.0172275 * 6.0;

bool endsWith(std::string_view s, std::string_view suffix) { return s.size() >= suffix.size() && s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0; }

bool replaceable(const DispenseWorld& world, Block b) { return world.registry.isAir(b) || world.registry.state(b).has(kStateReplaceable); }

// The behaviour registry as a table: one line per item, the way DispenserBlock.registerBehavior adds them. An item that is
// not in it gets the game's default (Drop); adding a behaviour later is a DispenseKind, a line here, and a case where the
// plan is carried out (GameSession::dispenseFrom).
struct DispenseBehaviour {
    const char* item;
    DispenseKind kind;
};
constexpr DispenseBehaviour kDispenseBehaviours[] = {
    {"arrow", DispenseKind::Arrow},
    {"spectral_arrow", DispenseKind::Arrow},
    {"tipped_arrow", DispenseKind::Arrow},
    {"splash_potion", DispenseKind::Potion},
    {"lingering_potion", DispenseKind::Potion},
    {"water_bucket", DispenseKind::EmptyBucket},
    {"lava_bucket", DispenseKind::EmptyBucket},
    {"bucket", DispenseKind::FillBucket},
    {"bone_meal", DispenseKind::BoneMeal},
    {"flint_and_steel", DispenseKind::LightFire},
    {"tnt", DispenseKind::PrimeTnt},
};

// The velocity of a shot from a dispenser facing `face`: the facing, a tenth of a block up, normalised, scattered and
// scaled to the shot's speed (AbstractProjectileDispenseBehavior.execute -> Projectile.shoot).
std::array<double, 3> shotVelocity(int face, const DispenseWorld& world) {
    const int f = face >= 0 && face <= 5 ? face : 0;
    double v[3] = {static_cast<double>(kDx[f]), static_cast<double>(kDy[f]) + 0.1, static_cast<double>(kDz[f])};
    const double length = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    if (length > 0.0) {
        for (double& d : v) d /= length;
    }
    if (world.random) {
        for (double& d : v) d += (static_cast<double>(world.random()) - static_cast<double>(world.random())) * kShotScatter;
    }
    for (double& d : v) d *= kShotSpeed;
    return {v[0], v[1], v[2]};
}

}  // namespace

DispenseKind dispenseKindOf(std::string_view itemName) {
    if (endsWith(itemName, "shulker_box")) return DispenseKind::PlaceBlock;  // (every colour of box has it)
    for (const DispenseBehaviour& behaviour : kDispenseBehaviours) {
        if (itemName == behaviour.item) return behaviour.kind;
    }
    // Everything else, the game's DefaultDispenseItemBehavior: one item thrown out in front. That includes what a dispenser
    // does in the game and this client cannot do yet (a snowball, an egg or an ender pearl shot; a firework, a fire charge; a
    // boat or a minecart launched; a saddle or horse armour put on a horse; a bucket into a cauldron; an experience bottle) --
    // they are honestly dropped rather than pretending to be shot.
    return DispenseKind::Drop;
}

int dispenseFaceOf(std::string_view facingName) {
    static constexpr const char* kName[6] = {"east", "west", "up", "down", "south", "north"};
    for (int f = 0; f < 6; ++f) {
        if (facingName == kName[f]) return f;
    }
    return -1;
}

std::array<int, 3> dispenseCell(int face, int x, int y, int z) {
    if (face < 0 || face > 5) return {x, y, z};
    return {x + kDx[face], y + kDy[face], z + kDz[face]};
}

std::array<double, 3> dispensePosition(int face, int x, int y, int z) {
    const int f = face >= 0 && face <= 5 ? face : 0;
    const double dx = face >= 0 && face <= 5 ? static_cast<double>(kDx[f]) : 0.0;
    const double dy = face >= 0 && face <= 5 ? static_cast<double>(kDy[f]) : 0.0;
    const double dz = face >= 0 && face <= 5 ? static_cast<double>(kDz[f]) : 0.0;
    return {static_cast<double>(x) + 0.5 + 0.7 * dx, static_cast<double>(y) + 0.5 + 0.7 * dy, static_cast<double>(z) + 0.5 + 0.7 * dz};
}

DispenseEdge dispenseEdge(bool powered, bool triggered) {
    if (powered && !triggered) return DispenseEdge::Fire;
    if (!powered && triggered) return DispenseEdge::Clear;
    return DispenseEdge::None;
}

int dispenseRandomSlot(const Container& items, const std::function<int(int)>& nextInt) {
    // DispenserBlockEntity.getRandomSlot: the reservoir pick, in one pass. nextInt is handed the number of non-empty
    // slots seen so far, so the first non-empty slot is always taken and the k-th one only with a chance of 1/k.
    int slot = -1;
    int seen = 1;
    for (int i = 0; i < items.size(); ++i) {
        if (items.item(i).isEmpty()) continue;
        if (nextInt(seen++) == 0) slot = i;
    }
    return slot;
}

DispensePlan planDispense(const ItemStack& stack, int face, int x, int y, int z, const DispenseWorld& world, bool dropper) {
    DispensePlan plan;
    plan.cell = dispenseCell(face, x, y, z);
    plan.position = dispensePosition(face, x, y, z);
    if (stack.isEmpty()) return plan;  // Fail: the game's NOOP
    plan.stack = stack.copyWithCount(1);
    const std::string& name = stack.type().name;
    // DropperBlock.getDispenseBehavior: a dropper has one behaviour and it is the default one.
    const DispenseKind kind = dropper ? DispenseKind::Drop : dispenseKindOf(name);
    const int cx = plan.cell[0], cy = plan.cell[1], cz = plan.cell[2];
    const Block front = world.block ? world.block(cx, cy, cz) : Block::Air;
    const StateInfo& frontInfo = world.registry.state(front);
    switch (kind) {
        case DispenseKind::Arrow:
            // AbstractProjectileDispenseBehavior: an arrow shot along the facing. (The projectile this client has carries no
            // potion of its own, so a tipped arrow's effect stays behind in the item that is used up.)
            plan.kind = DispenseKind::Arrow;
            plan.velocity = shotVelocity(face, world);
            return plan;
        case DispenseKind::Potion:
            // The splash and lingering potion behaviours throw a ThrownPotion at the same speed as any other shot.
            plan.kind = DispenseKind::Potion;
            plan.velocity = shotVelocity(face, world);
            return plan;
        case DispenseKind::EmptyBucket: {
            // BucketItemDispenseBehavior: the source goes in front. A source of the same fluid already there is left alone,
            // and a solid block bars it (the bucket is thrown out instead, which is the behaviour's own fallback).
            const bool sameFluid = frontInfo.has(kStateLiquid) && frontInfo.fluidLevel == 0 &&
                                   ((name == "water_bucket" && frontInfo.has(kStateWater)) || (name == "lava_bucket" && frontInfo.has(kStateLava)));
            if (sameFluid || (!frontInfo.has(kStateLiquid) && !replaceable(world, front))) {
                plan.kind = DispenseKind::Drop;
                return plan;
            }
            const auto emptyBucket = itemRegistry().find("bucket");
            if (!emptyBucket) {
                plan.kind = DispenseKind::Drop;
                return plan;
            }
            plan.kind = DispenseKind::EmptyBucket;
            plan.replacement = *emptyBucket;
            return plan;
        }
        case DispenseKind::FillBucket: {
            // The empty bucket takes the source of fluid in front (a flowing block is not a source).
            const bool source = frontInfo.has(kStateLiquid) && frontInfo.fluidLevel == 0 && (frontInfo.has(kStateWater) || frontInfo.has(kStateLava));
            std::optional<Item> filled;
            if (source) filled = itemRegistry().find(frontInfo.has(kStateLava) ? "lava_bucket" : "water_bucket");
            if (!filled) {
                plan.kind = DispenseKind::Drop;
                return plan;
            }
            plan.kind = DispenseKind::FillBucket;
            plan.replacement = *filled;
            return plan;
        }
        case DispenseKind::BoneMeal:
            // The bone meal behaviour grows the block in front; with nothing there that it can grow, the game's own fallback
            // throws the bone meal out.
            plan.kind = world.canBoneMeal && world.canBoneMeal(cx, cy, cz) ? DispenseKind::BoneMeal : DispenseKind::Drop;
            return plan;
        case DispenseKind::LightFire:
            // FlintAndSteelItem's behaviour lights the cell in front where a fire can stand (BaseFireBlock.canBePlacedAt);
            // the tool wears a point each time.
            if (!world.canPlaceFire || !world.canPlaceFire(cx, cy, cz)) {
                plan.kind = DispenseKind::Drop;
                return plan;
            }
            plan.kind = DispenseKind::LightFire;
            plan.wear = 1;
            return plan;
        case DispenseKind::PrimeTnt:
            // The game's TNT behaviour spawns a PrimedTnt at the middle of the cell in front without looking at what is
            // there: unlike ShulkerBoxDispenseBehavior it needs no replaceable cell, and it leaves the block in front alone
            // (the TNT is an entity, not a block).
            plan.kind = DispenseKind::PrimeTnt;
            return plan;
        case DispenseKind::PlaceBlock: {
            // ShulkerBoxDispenseBehavior: the box goes down in front (its own facing is the default one, as the game's
            // behaviour uses Blocks.SHULKER_BOX.defaultBlockState()).
            const auto blockIndex = itemRegistry().blockOf(stack.item);
            if (!blockIndex || !replaceable(world, front)) {
                plan.kind = DispenseKind::Drop;
                return plan;
            }
            plan.kind = DispenseKind::PlaceBlock;
            plan.block = world.registry.defaultState(*blockIndex);
            return plan;
        }
        case DispenseKind::Fail:
        case DispenseKind::Drop: break;
    }
    plan.kind = DispenseKind::Drop;
    return plan;
}

const char* dispenseSound(DispenseKind kind) {
    switch (kind) {
        case DispenseKind::Fail: return "block.dispenser.fail";       // level event 1001
        case DispenseKind::Arrow:
        case DispenseKind::Potion: return "block.dispenser.launch";   // level event 1002
        default: return "block.dispenser.dispense";                   // level event 1000
    }
}

const char* dispenseKindName(DispenseKind kind) {
    switch (kind) {
        case DispenseKind::Fail: return "nothing (fail)";
        case DispenseKind::Drop: return "dropped the item";
        case DispenseKind::Arrow: return "shot an arrow";
        case DispenseKind::Potion: return "threw a potion";
        case DispenseKind::EmptyBucket: return "emptied a bucket";
        case DispenseKind::FillBucket: return "filled a bucket";
        case DispenseKind::BoneMeal: return "used bone meal";
        case DispenseKind::LightFire: return "lit a fire";
        case DispenseKind::PrimeTnt: return "primed TNT";
        case DispenseKind::PlaceBlock: return "placed a block";
    }
    return "nothing (fail)";
}

}  // namespace falcon
