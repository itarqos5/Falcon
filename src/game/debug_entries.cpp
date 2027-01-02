#include "falcon/game/debug_entries.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <fstream>

namespace falcon {

const std::vector<std::string>& DebugEntries::ids() {
    static const std::vector<std::string> kIds = {
        "biome", "chunk_borders", "chunk_render_stats", "day_count", "entity_hitboxes", "entity_render_stats", "falcon_stats", "fps", "game_version",
        "gpu_utilization", "light_levels", "local_difficulty", "looking_at_block_state", "looking_at_block_tags", "looking_at_entity", "looking_at_fluid_state", "memory",
        "particle_render_stats",
        "player_position", "player_section_position", "player_speed", "post_effects", "simple_performance_impactors", "system_specs", "tps"};
    return kIds;
}

DebugStatus DebugEntries::status(const std::string& id) const {
    const auto found = statuses_.find(id);
    return found == statuses_.end() ? DebugStatus::Never : found->second;
}

void DebugEntries::set(const std::string& id, DebugStatus status) { statuses_[id] = status; }

void DebugEntries::applyProfile(bool performance) {
    statuses_.clear();
    const auto on = [this](const char* id) { statuses_[id] = DebugStatus::InOverlay; };
    for (const char* id : {"tps", "fps", "memory", "simple_performance_impactors"}) on(id);
    if (performance) {
        statuses_["fps"] = DebugStatus::Always;
        on("gpu_utilization");
    } else {
        // Falcon shows more than the game's default does: frame times, memory, what is drawn and what is looked at.
        for (const char* id : {"game_version", "system_specs", "player_position", "player_section_position", "player_speed", "falcon_stats", "gpu_utilization",
                               "chunk_render_stats", "entity_render_stats", "particle_render_stats", "biome", "light_levels", "day_count", "local_difficulty", "looking_at_block_state",
                               "looking_at_block_tags", "looking_at_fluid_state", "looking_at_entity"}) {
            on(id);
        }
    }
}

void DebugEntries::load(const std::filesystem::path& file) {
    file_ = file;
    std::ifstream in(file, std::ios::binary);
    if (!in) return;
    const nlohmann::json root = nlohmann::json::parse(in, nullptr, false);
    if (root.is_discarded() || !root.is_object()) return;
    for (const std::string& id : ids()) {
        const auto found = root.find(id);
        if (found == root.end() || !found->is_string()) continue;
        const std::string value = found->get<std::string>();
        if (value == "alwaysOn") statuses_[id] = DebugStatus::Always;
        if (value == "inOverlay") statuses_[id] = DebugStatus::InOverlay;
        if (value == "never") statuses_[id] = DebugStatus::Never;
    }
}

void DebugEntries::save() const {
    if (file_.empty()) return;
    nlohmann::json root = nlohmann::json::object();
    for (const auto& [id, status] : statuses_) {
        root[id] = status == DebugStatus::Always ? "alwaysOn" : status == DebugStatus::InOverlay ? "inOverlay" : "never";
    }
    std::ofstream(file_, std::ios::binary) << root.dump(2);
}

bool DebugEntries::anyAlwaysOn() const {
    return std::any_of(statuses_.begin(), statuses_.end(), [](const auto& entry) { return entry.second == DebugStatus::Always; });
}

}  // namespace falcon
