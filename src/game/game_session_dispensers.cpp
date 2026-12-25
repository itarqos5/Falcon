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
#include "falcon/world/dispenser.hpp"
#include "falcon/world/mob.hpp"
#include "falcon/world/potions.hpp"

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
    const DispenseWorld world{
        *registry_,
        [this](int bx, int by, int bz) { return renderer_.level().block(bx, by, bz); },
        [this](int bx, int by, int bz) { return physics_ != nullptr && physics_->canPlaceFireAt(bx, by, bz); },
        [this](int bx, int by, int bz) { return physics_ != nullptr && physics_->canBoneMeal(bx, by, bz); },
        [this] { return randomFloat(); },
    };
    ItemStack& held = storage->items.item(slot);
    const DispensePlan plan = planDispense(held, face, x, y, z, world, dropper);
    playWorldSound(dispenseSound(plan.kind), SoundSource::Blocks, 1.0f, 1.0f, &at);
    // DefaultDispenseItemBehavior's spawnItem: the toss an ItemEntity's own constructor gives a stack (a tenth either way,
    // two tenths up). Also the fallback when a behaviour that the plan allowed turns out to do nothing here.
    const auto throwOut = [this, &plan] {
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
        case DispenseKind::EmptyBucket: {
            // BucketItemDispenseBehavior: a source of that fluid in front, and the empty bucket left in the slot. Water in the
            // Nether is boiled away by fluidReact, exactly as a bucket emptied by hand there is.
            const bool lava = plan.stack.type().name == "lava_bucket";
            const Block fluid = registry_->with(lava ? commonBlocks().lava : commonBlocks().water, "level", "0");
            setBlock(plan.cell[0], plan.cell[1], plan.cell[2], fluid);
            playWorldSound(lava ? "item.bucket.empty_lava" : "item.bucket.empty", SoundSource::Blocks, 1.0f, 1.0f, &at);
            held = ItemStack(plan.replacement, 1);
            break;
        }
        case DispenseKind::FillBucket:
            // The source in front goes into the bucket, which is left in the slot.
            setBlock(plan.cell[0], plan.cell[1], plan.cell[2], Block::Air);
            playWorldSound(itemRegistry().item(plan.replacement).name == "lava_bucket" ? "item.bucket.fill_lava" : "item.bucket.fill", SoundSource::Blocks,
                           1.0f, 1.0f, &at);
            held = ItemStack(plan.replacement, 1);
            break;
        case DispenseKind::BoneMeal:
            // BoneMealItem.applyBonemeal on the block in front; one piece of bone meal is used up when something grew (the plan
            // already said it would, so a "no" here only happens if the block changed in between).
            if (physics_ != nullptr && physics_->boneMeal(plan.cell[0], plan.cell[1], plan.cell[2])) {
                growthParticles(plan.cell[0], plan.cell[1], plan.cell[2], 15);
                playWorldSound("item.bone_meal.use", SoundSource::Blocks, 1.0f, 1.0f, &at);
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
            if (physics_ != nullptr) physics_->primeTnt(plan.cell[0], plan.cell[1], plan.cell[2]);
            const std::array<double, 3> where = {plan.cell[0] + 0.5, static_cast<double>(plan.cell[1]), plan.cell[2] + 0.5};
            playWorldSound("entity.tnt.primed", SoundSource::Blocks, 1.0f, 1.0f, &where);
            held.shrink(1);
            break;
        }
        case DispenseKind::PlaceBlock:
            // ShulkerBoxDispenseBehavior: the box goes down in the cell in front.
            setBlock(plan.cell[0], plan.cell[1], plan.cell[2], plan.block);
            held.shrink(1);
            break;
    }
    if (held.isEmpty()) held = ItemStack();
    // One line a fire, so a scripted run can see what each redstone pulse did (and which slot it came from).
    falcon::log::line("%s at %d %d %d: %s from slot %d\n", blockName.c_str(), x, y, z, dispenseKindName(plan.kind), slot);  // (a test aid)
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
