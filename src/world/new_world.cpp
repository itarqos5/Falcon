#include "falcon/world/new_world.hpp"

#include "falcon/game/game_rules.hpp"
#include "falcon/util/text_util.hpp"
#include "falcon/world/level_summary.hpp"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <iterator>
#include <limits>
#include <map>

namespace falcon {
namespace {

namespace fs = std::filesystem;

// FileUtil.findAvailableName's own limit on a file name.
constexpr std::size_t kMaxNameLength = 255;

bool isIllegalFileChar(char32_t c) {
    // SharedConstants.ILLEGAL_FILE_CHARACTERS, plus the other control characters (Windows refuses
    // them in a file name; the game would fall back to the name "World" for such a world).
    switch (c) {
        case U'/': case U'\\': case U'`': case U'?': case U'*': case U'<': case U'>': case U'|': case U'"': case U':':
            return true;
        default:
            return c < 0x20;
    }
}

// Names Windows reserves for devices (the game's "not portable" check): COM, CON, PRN, AUX, NUL,
// CLOCK$, COM1-9 and LPT1-9, in any case.
bool isReservedName(const std::string& name) {
    std::string upper = name;
    for (char& c : upper) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    if (upper == "COM" || upper == "CLOCK$" || upper == "CON" || upper == "PRN" || upper == "AUX" || upper == "NUL") {
        return true;
    }
    return upper.size() == 4 && (upper.rfind("COM", 0) == 0 || upper.rfind("LPT", 0) == 0) && upper[3] >= '1' && upper[3] <= '9';
}

// FileUtil.findAvailableName(saves, name, ""). Nullopt where the game would throw (and fall back to
// the name "World").
// FileUtil.sanitizeName: the characters a file name cannot have (and ".") become "_", and a device name is fenced in.
std::string sanitizeName(const std::string& name) {
    std::u32string safe;
    for (const char32_t c : decodeUtf8(name)) {
        safe.push_back(isIllegalFileChar(c) || c == U'.' ? U'_' : c);  // "." too: no extension tricks
    }
    std::string base = encodeUtf8(safe);
    if (isReservedName(base)) base = "_" + base + "_";
    return base;
}

std::optional<std::string> findAvailableName(const fs::path& savesDir, const std::string& name) {
    std::string base = sanitizeName(name);

    // "World (3)" carries on counting from 3.
    int count = 0;
    if (!base.empty() && base.back() == ')') {
        const std::size_t open = base.rfind('(');
        if (open != std::string::npos && open >= 1 && base[open - 1] == ' ') {
            const std::string digits = base.substr(open + 1, base.size() - open - 2);
            if (!std::all_of(digits.begin(), digits.end(), [](char c) { return c >= '0' && c <= '9'; })) {
                // not a counter: part of the name
            } else if (digits.empty() || digits.size() > 9) {
                return std::nullopt;  // Integer.parseInt fails
            } else {
                count = std::stoi(digits);
                base.resize(open - 1);
            }
        }
    }
    std::u32string units = [&] {
        std::u32string u;
        for (const char32_t c : decodeUtf8(base)) u.push_back(c);
        return u;
    }();
    if (units.size() > kMaxNameLength) base = encodeUtf8(units.substr(0, kMaxNameLength));

    std::error_code ec;
    for (int tries = 0; tries < 100000; ++tries, ++count) {
        const std::string candidate = count == 0 ? base : base + " (" + std::to_string(count) + ")";
        if (!fs::exists(fs::symlink_status(savesDir / pathFromUtf8(candidate), ec))) return candidate;
    }
    return std::nullopt;
}

bool writeFile(const fs::path& file, const std::vector<unsigned char>& bytes) {
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    if (!out) return false;
    out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    out.flush();
    return static_cast<bool>(out);
}

const char* difficultyName(NewWorldDifficulty d) {
    switch (d) {
        case NewWorldDifficulty::Peaceful: return "peaceful";
        case NewWorldDifficulty::Easy: return "easy";
        case NewWorldDifficulty::Normal: return "normal";
        case NewWorldDifficulty::Hard: return "hard";
    }
    return "normal";
}

const char* typeName(NewWorldType t) {
    switch (t) {
        case NewWorldType::Default: return "minecraft:normal";
        case NewWorldType::Superflat: return "minecraft:flat";
        case NewWorldType::LargeBiomes: return "minecraft:large_biomes";
        case NewWorldType::Amplified: return "minecraft:amplified";
        case NewWorldType::SingleBiome: return "minecraft:single_biome_surface";
        case NewWorldType::Debug: return "minecraft:debug_all_block_states";
    }
    return "minecraft:normal";
}

}  // namespace

std::string findAvailableWorldFolder(const fs::path& savesDir, const std::string& worldName, const std::string& defaultName) {
    std::string base = javaTrim(worldName);
    if (base.empty()) base = defaultName;
    if (auto found = findAvailableName(savesDir, base)) return *found;
    if (auto fallback = findAvailableName(savesDir, "World")) return *fallback;
    return "World";
}

std::int64_t parseWorldSeed(const std::string& text, std::mt19937_64& rng) {
    const std::string trimmed = javaTrim(text);
    if (trimmed.empty()) return static_cast<std::int64_t>(rng());

    // Long.parseLong: an optional sign and decimal digits that fit in 64 bits.
    std::size_t i = 0;
    bool negative = false;
    if (trimmed[0] == '-' || trimmed[0] == '+') {
        negative = trimmed[0] == '-';
        i = 1;
    }
    bool valid = i < trimmed.size();
    std::uint64_t magnitude = 0;
    const std::uint64_t limit = static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()) + (negative ? 1u : 0u);
    for (; valid && i < trimmed.size(); ++i) {
        const char c = trimmed[i];
        if (c < '0' || c > '9') {
            valid = false;
        } else if (magnitude > (limit - static_cast<std::uint64_t>(c - '0')) / 10) {
            valid = false;
        } else {
            magnitude = magnitude * 10 + static_cast<std::uint64_t>(c - '0');
        }
    }
    if (valid) return static_cast<std::int64_t>(negative ? 0 - magnitude : magnitude);
    return javaStringHash(trimmed);  // (long) String.hashCode()
}

NbtTag buildLevelDat(const NewWorldSettings& settings, std::int64_t seed, std::int64_t nowMillis) {
    using Type = NbtTag::Type;
    NbtTag difficulty = NbtTag::compound();
    difficulty.put("difficulty", NbtTag::ofString(difficultyName(settings.effectiveDifficulty())))
        .put("hardcore", NbtTag::ofBool(settings.hardcore()))
        .put("locked", NbtTag::ofBool(false));

    NbtTag version = NbtTag::compound();
    version.put("Id", NbtTag::ofInteger(Type::Int, kCurrentDataVersion))
        .put("Name", NbtTag::ofString(kCurrentVersionName))
        .put("Series", NbtTag::ofString(kCurrentSeries))
        .put("Snapshot", NbtTag::ofBool(false));

    NbtTag generation = NbtTag::compound();
    generation.put("seed", NbtTag::ofInteger(Type::Long, seed))
        .put("generate_features", NbtTag::ofBool(settings.generateStructures))
        .put("bonus_chest", NbtTag::ofBool(settings.effectiveBonusChest()));

    // This client's own note of the chosen world preset; nothing generates a world from it yet.
    NbtTag falconNote = NbtTag::compound();
    falconNote.put("world_type", NbtTag::ofString(typeName(settings.type)));
    if (settings.type == NewWorldType::Superflat && !settings.flatSettings.empty()) {
        falconNote.put("flat_settings", NbtTag::ofString(settings.flatSettings));
    }
    if (settings.type == NewWorldType::SingleBiome && !settings.singleBiome.empty()) {
        falconNote.put("biome", NbtTag::ofString(settings.singleBiome));
    }

    // The world's game rules, as the game keeps them (Data.GameRules, a compound of strings): every rule with the value
    // the world starts with, and the ones the player changed in the More tab over those.
    std::map<std::string, std::string> rules = defaultGameRules();
    for (const auto& [rule, value] : settings.gameRules) rules[rule] = value;
    NbtTag gameRules = NbtTag::compound();
    for (const auto& [rule, value] : rules) gameRules.put(rule, NbtTag::ofString(value));

    // The data packs the world starts with (LevelData.DataPacks): the game's own data, then the chosen packs in order, and
    // nothing turned off. A world made without any pack carries the list with just "vanilla" in it, as the game writes it.
    std::vector<NbtTag> packIds{NbtTag::ofString("vanilla")};
    for (const std::string& id : settings.dataPacks) packIds.push_back(NbtTag::ofString(id));
    NbtTag dataPacks = NbtTag::compound();
    dataPacks.put("Enabled", NbtTag::ofList(std::move(packIds))).put("Disabled", NbtTag::ofList({}));

    NbtTag data = NbtTag::compound();
    data.put("version", NbtTag::ofInteger(Type::Int, 19133))
        .put("DataVersion", NbtTag::ofInteger(Type::Int, kCurrentDataVersion))
        .put("LevelName", NbtTag::ofString(javaTrim(settings.name)))
        .put("GameType", NbtTag::ofInteger(Type::Int, settings.type == NewWorldType::Debug      ? 3  // (the debug world is looked at in Spectator)
                                                      : settings.mode == NewWorldMode::Creative ? 1
                                                                                                : 0))
        .put("allowCommands", NbtTag::ofBool(settings.effectiveAllowCommands()))
        .put("LastPlayed", NbtTag::ofInteger(Type::Long, nowMillis))
        .put("difficulty_settings", std::move(difficulty))
        .put("GameRules", std::move(gameRules))
        .put("DataPacks", std::move(dataPacks))
        .put("Version", std::move(version))
        .put("WorldGenSettings", std::move(generation))
        .put("Falcon", std::move(falconNote));

    NbtTag root = NbtTag::compound();
    root.put("Data", std::move(data));
    return root;
}

std::optional<NewWorldSettings> readNewWorldSettings(const fs::path& worldDir) {
    std::ifstream in(worldDir / "level.dat", std::ios::binary);
    if (!in) return std::nullopt;
    const std::vector<unsigned char> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    const auto root = parseNbt(bytes);
    const NbtTag* data = root ? root->get("Data") : nullptr;
    if (data == nullptr) return std::nullopt;

    NewWorldSettings s;
    s.name = data->getString("LevelName");
    const NbtTag* difficulty = data->get("difficulty_settings");
    const bool hardcore = difficulty != nullptr && difficulty->getBool("hardcore");
    s.mode = hardcore ? NewWorldMode::Hardcore : data->getInt("GameType", 0) == 1 ? NewWorldMode::Creative : NewWorldMode::Survival;
    if (difficulty != nullptr) {
        const std::string name = difficulty->getString("difficulty");
        for (const NewWorldDifficulty d : {NewWorldDifficulty::Peaceful, NewWorldDifficulty::Easy, NewWorldDifficulty::Normal, NewWorldDifficulty::Hard}) {
            if (name == difficultyName(d)) s.difficulty = d;
        }
    }
    if (data->get("allowCommands") != nullptr) s.allowCommands = data->getBool("allowCommands");
    std::int64_t seed = data->getInt("RandomSeed", 0);
    if (const NbtTag* generation = data->get("WorldGenSettings")) {
        seed = generation->getInt("seed", seed);
        if (generation->get("generate_features") != nullptr) s.generateStructures = generation->getBool("generate_features");
        s.bonusChest = generation->getBool("bonus_chest");
    }
    s.seedText = std::to_string(seed);
    if (const NbtTag* own = data->get("Falcon")) {
        const std::string type = own->getString("world_type");
        for (const NewWorldType t : {NewWorldType::Default, NewWorldType::Superflat, NewWorldType::LargeBiomes, NewWorldType::Amplified,
                                     NewWorldType::SingleBiome, NewWorldType::Debug}) {
            if (type == typeName(t)) s.type = t;
        }
        s.flatSettings = own->getString("flat_settings");
        s.singleBiome = own->getString("biome");
    }
    if (const NbtTag* rules = data->get("GameRules"); rules != nullptr && rules->type == NbtTag::Type::Compound) {
        const std::map<std::string, std::string> defaults = defaultGameRules();
        for (const auto& [rule, value] : rules->fields) {
            const auto it = defaults.find(rule);
            if (value.type == NbtTag::Type::String && it != defaults.end() && it->second != value.text) s.gameRules[rule] = value.text;
        }
    }
    if (const NbtTag* packs = data->get("DataPacks")) {
        if (const NbtTag* enabled = packs->get("Enabled"); enabled != nullptr && enabled->type == NbtTag::Type::List) {
            for (const NbtTag& item : enabled->items) {
                if (item.type == NbtTag::Type::String && item.text != "vanilla") s.dataPacks.push_back(item.text);
            }
        }
    }
    return s;
}

bool createWorldFolder(const fs::path& savesDir, const std::string& folder, const NewWorldSettings& settings,
                       std::int64_t seed, std::int64_t nowMillis, std::string& error) {
    std::error_code ec;
    fs::create_directories(savesDir, ec);
    if (ec || !fs::is_directory(savesDir)) {
        error = "could not create the saves folder " + utf8FromPath(savesDir);
        return false;
    }
    const fs::path dir = savesDir / pathFromUtf8(folder);
    if (!fs::create_directory(dir, ec) || ec) {
        error = ec ? "could not create the world folder: " + ec.message() : "the world folder already exists";
        return false;  // an existing folder is never touched
    }

    const auto fail = [&](const char* what) {
        error = std::string("could not write ") + what;
        std::error_code ignored;
        fs::remove_all(dir, ignored);  // only the folder created just above
        return false;
    };
    const std::vector<unsigned char> levelDat = gzipStored(serializeNbt(buildLevelDat(settings, seed, nowMillis)));
    if (!writeFile(dir / "level.dat", levelDat)) return fail("level.dat");
    // session.lock holds writeUTF("☃") (the snowman), as the game writes it.
    if (!writeFile(dir / "session.lock", {0x00, 0x03, 0xE2, 0x98, 0x83})) return fail("session.lock");
    return true;
}

// Edit World's Save: LevelStorageAccess.renameLevel, which renames the world's folder when the name makes a different
// one and then writes the name itself into level.dat. A folder that name already wants is refused, as the game refuses it.
bool renameWorld(const fs::path& savesDir, const std::string& folder, const std::string& newName, std::string& newFolder,
                 std::string& error) {
    newFolder = folder;
    const std::string safe = sanitizeName(newName);
    if (safe != folder) {
        const fs::path target = safe.empty() ? savesDir : savesDir / pathFromUtf8(safe);
        std::error_code ec;
        if (fs::exists(target, ec)) {
            error = "the world folder " + safe + " is already there";
            return false;
        }
        fs::rename(savesDir / pathFromUtf8(folder), target, ec);
        if (ec) {
            error = "could not rename the world folder: " + ec.message();
            return false;
        }
        newFolder = safe;
    }

    // The name as typed, in level.dat's Data.LevelName (the folder stays as the file system made it).
    const fs::path levelDat = savesDir / pathFromUtf8(newFolder) / "level.dat";
    std::ifstream in(levelDat, std::ios::binary);
    if (!in) {
        error = "level.dat cannot be read";
        return false;
    }
    const std::vector<unsigned char> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    in.close();
    NbtTag root = parseNbt(bytes).value_or(NbtTag::compound());
    NbtTag* data = nullptr;
    for (auto& [key, value] : root.fields) {
        if (key == "Data") data = &value;
    }
    if (data == nullptr) {
        error = "level.dat has no Data";
        return false;
    }
    data->put("LevelName", NbtTag::ofString(newName));
    if (!writeFile(levelDat, gzipStored(serializeNbt(root)))) {
        error = "level.dat cannot be written";
        return false;
    }
    return true;
}

}  // namespace falcon
