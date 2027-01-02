#include "falcon/world/dispenser.hpp"

#include "falcon/world/item_registry.hpp"
#include "falcon/world/potions.hpp"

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
    {"snowball", DispenseKind::Throw},
    {"ice_ball", DispenseKind::Throw},  // (minecraft:default_projectile: shoot_projectile, as a snowball)
    {"egg", DispenseKind::Throw},
    {"brown_egg", DispenseKind::Throw},
    {"blue_egg", DispenseKind::Throw},
    {"experience_bottle", DispenseKind::Throw},
    {"wind_charge", DispenseKind::Throw},
    {"fire_charge", DispenseKind::Fireball},
    {"firework_rocket", DispenseKind::Rocket},
    {"water_bucket", DispenseKind::EmptyBucket},
    {"lava_bucket", DispenseKind::EmptyBucket},
    {"powder_snow_bucket", DispenseKind::EmptyBucket},
    {"cod_bucket", DispenseKind::EmptyBucket},
    {"salmon_bucket", DispenseKind::EmptyBucket},
    {"pufferfish_bucket", DispenseKind::EmptyBucket},
    {"tropical_fish_bucket", DispenseKind::EmptyBucket},
    {"axolotl_bucket", DispenseKind::EmptyBucket},  // (DispenseItemBehavior: filledBucketBehavior for these two too)
    {"tadpole_bucket", DispenseKind::EmptyBucket},
    {"sulfur_cube_bucket", DispenseKind::EmptyBucket},  // (DispenseItemBehavior: filledBucketBehavior too)
    {"bucket", DispenseKind::FillBucket},
    {"bone_meal", DispenseKind::BoneMeal},
    {"flint_and_steel", DispenseKind::LightFire},
    {"tnt", DispenseKind::PrimeTnt},
    {"shears", DispenseKind::Shear},
    {"brush", DispenseKind::Brush},
    {"carved_pumpkin", DispenseKind::CarvedPumpkin},
    {"wither_skeleton_skull", DispenseKind::WitherSkull},
    {"chest", DispenseKind::ChestOnAnimal},
    {"glass_bottle", DispenseKind::Bottle},
    {"potion", DispenseKind::WaterBottle},
    {"honeycomb", DispenseKind::Wax},
    {"glowstone", DispenseKind::ChargeAnchor},
    {"armor_stand", DispenseKind::SpawnMob},
};

// The velocity of a shot from a dispenser facing `face`: the facing, a tenth of a block up, normalised, scattered and
// scaled to the shot's speed (AbstractProjectileDispenseBehavior.execute -> Projectile.shoot).
std::array<double, 3> shotVelocity(int face, const DispenseWorld& world, double speed = kShotSpeed, double uncertainty = 6.0) {
    const int f = face >= 0 && face <= 5 ? face : 0;
    double v[3] = {static_cast<double>(kDx[f]), static_cast<double>(kDy[f]) + 0.1, static_cast<double>(kDz[f])};
    const double length = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    if (length > 0.0) {
        for (double& d : v) d /= length;
    }
    if (world.random) {
        for (double& d : v) d += (static_cast<double>(world.random()) - static_cast<double>(world.random())) * (0.0172275 * uncertainty);
    }
    for (double& d : v) d *= speed;
    return {v[0], v[1], v[2]};
}

}  // namespace

DispenseKind dispenseKindOf(std::string_view itemName) {
    if (endsWith(itemName, "shulker_box")) return DispenseKind::PlaceBlock;  // (every colour of box has it)
    if (endsWith(itemName, "_boat") || endsWith(itemName, "_raft")) return DispenseKind::Boat;
    if (itemName == "minecart" || endsWith(itemName, "_minecart")) return DispenseKind::Minecart;
    if (endsWith(itemName, "spawn_egg")) return DispenseKind::SpawnMob;  // (minecraft:spawn_egg: spawn_mob, every egg)
    for (const DispenseBehaviour& behaviour : kDispenseBehaviours) {
        if (itemName == behaviour.item) return behaviour.kind;
    }
    // Everything else, the game's DefaultDispenseItemBehavior: one item thrown out in front. That includes what a dispenser
    // does in the game and this client cannot do yet (a saddle or horse
    // armour put on a horse; a bucket into a cauldron) -- they are honestly dropped rather than pretending. (An ender pearl is
    // dropped by the game too.)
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
    DispenseKind kind = dropper ? DispenseKind::Drop : dispenseKindOf(name);
    // DispenserBlock.getDispenseMethod: an item with no behaviour of its own that can be worn is put on whoever is in front.
    const EquipSlot slot = stack.type().armorSlot;
    if (!dropper && kind == DispenseKind::Drop && !stack.type().spawnEntityOrDerived().empty()) kind = DispenseKind::SpawnMob;
    if (!dropper && kind == DispenseKind::Drop &&
        (slot == EquipSlot::Head || slot == EquipSlot::Chest || slot == EquipSlot::Legs || slot == EquipSlot::Feet || slot == EquipSlot::Body || slot == EquipSlot::Saddle)) {
        kind = DispenseKind::Equip;
    }
    const int cx = plan.cell[0], cy = plan.cell[1], cz = plan.cell[2];
    const Block front = world.block ? world.block(cx, cy, cz) : Block::Air;
    const StateInfo& frontInfo = world.registry.state(front);
    // SpawnGolemFromCarvedPumpkinDispenseBehavior: the pumpkin goes down only in an empty cell where a golem's base stands; else the next behaviour (equip) runs.
    if (kind == DispenseKind::CarvedPumpkin && !(world.registry.isAir(front) && world.canSpawnGolem && world.canSpawnGolem(cx, cy, cz))) kind = DispenseKind::Equip;
    // SpawnWitherFromWitherSkeletonSkullDispenseBehavior: WitherSkullBlock.canSpawnMob decides; a skull that cannot is worn instead.
    if (kind == DispenseKind::WitherSkull && !(world.canSpawnWither && world.canSpawnWither(cx, cy, cz))) kind = DispenseKind::Equip;
    // OptionalDispenseItemBehavior (chest): with no chestable animal to strap it on, the game's DefaultDispenseItemBehavior throws it out.
    if (kind == DispenseKind::ChestOnAnimal && !(world.takesChestIn && world.takesChestIn(cx, cy, cz))) kind = DispenseKind::Drop;
    switch (kind) {
        case DispenseKind::Arrow:
            // AbstractProjectileDispenseBehavior: an arrow shot along the facing; a tipped or spectral one keeps what it does.
            plan.kind = DispenseKind::Arrow;
            plan.velocity = shotVelocity(face, world);
            return plan;
        case DispenseKind::Potion:
            // The splash and lingering potion behaviours throw a ThrownPotion, a quarter faster than an arrow (DispenseConfig's power 1.375).
            plan.kind = DispenseKind::Potion;
            plan.velocity = shotVelocity(face, world, 1.375, 3.0);
            return plan;
        case DispenseKind::Throw:
        case DispenseKind::Fireball:
            plan.kind = kind;
            plan.velocity = name == "experience_bottle" ? shotVelocity(face, world, 1.375, 3.0)
                             : name == "wind_charge" || kind == DispenseKind::Fireball ? shotVelocity(face, world, 1.0, 6.6666665)
                                                                                        : shotVelocity(face, world);
            return plan;
        case DispenseKind::EmptyBucket: {
            // BucketItemDispenseBehavior: the source goes in front. A source of the same fluid already there is left alone,
            // and a solid block bars it (the bucket is thrown out instead, which is the behaviour's own fallback).
            // (a fish may go into water that is already a source: the fish is what is new; powder snow is a solid and fills no fluid)
            // A sulfur cube bucket is a MobBucketItem with no fluid: it always empties (the bucket's emptyContents has no block test), and
            // the cube is let out in front whether that is solid or not.
            if (name == "sulfur_cube_bucket") {
                const auto sulfurBucket = itemRegistry().find("bucket");
                if (!sulfurBucket) {
                    plan.kind = DispenseKind::Drop;
                    return plan;
                }
                plan.kind = DispenseKind::EmptyBucket;
                plan.replacement = *sulfurBucket;
                return plan;
            }
            const bool sameFluid = frontInfo.has(kStateLiquid) && frontInfo.fluidLevel == 0 &&
                                   ((name == "water_bucket" && frontInfo.has(kStateWater)) || (name == "lava_bucket" && frontInfo.has(kStateLava)) ||
                                    (name == "powder_snow_bucket"));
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
            const bool snow = world.registry.type(front).name == "powder_snow";  // (PowderSnowBlock is a BucketPickup too)
            std::optional<Item> filled;
            if (source) filled = itemRegistry().find(frontInfo.has(kStateLava) ? "lava_bucket" : "water_bucket");
            if (snow) filled = itemRegistry().find("powder_snow_bucket");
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
        case DispenseKind::Boat: {
            // BoatDispenseItemBehavior: on water in front, or in the air over water; anywhere else the boat is thrown out.
            const bool water = frontInfo.has(kStateWater);
            const bool overWater = !water && world.registry.isAir(front) && world.block && world.registry.state(world.block(cx, cy - 1, cz)).has(kStateWater);
            if (!water && !overWater) break;
            plan.kind = DispenseKind::Boat;
            plan.position = {x + 0.5 + kDx[face] * 1.125, static_cast<double>(y) + kDy[face] * 1.125 + (water ? 1.0 : 0.0), z + 0.5 + kDz[face] * 1.125};
            return plan;
        }
        case DispenseKind::Minecart: {
            // MinecartDispenseItemBehavior: on the rail in front, or on the one a block below the air in front.
            const auto railAt = [&](int ry) {
                return world.block && endsWith(world.registry.type(world.block(cx, ry, cz)).name, "rail");
            };
            if (railAt(cy)) {
                plan.kind = DispenseKind::Minecart;
                return plan;
            }
            if (world.registry.isAir(front) && railAt(cy - 1)) {
                plan.kind = DispenseKind::Minecart;
                plan.cell = {cx, cy - 1, cz};  // (the rail the cart goes on)
                return plan;
            }
            break;
        }
        case DispenseKind::Shear:
            plan.kind = DispenseKind::Shear;  // (a sheep is the caller's to find)
            plan.wear = 1;
            return plan;
        case DispenseKind::Bottle: {
            const std::string& type = world.registry.type(front).name;
            const bool honey = (type == "beehive" || type == "bee_nest") && world.registry.get(front, "honey_level") == "5";
            const auto filled = itemRegistry().find(honey ? "honey_bottle" : "potion");
            if (!filled || (!honey && !(frontInfo.has(kStateWater) && (!frontInfo.has(kStateLiquid) || frontInfo.fluidLevel == 0)))) break;
            plan.kind = DispenseKind::Bottle;
            plan.replacement = *filled;
            return plan;
        }
        case DispenseKind::WaterBottle: {
            const std::string& type = world.registry.type(front).name;
            const auto glass = itemRegistry().find("glass_bottle");
            if (!glass || potionOfStack(stack).type != "water" || (type != "dirt" && type != "coarse_dirt" && type != "rooted_dirt")) break;
            plan.kind = DispenseKind::WaterBottle;
            plan.replacement = *glass;
            return plan;
        }
        case DispenseKind::Wax: {
            const std::string& type = world.registry.type(front).name;
            if (type.find("copper") == std::string::npos || type.starts_with("waxed_") || !world.registry.find("waxed_" + type)) break;
            plan.kind = DispenseKind::Wax;
            return plan;
        }
        case DispenseKind::ChargeAnchor:
            if (world.registry.type(front).name != "respawn_anchor" || world.registry.get(front, "charges") == "4") break;
            plan.kind = DispenseKind::ChargeAnchor;
            return plan;
        case DispenseKind::SpawnMob:
            plan.kind = DispenseKind::SpawnMob;
            return plan;
        case DispenseKind::Rocket:
            // ProjectileDispenseBehavior with the rocket's DispenseConfig: half a block a tick, shot at an angle (no climb of its own).
            plan.kind = DispenseKind::Rocket;
            plan.velocity = shotVelocity(face, world, 0.5, 1.0);
            return plan;
        case DispenseKind::Equip:
            plan.kind = DispenseKind::Equip;  // (who is there is the caller's to see)
            return plan;
        case DispenseKind::CarvedPumpkin: {
            const auto blockIndex = itemRegistry().blockOf(stack.item);
            if (!blockIndex) {
                plan.kind = DispenseKind::Equip;
                return plan;
            }
            plan.kind = DispenseKind::CarvedPumpkin;
            plan.block = world.registry.defaultState(*blockIndex);  // (CarvedPumpkinBlock.defaultBlockState)
            return plan;
        }
        case DispenseKind::WitherSkull: {
            const auto blockIndex = itemRegistry().blockOf(stack.item);
            if (!blockIndex) {
                plan.kind = DispenseKind::Equip;
                return plan;
            }
            // SkullBlock's rotation is RotationSegment.convertToSegment(facing): the horizontal facings of east, west, north and south
            // are 12, 4, 8 and 0 (a quarter turn each), and up or down is 0. Falcon's faces are east, west, up, down, south, north.
            static constexpr int kSkullSegment[6] = {12, 4, 0, 0, 0, 8};
            plan.kind = DispenseKind::WitherSkull;
            plan.block = world.registry.with(world.registry.defaultState(*blockIndex), "rotation", std::to_string(kSkullSegment[face]));
            return plan;
        }
        case DispenseKind::Brush:
            // BrushArmadilloDispenseBehavior: whether an armadillo is there is the caller's to see; the brush wears by sixteen when one gives a scute.
            plan.kind = DispenseKind::Brush;
            plan.wear = 16;
            return plan;
        case DispenseKind::ChestOnAnimal:
            // (whether a chestable animal is there was settled above)
            plan.kind = DispenseKind::ChestOnAnimal;
            return plan;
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
        case DispenseKind::Potion:
        case DispenseKind::Throw:
        case DispenseKind::Fireball:
        case DispenseKind::Rocket: return "block.dispenser.launch";   // level event 1002
        default: return "block.dispenser.dispense";                   // level event 1000
    }
}

const char* dispenseKindName(DispenseKind kind) {
    switch (kind) {
        case DispenseKind::Fail: return "nothing (fail)";
        case DispenseKind::Drop: return "dropped the item";
        case DispenseKind::Arrow: return "shot an arrow";
        case DispenseKind::Potion: return "threw a potion";
        case DispenseKind::Throw: return "threw it";
        case DispenseKind::Fireball: return "shot a fireball";
        case DispenseKind::EmptyBucket: return "emptied a bucket";
        case DispenseKind::FillBucket: return "filled a bucket";
        case DispenseKind::BoneMeal: return "used bone meal";
        case DispenseKind::LightFire: return "lit a fire";
        case DispenseKind::PrimeTnt: return "primed TNT";
        case DispenseKind::PlaceBlock: return "placed a block";
        case DispenseKind::Boat: return "set a boat down";
        case DispenseKind::Minecart: return "set a minecart down";
        case DispenseKind::Equip: return "equipped armour";
        case DispenseKind::Brush: return "brushed an armadillo";
        case DispenseKind::CarvedPumpkin: return "set a carved pumpkin down";
        case DispenseKind::WitherSkull: return "set a wither skull down";
        case DispenseKind::Rocket: return "launched a firework";
        case DispenseKind::SpawnMob: return "spawned a creature";
        case DispenseKind::Wax: return "waxed copper";
        case DispenseKind::ChargeAnchor: return "charged a respawn anchor";
        case DispenseKind::Bottle: return "filled a glass bottle";
        case DispenseKind::WaterBottle: return "made mud";
        case DispenseKind::Shear: return "used shears";
        case DispenseKind::ChestOnAnimal: return "strapped a chest on";
    }
    return "nothing (fail)";
}

}  // namespace falcon
