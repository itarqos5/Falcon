// Villagers' gossip (ai/gossip/GossipContainer and GossipType): what each villager thinks of each player, as values that fade with the days, and
// the reputation that the sum of them makes. What a villager remembers is kept by that villager (VillagerTrader::gossip).
#pragma once

#include <array>
#include <cstddef>
#include <functional>
#include <map>

namespace falcon {

// GossipType: the five kinds, with the weight that turns a value into reputation, the most a value may reach, and what it loses a day and when
// it is passed on to another villager.
enum class GossipType : std::size_t { MajorNegative, MinorNegative, MinorPositive, MajorPositive, Trading };
inline constexpr std::size_t kGossipTypes = 5;

struct GossipRule {
    int weight;
    int max;
    int decayPerDay;
    int decayPerTransfer;
};
const GossipRule& gossipRule(GossipType type);

// GossipContainer: the values a villager holds about each target (a player, by id). A value below two is no gossip at all.
class GossipContainer {
public:
    // GossipContainer.add: the amount is added to what is there, and a total over the type's max keeps the old value, never more than the max.
    void add(int target, GossipType type, int amount);
    // GossipContainer.getReputation with every type: the sum of value times weight for the target.
    [[nodiscard]] int reputation(int target) const;
    // GossipContainer.decay: every value loses its type's decayPerDay, and what falls below two is forgotten.
    void decay();
    // GossipContainer.transferFrom: up to maxCount gossips are picked from the source at random, weighted by value times weight, and each is
    // passed on with its decayPerTransfer taken off (kept only if two or more, and the larger of the two values where the target already had one).
    // Returns how many were picked.
    int transferFrom(const GossipContainer& source, const std::function<int(int)>& roll, int maxCount);
    [[nodiscard]] bool empty() const { return gossips_.empty(); }
    // Every target with its value per type (zero: none), for the world's save.
    [[nodiscard]] const std::map<int, std::array<int, kGossipTypes>>& entries() const { return gossips_; }

private:
    std::map<int, std::array<int, kGossipTypes>> gossips_;  // target id -> value per type (zero: none)
};

// The target of every gossip about the player (there is one, the local player: the game keys them by the player's UUID).
inline constexpr int kPlayerGossipTarget = 0;

// A villager's own memory (held by its VillagerTrader): its gossips, and the last day's decay it has had.
struct VillagerGossip {
    GossipContainer gossips;
    long long lastDecayTime = 0;   // (zero: not started yet)
    long long lastGossipTime = 0;  // Villager.lastGossipTime: when it last passed gossip on (it waits 1200 ticks between them)
};

// Villager.gossip's clock for one villager at game time `gameTime`: the memory is brought up to date first (its daily decay, which the game
// does on the villager's own ticks).
VillagerGossip& villagerGossipAt(VillagerGossip& memory, long long gameTime);
// The reputation one villager has of a target at this time.
int villagerReputation(VillagerGossip& memory, int target, long long gameTime);
// Villager.onReputationEventFrom: the villager hears a gossip about the target.
void addVillagerGossip(VillagerGossip& memory, long long gameTime, int target, GossipType type, int amount);

}  // namespace falcon
