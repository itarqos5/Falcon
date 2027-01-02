#include "falcon/world/trading.hpp"

#include "falcon/util/log.hpp"
#include "falcon/world/enchantments.hpp"
#include "falcon/world/item_registry.hpp"
#include "falcon/world/maps.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <fstream>
#include <functional>
#include <set>
#include <tuple>

namespace falcon {
namespace fs = std::filesystem;
using nlohmann::json;

namespace {

std::string_view stripNamespace(std::string_view name) {
    if (name.substr(0, 10) == "minecraft:") name.remove_prefix(10);
    return name;
}

std::optional<json> readJson(const fs::path& file) {
    std::ifstream in(file);
    if (!in) return std::nullopt;
    json doc = json::parse(in, nullptr, false);
    if (doc.is_discarded()) return std::nullopt;
    return doc;
}

// The count of a `wants`/`gives` of the data (a missing count is one).
int countOf(const json& j) {
    if (j.is_object()) {
        const auto it = j.find("count");
        if (it != j.end() && it->is_number()) return std::max(0, it->get<int>());
    }
    return 1;
}

std::string idOf(const json& j) {
    if (!j.is_object()) return {};
    const auto it = j.find("id");
    return it != j.end() && it->is_string() ? it->get<std::string>() : std::string();
}

// The item of a data id ("minecraft:emerald", or "#minecraft:planks" for a tag, which no offer of this data uses): none when this game does
// not know it, or when it is not an item.
ItemStack stackOfId(const ItemRegistry& items, const std::string& id, int count) {
    if (id.empty() || id.front() == '#') return ItemStack();
    const auto item = items.find(id);
    if (!item || *item == Item::Air) return ItemStack();
    return ItemStack(*item, count);
}

// The number of a field of the data, or the fallback (a data pack's odd value must not throw while a world loads).
template <typename T>
T numberOr(const json& doc, const char* key, T fallback) {
    const auto it = doc.find(key);
    return it != doc.end() && it->is_number() ? it->get<T>() : fallback;
}

// An IntProvider of the data as (min, max): `amount` is usually a plain number.
std::pair<int, int> intRange(const json& j, int fallback) {
    if (j.is_number()) return {std::max(0, j.get<int>()), std::max(0, j.get<int>())};
    if (j.is_object()) {
        const auto lo = j.find("min"), hi = j.find("max");
        if (lo != j.end() && hi != j.end() && lo->is_number() && hi->is_number()) {
            const int a = std::max(0, lo->get<int>()), b = std::max(0, hi->get<int>());
            return {std::min(a, b), std::max(a, b)};
        }
        const auto value = j.find("value");
        if (value != j.end() && value->is_number()) return intRange(*value, fallback);
    }
    return {fallback, fallback};
}

// The experience a villager needs for a level (Villager.setVillagerXp moves it up one level at a time, so a huge xp can pass several).
int levelOfXp(std::int64_t xp) {
    int level = 1;
    while (level < 5 && xp >= kVillagerLevelXp[level]) ++level;  // (kVillagerLevelXp[level] is where level + 1 starts)
    return level;
}

}  // namespace

// -------------------------------------------------------------------------------------------------------------------------------
// MerchantOffer

// MerchantOffer.getCostA: the base count, a share of it by the demand, and the special price of this player, at least one and never more than a
// slot holds.
ItemStack MerchantOffer::priced(const ItemStack& base) const {
    if (base.isEmpty()) return ItemStack();
    const int share = std::max(0, static_cast<int>(std::floor(static_cast<float>(base.count * demand) * priceMultiplier)));
    ItemStack out = base;
    out.count = std::clamp(base.count + share + specialPriceDiff, 1, std::max(1, base.maxStackSize()));
    return out;
}

// MerchantOffer.increaseUses: one more use of the offer, and the price follows (see updateDemand).
void MerchantOffer::increaseUses() {
    ++uses;
    updateDemand();
}

// MerchantOffer.updateDemand: the price follows how far through its uses the offer is — no effect (0 or less) while plenty are left, and more
// for the last few, which is what keeps a nearly-used-up offer dear. The game accumulates that difference into a demand it keeps; Falcon writes
// it from the uses, so a restocked offer starts again at its base price (resetUses recomputes it too).
void MerchantOffer::updateDemand() { demand = uses - (maxUses - uses); }

int villagerLevelForXp(int xp) { return levelOfXp(xp); }

int villagerNextLevelXp(int level) { return level >= 1 && level < 5 ? kVillagerLevelXp[level] : 0; }

// VillagerProfession's own table (it is code in the game, not data): the block a villager works at, and the profession it gives. The leatherworker's
// is a cauldron of any fill.
const char* professionOfWorkstation(std::string_view blockName) {
    static const std::pair<std::string_view, std::string_view> kTable[] = {
        {"blast_furnace", "armorer"},   {"smoker", "butcher"},         {"cartography_table", "cartographer"}, {"brewing_stand", "cleric"},
        {"composter", "farmer"},        {"barrel", "fisherman"},       {"fletching_table", "fletcher"},       {"cauldron", "leatherworker"},
        {"water_cauldron", "leatherworker"}, {"lava_cauldron", "leatherworker"}, {"powder_snow_cauldron", "leatherworker"},
        {"lectern", "librarian"},       {"stonecutter", "mason"},      {"loom", "shepherd"},
        {"smithing_table", "toolsmith"}, {"grindstone", "weaponsmith"},
    };
    for (const auto& [block, profession] : kTable) {
        if (block == blockName) return profession.data();
    }
    return "";
}

bool isTradingProfession(std::string_view name) {
    // The professions of #minecraft:point_of_interest_type/acquirable_job_site (the 13 that have a job site; a nitwit and none have none).
    static constexpr std::string_view kProfessions[] = {"armorer", "butcher", "cartographer", "cleric", "farmer", "fisherman", "fletcher",
                                                        "leatherworker", "librarian", "mason", "shepherd", "toolsmith", "weaponsmith"};
    return std::find(std::begin(kProfessions), std::end(kProfessions), name) != std::end(kProfessions);
}

// -------------------------------------------------------------------------------------------------------------------------------
// The data

std::shared_ptr<const TradeData> TradeData::loadFromGameData(const fs::path& dataRoot, const ItemRegistry& items, std::string& error) {
    const fs::path root = dataRoot / "data" / "minecraft";
    std::error_code ec;
    if (!fs::is_directory(root / "villager_trade", ec)) {
        error = "no villager_trade folder in " + root.string();
        return nullptr;
    }
    auto data = std::make_shared<TradeData>();
    data->fromGameData_ = true;

    // The offers: villager_trade/<profession>/<level>/<name>.json, one file each.
    for (const auto& professionDir : fs::directory_iterator(root / "villager_trade", ec)) {
        if (!professionDir.is_directory()) continue;
        const std::string profession = professionDir.path().filename().string();
        for (const auto& levelDir : fs::directory_iterator(professionDir.path(), ec)) {
            if (!levelDir.is_directory()) continue;
            const int level = std::atoi(levelDir.path().filename().string().c_str());
            if (level < 1 || level > 5) continue;
            for (const auto& file : fs::directory_iterator(levelDir.path(), ec)) {
                if (file.path().extension() != ".json") continue;
                const auto doc = readJson(file.path());
                if (!doc || !doc->is_object()) continue;
                Entry entry;
                entry.id = "minecraft:" + profession + "/" + std::to_string(level) + "/" + file.path().stem().string();
                entry.profession = profession;
                entry.level = level;
                const auto wants = doc->find("wants");
                const auto gives = doc->find("gives");
                if (wants == doc->end() || gives == doc->end()) continue;
                entry.offer.costA = stackOfId(items, idOf(*wants), countOf(*wants));
                if (const auto extra = doc->find("additional_wants"); extra != doc->end()) entry.offer.costB = stackOfId(items, idOf(*extra), countOf(*extra));
                entry.offer.result = stackOfId(items, idOf(*gives), countOf(*gives));
                // An offer of an item this game does not know would show an empty slot: leave it out. (A cost of no items at all — a librarian's book,
                // whose price is the enchantment's — is still a cost of a kind: it is the item that has to be known.)
                if (entry.offer.costA.item == Item::Air || entry.offer.result.item == Item::Air) {
                    falcon::log::line("trades: %s asks for or gives an item this game does not know\n", entry.id.c_str());
                    continue;
                }
                entry.offer.maxUses = numberOr(*doc, "max_uses", 1);
                entry.offer.xp = numberOr(*doc, "xp", 0);
                entry.offer.priceMultiplier = numberOr(*doc, "reputation_discount", 0.0f);
                entry.offer.rewardExp = true;
                // The item modifiers: only an enchantment of levels is run here. The others (a treasure map, dyes, a potion, a stew effect) would
                // change the given item into something this game does not make, so their offers are not made at all: the game's own "filtered"
                // step at the end of the chain would discard them too.
                if (const auto modifiers = doc->find("given_item_modifier"); modifiers != doc->end()) {
                    const json list = modifiers->is_array() ? *modifiers : json::array({*modifiers});
                    for (const json& modifier : list) {
                        const auto typeField = modifier.is_object() ? modifier.find("type") : modifier.end();
                        const std::string type = typeField != modifier.end() && typeField->is_string() ? typeField->get<std::string>() : std::string();
                        if (type == "minecraft:filtered") continue;  // (the check that follows the modifier; an enchanted item passes it)
                        if (type == "minecraft:enchant_with_levels") {
                            entry.enchanted = true;
                            const auto levels = modifier.find("levels");
                            const auto [lo, hi] = levels != modifier.end() ? intRange(*levels, 1) : std::pair<int, int>{1, 1};
                            entry.enchantMin = std::max(1, lo);
                            entry.enchantMax = std::max(entry.enchantMin, hi);
                        } else if (type == "minecraft:exploration_map") {
                            // ExplorationMapFunction: the map is the nearest structure of the destination, made when the bought map is in the pack
                            // (GameSession::makeExplorationMap reads the marker). The icon's name comes without its namespace.
                            std::string decoration = modifier.value("decoration", std::string("minecraft:mansion"));
                            if (decoration.rfind("minecraft:", 0) == 0) decoration.erase(0, 10);
                            entry.offer.result.components = explorationMapMarker(modifier.value("destination", std::string()), decoration,
                                                                                 modifier.value("zoom", 2), modifier.value("search_radius", 50));
                        } else {
                            entry.unsupported = true;  // (an enchanted book is priced by its enchantment, which the data does not spell out: never free)
                        }
                    }
                }
                data->offers_[entry.id] = std::move(entry);
            }
        }
    }

    // The tags: tags/villager_trade/<profession>/<...>.json, values that are offer ids or other tags ("#minecraft:common_smith/level_1").
    const fs::path tagRoot = root / "tags" / "villager_trade";
    if (fs::is_directory(tagRoot, ec)) {
        for (const auto& file : fs::recursive_directory_iterator(tagRoot, ec)) {
            if (file.path().extension() != ".json") continue;
            const auto doc = readJson(file.path());
            if (!doc || !doc->is_object()) continue;
            std::string name = fs::relative(file.path(), tagRoot, ec).replace_extension().generic_string();
            std::vector<std::string> values;
            if (const auto list = doc->find("values"); list != doc->end() && list->is_array()) {
                for (const json& value : *list) {
                    if (value.is_string()) values.push_back(value.get<std::string>());
                }
            }
            data->tags_[name] = std::move(values);
        }
    }

    // The trade sets: trade_set/<profession>/level_<n>.json says how many of the tag's offers a villager of that level makes.
    for (const auto& professionDir : fs::directory_iterator(root / "trade_set", ec)) {
        if (!professionDir.is_directory()) continue;
        const std::string profession = professionDir.path().filename().string();
        for (const auto& file : fs::directory_iterator(professionDir.path(), ec)) {
            if (file.path().extension() != ".json") continue;
            const auto doc = readJson(file.path());
            if (!doc || !doc->is_object()) continue;
            int level = 0;
            const std::string stem = file.path().stem().string();
            if (stem.compare(0, 6, "level_") == 0) level = std::atoi(stem.c_str() + 6);
            if (level < 1 || level > 5) continue;  // (the wandering trader's buying/common/uncommon sets are not levels)
            Set set;
            const auto trades = doc->find("trades");
            if (trades == doc->end() || !trades->is_string()) continue;
            std::tie(set.amount, set.amountMax) = intRange(doc->contains("amount") ? (*doc)["amount"] : json(1), 1);
            const std::string tag = trades->get<std::string>();
            set.ids = data->tagValues(tag);
            if (set.ids.empty()) continue;
            data->sets_[{profession, level}] = std::move(set);
        }
    }
    return data;
}

std::vector<std::string> TradeData::tagValues(std::string_view tag) const {
    std::vector<std::string> out;
    std::set<std::string> seen;
    const std::function<void(std::string_view)> add = [&](std::string_view name) {
        if (!name.empty() && name.front() == '#') name.remove_prefix(1);
        std::string key(stripNamespace(name));
        if (!seen.insert(key).second) return;  // (a tag that includes itself, or two that include each other)
        const auto it = tags_.find(key);
        if (it == tags_.end()) return;
        for (const std::string& value : it->second) {
            if (!value.empty() && value.front() == '#') {
                add(value);
            } else {
                out.push_back(value);  // ("minecraft:farmer/1/wheat_emerald")
            }
        }
    };
    add(tag);
    return out;
}

std::vector<std::string> TradeData::offerIds(const std::string& profession, int level) const {
    const auto it = sets_.find({profession, level});
    return it == sets_.end() ? std::vector<std::string>() : it->second.ids;
}

// The offer of one entry: its costs and what it gives, with the enchantment of its given item rolled when it has one. `made` turns false when the
// entry cannot be made here (an enchantment that rolled nothing would be discarded by the data's own filter).
MerchantOffer TradeData::makeOffer(const Entry& entry, std::mt19937& random, const EnchantmentRegistry* enchants, bool& made) const {
    made = false;
    if (entry.unsupported) return MerchantOffer();
    MerchantOffer offer = entry.offer;
    offer.uses = 0;
    if (entry.enchanted) {
        if (enchants == nullptr) return MerchantOffer();  // (the game's files have no enchantments: the item would not pass the filter)
        const int level = entry.enchantMax > entry.enchantMin ? entry.enchantMin + static_cast<int>(random() % static_cast<unsigned>(entry.enchantMax - entry.enchantMin + 1)) : entry.enchantMin;
        const auto rolled = rollEnchantments(level, offer.result.item, *enchants, random);
        if (rolled.empty()) return MerchantOffer();
        for (const AppliedEnchantment& e : rolled) applyEnchantment(offer.result, e.id, e.level);
    }
    made = true;
    return offer;
}

std::vector<MerchantOffer> TradeData::rollOffers(const std::string& profession, int level, std::mt19937& random, const EnchantmentRegistry* enchants) const {
    std::vector<MerchantOffer> out;
    const auto it = sets_.find({profession, level});
    if (it == sets_.end()) return out;
    std::vector<std::string> pool = it->second.ids;
    std::shuffle(pool.begin(), pool.end(), random);
    const int amount = it->second.amountMax > it->second.amount
                           ? it->second.amount + static_cast<int>(random() % static_cast<unsigned>(it->second.amountMax - it->second.amount + 1))
                           : it->second.amount;
    for (const std::string& id : pool) {
        if (static_cast<int>(out.size()) >= amount) break;
        const auto entry = offers_.find(id);
        if (entry == offers_.end()) continue;  // (a tag that names an offer the files do not have)
        bool made = false;
        MerchantOffer offer = makeOffer(entry->second, random, enchants, made);
        if (made) out.push_back(std::move(offer));
    }
    return out;
}

void TradeData::defineOffer(const std::string& id, const std::string& profession, int level, MerchantOffer offer) {
    Entry entry;
    entry.id = id;
    entry.profession = profession;
    entry.level = level;
    entry.offer = std::move(offer);
    offers_[entry.id] = std::move(entry);
}

void TradeData::defineTradeSet(const std::string& profession, int level, int amount, std::vector<std::string> ids) {
    Set set;
    set.amount = set.amountMax = std::max(0, amount);
    set.ids = std::move(ids);
    sets_[{profession, level}] = std::move(set);
}

}  // namespace falcon
