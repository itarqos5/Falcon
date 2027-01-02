#include "falcon/world/spawn_tables.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <fstream>

namespace falcon {
namespace {

constexpr const char* kCategoryNames[kSpawnCategories] = {"monster", "creature", "ambient", "axolotls", "underground_water_creature", "water_creature", "water_ambient"};

std::string bare(const std::string& id) {
    const std::size_t colon = id.find(':');
    return colon == std::string::npos ? id : id.substr(colon + 1);
}

}  // namespace

std::shared_ptr<const SpawnTables> SpawnTables::load(const std::filesystem::path& biomeDir) {
    auto out = std::make_shared<SpawnTables>();
    std::error_code error;
    for (const auto& entry : std::filesystem::directory_iterator(biomeDir, error)) {
        if (entry.path().extension() != ".json") continue;
        std::ifstream in(entry.path(), std::ios::binary);
        const nlohmann::json doc = nlohmann::json::parse(in, nullptr, /*allow_exceptions=*/false);
        const nlohmann::json::json_pointer at("/attributes/minecraft:gameplay~1natural_mob_spawns/argument/spawns_by_category");
        if (!doc.is_object() || !doc.contains(at)) continue;
        const nlohmann::json& categories = doc.at(at);
        const nlohmann::json::json_pointer costsAt("/attributes/minecraft:gameplay~1natural_mob_spawns/argument/spawn_costs");
        if (doc.contains(costsAt)) {
            for (const auto& [type, cost] : doc.at(costsAt).items()) {
                out->costs_["minecraft:" + entry.path().stem().string()][bare(type)] = {cost.value("charge", 0.0), cost.value("energy_budget", 0.0)};
            }
        }
        Lists& lists = out->biomes_["minecraft:" + entry.path().stem().string()];
        for (std::size_t c = 0; c < kSpawnCategories; ++c) {
            const auto found = categories.find(kCategoryNames[c]);
            if (found == categories.end() || !found->is_array()) continue;
            for (const nlohmann::json& spawn : *found) {
                if (!spawn.is_object() || !spawn.contains("type")) continue;
                SpawnChoice choice;
                choice.id = bare(spawn.value("type", std::string()));
                choice.weight = spawn.value("weight", 1);
                if (const auto count = spawn.find("count"); count != spawn.end()) {  // a number, or a uniform range
                    if (count->is_number_integer()) {
                        choice.minGroup = choice.maxGroup = count->get<int>();
                    } else if (count->is_object()) {
                        choice.minGroup = count->value("min_inclusive", 1);
                        choice.maxGroup = std::max(choice.minGroup, count->value("max_inclusive", choice.minGroup));
                    }
                }
                if (choice.weight > 0) lists[c].push_back(std::move(choice));
            }
        }
    }
    if (out->biomes_.empty()) return nullptr;
    return out;
}

const std::vector<SpawnChoice>* SpawnTables::list(const std::string& biome, SpawnCategory category) const {
    const auto found = biomes_.find(biome);
    if (found == biomes_.end() || category == SpawnCategory::Count) return nullptr;
    return &found->second[static_cast<std::size_t>(category)];
}

const SpawnCost* SpawnTables::cost(const std::string& biome, const std::string& species) const {
    const auto found = costs_.find(biome);
    if (found == costs_.end()) return nullptr;
    const auto one = found->second.find(species);
    return one == found->second.end() ? nullptr : &one->second;
}

SpawnCategory spawnCategoryOf(std::string_view species) {
    if (species == "bat") return SpawnCategory::Ambient;
    if (species == "axolotl") return SpawnCategory::Axolotls;
    if (species == "glow_squid") return SpawnCategory::UndergroundWater;
    if (species == "squid" || species == "dolphin" || species == "nautilus" || species == "zombie_nautilus") return SpawnCategory::Water;  // (MobCategory.WATER_CREATURE)
    if (species == "cod" || species == "salmon" || species == "pufferfish" || species == "tropical_fish") return SpawnCategory::WaterAmbient;
    for (const std::string_view monster : {"zombie", "zombie_villager", "husk", "drowned", "skeleton", "stray", "bogged", "wither_skeleton", "creeper", "spider", "cave_spider", "enderman",
                                           "witch", "slime", "magma_cube", "zombified_piglin", "piglin", "ghast", "blaze", "hoglin", "zoglin", "zombie_horse", "guardian",
                                           "phantom", "parched", "frostbite", "silverfish", "endermite", "pillager", "vindicator", "evoker", "illusioner", "piglin_brute", "ravager", "vex", "wither", "shulker", "creaking",
                                           "breeze", "elder_guardian", "warden", "sulfur_cube"}) {
        if (species == monster) return SpawnCategory::Monster;
    }
    return SpawnCategory::Creature;
}

}  // namespace falcon
