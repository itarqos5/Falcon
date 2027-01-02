// The copper golem's work (TransportItemsBetweenContainers, with CopperGolemAi's timings): it takes up to sixteen of something from a
// copper chest and puts them in a chest that holds the same or nothing. And the statue an oxidized one turns into (CopperGolem.turnToStatue).
// What it remembers of a trip is not saved with the world.
#include "falcon/game/game_session.hpp"
#include "game_session_internal.hpp"

#include "falcon/world/mob.hpp"

#include <algorithm>
#include <cmath>

namespace falcon {

namespace {

constexpr int kAcross = 32, kUpDown = 8;         // TRANSPORT_ITEM_HORIZONTAL/VERTICAL_SEARCH_RADIUS
constexpr int kInteraction = 60;                 // TARGET_INTERACTION_TIME
constexpr int kCooldown = 140;                   // IDLE_COOLDOWN
constexpr int kCarried = 16;                     // TRANSPORTED_ITEM_MAX_STACK_SIZE
constexpr std::size_t kMaxVisited = 10, kMaxUnreachable = 50;
constexpr int kGiveUp = 400;                     // ticks of walking after which a chest counts as unreachable

bool isCopperChest(const std::string& name) { return name.ends_with("copper_chest"); }
bool isPlainChest(const std::string& name) { return name == "chest" || name == "trapped_chest"; }

}  // namespace

void GameSession::tickGolems() {
    if (remote_ || !mobSim_ || !registry_) return;
    const Level& level = renderer_.level();
    const auto known = [](const std::vector<std::array<int, 3>>& list, const std::array<int, 3>& at) { return std::find(list.begin(), list.end(), at) != list.end(); };

    std::vector<int> ids;
    for (const Mob& m : mobSim_->mobs()) {
        if (!m.dead() && std::string_view(m.species->id) == "copper_golem") ids.push_back(m.id);
    }
    std::erase_if(golems_, [&](const auto& entry) { return std::find(ids.begin(), ids.end(), entry.first) == ids.end(); });

    for (const int id : ids) {
        Mob* m = mobSim_->find(id);
        if (m == nullptr) continue;
        const int cx = static_cast<int>(std::floor(m->x)), cy = static_cast<int>(std::floor(m->y)), cz = static_cast<int>(std::floor(m->z));

        // canTurnToStatue: a fully oxidized, unwaxed golem standing in air, now and then.
        if (m->copperStage >= 3 && m->copperWeatherTick != -2 && registry_->isAir(level.block(cx, cy, cz)) && randomFloat() <= 0.0058f) {
            static constexpr const char* kPoses[] = {"standing", "sitting", "running", "star"};
            static constexpr const char* kFacing[] = {"south", "west", "north", "east"};
            const int facing = static_cast<int>(std::floor(static_cast<double>(m->yaw) / 90.0 + 0.5)) & 3;
            if (const auto statue = registry_->parse(std::string("oxidized_copper_golem_statue[facing=") + kFacing[facing] + ",pose=" + kPoses[randomInt(4)] + "]")) {
                setBlock(cx, cy, cz, *statue);
                const std::array<double, 3> at = {m->x, m->y, m->z};
                playWorldSound("entity.copper_golem_become_statue", SoundSource::Neutral, 1.0f, 1.0f, &at);
                if (!m->equipment[kMobHand].isEmpty()) itemEntities_.spawn(m->equipment[kMobHand], m->x, m->y + 0.5, m->z, 0.0, 0.1, 0.0, 10, 0.0f);
                mobSim_->remove([id](const Mob& other) { return other.id == id; });
                golems_.erase(id);
                continue;
            }
        }

        GolemTrip& trip = golems_[id];
        const auto rest = [&] {  // enterCooldownAfterNoMatchingTargetFound
            trip = GolemTrip{};
            trip.cooldown = kCooldown;
            m->errand.reset();
        };
        const auto finish = [&] {
            trip.target.reset();
            trip.ticks = trip.walked = 0;
            m->errand.reset();
        };
        if (trip.cooldown > 0) {
            --trip.cooldown;
            continue;
        }
        if (m->panic > 0 || m->leashed) {
            finish();
            continue;
        }

        const bool picking = m->equipment[kMobHand].isEmpty();
        const auto wanted = [&](const std::array<int, 3>& pos) {
            const std::string& name = registry_->type(level.block(pos[0], pos[1], pos[2])).name;
            return picking ? isCopperChest(name) : isPlainChest(name);
        };
        if (trip.target && !wanted(*trip.target)) finish();

        if (!trip.target) {  // getTransportTarget: the nearest it has not tried
            if (gameTime_ % 10 != static_cast<long long>(id) % 10) continue;
            double best = 1.0e18;
            for (int y = cy - kUpDown; y <= cy + kUpDown; ++y) {
                for (int z = cz - kAcross; z <= cz + kAcross; ++z) {
                    for (int x = cx - kAcross; x <= cx + kAcross; ++x) {
                        const std::array<int, 3> pos{x, y, z};
                        const double dx = x + 0.5 - m->x, dy = y + 0.5 - m->y, dz = z + 0.5 - m->z;
                        const double far = dx * dx + dy * dy + dz * dz;
                        if (far >= best || registry_->isAir(level.block(x, y, z)) || !wanted(pos) || known(trip.visited, pos) || known(trip.unreachable, pos)) continue;
                        best = far;
                        trip.target = pos;
                    }
                }
            }
            if (!trip.target) {
                rest();
                continue;
            }
            trip.visited.push_back(*trip.target);
            if (trip.visited.size() > kMaxVisited) {
                rest();
                continue;
            }
        }

        const std::array<int, 3> pos = *trip.target;
        const bool near = std::abs(m->x - (pos[0] + 0.5)) <= 1.5 && std::abs(m->z - (pos[2] + 0.5)) <= 1.5 && std::abs(m->y - pos[1]) <= 1.5;
        if (trip.ticks == 0) {
            if (!near) {
                m->errand = pos;
                m->errandThere = false;
                if (++trip.walked > kGiveUp) {
                    std::erase(trip.visited, pos);
                    trip.unreachable.push_back(pos);
                    if (trip.unreachable.size() > kMaxUnreachable) rest();
                    else finish();
                }
                continue;
            }
            // (someone else at the chest: it waits its turn)
            const auto lid = chestLids_.find(pos);
            if (lid != chestLids_.end() && lid->second.wanted) continue;
        }

        // The chest's contents: both halves of a double one, the right half's slots first (ChestBlock.getBlockType: RIGHT is FIRST).
        BlockStorage& here = storages_.ensure(pos, StorageKind::Chest);
        prepareLootStorage(here);
        BlockStorage* other = nullptr;
        const Block block = level.block(pos[0], pos[1], pos[2]);
        const std::string_view half = registry_->get(block, "type");
        if (half == "left" || half == "right") {
            const std::string_view facing = registry_->get(block, "facing");
            int dx = facing == "north" ? 1 : facing == "south" ? -1 : 0, dz = facing == "east" ? 1 : facing == "west" ? -1 : 0;
            if (half == "right") dx = -dx, dz = -dz;
            other = &storages_.ensure({pos[0] + dx, pos[1], pos[2] + dz}, StorageKind::Chest);
            prepareLootStorage(*other);
        }
        SimpleContainer none(0);
        CompoundContainer box(other != nullptr && half == "left" ? other->items : here.items, other == nullptr ? static_cast<Container&>(none) : half == "left" ? here.items : other->items);
        // What the visit will do, decided as it begins: which of the four motions and sounds it is.
        const auto matches = [&] {
            if (picking) {
                for (int i = 0; i < box.size(); ++i) {
                    if (!box.item(i).isEmpty()) return true;
                }
                return false;
            }
            bool empty = true;
            for (int i = 0; i < box.size(); ++i) {
                const ItemStack& stack = box.item(i);
                if (stack.isEmpty()) continue;
                empty = false;
                if (stack.item == m->equipment[kMobHand].item) return true;
            }
            return empty;
        };
        m->errand = pos;
        m->errandThere = true;
        m->yaw = static_cast<float>(std::atan2(-(pos[0] + 0.5 - m->x), pos[2] + 0.5 - m->z) * 57.29577951308232);
        ++trip.ticks;
        const ModelAnim motion = picking ? (trip.found ? kAnimGolemGet : kAnimGolemNoGet) : (trip.found ? kAnimGolemDrop : kAnimGolemNoDrop);
        if (trip.ticks == 1) {
            trip.found = matches();
            openChestLids(pos);
            m->animStart[picking ? (trip.found ? kAnimGolemGet : kAnimGolemNoGet) : (trip.found ? kAnimGolemDrop : kAnimGolemNoDrop)] = m->age;
        } else if (trip.ticks == 9) {
            const std::array<double, 3> at = {m->x, m->y, m->z};
            const char* sound = picking ? (trip.found ? "entity.copper_golem.no_item_get" : "entity.copper_golem.no_item_no_get")
                                        : (trip.found ? "entity.copper_golem.item_drop" : "entity.copper_golem.item_no_drop");
            playWorldSound(sound, SoundSource::Neutral, 1.0f, 1.0f, &at);
        }
        if (trip.ticks < kInteraction) continue;

        m->animStart[motion] = kAnimNotStarted;
        if (const auto lid = chestLids_.find(pos); lid != chestLids_.end()) lid->second.wanted = false;
        const bool still = matches();
        if (picking && still) {  // pickUpItems
            for (int i = 0; i < box.size(); ++i) {
                ItemStack& stack = box.item(i);
                if (stack.isEmpty()) continue;
                m->equipment[kMobHand] = stack.split(std::min(stack.count, kCarried));
                if (stack.count <= 0) stack = ItemStack();
                break;
            }
            trip.visited.clear();
            trip.unreachable.clear();
        } else if (!picking && still) {  // addItemsToContainer
            ItemStack& hand = m->equipment[kMobHand];
            for (int i = 0; i < box.size() && !hand.isEmpty(); ++i) {
                ItemStack& stack = box.item(i);
                if (stack.isEmpty()) {
                    stack = hand;
                    hand = ItemStack();
                } else if (isSameItemSameComponents(stack, hand) && stack.count < stack.maxStackSize()) {
                    const int moved = std::min(stack.maxStackSize() - stack.count, hand.count);
                    stack.grow(moved);
                    hand.shrink(moved);
                }
            }
            if (hand.isEmpty()) {
                hand = ItemStack();
                trip.visited.clear();
                trip.unreachable.clear();
            }
        }
        box.setChanged();
        finish();
    }
}

}  // namespace falcon
