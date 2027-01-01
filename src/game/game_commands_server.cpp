// The commands a singleplayer world answers about itself rather than about its blocks: /version, /kick, /publish, /unpublish, /debug and /forceload.

#include "command_runner.hpp"

#include <algorithm>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <fstream>

namespace falcon {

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
