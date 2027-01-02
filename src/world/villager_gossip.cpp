// Villagers' gossip (GossipContainer, GossipType, Villager.maybeDecayGossip): the values are kept by villager id, and a villager's memory is brought
// up to date with its daily decay whenever it is read.
#include "falcon/world/villager_gossip.hpp"

#include <algorithm>
#include <cstdlib>
#include <set>
#include <unordered_map>
#include <vector>

namespace falcon {
namespace {

constexpr long long kDecayEvery = 24000;  // Villager.maybeDecayGossip: once a day of game time

bool nothingLeft(const std::array<int, kGossipTypes>& values) {
    return std::all_of(values.begin(), values.end(), [](int v) { return v == 0; });
}

std::unordered_map<int, VillagerGossip> memories;

}  // namespace

// GossipType's constants: weight, max, decayPerDay, decayPerTransfer (in the enum's order).
const GossipRule& gossipRule(GossipType type) {
    static constexpr std::array<GossipRule, kGossipTypes> kRules = {{
        {-5, 100, 10, 10},  // MAJOR_NEGATIVE
        {-1, 200, 20, 20},  // MINOR_NEGATIVE
        {1, 25, 1, 5},      // MINOR_POSITIVE
        {5, 20, 0, 20},     // MAJOR_POSITIVE
        {1, 25, 2, 20},     // TRADING
    }};
    return kRules[static_cast<std::size_t>(type)];
}

// GossipContainer.add: a type that is not there yet takes the amount as it is; one that is takes the sum, or keeps its old value when the sum
// would go over the type's max (mergeValuesForAddition). Then it is clamped to the max, and a value below two is forgotten.
void GossipContainer::add(int target, GossipType type, int amount) {
    const GossipRule& rule = gossipRule(type);
    const std::size_t t = static_cast<std::size_t>(type);
    std::array<int, kGossipTypes>& values = gossips_[target];
    int value = values[t];
    if (value == 0) {
        value = amount;
    } else {
        const int sum = value + amount;
        value = sum > rule.max ? std::max(rule.max, value) : sum;
    }
    if (value > rule.max) value = rule.max;  // (makeSureValueIsntTooLowOrTooHigh)
    values[t] = value < 2 ? 0 : value;
    if (nothingLeft(values)) gossips_.erase(target);
}

int GossipContainer::reputation(int target) const {
    const auto found = gossips_.find(target);
    if (found == gossips_.end()) return 0;
    int total = 0;
    for (std::size_t t = 0; t < kGossipTypes; ++t) total += found->second[t] * gossipRule(static_cast<GossipType>(t)).weight;
    return total;
}

// GossipContainer.decay and EntityGossips.decay: each value loses its day's amount, and one that falls below two is gone.
void GossipContainer::decay() {
    for (auto it = gossips_.begin(); it != gossips_.end();) {
        for (std::size_t t = 0; t < kGossipTypes; ++t) {
            int& value = it->second[t];
            if (value == 0) continue;
            const int next = value - gossipRule(static_cast<GossipType>(t)).decayPerDay;
            value = next < 2 ? 0 : next;
        }
        if (nothingLeft(it->second)) {
            it = gossips_.erase(it);
        } else {
            ++it;
        }
    }
}

// GossipContainer.transferFrom: selectGossipsForTransfer picks maxCount gossips of the source (a gossip is as likely as its value times its weight,
// and the same one is picked once), and each comes over with its decayPerTransfer taken off, if two or more are left. A target the villager
// already has a value for keeps the larger of the two (mergeValuesForTransfer).
int GossipContainer::transferFrom(const GossipContainer& source, const std::function<int(int)>& roll, int maxCount) {
    struct Item {
        int target;
        std::size_t type;
        int value;
    };
    std::vector<Item> items;
    for (const auto& [target, values] : source.gossips_) {
        for (std::size_t t = 0; t < kGossipTypes; ++t) {
            if (values[t] != 0) items.push_back({target, t, values[t]});
        }
    }
    if (items.empty()) return 0;
    std::vector<int> ends;  // the end of each gossip's share of the whole (exclusive)
    int total = 0;
    for (const Item& item : items) {
        total += std::abs(item.value * gossipRule(static_cast<GossipType>(item.type)).weight);
        ends.push_back(total);
    }
    std::set<std::size_t> picked;
    for (int i = 0; i < maxCount; ++i) {
        const int choice = roll(total);
        picked.insert(static_cast<std::size_t>(std::upper_bound(ends.begin(), ends.end(), choice) - ends.begin()));
    }
    for (std::size_t index : picked) {
        const Item& item = items[index];
        const GossipType type = static_cast<GossipType>(item.type);
        const int decayed = item.value - gossipRule(type).decayPerTransfer;
        if (decayed < 2) continue;
        int& value = gossips_[item.target][item.type];
        value = value == 0 ? decayed : std::max(value, decayed);
    }
    return static_cast<int>(picked.size());
}

VillagerGossip& villagerGossipAt(int id, long long gameTime) {
    VillagerGossip& memory = memories[id];
    if (gameTime < memory.lastSeen) memory = VillagerGossip{};  // a game time before the last one is a world loaded again
    memory.lastSeen = gameTime;
    if (memory.lastDecayTime == 0) {
        memory.lastDecayTime = gameTime;
    } else if (gameTime >= memory.lastDecayTime + kDecayEvery) {
        const long long days = (gameTime - memory.lastDecayTime) / kDecayEvery;
        for (long long d = 0; d < days && !memory.gossips.empty(); ++d) memory.gossips.decay();
        memory.lastDecayTime += days * kDecayEvery;
    }
    return memory;
}

int villagerReputation(int id, int target, long long gameTime) {
    return villagerGossipAt(id, gameTime).gossips.reputation(target);
}

void addVillagerGossip(int id, long long gameTime, int target, GossipType type, int amount) {
    villagerGossipAt(id, gameTime).gossips.add(target, type, amount);
}

}  // namespace falcon
