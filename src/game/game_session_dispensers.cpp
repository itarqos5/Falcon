// GameSession: dispensers and droppers. A rising redstone edge schedules DispenserBlock's four-tick tick (world/redstone.cpp
// asks world/dispenser.hpp what the edge means); four ticks later this file fires the block: DispenserBlockEntity.dispenseFrom
// picks the game's random slot, world/dispenser.hpp turns what is in it into a plan, and the plan is carried out here with the
// world's own things -- an item entity, an arrow, a thrown splash potion, a block put down or lit, a bucket filled or emptied,
// bone meal on a crop, or a fire.
#include "falcon/game/game_session.hpp"
#include "game_session_internal.hpp"

#include "falcon/util/log.hpp"
#include "falcon/world/block_containers.hpp"
#include "falcon/world/block_physics.hpp"
#include "falcon/world/breeding.hpp"
#include "falcon/world/dispenser.hpp"
#include "falcon/world/mob.hpp"
#include "falcon/world/mount.hpp"
#include "falcon/world/potions.hpp"
#include "falcon/world/wither_summon.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <string>

namespace falcon {

using namespace session;

namespace {

constexpr float kArrowDamage = 2.0f;  // Arrow's own base damage

// The direction a player's yaw names: yaw 0 looks south (towards +Z), 90 west, 180 north, 270 east -- the order the
// dispenser's `facing` names the four horizontal directions in.
const char* facingFromYaw(float yaw) {
    static constexpr const char* kName[4] = {"south", "west", "north", "east"};
    const int octant = ((static_cast<int>(std::floor(static_cast<double>(yaw) / 90.0 + 0.5)) % 4) + 4) % 4;
    return kName[octant];
}

// OptionalDispenseItemBehavior (chest) with AbstractChestedHorse's slot 499: a tamed, living donkey, mule or llama whose box is in the cell and
// that has no chest takes one. The behaviour asks for no grown-up (a baby takes it too) and plays no sound.
bool chestableAnimalIn(Mob& m, const Aabb& space) {
    return !m.dead() && m.species != nullptr && takesChest(m.species->id) && m.tamed && !m.mount.chested && space.intersects(m.box());
}

}  // namespace

// DispenserBlock.tick (the tick DispenserBlock.neighborChanged scheduled): DispenserBlockEntity.dispenseFrom. The item comes out
// of the game's random slot, and the dropper's one behaviour or the dispenser's table decides what happens to it.
void GameSession::dispenseFrom(int x, int y, int z) {
    if (remote_) return;  // (on a server the storage is the server's; redstone does not tick there anyway)
    const Block blockHere = renderer_.level().block(x, y, z);
    const std::string& blockName = registry_->type(blockHere).name;
    const bool dropper = blockName == "dropper";
    if (!dropper && blockName != "dispenser") return;  // (it was broken or replaced in the four ticks)
    const std::array<double, 3> at = {x + 0.5, y + 0.5, z + 0.5};
    BlockStorage* storage = storages_.find({x, y, z});
    const auto nextInt = [this](int bound) { return bound <= 1 ? 0 : static_cast<int>(randomFloat() * static_cast<float>(bound)) % bound; };
    const int slot = storage != nullptr ? dispenseRandomSlot(storage->items, nextInt) : -1;
    if (slot < 0) {
        // "There is nothing to give": the fail sound (level event 1001), and the log line a scripted run looks for.
        playWorldSound("block.dispenser.fail", SoundSource::Blocks, 1.0f, 1.0f, &at);
        falcon::log::line("%s at %d %d %d: no item to dispense\n", blockName.c_str(), x, y, z);  // (a test aid)
        return;
    }
    const int face = dispenseFaceOf(registry_->get(blockHere, "facing"));
    if (face < 0) return;  // (a state with no facing at all: not a dispenser this tick could fire)
    if (dropper) {  // DropperBlock.dispenseFrom: a container in front takes one item instead of it being thrown, and a full one keeps it back
        const std::string_view facing = registry_->get(blockHere, "facing");
        const int dx = facing == "east" ? 1 : facing == "west" ? -1 : 0, dy = facing == "up" ? 1 : facing == "down" ? -1 : 0, dz = facing == "south" ? 1 : facing == "north" ? -1 : 0;
        // ComposterBlock.InputContainer: a composter takes from above only; from any other side the dropper keeps the item.
        if (registry_->type(renderer_.level().block(x + dx, y + dy, z + dz)).name == "composter") {
            ItemStack& stack = storage->items.item(slot);
            if (dy == -1 && compostInto(x + dx, y + dy, z + dz, stack.type().name)) {
                stack.shrink(1);
                if (stack.isEmpty()) stack = ItemStack();
                if (redstone_) redstone_->blockChanged(x, y, z);
            }
            return;
        }
        const auto targets = hopperContainers(x + dx, y + dy, z + dz);
        if (!targets.empty()) {
            storage = storages_.find({x, y, z});  // (the targets may have added storages: the pointer is asked for again)
            if (storage != nullptr && insertOneItem(storage->items.item(slot), targets, facing == "down") && redstone_) redstone_->blockChanged(x, y, z);
            return;
        }
    }
    const DispenseWorld world{
        *registry_,
        [this](int bx, int by, int bz) { return renderer_.level().block(bx, by, bz); },
        [this](int bx, int by, int bz) { return physics_ != nullptr && physics_->canPlaceFireAt(bx, by, bz); },
        [this](int bx, int by, int bz) { return physics_ != nullptr && physics_->canBoneMeal(bx, by, bz); },
        [this](int bx, int by, int bz) {
            GolemPattern base;
            return findGolemPattern(renderer_.level(), bx, by, bz, base);
        },
        [this](int bx, int by, int bz) { return difficulty_ > 0 && by >= kMinY + 2 && witherBaseAt(renderer_.level(), bx, by, bz); },
        [this] { return randomFloat(); },
        [this](int bx, int by, int bz) {
            if (mobSim_ == nullptr) return false;
            const Aabb space{static_cast<double>(bx), static_cast<double>(by), static_cast<double>(bz), bx + 1.0, by + 1.0, bz + 1.0};
            for (Mob& m : mobSim_->mobs()) {
                if (chestableAnimalIn(m, space)) return true;
            }
            return false;
        },
    };
    ItemStack& held = storage->items.item(slot);
    const DispensePlan plan = planDispense(held, face, x, y, z, world, dropper);
    // DefaultDispenseItemBehavior's spawnItem: the toss an ItemEntity's own constructor gives a stack (a tenth either way,
    // two tenths up). Also the fallback when a behaviour that the plan allowed turns out to do nothing here.
    bool thrownOut = false;  // (an OptionalDispenseItemBehavior that did nothing: its fail click, below)
    const auto throwOut = [this, &plan, &thrownOut] {
        thrownOut = true;
        itemEntities_.spawn(plan.stack, plan.position[0], plan.position[1], plan.position[2], static_cast<double>(randomFloat()) * 0.2 - 0.1, 0.2,
                            static_cast<double>(randomFloat()) * 0.2 - 0.1, 10, randomFloat() * 6.2831855f);
    };
    switch (plan.kind) {
        case DispenseKind::Fail: break;
        case DispenseKind::Drop:
            throwOut();
            held.shrink(1);
            break;
        case DispenseKind::Arrow:
            // AbstractProjectileDispenseBehavior: a real arrow, shot along the facing with the plan's velocity (1.1 a tick and
            // six degrees of scatter). A skeletal archer's arrow is the same projectile; it lands and sticks where it hits.
            if (mobSim_ != nullptr) {
                mobSim_->shoot(Projectile::Kind::Arrow, plan.position[0], plan.position[1], plan.position[2], plan.velocity[0], plan.velocity[1],
                               plan.velocity[2], kArrowDamage, 0);
                if (!mobSim_->projectiles().empty()) {
                    Projectile& shot = mobSim_->projectiles().back();
                    shot.spectral = plan.stack.type().name == "spectral_arrow";
                    shot.effects = arrowHitEffects(plan.stack);
                    shot.pickup = plan.stack;  // (DispenseItemBehavior's arrows are Pickup.ALLOWED)
                }
            }
            held.shrink(1);
            break;
        case DispenseKind::Potion: {
            // The splash and lingering potion behaviours throw a ThrownPotion: the bottle breaks where it lands and gives its
            // effects to whoever stood within four blocks (the same LocalPotion the player's own throw makes).
            LocalPotion potion;
            potion.contents = potionOfStack(plan.stack);
            potion.item = plan.stack.item;
            potion.dimension = dimension_;
            potion.x = potion.xo = plan.position[0];
            potion.y = potion.yo = plan.position[1];
            potion.z = potion.zo = plan.position[2];
            potion.vx = plan.velocity[0];
            potion.vy = plan.velocity[1];
            potion.vz = plan.velocity[2];
            potions_.push_back(std::move(potion));
            held.shrink(1);
            break;
        }
        case DispenseKind::Throw: {
            // ProjectileDispenseBehavior: the same flying thing the player's own throw makes, with nobody behind it.
            LocalPotion shot;
            shot.throwable = plan.stack.type().name;
            shot.item = plan.stack.item;
            shot.dimension = dimension_;
            shot.x = shot.xo = plan.position[0];
            shot.y = shot.yo = plan.position[1];
            shot.z = shot.zo = plan.position[2];
            shot.vx = plan.velocity[0];
            shot.vy = plan.velocity[1];
            shot.vz = plan.velocity[2];
            potions_.push_back(std::move(shot));
            held.shrink(1);
            break;
        }
        case DispenseKind::Fireball:
            if (mobSim_ != nullptr) {
                // (AbstractHurtingProjectile.assignDirectionalMovement: only the dispenser's direction is kept, at the speed a fireball starts with)
                const double length = std::max(1.0e-6, std::sqrt(plan.velocity[0] * plan.velocity[0] + plan.velocity[1] * plan.velocity[1] + plan.velocity[2] * plan.velocity[2]));
                mobSim_->shoot(Projectile::Kind::SmallFireball, plan.position[0], plan.position[1], plan.position[2], plan.velocity[0] / length * 0.1, plan.velocity[1] / length * 0.1,
                               plan.velocity[2] / length * 0.1, 5.0f, 0);
            }
            held.shrink(1);
            break;
        case DispenseKind::EmptyBucket: {
            // BucketItemDispenseBehavior: a source of that fluid in front, and the empty bucket left in the slot. Water in the
            // Nether is boiled away by fluidReact, exactly as a bucket emptied by hand there is.
            const std::string& bucket = plan.stack.type().name;
            const bool lava = bucket == "lava_bucket";
            const std::string fish = fishSpeciesOfBucket(bucket);
            if (bucket == "sulfur_cube_bucket") {
                // MobBucketItem.checkExtraContent: the cube is let out where the bucket points (no fluid is placed), and the sound is the bucket's own.
                if (mobSim_ != nullptr) mobSim_->spawn("sulfur_cube", plan.cell[0] + 0.5, plan.cell[1], plan.cell[2] + 0.5, /*persistent=*/true);
                playWorldSound("item.bucket.empty_sulfur_cube", SoundSource::Neutral, 1.0f, 1.0f, &at);
            } else if (bucket == "powder_snow_bucket") {
                if (const auto snow = registry_->find("powder_snow")) setBlock(plan.cell[0], plan.cell[1], plan.cell[2], *snow);
                playWorldSound("item.bucket.empty_powder_snow", SoundSource::Blocks, 1.0f, 1.0f, &at);
            } else {
                const Block fluid = registry_->with(lava ? commonBlocks().lava : commonBlocks().water, "level", "0");
                setBlock(plan.cell[0], plan.cell[1], plan.cell[2], fluid);
                playWorldSound(lava ? "item.bucket.empty_lava" : fish.empty() ? "item.bucket.empty" : mobBucketEmptyEvent(fish), SoundSource::Blocks, 1.0f, 1.0f, &at);
                // MobBucketItem.checkExtraContent: the fish goes into the water with it.
                if (!fish.empty() && mobSim_ != nullptr) {
                    if (Mob* placed = mobSim_->spawn(fish, plan.cell[0] + 0.5, plan.cell[1] + 0.5, plan.cell[2] + 0.5, /*persistent=*/true); placed != nullptr) {
                        if (const int variant = fish == "axolotl" ? axolotlVariantOfBucket(plan.stack.components) : tropicalVariantOfBucket(plan.stack.components); variant >= 0) {
                            placed->variant = variant;
                        }
                    }
                }
            }
            held = ItemStack(plan.replacement, 1);
            break;
        }
        case DispenseKind::FillBucket:
            // The source in front goes into the bucket, which is left in the slot.
            setBlock(plan.cell[0], plan.cell[1], plan.cell[2], Block::Air);
            {
                const std::string& full = itemRegistry().item(plan.replacement).name;
                playWorldSound(full == "lava_bucket" ? "item.bucket.fill_lava" : full == "powder_snow_bucket" ? "item.bucket.fill_powder_snow" : "item.bucket.fill",
                               SoundSource::Blocks, 1.0f, 1.0f, &at);
            }
            held = ItemStack(plan.replacement, 1);
            break;
        case DispenseKind::BoneMeal:
            // BoneMealItem.applyBonemeal on the block in front; one piece of bone meal is used up when something grew (the plan
            // already said it would, so a "no" here only happens if the block changed in between).
            if (physics_ != nullptr && physics_->boneMeal(plan.cell[0], plan.cell[1], plan.cell[2])) {
                growthParticles(plan.cell[0], plan.cell[1], plan.cell[2], 15);
                // Level event 1505 plays BONE_MEAL_USE at the block that grew (LevelEventHandler), not at the dispenser.
                const std::array<double, 3> grown = {plan.cell[0] + 0.5, plan.cell[1] + 0.5, plan.cell[2] + 0.5};
                playWorldSound("item.bone_meal.use", SoundSource::Blocks, 1.0f, 1.0f, &grown);
            } else {
                throwOut();
            }
            held.shrink(1);
            break;
        case DispenseKind::LightFire: {
            // FlintAndSteelItem: a fire where one can stand, and a point of wear on the tool (which is gone at its last point).
            const Block fire = physics_ != nullptr ? physics_->fireStateAt(plan.cell[0], plan.cell[1], plan.cell[2]) : Block::Air;
            if (!registry_->isAir(fire)) {
                setBlock(plan.cell[0], plan.cell[1], plan.cell[2], fire);
                playWorldSound("item.flintandsteel.use", SoundSource::Blocks, 1.0f, 1.0f, &at);
                if (plan.wear > 0 && held.isDamageable()) {
                    held.damage += plan.wear;
                    if (held.damage >= held.maxDamage()) held = ItemStack();
                }
            } else {
                throwOut();  // (nothing there took a fire after all: the behaviour's own fallback)
                held.shrink(1);
            }
            break;
        }
        case DispenseKind::PrimeTnt: {
            // The TNT behaviour spawns a PrimedTnt at the middle of the cell in front, whatever block is there, and plays
            // entity.tnt.primed where it appears (TntBlock's behaviour); the block in front is not changed.
            // With the tnt_explodes rule off the behaviour does nothing at all (setSuccess(false) and the stack stays): the fail click.
            if (physics_ != nullptr && !physics_->tntExplodes()) {
                thrownOut = true;  // (the optional behaviour's fail click, below; the TNT stays in the dispenser)
                break;
            }
            if (physics_ != nullptr) physics_->primeTnt(plan.cell[0], plan.cell[1], plan.cell[2]);
            const std::array<double, 3> where = {plan.cell[0] + 0.5, static_cast<double>(plan.cell[1]), plan.cell[2] + 0.5};
            playWorldSound("entity.tnt.primed", SoundSource::Blocks, 1.0f, 1.0f, &where);
            held.shrink(1);
            break;
        }
        case DispenseKind::Boat: {
            // BoatDispenseItemBehavior: a boat heading the way the dispenser faces.
            BoatBody body;
            body.x = plan.position[0];
            body.y = plan.position[1];
            body.z = plan.position[2];
            body.yaw = face == 0 ? -90.0f : face == 1 ? 90.0f : face == 5 ? 180.0f : 0.0f;
            LocalBoat boat;
            boat.body = body;
            boat.type = plan.stack.type().name;
            boat.id = nextBoatId_++;
            boat.xo = body.x;
            boat.yo = body.y;
            boat.zo = body.z;
            boat.yawo = body.yaw;
            if (boat.type.find("_chest_") != std::string::npos) boat.chest = std::make_shared<SimpleContainer>(27);
            localBoats_.push_back(boat);
            held.shrink(1);
            break;
        }
        case DispenseKind::Minecart: {
            const auto shape = railShapeOf(*registry_, renderer_.level().block(plan.cell[0], plan.cell[1], plan.cell[2]));
            MinecartBody body;
            body.x = plan.cell[0] + 0.5;
            body.y = plan.cell[1] + MinecartBody::kRailTop;
            body.z = plan.cell[2] + 0.5;
            if (shape.has_value() && railShapeRunsAlongZ(*shape)) {
                body.yaw = face == 5 ? 270.0f : 90.0f;  // (a cart's own yaw: 0 is east, 90 south)
            } else {
                body.yaw = face == 1 ? 180.0f : 0.0f;
            }
            LocalMinecart cart;
            cart.body = body;
            cart.type = plan.stack.type().name;
            cart.id = nextMinecartId_++;
            cart.xo = body.x;
            cart.yo = body.y;
            cart.zo = body.z;
            cart.yawo = body.yaw;
            localMinecarts_.push_back(cart);
            held.shrink(1);
            break;
        }
        case DispenseKind::Shear:
            // ShearsDispenseItemBehavior is optional: with nothing to shear it only clicks, and the shears stay as they were.
            if (shearFromDispenser(plan.cell)) {
                if (held.isDamageable()) {
                    held.damage += plan.wear;
                    if (held.damage >= held.maxDamage()) held = ItemStack();
                }
            } else {
                playWorldSound("block.dispenser.fail", SoundSource::Blocks, 1.0f, 1.0f, &at);
            }
            break;
        case DispenseKind::CarvedPumpkin: {
            // CarvedPumpkinBlock.onPlace: the pumpkin set down completes a golem if its body is there; the cells it is made of are cleared.
            setBlock(plan.cell[0], plan.cell[1], plan.cell[2], plan.block);
            GolemPattern golem;
            if (mobSim_ != nullptr && findGolemPattern(renderer_.level(), plan.cell[0], plan.cell[1], plan.cell[2], golem)) {
                for (int i = 0; i < golem.count; ++i) {
                    const std::array<int, 3>& cell = golem.cells[static_cast<std::size_t>(i)];
                    setBlock(cell[0], cell[1], cell[2], Block::Air);
                }
                if (Mob* made = mobSim_->spawn(golem.species, golem.x, golem.y, golem.z, true); made != nullptr) {
                    made->playerCreated = true;
                    advancementEvent("summoned_entity", golem.species);
                }
            }
            held.shrink(1);
            break;
        }
        case DispenseKind::WitherSkull: {
            // WitherSkullBlock.checkSpawn: the skull just put down may complete a wither, which takes the cells it is made of.
            setBlock(plan.cell[0], plan.cell[1], plan.cell[2], plan.block);
            WitherPattern pattern;
            if (mobSim_ != nullptr && findWitherPattern(renderer_.level(), plan.cell[0], plan.cell[1], plan.cell[2], pattern)) {
                for (const std::array<int, 3>& cell : pattern.cells) setBlock(cell[0], cell[1], cell[2], Block::Air);
                if (Mob* wither = mobSim_->spawn("wither", pattern.x, pattern.y, pattern.z, true); wither != nullptr) {
                    wither->yaw = wither->yawo = pattern.yaw;
                    wither->stateTicks = 220;  // (WitherBoss.makeInvulnerable)
                    wither->health = wither->healthValue() / 3.0f;
                    advancementEvent("summoned_entity", "wither");
                }
            }
            held.shrink(1);
            break;
        }
        case DispenseKind::Brush: {
            // Armadillo.brushOffScute: a grown armadillo in front gives up a scute and the brush wears by sixteen; with none there the dispenser only clicks.
            bool brushed = false;
            if (mobSim_ != nullptr) {
                const Aabb space{static_cast<double>(plan.cell[0]), static_cast<double>(plan.cell[1]), static_cast<double>(plan.cell[2]), plan.cell[0] + 1.0, plan.cell[1] + 1.0, plan.cell[2] + 1.0};
                for (const Mob& m : mobSim_->mobs()) {
                    if (m.dead() || !space.intersects(m.box()) || std::string_view(m.species->id) != "armadillo" || m.baby()) continue;
                    const std::array<double, 3> body = {m.x, m.y + 0.3, m.z};
                    playWorldSound("entity.armadillo.brush", SoundSource::Neutral, 1.0f, 1.0f, &body);
                    // gameplay/armadillo_shed: the gift table gives the scute.
                    if (loot_) {
                        for (const ItemStack& stack : loot_->rollMob("gameplay/armadillo_shed", mobLootOf(m, false, nullptr), rng_)) itemEntities_.spawn(stack, body[0], body[1], body[2], 0.0, 0.2, 0.0, 10, randomFloat() * 6.2831855f);
                    }
                    brushed = true;
                    break;
                }
            }
            if (brushed) {
                if (held.isDamageable()) {
                    held.damage += plan.wear;
                    if (held.damage >= held.maxDamage()) held = ItemStack();
                }
            } else {
                playWorldSound("block.dispenser.fail", SoundSource::Blocks, 1.0f, 1.0f, &at);
            }
            break;
        }
        case DispenseKind::Bottle: {
            ItemStack filled(plan.replacement, 1);
            if (itemRegistry().item(plan.replacement).name == "potion") {
                filled.potion = makePotionContents("water");
                filled.tintColor = filled.potion.color;
            } else {
                setBlock(plan.cell[0], plan.cell[1], plan.cell[2], registry_->with(renderer_.level().block(plan.cell[0], plan.cell[1], plan.cell[2]), "honey_level", "0"));
            }
            playWorldSound("item.bottle.fill", SoundSource::Blocks, 1.0f, 1.0f, &at);
            held.shrink(1);
            returnToDispenser(storage->items, slot, std::move(filled), plan.position);
            break;
        }
        case DispenseKind::WaterBottle: {
            const auto mud = registry_->find("mud");
            if (!mud) {
                throwOut();
                held.shrink(1);
                break;
            }
            setBlock(plan.cell[0], plan.cell[1], plan.cell[2], *mud);
            playWorldSound("item.bottle.empty", SoundSource::Blocks, 1.0f, 1.0f, &at);
            held.shrink(1);
            returnToDispenser(storage->items, slot, ItemStack(plan.replacement, 1), plan.position);
            break;
        }
        case DispenseKind::Wax:
            waxCopper(plan.cell[0], plan.cell[1], plan.cell[2]);
            held.shrink(1);
            break;
        case DispenseKind::ChargeAnchor: {
            const Block anchor = renderer_.level().block(plan.cell[0], plan.cell[1], plan.cell[2]);
            const int charges = std::atoi(std::string(registry_->get(anchor, "charges")).c_str());
            setBlock(plan.cell[0], plan.cell[1], plan.cell[2], registry_->with(anchor, "charges", std::to_string(std::min(charges + 1, 4))));
            playWorldSound("block.respawn_anchor.charge", SoundSource::Blocks, 1.0f, 1.0f, &at);
            held.shrink(1);
            break;
        }
        case DispenseKind::SpawnMob: {
            const std::string egg = plan.stack.type().spawnEntityOrDerived();
            const std::string what = egg.empty() ? plan.stack.type().name : egg;
            if (mobSim_ == nullptr || mobSim_->spawn(what, plan.cell[0] + 0.5, plan.cell[1], plan.cell[2] + 0.5) == nullptr) throwOut();
            held.shrink(1);
            break;
        }
        case DispenseKind::ChestOnAnimal: {
            // The first chestable animal in the cell takes the chest (AbstractChestedHorse.setChest, five columns of three rows as riding uses).
            const Aabb space{static_cast<double>(plan.cell[0]), static_cast<double>(plan.cell[1]), static_cast<double>(plan.cell[2]),
                             plan.cell[0] + 1.0, plan.cell[1] + 1.0, plan.cell[2] + 1.0};
            bool strapped = false;
            if (mobSim_ != nullptr) {
                for (Mob& m : mobSim_->mobs()) {
                    if (!chestableAnimalIn(m, space)) continue;
                    m.mount.chested = true;
                    m.mount.chest.assign(15, ItemStack());
                    strapped = true;
                    break;
                }
            }
            if (!strapped) throwOut();
            held.shrink(1);
            break;
        }
        case DispenseKind::Rocket:
            launchRocket(plan.stack, plan.position, plan.velocity, true);
            held.shrink(1);
            break;
        case DispenseKind::Equip:
            // EquipmentDispenseItemBehavior: the first body in the cell in front with that slot free wears it.
            if (!equipFromDispenser(plan.stack, plan.cell)) throwOut();
            held.shrink(1);
            break;
        case DispenseKind::PlaceBlock:
            // ShulkerBoxDispenseBehavior: the box goes down in the cell in front.
            setBlock(plan.cell[0], plan.cell[1], plan.cell[2], plan.block);
            if (!held.contents.empty()) {
                BlockStorage& box = storages_.ensure({plan.cell[0], plan.cell[1], plan.cell[2]}, StorageKind::Shulker);
                for (int i = 0; i < box.items.size() && i < static_cast<int>(held.contents.size()); ++i) box.items.item(i) = held.contents[static_cast<std::size_t>(i)];
            }
            held.shrink(1);
            break;
    }
    // Each behaviour's own sound, once it has done what it does. The OptionalDispenseItemBehavior family (bone meal, TNT, flint and steel,
    // shears, brushes, honeycomb, glowstone, glass bottles, chests, skulls, pumpkins, armour, shulker boxes) plays the fail click (level
    // event 1001) when it did nothing and the dispense sound when it did; the others play their own, as before.
    // (a dropper has the one default behaviour, so none of this is its)
    const bool optionalBehaviour =
        !dropper && (plan.kind == DispenseKind::BoneMeal || plan.kind == DispenseKind::PrimeTnt || plan.kind == DispenseKind::LightFire ||
                     plan.kind == DispenseKind::Shear || plan.kind == DispenseKind::Brush || plan.kind == DispenseKind::CarvedPumpkin ||
                     plan.kind == DispenseKind::WitherSkull || plan.kind == DispenseKind::Bottle || plan.kind == DispenseKind::Wax ||
                     plan.kind == DispenseKind::ChargeAnchor || plan.kind == DispenseKind::Equip || plan.kind == DispenseKind::ChestOnAnimal ||
                     plan.kind == DispenseKind::PlaceBlock ||
                     // (the planner sends these to Drop when nothing is there for them: their optional behaviour did nothing)
                     (plan.kind == DispenseKind::Drop && (plan.stack.type().name == "flint_and_steel" || plan.stack.type().name == "chest" ||
                                                          plan.stack.type().name.ends_with("shulker_box"))));
    // ShootProjectileDispenseBehavior.playSuccessSound: a fire charge has its own shot (a blaze, loud, and a pitch that
    // triangles between 0.8 and 1.2); the other shots make the launch sound.
    if (optionalBehaviour && thrownOut) {
        playWorldSound("block.dispenser.fail", SoundSource::Blocks, 1.0f, 1.0f, &at);
    } else if (plan.kind == DispenseKind::Fireball) {
        playWorldSound("entity.blaze.shoot", SoundSource::Blocks, 2.0f, 1.0f + (randomFloat() - randomFloat()) * 0.2f, &at);
    } else if (plan.kind == DispenseKind::Rocket) {
        playWorldSound("entity.firework_rocket.shoot", SoundSource::Blocks, 1.0f, 1.2f, &at);  // (firework_rocket.json: pitch 1.2)
    } else if (plan.stack.type().name == "wind_charge") {
        // (wind_charge.json: the throw sound at half volume, and a pitch uniform between a third and a half)
        playWorldSound("entity.wind_charge.throw", SoundSource::Blocks, 0.5f, 0.33333334f + randomFloat() * (0.5f - 0.33333334f), &at);
    } else {
        playWorldSound(dispenseSound(plan.kind), SoundSource::Blocks, 1.0f, 1.0f, &at);
    }
    // DefaultDispenseItemBehavior.dispense -> playAnimation: level event 2000, the smoke puffs out of the face the dispenser points along, for
    // every item it gives out (the dropper too, as it uses the same behaviour).
    if (plan.kind != DispenseKind::Fail) {
        static constexpr int kFaceDataNumber[6] = {5, 4, 1, 0, 3, 2};  // (Direction.get3DDataValue for east, west, up, down, south, north)
        levelEventParticles(2000, x, y, z, kFaceDataNumber[face]);
    }
    if (held.isEmpty()) held = ItemStack();
    // One line a fire, so a scripted run can see what each redstone pulse did (and which slot it came from).
    falcon::log::line("%s at %d %d %d: %s from slot %d\n", blockName.c_str(), x, y, z, dispenseKindName(plan.kind), slot);  // (a test aid)
}

// DefaultDispenseItemBehavior.consumeWithRemainder: what a used item leaves goes back into the slot it came from if that is empty now,
// else into another with room, else out of the front.
void GameSession::returnToDispenser(Container& items, int slot, ItemStack stack, const std::array<double, 3>& at) {
    if (items.item(slot).isEmpty()) {
        items.item(slot) = std::move(stack);
        return;
    }
    for (int i = 0; i < items.size(); ++i) {
        ItemStack& there = items.item(i);
        if (there.isEmpty()) {
            there = std::move(stack);
            return;
        }
        if (isSameItemSameComponents(there, stack) && there.count + stack.count <= there.maxStackSize()) {
            there.grow(stack.count);
            return;
        }
    }
    itemEntities_.spawn(std::move(stack), at[0], at[1], at[2], 0.0, 0.2, 0.0, 10, randomFloat() * 6.2831855f);
}

// ShearsDispenseItemBehavior: tryShearBeehive (a full hive drops three combs and is empty again), else tryShearEntity.
bool GameSession::shearFromDispenser(const std::array<int, 3>& cell) {
    const Block front = renderer_.level().block(cell[0], cell[1], cell[2]);
    const std::array<double, 3> at = {cell[0] + 0.5, cell[1] + 0.5, cell[2] + 0.5};
    if (fullBeehive(front)) {
        playWorldSound("block.beehive.shear", SoundSource::Blocks, 1.0f, 1.0f, &at);
        if (const auto comb = itemRegistry().find("honeycomb")) {
            itemEntities_.spawn(ItemStack(*comb, 3), at[0], at[1] + 0.6, at[2], 0.0, 0.2, 0.0, 10, randomFloat() * 6.2831855f);
        }
        setBlock(cell[0], cell[1], cell[2], registry_->with(front, "honey_level", "0"));
        return true;
    }
    if (mobSim_ == nullptr) return false;
    const Aabb space{static_cast<double>(cell[0]), static_cast<double>(cell[1]), static_cast<double>(cell[2]), cell[0] + 1.0, cell[1] + 1.0, cell[2] + 1.0};
    for (const Mob& m : mobSim_->mobs()) {
        if (m.dead() || !space.intersects(m.box())) continue;
        const std::array<double, 3> body = {m.x, m.y + 0.5, m.z};
        const std::vector<ItemStack> wool = mobSim_->shear(m.id);
        if (wool.empty()) continue;
        playWorldSound("entity.sheep.shear", SoundSource::Blocks, 1.0f, 1.0f, &body);
        for (const ItemStack& stack : wool) itemEntities_.spawn(stack, body[0], body[1], body[2], 0.0, 0.2, 0.0, 10, randomFloat() * 6.2831855f);
        return true;
    }
    return false;
}

bool GameSession::fullBeehive(Block b) const {
    const std::string& name = registry_->type(b).name;
    return (name == "beehive" || name == "bee_nest") && registry_->get(b, "honey_level") == "5";
}

// LivingEntity.canEquipWithDispenser: the player, an armour stand, or a mob that takes things off the ground, with the slot empty.
bool GameSession::equipFromDispenser(const ItemStack& stack, const std::array<int, 3>& cell) {
    const Aabb space{static_cast<double>(cell[0]), static_cast<double>(cell[1]), static_cast<double>(cell[2]), cell[0] + 1.0, cell[1] + 1.0, cell[2] + 1.0};
    const EquipSlot slot = stack.type().armorSlot;
    const char* equipSound = armorEquipSound(stack.type().name);
    const auto sound = [this, &cell, equipSound] {
        const std::array<double, 3> at = {cell[0] + 0.5, cell[1] + 0.5, cell[2] + 0.5};
        playWorldSound(equipSound, SoundSource::Blocks, 1.0f, 1.0f, &at);
    };
    // A saddle or an animal's body wear: AbstractHorse, Pig, Strider, HappyGhast and AbstractNautilus say who takes it from a dispenser.
    // (A wolf takes none: it has no slot a dispenser may fill.)
    if (slot == EquipSlot::Saddle || slot == EquipSlot::Body) {
        if (mobSim_ == nullptr) return false;
        const std::string& item = stack.type().name;
        for (Mob& m : mobSim_->mobs()) {
            if (m.dead() || m.species == nullptr || !space.intersects(m.box())) continue;
            const std::string_view species = m.species->id;
            std::string heard;
            if (slot == EquipSlot::Saddle) {
                if (!canSaddle(m)) continue;
                m.mount.saddled = true;
                heard = species == "pig" || species == "strider" || species == "camel" || species == "camel_husk" ? "entity." + std::string(species) + ".saddle"
                        : species.ends_with("nautilus")                                                          ? "item.nautilus_saddle_equip"
                                                                                                                  : "entity.horse.saddle";
            } else {
                const bool armor = species == "horse" && !horseArmorMaterial(item).empty() && m.tamed;
                const bool carpet = (species == "llama" || species == "trader_llama") && !llamaCarpetMaterial(item).empty() && m.tamed;
                const bool shell = species == "nautilus" && !nautilusArmorMaterial(item).empty() && m.tamed;
                const bool harness = species == "happy_ghast" && item.ends_with("_harness");
                if (!(armor || carpet || shell || harness) || m.baby() || !m.mount.bodyArmor.isEmpty()) continue;
                m.mount.bodyArmor = stack;
                m.mount.bodyArmor.count = 1;
                heard = shell ? "item.armor.equip_nautilus" : carpet ? "entity.llama.swag" : harness ? "entity.happy_ghast.equip" : "entity.horse.armor";
            }
            m.persistent = true;
            const std::array<double, 3> at = {cell[0] + 0.5, cell[1] + 0.5, cell[2] + 0.5};
            playWorldSound(heard, SoundSource::Blocks, 0.5f, 1.0f, &at);
            return true;
        }
        return false;
    }
    if (!dead_ && info_.gameType != 3 && space.intersects(player_.boundingBox())) {
        const int own = slot == EquipSlot::Head ? Inventory::kHead : slot == EquipSlot::Chest ? Inventory::kChest : slot == EquipSlot::Legs ? Inventory::kLegs : Inventory::kFeet;
        if (inventory_.item(own).isEmpty()) {
            inventory_.item(own) = stack;
            sound();
            return true;
        }
    }
    if (mobSim_ == nullptr) return false;
    const MobSlot worn = slot == EquipSlot::Head ? kMobHead : slot == EquipSlot::Chest ? kMobChest : slot == EquipSlot::Legs ? kMobLegs : kMobFeet;
    for (Mob& m : mobSim_->mobs()) {
        if (m.dead() || m.species == nullptr || !space.intersects(m.box())) continue;
        if (!m.canPickUpLoot && std::string_view(m.species->id) != "armor_stand") continue;
        if (!m.equipment[worn].isEmpty()) continue;
        m.equipment[worn] = stack;
        m.equipmentDropChance[worn] = 2.0f;  // (setGuaranteedDrop)
        m.persistent = true;
        sound();
        return true;
    }
    return false;
}

// FALCON_TEST_DISPENSER=<dispenser|dropper>:<item>[:<count>]: that block three blocks in front of the player, at head height,
// facing away, with the item in a slot and a stone button against its back, pressed. Its signal is the rising edge a dispenser
// waits for, so the block fires four ticks later, where a capture and FALCON_SOUND_LOG can see it. A test aid, as
// FALCON_TEST_VILLAGER is: a scripted run cannot open a dispenser and fill it.
void GameSession::testDispenser() {
    static const char* const spec = std::getenv("FALCON_TEST_DISPENSER");
    static bool done = false;
    if (spec == nullptr || done || !ready_ || remote_) return;
    done = true;
    const std::string text(spec);
    const std::size_t first = text.find(':');
    const std::string blockName = text.substr(0, first);
    const std::string rest = first == std::string::npos ? std::string() : text.substr(first + 1);
    const std::size_t second = rest.find(':');
    const std::string itemName = rest.substr(0, second);
    const int count = second == std::string::npos ? 1 : std::max(1, std::atoi(rest.c_str() + second + 1));
    if (blockName != "dispenser" && blockName != "dropper") {
        falcon::log::line("FALCON_TEST_DISPENSER: '%s' is neither dispenser nor dropper\n", blockName.c_str());
        return;
    }
    const auto item = itemRegistry().find(itemName);
    if (!item || *item == Item::Air) {
        falcon::log::line("FALCON_TEST_DISPENSER: no item called '%s'\n", itemName.c_str());
        return;
    }
    const double radians = static_cast<double>(player_.yaw) * 0.017453292519943295;
    // Three blocks ahead at head height: in view, and high enough that the arrow flies over the ground it is standing on.
    const int x = static_cast<int>(std::floor(player_.x - std::sin(radians) * 3.0));
    const int z = static_cast<int>(std::floor(player_.z + std::cos(radians) * 3.0));
    const int y = static_cast<int>(std::floor(player_.y)) + 1;
    const char* facing = facingFromYaw(player_.yaw);
    const auto placed = registry_->parse(std::string(blockName) + "[facing=" + facing + "]");
    if (!placed) {
        falcon::log::line("FALCON_TEST_DISPENSER: this game's blocks have no '%s'\n", blockName.c_str());
        return;
    }
    setBlock(x, y, z, *placed);
    // The item goes in before the signal does: the signal has to be the change that starts the firing.
    BlockStorage& storage = storages_.ensure({x, y, z}, StorageKind::Dispenser);
    storage.items.item(4) = ItemStack(*item, std::min(count, itemRegistry().item(*item).maxStack));
    // A button against its back, pressed here -- the rising edge a dispenser waits for, as a player's press in the game. A
    // block of redstone (constant power) stands in when the button cannot be put there; it is a rising edge too.
    const int face = dispenseFaceOf(facing);
    const std::array<int, 3> back = dispenseCell(face ^ 1, x, y, z);  // (the face order pairs east/west, up/down, south/north)
    // A wall button faces away from the wall it hangs on: the dispenser is on its far side, so it looks the way the back cell
    // lies from the dispenser (the opposite of the dispenser's own facing).
    static constexpr const char* kFaceName[6] = {"east", "west", "up", "down", "south", "north"};
    const auto button = registry_->parse(std::string("stone_button[face=wall,facing=") + kFaceName[face ^ 1] + ",powered=false]");
    bool pressed = false;
    if (button) {
        setBlock(back[0], back[1], back[2], *button);
        if (redstone_) pressed = redstone_->use(back[0], back[1], back[2]);
    }
    if (!pressed) {
        if (const auto redstone = registry_->find("redstone_block")) setBlock(back[0], back[1], back[2], *redstone);
    }
    falcon::log::line("FALCON_TEST_DISPENSER: %s at %d %d %d facing %s, %s in slot 4, a %s at %d %d %d\n", blockName.c_str(), x, y, z, facing, itemName.c_str(),
                      pressed ? "pressed stone button" : "block of redstone", back[0], back[1], back[2]);
}

}  // namespace falcon
