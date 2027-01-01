// What the commands made and the world keeps: scoreboard objectives, teams, the player's tags and the boss bars (the game's
// data/scoreboard.dat and custom_boss_events). Falcon writes them as falcon_commands.json beside its save.

#include "falcon/game/game_session.hpp"
#include "falcon/game/snbt.hpp"
#include "falcon/util/log.hpp"

#include <nlohmann/json.hpp>

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <system_error>

namespace falcon {

namespace {

using json = nlohmann::json;

json textToJson(const StyledText& styled) {
    json out = json::array({""});
    for (const TextSpan& span : styled) {
        json part = {{"text", span.text}};
        if (span.hasColor) {
            char colour[8];
            std::snprintf(colour, sizeof colour, "#%06x", static_cast<unsigned>(span.rgb & 0xFFFFFFu));
            part["color"] = colour;
        }
        if (span.bold) part["bold"] = true;
        if (span.italic) part["italic"] = true;
        if (span.underlined) part["underlined"] = true;
        if (span.strikethrough) part["strikethrough"] = true;
        out.push_back(std::move(part));
    }
    return out;
}

}  // namespace

void GameSession::saveCommandData() const {
    json root = json::object();
    root["tags"] = tags_;
    for (const auto& [name, o] : objectives_) {
        root["objectives"][name] = {{"criteria", o.criteria}, {"display", o.display}, {"scores", o.scores}, {"enabled", o.enabled}, {"statSeen", o.statSeen}, {"names", o.names}, {"formats", o.formats}};
        if (o.format) root["objectives"][name]["format"] = *o.format;
    }
    root["sidebar"] = sidebarObjective_;
    for (const auto& [where, cells] : biomeEdits_) {
        const auto [dimension, cx, cz] = where;
        root["biomes"].push_back({{"dimension", dimension}, {"x", cx}, {"z", cz}, {"cells", cells}});
    }
    root["teamSidebars"] = teamSidebars_;
    root["postEffects"] = postEffectIds_;
    for (const auto& [dimension, x, z] : forcedChunks_) root["forced"].push_back({dimension, x, z});
    root["border"] = {{"x", border_.x}, {"z", border_.z}, {"from", border_.from}, {"to", border_.to},
                      {"start", border_.startTick}, {"end", border_.endTick}, {"damage", border_.damagePerBlock}, {"safeZone", border_.safeZone},
                      {"warningBlocks", border_.warningBlocks}, {"warningTime", border_.warningTime}};
    if (spawnSet_) root["spawn"] = {{"x", spawn_[0]}, {"y", spawn_[1]}, {"z", spawn_[2]}, {"personal", personalSpawn_}, {"yaw", spawnYaw_},
                                  {"dimension", spawnDimension_}, {"anchor", spawnAnchor_}, {"bed", spawnBed_}};
    for (const ScheduledFunction& entry : scheduled_) root["scheduled"].push_back({{"id", entry.id}, {"when", entry.when}});
    for (const auto& [id, tag] : storage_) root["storage"][id] = toSnbt(tag);
    for (const auto& [name, t] : teams_) {
        root["teams"][name] = {{"display", t.display},
                               {"color", t.color},
                               {"prefix", t.prefix},
                               {"suffix", t.suffix},
                               {"friendlyFire", t.friendlyFire},
                               {"seeFriendlyInvisibles", t.seeFriendlyInvisibles},
                               {"nametagVisibility", t.nametagVisibility},
                               {"deathMessageVisibility", t.deathMessageVisibility},
                               {"collisionRule", t.collisionRule},
                               {"members", t.members}};
    }
    for (const auto& [id, bar] : customBossBars_) {
        root["bossbars"][id] = {{"name", textToJson(bar.name)},       {"value", bar.value},     {"max", bar.max},
                                {"color", static_cast<int>(bar.color)}, {"style", static_cast<int>(bar.style)},
                                {"visible", bar.visible},             {"forPlayer", bar.forPlayer}};
    }
    const std::filesystem::path file = savePath_.parent_path() / "falcon_commands.json";
    std::filesystem::path partial = file;
    partial += ".tmp";
    {
        std::ofstream out(partial, std::ios::binary | std::ios::trunc);
        out << root.dump(1);
        if (!out) {
            falcon::log::line("could not write the command data\n");
            return;
        }
    }
    std::error_code error;
    std::filesystem::rename(partial, file, error);
    if (error) falcon::log::line("could not write the command data: %s\n", error.message().c_str());
}

void GameSession::loadCommandData() {
    std::ifstream in(savePath_.parent_path() / "falcon_commands.json", std::ios::binary);
    if (!in) return;
    const json root = json::parse(in, nullptr, /*allow_exceptions=*/false);
    if (!root.is_object()) return;
    try {  // (a file edited by hand may hold the wrong kind of value anywhere)
        tags_ = root.value("tags", std::set<std::string>());
        for (const json& v : root.value("biomes", json::array())) {
            biomeEdits_[{v.value("dimension", 0), v.value("x", 0), v.value("z", 0)}] = v.value("cells", std::map<int, std::string>());
        }
        for (const json& v : root.value("forced", json::array())) {
            if (v.is_array() && v.size() == 3) forcedChunks_.insert({v[0].get<int>(), v[1].get<int>(), v[2].get<int>()});
        }
        applyForcedChunks();
        postEffectIds_ = root.value("postEffects", std::vector<std::string>());
        const json objectives = root.value("objectives", json::object());
        for (const auto& [name, v] : objectives.items()) {
            Objective& o = objectives_[name];
            o.criteria = v.value("criteria", std::string("dummy"));
            o.display = v.value("display", name);
            o.scores = v.value("scores", std::map<std::string, int>());
            o.enabled = v.value("enabled", std::set<std::string>());
            o.statSeen = v.value("statSeen", std::int64_t{-1});
            o.names = v.value("names", std::map<std::string, std::string>());
            o.formats = v.value("formats", std::map<std::string, std::string>());
            if (v.contains("format") && v["format"].is_string()) o.format = v["format"].get<std::string>();
        }
        sidebarObjective_ = root.value("sidebar", std::string());
        teamSidebars_ = root.value("teamSidebars", std::map<std::string, std::string>());
        if (const auto border = root.find("border"); border != root.end()) {
            border_.x = border->value("x", 0.0);
            border_.z = border->value("z", 0.0);
            border_.from = border->value("from", border_.from);
            border_.to = border->value("to", border_.to);
            border_.startTick = border->value("start", 0LL);  // (game ticks, as the world's own clock counts them)
            border_.endTick = border->value("end", 0LL);
            border_.damagePerBlock = border->value("damage", border_.damagePerBlock);
            border_.safeZone = border->value("safeZone", border_.safeZone);
            border_.warningBlocks = border->value("warningBlocks", border_.warningBlocks);
            border_.warningTime = border->value("warningTime", border_.warningTime);
        }
        if (const auto spawn = root.find("spawn"); spawn != root.end()) {
            spawn_ = {spawn->value("x", spawn_[0]), spawn->value("y", spawn_[1]), spawn->value("z", spawn_[2])};
            personalSpawn_ = spawn->value("personal", false);
            spawnYaw_ = spawn->value("yaw", 0.0f);
            spawnDimension_ = std::clamp(spawn->value("dimension", 0), 0, 2);
            spawnSet_ = true;
            spawnAnchor_ = spawn->value("anchor", false);
            spawnBed_ = spawn->value("bed", false);
            if (!personalSpawn_) worldSpawn_ = spawn_;
        }
        for (const json& v : root.value("scheduled", json::array())) scheduled_.push_back({v.value("id", std::string()), v.value("when", 0LL)});
        const json storage = root.value("storage", json::object());
        for (const auto& [id, v] : storage.items()) {
            if (const std::optional<NbtTag> tag = parseSnbt(v.get<std::string>())) storage_[id] = *tag;
        }
        const json teams = root.value("teams", json::object());
        for (const auto& [name, v] : teams.items()) {
            Team& t = teams_[name];
            t.display = v.value("display", name);
            t.color = v.value("color", std::string());
            t.prefix = v.value("prefix", std::string());
            t.suffix = v.value("suffix", std::string());
            t.friendlyFire = v.value("friendlyFire", true);
            t.seeFriendlyInvisibles = v.value("seeFriendlyInvisibles", true);
            t.nametagVisibility = v.value("nametagVisibility", std::string("always"));
            t.deathMessageVisibility = v.value("deathMessageVisibility", std::string("always"));
            t.collisionRule = v.value("collisionRule", std::string("always"));
            t.members = v.value("members", std::set<std::string>());
        }
        const json bossbars = root.value("bossbars", json::object());
        for (const auto& [id, v] : bossbars.items()) {
            CustomBossBar& bar = customBossBars_[id];
            bar.name = parseChatComponent(v.value("name", json()));
            bar.value = v.value("value", 0);
            bar.max = std::max(1, v.value("max", 100));
            bar.color = static_cast<BossBarColor>(v.value("color", static_cast<int>(BossBarColor::White)));
            bar.style = static_cast<BossBarStyle>(v.value("style", static_cast<int>(BossBarStyle::Progress)));
            bar.visible = v.value("visible", true);
            bar.forPlayer = v.value("forPlayer", false);
            if (bar.visible && bar.forPlayer) showBossBar(id, bar);
        }
    } catch (const json::exception& e) {
        falcon::log::line("the command data is damaged: %s\n", e.what());
    }
}

void GameSession::showBossBar(const std::string& id, const CustomBossBar& bar) {
    if (!bar.visible || !bar.forPlayer) {
        overlays().bossBars().remove(id);
        return;
    }
    BossBar drawn;
    drawn.id = id;
    drawn.name = bar.name;
    drawn.progress = std::clamp(static_cast<float>(bar.value) / static_cast<float>(bar.max), 0.0f, 1.0f);
    drawn.color = bar.color;
    drawn.style = bar.style;
    overlays().bossBars().add(std::move(drawn));
}

}  // namespace falcon
