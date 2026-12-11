#include "falcon/world/block_behaviours.hpp"

#include "falcon/world/item_registry.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstdint>
#include <fstream>

namespace falcon {

namespace {

// Where a tier sits among the game's tool materials: what incorrect_for_<material>_tool lists, read from the game's own tag files (gold digs like wood,
// copper like stone, and nothing but a diamond or netherite tool is enough for the last two).
int tierRank(ModToolTier tier) {
    switch (tier) {
        case ModToolTier::Any: return 0;
        case ModToolTier::Wood: return 0;
        case ModToolTier::Gold: return 0;
        case ModToolTier::Stone: return 1;
        case ModToolTier::Copper: return 1;
        case ModToolTier::Iron: return 2;
        case ModToolTier::Diamond: return 3;
        case ModToolTier::Netherite: return 4;
    }
    return 0;
}

}  // namespace

std::shared_ptr<const BlockBehaviours> BlockBehaviours::loadFromGameData(const std::filesystem::path& gameDataDir, const BlockRegistry& registry, std::string& error) {
    std::ifstream in(gameDataDir / "block-behaviours.json", std::ios::binary);
    if (!in) {
        error = "block-behaviours.json is missing";
        return nullptr;
    }
    // The file is mostly a list of every block state; it is dropped while reading (the parts used are small).
    const nlohmann::json doc = nlohmann::json::parse(
        in,
        [](int depth, nlohmann::json::parse_event_t event, nlohmann::json& parsed) {
            if (depth == 1 && event == nlohmann::json::parse_event_t::key) {
                const std::string& key = parsed.get_ref<const std::string&>();
                return key != "states" && key != "items" && key != "fluids";
            }
            return true;
        },
        /*allow_exceptions=*/false);
    if (!doc.is_object() || !doc.contains("blocks") || !doc["blocks"].is_array()) {
        error = "block-behaviours.json is not what was expected";
        return nullptr;
    }
    auto out = std::make_shared<BlockBehaviours>();
    const std::size_t count = registry.blocks().size();
    out->flags_.assign(count, 0);
    out->ignite_.assign(count, 0);
    out->burn_.assign(count, 0);
    out->concrete_.assign(count, -1);
    const auto contains = [](const nlohmann::json& list, const char* name) {
        return list.is_array() && std::any_of(list.begin(), list.end(), [&](const nlohmann::json& v) { return v.is_string() && v.get<std::string>() == name; });
    };
    for (const nlohmann::json& b : doc["blocks"]) {
        if (!b.is_object() || !b.contains("name") || !b["name"].is_string()) continue;
        const std::string blockName = b["name"].get<std::string>();
        const auto index = registry.findBlock(blockName);
        if (!index) continue;
        const std::size_t i = static_cast<std::size_t>(*index);
        const nlohmann::json classes = b.value("class", nlohmann::json::array());
        const nlohmann::json interfaces = b.value("interfaces", nlohmann::json::array());
        std::uint8_t flags = 0;
        if (contains(interfaces, "Fallable")) flags |= kFallable;
        if (contains(classes, "BaseFireBlock")) flags |= kFire;
        if (contains(classes, "FireBlock")) flags |= kSpreadingFire;
        if (contains(classes, "TntBlock")) flags |= kTnt;
        if (contains(classes, "AnvilBlock")) flags |= kAnvil;
        if (contains(classes, "ConcretePowderBlock")) flags |= kPowder;
        out->flags_[i] = flags;
        const nlohmann::json fields = b.value("fields", nlohmann::json::object());
        if (fields.is_object()) {
            if (fields.contains("concrete") && fields["concrete"].is_string()) {
                if (const auto concrete = registry.findBlock(fields["concrete"].get<std::string>())) out->concrete_[i] = *concrete;
            }
            const auto readOdds = [&](const char* key, std::vector<std::uint16_t>& into) {
                const auto it = fields.find(key);
                if (it == fields.end() || !it->is_object()) return;
                for (const auto& [name, value] : it->items()) {
                    if (!value.is_number_integer()) continue;
                    if (const auto target = registry.findBlock(name)) into[static_cast<std::size_t>(*target)] = static_cast<std::uint16_t>(value.get<int>());
                }
            };
            readOdds("igniteOdds", out->ignite_);
            readOdds("burnOdds", out->burn_);
        }
    }
    return out;
}

std::shared_ptr<const BlockBehaviours> BlockBehaviours::withModBlocks(std::shared_ptr<const BlockBehaviours> base, const BlockRegistry& registry,
                                                                      std::vector<ModBlockBehaviour> mods) {
    auto out = std::make_shared<BlockBehaviours>(base ? *base : BlockBehaviours{});
    const std::size_t count = registry.blocks().size();
    // A base read before the mod blocks were added has shorter tables: the tail is the mod blocks' and starts empty.
    if (out->flags_.size() < count) out->flags_.resize(count, 0);
    if (out->ignite_.size() < count) out->ignite_.resize(count, 0);
    if (out->burn_.size() < count) out->burn_.resize(count, 0);
    if (out->concrete_.size() < count) out->concrete_.resize(count, -1);
    out->modIndex_.assign(count, -1);
    out->mods_.clear();
    out->hasEveryTick_ = false;
    for (ModBlockBehaviour& mod : mods) {
        const auto found = registry.findBlock(mod.name);
        if (!found) continue;  // (a name the registry did not take: the game already has it, or the registry is full)
        const std::size_t i = static_cast<std::size_t>(*found);
        if (i >= count || out->modIndex_[i] >= 0) continue;  // (the first definition of a name wins)
        if (mod.flammable) {
            // (FireBlock's own numbers for planks when a mod asked to burn without saying how: a block that burns at all still burns)
            out->ignite_[i] = static_cast<std::uint16_t>(std::clamp(mod.igniteOdds <= 0 ? 5 : mod.igniteOdds, 0, 65535));
            out->burn_[i] = static_cast<std::uint16_t>(std::clamp(mod.burnOdds <= 0 ? 20 : mod.burnOdds, 0, 65535));
        }
        if (mod.ticksEveryTick) out->hasEveryTick_ = true;
        out->modIndex_[i] = static_cast<int>(out->mods_.size());
        out->mods_.push_back(std::move(mod));
    }
    return out;
}

const ModBlockBehaviour* BlockBehaviours::modBlock(int blockIndex) const {
    if (blockIndex < 0 || static_cast<std::size_t>(blockIndex) >= modIndex_.size()) return nullptr;
    const int index = modIndex_[static_cast<std::size_t>(blockIndex)];
    return index < 0 ? nullptr : &mods_[static_cast<std::size_t>(index)];
}

bool BlockBehaviours::randomTicks(int blockIndex) const {
    const ModBlockBehaviour* mod = modBlock(blockIndex);
    return mod != nullptr && mod->randomTick != ModGrowKind::None;
}

bool BlockBehaviours::ticksEveryTick(int blockIndex) const {
    const ModBlockBehaviour* mod = modBlock(blockIndex);
    return mod != nullptr && mod->ticksEveryTick;
}

bool BlockBehaviours::replaceable(int blockIndex) const {
    const ModBlockBehaviour* mod = modBlock(blockIndex);
    return mod != nullptr && mod->replaceable;
}

int BlockBehaviours::modTagAnswer(int blockIndex, std::string_view tag) const {
    const ModBlockBehaviour* mod = modBlock(blockIndex);
    if (mod == nullptr) return -1;
    // The tag of the tool class the block is mined with (the game's mineable/<class>; a sword's and shears' rules name their own two tags). A class tag it
    // did not declare is left to the tag files, so a block put in one by BlockTags::define still answers yes.
    const auto classAnswer = [&](ModToolClass tool) { return mod->tool == tool ? 1 : (mod->tool == ModToolClass::None ? -1 : 0); };
    if (tag == "mineable/pickaxe") return classAnswer(ModToolClass::Pickaxe);
    if (tag == "mineable/axe") return classAnswer(ModToolClass::Axe);
    if (tag == "mineable/shovel") return classAnswer(ModToolClass::Shovel);
    if (tag == "mineable/hoe") return classAnswer(ModToolClass::Hoe);
    if (tag == "sword_efficient") return classAnswer(ModToolClass::Sword);
    if (tag == "shears_minor_breaking_speed") return classAnswer(ModToolClass::Shears);
    // The tier tags: needs_<tier>_tool is what the block answers to, and incorrect_for_<material>_tool is true for every material below the block's tier. A block
    // that named no tier leaves both to the tag files.
    if (mod->tier == ModToolTier::Any) return -1;
    static constexpr struct {
        const char* tag;
        int rank;
    } kIncorrect[] = {{"incorrect_for_wooden_tool", 0}, {"incorrect_for_gold_tool", 0}, {"incorrect_for_stone_tool", 1}, {"incorrect_for_copper_tool", 1},
                      {"incorrect_for_iron_tool", 2},   {"incorrect_for_diamond_tool", 3}, {"incorrect_for_netherite_tool", 4}};
    for (const auto& entry : kIncorrect) {
        if (tag == entry.tag) return tierRank(mod->tier) > entry.rank ? 1 : 0;
    }
    if (tag == "needs_stone_tool") return tierRank(mod->tier) >= 1 ? 1 : 0;
    if (tag == "needs_iron_tool") return tierRank(mod->tier) >= 2 ? 1 : 0;
    if (tag == "needs_diamond_tool") return tierRank(mod->tier) >= 3 ? 1 : 0;
    return -1;  // (a tag about blocks in general, or a mod's own: the tag files answer, and they do not hold it)
}

std::vector<ItemStack> modBlockDrops(const BlockRegistry& registry, const BlockBehaviours& behaviours, Block block, std::mt19937& random) {
    const ModBlockBehaviour* mod = behaviours.modBlock(static_cast<int>(registry.state(block).block));
    if (mod == nullptr) return {};
    if (mod->dropKind == ModDropKind::Nothing) return {};
    if (mod->dropKind == ModDropKind::Self) {
        const Item own = itemRegistry().itemOfBlock(static_cast<int>(registry.state(block).block));
        return own == Item::Air ? std::vector<ItemStack>{} : std::vector<ItemStack>{ItemStack(own, 1)};
    }
    std::vector<ItemStack> out;
    for (const ModBlockDrop& drop : mod->drops) {
        if (drop.chance <= 0.0f) continue;
        if (drop.chance < 1.0f) {
            const float roll = static_cast<float>(random() & 0xFFFFFFu) * (1.0f / 16777216.0f);
            if (roll >= drop.chance) continue;
        }
        const auto item = itemRegistry().find(drop.item);
        if (!item) continue;  // (an item this build does not have: it drops nothing rather than a wrong thing)
        const int lo = std::max(0, std::min(drop.min, drop.max));
        const int hi = std::max(lo, std::max(drop.min, drop.max));
        const int count = lo == hi ? lo : lo + static_cast<int>(random() % static_cast<std::uint32_t>(hi - lo + 1));
        if (count > 0) out.emplace_back(*item, count);
    }
    return out;
}

}  // namespace falcon
