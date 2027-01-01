#include "falcon/world/level_info.hpp"

#include "falcon/assets/nbt.hpp"
#include "falcon/util/text_util.hpp"

#include <fstream>
#include <iterator>

namespace falcon {

std::optional<LevelInfo> readLevelInfo(const std::filesystem::path& worldDir) {
    std::ifstream in(worldDir / "level.dat", std::ios::binary);
    if (!in) return std::nullopt;
    const std::vector<unsigned char> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    const auto root = parseNbt(bytes);
    if (!root) return std::nullopt;
    const NbtTag* data = root->get("Data");
    if (data == nullptr || data->type != NbtTag::Type::Compound) return std::nullopt;

    LevelInfo info;
    info.folder = utf8FromPath(worldDir.filename());
    info.name = data->getString("LevelName");
    if (info.name.empty()) info.name = info.folder;
    info.gameType = static_cast<int>(data->getInt("GameType", 0));
    if (const NbtTag* difficulty = data->get("difficulty_settings")) info.hardcore = difficulty->getBool("hardcore");
    info.allowCommands = data->get("allowCommands") != nullptr ? data->getBool("allowCommands") : info.gameType == 1;  // (as the world list reads it)

    if (const NbtTag* generation = data->get("WorldGenSettings")) info.seed = generation->getInt("seed", 0);
    if (info.seed == 0) info.seed = data->getInt("RandomSeed", 0);
    if (info.seed == 0) {  // 26.x: data/minecraft/world_gen_settings.dat
        std::ifstream settings(worldDir / "data" / "minecraft" / "world_gen_settings.dat", std::ios::binary);
        if (settings) {
            const std::vector<unsigned char> saved((std::istreambuf_iterator<char>(settings)), std::istreambuf_iterator<char>());
            if (const auto generation = parseNbt(saved)) {
                const NbtTag* inner = generation->get("data");
                info.seed = (inner != nullptr ? *inner : *generation).getInt("seed", 0);
            }
        }
    }

    // The game rules the world was made with and has had changed (the game keeps every one of them here).
    if (const NbtTag* rules = data->get("GameRules"); rules != nullptr && rules->type == NbtTag::Type::Compound) {
        for (const auto& [rule, value] : rules->fields) {
            if (value.type == NbtTag::Type::String) info.gameRules[rule] = value.text;
        }
    }
    // The data packs the world has on (LevelData's DataPacks: what is enabled, in order, and what was turned off).
    if (const NbtTag* packs = data->get("DataPacks"); packs != nullptr) {
        if (const NbtTag* enabled = packs->get("Enabled"); enabled != nullptr && enabled->type == NbtTag::Type::List) {
            for (const NbtTag& item : enabled->items) {
                if (item.type == NbtTag::Type::String) info.dataPacks.push_back(item.text);
            }
        }
        if (const NbtTag* disabled = packs->get("Disabled"); disabled != nullptr && disabled->type == NbtTag::Type::List) {
            for (const NbtTag& item : disabled->items) {
                if (item.type == NbtTag::Type::String) info.disabledDataPacks.push_back(item.text);
            }
        }
    }

    // Falcon's own note: the world type the player picked.
    const NbtTag* own = data->get("Falcon");
    if (own == nullptr) own = data->get("ApexClient");  // (worlds made while the game was still called Apex Client are Falcon's too)
    if (own != nullptr) {
        info.madeByFalcon = true;
        const std::string type = own->getString("world_type");
        if (type == "minecraft:flat") {
            info.style = TerrainStyle::Flat;
        } else if (type == "minecraft:amplified") {
            info.style = TerrainStyle::Amplified;
        } else if (type == "minecraft:large_biomes") {
            info.style = TerrainStyle::LargeBiomes;
        } else if (type == "minecraft:single_biome_surface") {
            info.style = TerrainStyle::SingleBiome;
        } else if (type == "minecraft:debug_all_block_states") {
            info.style = TerrainStyle::Debug;
        }
        info.flatSettings = own->getString("flat_settings");
        info.singleBiome = own->getString("biome");
    }
    return info;
}

}  // namespace falcon
