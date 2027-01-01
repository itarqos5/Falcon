// The commands a singleplayer world answers about itself rather than about its blocks: /version, /kick, /publish, /unpublish, /debug and /forceload.

#include "command_runner.hpp"

#include "falcon/platform/http.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <fstream>

namespace falcon {

namespace {

// "01234567-89ab-..." (dashes optional) as the int array NBT keeps a UUID in; empty when it is not 32 hex digits.
std::string uuidInts(std::string id) {
    id.erase(std::remove(id.begin(), id.end(), '-'), id.end());
    if (id.size() != 32 || id.find_first_not_of("0123456789abcdefABCDEF") != std::string::npos) return {};
    std::string out = "[I;";
    for (int i = 0; i < 4; ++i) {
        const auto part = static_cast<std::uint32_t>(std::stoul(id.substr(static_cast<std::size_t>(i) * 8, 8), nullptr, 16));
        out += (i > 0 ? "," : "") + std::to_string(static_cast<std::int32_t>(part));
    }
    return out + "]";
}

// ResolvableProfile as SNBT. Strings here come from Mojang's servers: quotes and backslashes are escaped all the same.
std::string quoted(const std::string& s) {
    std::string out = "\"";
    for (const char c : s) {
        if (c == '"' || c == '\\') out += '\\';
        out += c;
    }
    return out + "\"";
}

// What /fetchprofile answers with: the message with its four clickable parts.
std::string profileAnswer(const std::string& line, const std::string& profile, const std::array<std::string, 4>& labels) {
    const std::string head = "{player:" + profile + ",hat:true}";
    const std::array<std::pair<const char*, std::string>, 4> clicks = {{{"copy_to_clipboard", profile},
                                                                       {"run_command", "/give @s minecraft:player_head[profile=" + profile + "]"},
                                                                       {"run_command", "/summon minecraft:mannequin ~ ~ ~ {profile:" + profile + "}"},
                                                                       {"copy_to_clipboard", head}}};
    nlohmann::json out = nlohmann::json::array({line});
    for (std::size_t i = 0; i < clicks.size(); ++i) {
        const auto& [action, value] = clicks[i];
        out.push_back(" ");
        out.push_back({{"text", "[" + labels[i] + "]"}, {"color", "green"}, {"click_event", {{"action", action}, {std::string(action) == "run_command" ? "command" : "value", value}}}});
    }
    return out.dump();
}

}  // namespace

// FetchProfileCommand: an account's public profile, by name or id, asked of Mojang's servers without waiting for them here.
void CommandRunner::fetchProfileCommand() {
    const std::array<std::string, 4> labels = {tr("commands.fetchprofile.copy_component"), tr("commands.fetchprofile.give_item"),
                                               tr("commands.fetchprofile.summon_mannequin"), tr("commands.fetchprofile.copy_text", {"Head"})};
    const bool byName = has("name"), byEntity = has("entity");
    std::string asked, kind;
    if (byEntity) {
        const std::vector<Target> picked = targets(arg("entity"));
        if (picked.empty()) return;
        if (!picked.front().player) return fail(tr("commands.fetchprofile.no_profile", {picked.front().name}));
        kind = "entity";
        asked = s.services_.playerName;
    } else {
        kind = byName ? "name" : "id";
        asked = arg(kind);
    }
    const std::string success = tr("commands.fetchprofile." + kind + ".success", {asked, ""});
    const std::string failure = tr("commands.fetchprofile." + (byEntity ? "name" : kind) + ".failure", {asked});
    const std::string uuid = byEntity ? s.services_.playerUuid : byName ? std::string() : asked;
    const bool nameOk = !asked.empty() && asked.size() <= 16 && std::all_of(asked.begin(), asked.end(), [](unsigned char c) { return std::isalnum(c) != 0 || c == '_'; });
    if (byName && !nameOk) return fail(failure);
    s.lookups_.push_back(std::async(std::launch::async, [asked, uuid, byName, byEntity, success, failure, labels]() -> std::pair<bool, std::string> {
        std::string id = uuid;
        if (byName || (byEntity && id.empty())) {
            const HttpAnswer answer = httpsRequest("GET", "api.mojang.com", "/users/profiles/minecraft/" + asked);
            const nlohmann::json j = nlohmann::json::parse(answer.body, nullptr, false);
            if (answer.status != 200 || !j.is_object()) return {false, failure};
            id = j.value("id", std::string());
        }
        id.erase(std::remove(id.begin(), id.end(), '-'), id.end());
        if (uuidInts(id).empty()) return {false, failure};
        const HttpAnswer answer = httpsRequest("GET", "sessionserver.mojang.com", "/session/minecraft/profile/" + id + "?unsigned=false");
        const nlohmann::json j = nlohmann::json::parse(answer.body, nullptr, false);
        if (answer.status != 200 || !j.is_object()) return {false, failure};
        std::string profile = "{id:" + uuidInts(id) + ",name:" + quoted(j.value("name", std::string())) + ",properties:[";
        bool first = true;
        for (const nlohmann::json& p : j.value("properties", nlohmann::json::array())) {
            if (!p.is_object()) continue;
            profile += std::string(first ? "" : ",") + "{name:" + quoted(p.value("name", std::string())) + ",value:" + quoted(p.value("value", std::string()));
            if (p.contains("signature")) profile += ",signature:" + quoted(p.value("signature", std::string()));
            profile += "}";
            first = false;
        }
        return {true, profileAnswer(success, profile + "]}", labels)};
    }));
}

void GameSession::finishLookups() {
    for (std::size_t i = 0; i < lookups_.size();) {
        if (lookups_[i].wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
            ++i;
            continue;
        }
        const auto [found, text] = lookups_[i].get();
        if (found) addChatComponent(text);
        else addChatMessage(std::string(kSection) + "c" + text);
        lookups_.erase(lookups_.begin() + static_cast<std::ptrdiff_t>(i));
    }
}

// PostEffectCommand: the player's post effects, by the ids of assets/<ns>/post_effect.
void CommandRunner::postEffectCommand() {
    if (!picksPlayer(arg(has("list") ? "target" : "targets"))) return;
    const std::string name = s.services_.playerName;
    std::vector<std::string>& on = s.postEffectIds_;
    if (has("list")) {
        if (on.empty()) return say(tr("commands.posteffect.list.empty", {name}));
        std::string names;
        for (const std::string& id : on) names += (names.empty() ? "" : ", ") + id;
        result = static_cast<int>(on.size());
        return say(tr("commands.posteffect.list.success", {name, std::to_string(on.size()), names}));
    }
    if (has("clear")) {
        if (on.empty()) return fail(tr("commands.posteffect.clear.failed"));
        on.clear();
        return say(tr("commands.posteffect.clear.success.single", {name}));
    }
    std::string id = arg("posteffect");
    if (id.find(':') == std::string::npos) id = "minecraft:" + id;
    const auto found = std::find(on.begin(), on.end(), id);
    const bool add = has("add");
    if (add == (found != on.end())) return fail(tr(add ? "commands.posteffect.add.failed" : "commands.posteffect.remove.failed"));
    if (add) on.push_back(id);
    else on.erase(found);
    say(tr(std::string("commands.posteffect.") + (add ? "add" : "remove") + ".success.single", {id, name}));
}

// WaypointCommand: who transmits a waypoint (the player, and mobs given the attribute), and how theirs look.
void CommandRunner::waypointCommand() {
    static constexpr const char* kDimensions[3] = {"minecraft:overworld", "minecraft:the_nether", "minecraft:the_end"};
    const std::string where = kDimensions[s.dimension_];
    if (has("list")) {
        std::vector<std::pair<std::string, std::optional<std::uint32_t>>> found;
        if (s.waypointRange_ > 0.0) found.emplace_back(s.services_.playerName, s.waypointColor_);
        if (s.mobSim_ != nullptr) {
            for (const Target& t : targets("@e", false)) {
                const Mob* m = t.player ? nullptr : s.mobSim_->find(t.mobId);
                if (m != nullptr && m->waypointRange > 0.0) found.emplace_back(t.name, m->waypointColor);
            }
        }
        if (found.empty()) return say(tr("commands.waypoint.list.empty", {where}));
        std::string names;
        for (const auto& [name, colour] : found) names += (names.empty() ? "" : ", ") + name;
        result = static_cast<int>(found.size());
        return say(tr("commands.waypoint.list.success", {std::to_string(found.size()), where, names}));
    }
    const std::vector<Target> picked = targets(arg("waypoint"));
    if (picked.empty()) return;
    std::optional<std::uint32_t>* colour = &s.waypointColor_;
    std::string* style = &s.waypointStyle_;
    if (!picked.front().player) {
        Mob* m = s.mobSim_ != nullptr ? s.mobSim_->find(picked.front().mobId) : nullptr;
        if (m == nullptr) return;
        colour = &m->waypointColor;
        style = &m->waypointStyle;
    }
    if (has("style")) {
        *style = has("set") ? arg("style") : std::string();
        return say(tr("commands.waypoint.modify.style"));
    }
    if (has("reset")) {
        colour->reset();
        return say(tr("commands.waypoint.modify.color.reset"));
    }
    const std::string text = arg("color");
    if (has("hex")) {
        if (text.empty() || text.size() > 6 || text.find_first_not_of("0123456789abcdefABCDEF") != std::string::npos) return fail(tr("argument.hexcolor.invalid", {text}));
        *colour = static_cast<std::uint32_t>(std::stoul(text, nullptr, 16));
    } else {
        static constexpr std::pair<const char*, std::uint32_t> kTeam[16] = {
            {"black", 0x000000}, {"dark_blue", 0x0000AA}, {"dark_green", 0x00AA00}, {"dark_aqua", 0x00AAAA}, {"dark_red", 0xAA0000}, {"dark_purple", 0xAA00AA},
            {"gold", 0xFFAA00}, {"gray", 0xAAAAAA}, {"dark_gray", 0x555555}, {"blue", 0x5555FF}, {"green", 0x55FF55}, {"aqua", 0x55FFFF}, {"red", 0xFF5555},
            {"light_purple", 0xFF55FF}, {"yellow", 0xFFFF55}, {"white", 0xFFFFFF}};
        for (const auto& [name, rgb] : kTeam) {
            if (text == name) *colour = rgb;
        }
    }
    say(tr("commands.waypoint.modify.color", {text}));
}

// VersionCommand.dumpVersion: the values of the 26.3 version.json.
void CommandRunner::versionCommand() {
    s.addChatMessage(tr("commands.version.header"));
    const auto line = [this](const char* key, const std::string& value) { s.addChatMessage(tr(std::string("commands.version.") + key, {value})); };
    line("id", "26.3");
    line("name", "26.3");
    line("data", "5023");
    line("series", "main");
    s.addChatMessage(tr("commands.version.protocol", {"777", "0x309"}));
    line("build_time", "Tue Sep 15 11:20:48 UTC 2026");
    line("pack.resource", "97.1");
    line("pack.data", "121.0");
    s.addChatMessage(tr("commands.version.stable.yes"));
}

// DebugCommand: the tick counter, and the trace of a function (GameSession::runFunction writes it).
void CommandRunner::debugCommand() {
    const auto now = std::chrono::steady_clock::now();
    if (has("start")) {
        if (s.profileStartTick_ >= 0) return fail(tr("commands.debug.alreadyRunning"));
        s.profileStartTick_ = s.gameTime_;
        s.profileStart_ = now;
        return say(tr("commands.debug.started"));
    }
    if (has("stop")) {
        if (s.profileStartTick_ < 0) return fail(tr("commands.debug.notRunning"));
        const double seconds = std::chrono::duration<double>(now - s.profileStart_).count();
        const long long ticks = s.gameTime_ - s.profileStartTick_;
        s.profileStartTick_ = -1;
        const double tps = seconds > 0.0 ? static_cast<double>(ticks) / seconds : 0.0;
        result = static_cast<int>(tps);
        const auto twoPlaces = [](double v) {
            char text[32];
            std::snprintf(text, sizeof text, "%.2f", v);
            return std::string(text);
        };
        return say(tr("commands.debug.stopped", {twoPlaces(seconds), std::to_string(ticks), twoPlaces(tps)}));
    }
    // debug function <name>
    if (s.trace_ != nullptr) return fail(tr("commands.debug.function.noRecursion"));
    std::string name = arg("name");
    const bool tagged = !name.empty() && name[0] == '#';
    if (tagged) name.erase(0, 1);
    if (name.find(':') == std::string::npos) name = "minecraft:" + name;
    const std::vector<std::string> ids = tagged ? s.functionTag(name) : std::vector<std::string>{name};

    char stamp[32];
    const std::time_t seconds = std::time(nullptr);
    std::strftime(stamp, sizeof stamp, "%Y-%m-%d_%H.%M.%S", std::localtime(&seconds));
    const std::string file = std::string("debug-trace-") + stamp + ".txt";
    std::error_code ignored;
    std::filesystem::create_directories(s.services_.gameDir / "debug", ignored);
    std::ofstream out(s.services_.gameDir / "debug" / file);
    if (!out) return fail(tr("commands.debug.function.traceFailed"));
    s.trace_ = &out;
    int commands = 0, functions = 0;
    for (const std::string& id : ids) {
        const FunctionRun ran = s.runFunction(id, nullptr, selfIsPlayer, selfMob, origin);
        if (!ran.ran) {
            fail(tr(ran.error.empty() ? "arguments.function.unknown" : ran.error, {id, ran.argument}));
            continue;
        }
        commands += ran.commands;
        ++functions;
    }
    s.trace_ = nullptr;
    if (functions == 0) return;
    result = commands;
    if (functions == 1) return say(tr("commands.debug.function.success.single", {std::to_string(commands), name, file}));
    say(tr("commands.debug.function.success.multiple", {std::to_string(commands), std::to_string(functions), file}));
}

// ForceLoadCommand: chunks that stay loaded, and so keep ticking, however far the player goes.
void CommandRunner::forceloadCommand() {
    static constexpr const char* kDimensions[3] = {"minecraft:overworld", "minecraft:the_nether", "minecraft:the_end"};
    const int dimension = s.dimension_;
    const std::string where = kDimensions[dimension];
    const auto chunkText = [](int x, int z) { return "[" + std::to_string(x) + ", " + std::to_string(z) + "]"; };
    const auto column = [this](const std::string& name) {  // two block coordinates, each absolute or from here
        const std::string text = arg(name);
        const std::size_t space = text.find(' ');
        const auto one = [](const std::string& w, double base) {
            return !w.empty() && w[0] == '~' ? base + (w.size() > 1 ? std::atof(w.c_str() + 1) : 0.0) : std::atof(w.c_str());
        };
        return std::pair<double, double>{one(text.substr(0, space), origin.x), one(space == std::string::npos ? "~" : text.substr(space + 1), origin.z)};
    };

    if (has("query")) {
        if (find("pos") != nullptr) {
            const auto [x, z] = column("pos");
            const int cx = static_cast<int>(std::floor(x)) >> 4, cz = static_cast<int>(std::floor(z)) >> 4;
            if (s.forcedChunks_.count({dimension, cx, cz}) == 0) return fail(tr("commands.forceload.query.failure", {chunkText(cx, cz), where}));
            result = 1;
            return say(tr("commands.forceload.query.success", {chunkText(cx, cz), where}));
        }
        std::string list;
        int count = 0;
        for (const auto& [d, x, z] : s.forcedChunks_) {
            if (d != dimension) continue;
            list += (count++ > 0 ? ", " : "") + chunkText(x, z);
        }
        if (count == 0) return fail(tr("commands.forceload.added.none", {where}));
        result = count;
        if (count == 1) return say(tr("commands.forceload.list.single", {where, list}));
        return say(tr("commands.forceload.list.multiple", {std::to_string(count), where, list}));
    }
    if (has("all")) {
        for (auto it = s.forcedChunks_.begin(); it != s.forcedChunks_.end();) it = std::get<0>(*it) == dimension ? s.forcedChunks_.erase(it) : std::next(it);
        s.applyForcedChunks();
        return say(tr("commands.forceload.removed.all", {where}));
    }
    const bool add = has("add");
    const auto from = column("from");
    const auto to = find("to") != nullptr ? column("to") : from;
    const double minX = std::min(from.first, to.first), maxX = std::max(from.first, to.first);
    const double minZ = std::min(from.second, to.second), maxZ = std::max(from.second, to.second);
    if (minX < -30000000.0 || minZ < -30000000.0 || maxX >= 30000000.0 || maxZ >= 30000000.0) return fail(tr("argument.pos.outofworld"));
    const int x0 = static_cast<int>(std::floor(minX)) >> 4, x1 = static_cast<int>(std::floor(maxX)) >> 4;
    const int z0 = static_cast<int>(std::floor(minZ)) >> 4, z1 = static_cast<int>(std::floor(maxZ)) >> 4;
    const long long asked = (x1 - x0 + 1LL) * (z1 - z0 + 1LL);
    if (asked > 256) return fail(tr("commands.forceload.toobig", {"256", std::to_string(asked)}));
    std::vector<std::pair<int, int>> changed;
    for (int x = x0; x <= x1; ++x) {
        for (int z = z0; z <= z1; ++z) {
            if (add ? s.forcedChunks_.insert({dimension, x, z}).second : s.forcedChunks_.erase({dimension, x, z}) > 0) changed.emplace_back(x, z);
        }
    }
    if (changed.empty()) return fail(tr(add ? "commands.forceload.added.failure" : "commands.forceload.removed.failure"));
    s.applyForcedChunks();
    result = static_cast<int>(changed.size());
    const std::string verb = add ? "commands.forceload.added." : "commands.forceload.removed.";
    if (changed.size() == 1) return say(tr(verb + "single", {chunkText(changed[0].first, changed[0].second), where}));
    say(tr(verb + "multiple", {std::to_string(changed.size()), where, chunkText(x0, z0), chunkText(x1, z1)}));
}

}  // namespace falcon
