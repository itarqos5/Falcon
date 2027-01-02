#include "falcon/game/mining.hpp"

namespace falcon {

bool MiningRules::ruleNames(const std::string& blocks, Block block) const {
    if (blocks.empty()) return false;
    const std::size_t index = static_cast<std::size_t>(registry_.state(block).block);
    if (blocks[0] == '#') return tags_.contains(blocks, index);
    std::string name = blocks;
    if (name.rfind("minecraft:", 0) == 0) name.erase(0, 10);
    return registry_.blocks()[index].name == name;
}

// Tool.getMiningSpeed: the first rule that names the block and has a speed; the tool's default_mining_speed (1 for the items of the game)
// when none does. A stack's own tool component (see ItemStack::toolRules) is read in place of the item's.
float MiningRules::toolSpeed(const ItemStack& tool, Block block) const {
    if (tool.isEmpty()) return 1.0f;
    for (const ToolRule& rule : tool.toolRules()) {
        if (rule.hasSpeed && ruleNames(rule.blocks, block)) return rule.speed;
    }
    return tool.toolDefaultMiningSpeed();
}

bool MiningRules::correctForDrops(const ItemStack& tool, Block block) const {
    if (!registry_.state(block).has(kStateRequiresTool)) return true;
    if (tool.isEmpty()) return false;
    for (const ToolRule& rule : tool.toolRules()) {
        if (rule.correctForDrops >= 0 && ruleNames(rule.blocks, block)) return rule.correctForDrops == 1;
    }
    return false;
}

float MiningRules::destroySpeed(const ItemStack& tool, Block block, bool onGround, bool eyesInWater, float digSpeedMultiplier, float efficiencyBonus,
                                float submergedFactor) const {
    float speed = toolSpeed(tool, block);
    if (speed > 1.0f) speed += efficiencyBonus;  // Player.getDigSpeed: efficiency only speeds up a tool that is already faster than hands
    if (eyesInWater) speed *= submergedFactor;   // the submerged mining speed attribute (0.2, or 1 with aqua affinity)
    if (!onGround) speed /= 5.0f;
    speed *= digSpeedMultiplier;  // haste and mining fatigue (Player.getDigSpeed)
    return speed;
}

float MiningRules::progressPerTick(const ItemStack& tool, Block block, bool onGround, bool eyesInWater, float digSpeedMultiplier, float efficiencyBonus,
                                   float submergedFactor) const {
    return destroyProgress(hardness(block), destroySpeed(tool, block, onGround, eyesInWater, digSpeedMultiplier, efficiencyBonus, submergedFactor),
                           correctForDrops(tool, block));
}

}  // namespace falcon
