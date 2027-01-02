#include "falcon/world/anvil.hpp"

#include "falcon/world/recipes.hpp"  // ItemTags: the item tags the repairable component names

#include <algorithm>

namespace falcon {
namespace {

// A name as long as the game's box allows (AnvilMenu.MAX_NAME_LENGTH): counted in characters, cut between two of them.
std::string limitName(const std::string& name, int max) {
    int count = 0;
    for (std::size_t i = 0; i < name.size(); ++i) {
        if ((static_cast<unsigned char>(name[i]) & 0xC0) == 0x80) continue;  // (a byte inside a character)
        if (++count > max) return name.substr(0, i);
    }
    return name;
}

// StringUtils.isBlank: nothing but spaces, which the game reads as "no name at all".
bool blankName(std::string_view name) { return name.find_first_not_of(" \t\n\r") == std::string_view::npos; }

// AnvilMenu.createResult's enchantment merge: every enchantment of the sacrifice the item can take is added, or raised, each level of
// it costing the enchantment's own anvil_cost. One that cannot stand beside what the item already has is dropped (Enchantment's
// exclusive sets through EnchantmentRegistry.compatible) and costs a level for the attempt. Returns the levels in all.
int mergeEnchantments(ItemStack& result, const ItemStack& sacrifice, const EnchantmentRegistry& registry) {
    int cost = 0;
    const bool book = result.type().name == "enchanted_book";  // (a book takes any enchantment: its supported_items says nothing)
    for (const AppliedEnchantment& offered : sacrifice.enchantments) {
        const EnchantmentDef* def = registry.find(offered.id);
        if (def == nullptr) continue;                                     // (an enchantment the data does not have)
        if (!book && !def->supports(result.item)) continue;               // Enchantment.canEnchant: it is not for this item
        const int have = enchantmentLevel(result, offered.id);
        if (def->maxLevel < 1) continue;
        const int level = std::clamp(offered.level, 1, def->maxLevel);
        // The same level again makes one more (up to the maximum); a lower one adds nothing.
        int merged = level;
        if (have > 0) merged = level == have ? std::min(have + 1, def->maxLevel) : std::max(have, level);
        if (merged <= have) continue;
        bool compatible = true;
        for (const AppliedEnchantment& other : result.enchantments) {
            if (other.id == offered.id) continue;
            if (!registry.compatible(offered.id, other.id)) {
                compatible = false;
                break;
            }
        }
        if (!compatible) {  // dropped, and what was tried still costs a level
            cost += 1;
            continue;
        }
        applyEnchantment(result, offered.id, merged);
        cost += def->anvilCost * merged;
    }
    return cost;
}

}  // namespace

void RepairMaterials::define(Item item, std::vector<Item> materials) {
    std::vector<std::uint16_t> ids;
    ids.reserve(materials.size());
    for (const Item material : materials) {
        if (material != Item::Air) ids.push_back(itemId(material));
    }
    std::sort(ids.begin(), ids.end());
    ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
    byItem_[itemId(item)] = std::move(ids);
}

bool RepairMaterials::repairs(Item target, Item material) const {
    const auto it = byItem_.find(itemId(target));
    if (it == byItem_.end()) return false;
    return std::find(it->second.begin(), it->second.end(), itemId(material)) != it->second.end();
}

std::shared_ptr<const RepairMaterials> RepairMaterials::loadFromGameData(const std::filesystem::path& dataRoot, const ItemRegistry& items,
                                                                         std::string& error) {
    // The tags the component names ("#minecraft:repairs_iron_armor", "#minecraft:diamond_tool_materials"): the same reader the recipes
    // use, so a tag that names another tag is resolved the same way.
    std::string tagError;
    const ItemTags tags = ItemTags::load(dataRoot, items, tagError);
    auto out = std::make_shared<RepairMaterials>();
    for (const ItemType& type : items.items()) {
        if (type.repairItems.empty()) continue;
        std::vector<Item> materials;
        std::size_t start = 0;
        while (start <= type.repairItems.size()) {
            const std::size_t end = type.repairItems.find(',', start);
            const std::string spec = type.repairItems.substr(start, end == std::string::npos ? std::string::npos : end - start);
            if (!spec.empty() && spec.front() == '#') {
                for (const std::uint16_t id : tags.items(spec)) materials.push_back(static_cast<Item>(id));
            } else if (!spec.empty()) {
                if (const auto material = items.find(spec)) materials.push_back(*material);
            }
            if (end == std::string::npos) break;
            start = end + 1;
        }
        if (materials.empty()) continue;
        out->define(static_cast<Item>(type.protocolId), std::move(materials));
    }
    if (out->byItem_.empty()) {
        error = tagError.empty() ? "no item says what repairs it" : tagError;
        return nullptr;
    }
    return out;
}

int increasedRepairCost(int penalty) {
    if (penalty <= 0) return 1;
    return penalty >= 0x3FFFFFFF ? 0x7FFFFFFF : penalty * 2 + 1;  // (the game caps at Integer.MAX_VALUE)
}

bool anvilTakeable(int cost, int playerLevel, bool creative) {
    if (cost <= 0) return false;
    if (creative) return true;
    return cost < kAnvilTooExpensive && playerLevel >= cost;
}

AnvilResult createAnvilResult(const ItemStack& target, const ItemStack& sacrifice, const std::string& name, const std::string& shownName,
                              const EnchantmentRegistry* registry, const RepairMaterials* materials) {
    AnvilResult out;
    if (target.isEmpty()) return out;
    ItemStack result = target;
    int cost = 0;
    bool renamed = false;

    if (result.isDamageable() && !sacrifice.isEmpty() && materials != nullptr && materials->repairs(target.item, sacrifice.item)) {
        // Repairing with a material: one unit puts back a quarter of the maximum durability, and no more units are used than that
        // takes (AnvilMenu.createResult). An item that is not worn takes no material at all: nothing can be made of it.
        int perUnit = std::min(result.damage, result.maxDamage() / 4);
        if (perUnit <= 0) return out;
        int left = sacrifice.count;
        while (left > 0 && perUnit > 0) {
            result.damage = std::max(0, result.damage - perUnit);
            --left;
            ++out.materialsUsed;
            perUnit = std::min(result.damage, result.maxDamage() / 4);
        }
        cost += out.materialsUsed;  // one level a unit
    } else if (!sacrifice.isEmpty() && (sacrifice.type().name == "enchanted_book" || !result.isDamageable() || sacrifice.item == result.item)) {
        if (result.isDamageable() && sacrifice.item == result.item) {
            // Two of the same thing: the durability both have left, plus 12 % of the maximum, for two levels. A repair that would not
            // help (the result is no less worn) is no repair at all.
            const int left = (result.maxDamage() - result.damage) + (sacrifice.maxDamage() - sacrifice.damage) + result.maxDamage() * 12 / 100;
            const int damage = std::max(0, result.maxDamage() - left);
            if (damage < result.damage) {
                result.damage = damage;
                cost += 2;
            }
        }
        if (registry != nullptr && !sacrifice.enchantments.empty()) {
            const int before = cost;
            cost += mergeEnchantments(result, sacrifice, *registry);
            if (cost != before && result.type().name == "book") {  // a plain book and an enchanted book make an enchanted book
                if (const auto enchanted = itemRegistry().find("enchanted_book")) {
                    result.item = *enchanted;
                    result.count = 1;
                }
            }
        }
    }

    // The name (AnvilMenu.setItemName): a name of the player's own costs a level, and a box emptied of a name takes the name away.
    // A box holding the name the item already has changes nothing.
    if (name != shownName) {
        const bool clear = blankName(name);
        if (!clear || !result.customName.empty()) {
            cost += 1;
            renamed = true;
            result.customName.clear();
            if (!clear) result.customName.push_back(TextSpan{limitName(name, kAnvilMaxNameLength), 0, false, false, false, false, false});
        }
    }

    if (cost <= 0) return AnvilResult{};  // nothing can be made of these
    // The prior work penalty of both stacks is added to what the operation costs, and the result carries what its own next use will
    // add (AnvilMenu.createResult and ItemStack's repair cost: 0, 1, 3, 7, 15 ...).
    out.cost = cost + target.workPenalty + sacrifice.workPenalty;
    // A rename alone (AnvilMenu.createResult: namingCost == price) costs at most 39 levels, so it still goes through with a heavy
    // penalty, and it does not raise the penalty the item carries: only a repair or a combine does.
    const bool onlyRenaming = renamed && cost == 1;
    if (onlyRenaming) {
        if (out.cost >= kAnvilTooExpensive) out.cost = kAnvilTooExpensive - 1;
        result.workPenalty = std::max(target.workPenalty, sacrifice.workPenalty);
    } else {
        result.workPenalty = increasedRepairCost(std::max(target.workPenalty, sacrifice.workPenalty));
    }
    out.renamed = renamed;
    out.result = std::move(result);
    return out;
}

}  // namespace falcon
