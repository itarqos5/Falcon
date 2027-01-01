// Functions (data/<namespace>/function/*.mcfunction) and function tags: /function and /return (FunctionCommand, ReturnCommand,
// CommandFunction and its macros).

#include "command_runner.hpp"

#include "falcon/game/snbt.hpp"
#include "falcon/world/data_packs.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstdint>
#include <fstream>

namespace falcon {

namespace {

// How deep functions may call each other: each level is a level of this program's own stack.
constexpr int kMaxFunctionDepth = 128;

std::filesystem::path dataFile(const std::filesystem::path& root, const std::string& id, const char* folder, const char* extension) {
    const std::size_t colon = id.find(':');
    const std::string space = colon == std::string::npos ? "minecraft" : id.substr(0, colon);
    const std::string path = colon == std::string::npos ? id : id.substr(colon + 1);
    // An id names a file below the namespace's folder and nothing above it.
    if (space.find("..") != std::string::npos || path.find("..") != std::string::npos || space.find('/') != std::string::npos) return {};
    return root / "data" / space / folder / (path + extension);
}

std::string trimmed(const std::string& s) {
    const std::size_t from = s.find_first_not_of(" \t\r");
    if (from == std::string::npos) return std::string();
    return s.substr(from, s.find_last_not_of(" \t\r") - from + 1);
}

// What a macro argument is written as (MacroFunction.stringify): a string as it is, a number without its type letter.
std::string macroText(const NbtTag& tag) {
    if (tag.type == NbtTag::Type::String) return tag.text;
    std::string out = toSnbt(tag);
    if (tag.isNumber() && !out.empty() && std::isalpha(static_cast<unsigned char>(out.back())) != 0) out.pop_back();
    return out;
}

}  // namespace

// The commands of one function, comments dropped and lines ending in a backslash joined; null when there is no such function.
const std::vector<std::string>* GameSession::functionLines(const std::string& id) {
    if (const auto found = functionCache_.find(id); found != functionCache_.end()) return &found->second;
    const std::filesystem::path file = dataFile(dataRoot_, id, "function", ".mcfunction");
    std::ifstream in(file, std::ios::binary);
    if (file.empty() || !in) return nullptr;
    std::vector<std::string> lines;
    std::string line, pending;
    while (std::getline(in, line)) {
        std::string text = trimmed(line);
        if (!text.empty() && text.back() == '\\') {
            text.pop_back();
            pending += text;
            continue;
        }
        text = pending + text;
        pending.clear();
        if (!text.empty() && text[0] != '#') lines.push_back(std::move(text));
    }
    return &functionCache_.emplace(id, std::move(lines)).first->second;
}

// The functions a tag lists (and the tags it takes in), in order.
std::vector<std::string> GameSession::functionTag(const std::string& tag, int depth) const {
    std::vector<std::string> out;
    const std::filesystem::path file = dataFile(dataRoot_, tag, "tags/function", ".json");
    std::ifstream in(file, std::ios::binary);
    if (depth > 8 || file.empty() || !in) return out;
    const nlohmann::json doc = nlohmann::json::parse(in, nullptr, false);
    if (!doc.is_object() || !doc.contains("values") || !doc["values"].is_array()) return out;
    for (const nlohmann::json& value : doc["values"]) {
        std::string id;
        if (value.is_string()) id = value.get<std::string>();
        else if (value.is_object() && value.contains("id") && value["id"].is_string()) id = value["id"].get<std::string>();
        if (id.empty()) continue;
        if (id[0] == '#') {
            for (std::string& inner : functionTag(id.substr(1), depth + 1)) out.push_back(std::move(inner));
        } else {
            out.push_back(id);
        }
    }
    return out;
}

FunctionRun GameSession::runFunction(const std::string& id, const NbtTag* arguments, bool selfIsPlayer, int selfMob, const CommandOrigin& origin) {
    FunctionRun out;
    const std::vector<std::string>* found = functionLines(id);
    if (found == nullptr) {
        out.error = "arguments.function.unknown";
        return out;
    }
    if (functionDepth_ >= kMaxFunctionDepth) return out;
    const std::vector<std::string> lines = *found;  // (a /reload inside it drops the cache)
    // Macro lines are filled in first: a function that cannot be instantiated runs none of its commands.
    std::vector<std::string> commands;
    for (const std::string& line : lines) {
        if (line[0] != '$') {
            commands.push_back(line);
            continue;
        }
        if (arguments == nullptr) {
            out.error = "commands.function.error.missing_arguments";
            return out;
        }
        std::string made;
        for (std::size_t i = 1; i < line.size(); ++i) {
            const std::size_t close = line.compare(i, 2, "$(") == 0 ? line.find(')', i) : std::string::npos;
            if (close == std::string::npos) {
                made += line[i];
                continue;
            }
            const std::string name = line.substr(i + 2, close - i - 2);
            const NbtTag* value = arguments->get(name);
            if (value == nullptr) {
                out.error = "commands.function.error.missing_argument";
                out.argument = name;
                return out;
            }
            made += macroText(*value);
            i = close;
        }
        commands.push_back(std::move(made));
    }
    // max_command_sequence_length bounds everything one call from outside sets off.
    if (functionDepth_ == 0) commandsInFunction_ = 0;
    const long long limit = std::atoll(gameRuleValue("max_command_sequence_length").c_str());
    ++functionDepth_;
    ++quietCommands_;  // (a function's commands give no feedback)
    out.ran = true;
    // DebugCommand.Tracer: "[F] id size=n", then each command with its result, indented by how deep it ran.
    const std::string indent(static_cast<std::size_t>(functionDepth_) * 4, ' ');
    if (trace_ != nullptr) *trace_ << indent << "[F] " << id << " size=" << commands.size() << '\n';
    for (const std::string& command : commands) {
        if (commandsInFunction_ >= limit) break;
        ++commandsInFunction_;
        ++out.commands;
        if (trace_ != nullptr) *trace_ << indent << "[C] " << command << '\n';
        const std::optional<int> value = runCommandAs(command, selfIsPlayer, selfMob, origin, 0);
        if (trace_ != nullptr && value) *trace_ << indent << "[R = " << *value << "] " << command << '\n';
        if (functionReturn_) {
            out.returned = *functionReturn_;
            out.hasReturn = true;
            functionReturn_.reset();
            break;
        }
    }
    --quietCommands_;
    --functionDepth_;
    return out;
}

// ServerFunctionManager.tick and TimerQueue.tick: #minecraft:load once, #minecraft:tick every tick, then what /schedule left due.
void GameSession::tickFunctions() {
    updateObjectives();
    tickBorder();
    finishLookups();
    const CommandOrigin spawn{spawn_[0], spawn_[1], spawn_[2], 0.0f, 0.0f};
    // The server runs these, not a player: there is no @s.
    const auto run = [&](const std::string& id) { runFunction(id, nullptr, false, 0, spawn); };
    if (!loadFunctionsRan_) {
        loadFunctionsRan_ = true;
        for (const std::string& id : functionTag("minecraft:load")) run(id);
        tickFunctionIds_ = functionTag("minecraft:tick");
    }
    for (const std::string& id : tickFunctionIds_) run(id);
    std::vector<ScheduledFunction> due;
    for (std::size_t i = 0; i < scheduled_.size();) {
        if (scheduled_[i].when > gameTime_) {
            ++i;
            continue;
        }
        due.push_back(std::move(scheduled_[i]));
        scheduled_.erase(scheduled_.begin() + static_cast<std::ptrdiff_t>(i));
    }
    for (const ScheduledFunction& entry : due) {
        if (entry.id.empty()) continue;
        if (entry.id[0] != '#') {
            run(entry.id);
            continue;
        }
        for (const std::string& id : functionTag(entry.id.substr(1))) run(id);
    }
}

// schedule function <function> <time> [append|replace] | schedule clear <id> (ScheduleCommand).
void CommandRunner::scheduleCommand() {
    std::string name = arg("function");
    const bool tagged = !name.empty() && name[0] == '#';
    if (tagged) name.erase(0, 1);
    if (name.find(':') == std::string::npos) name = "minecraft:" + name;
    const std::string id = (tagged ? "#" : "") + name;
    const auto drop = [&] {
        const std::size_t before = s.scheduled_.size();
        s.scheduled_.erase(std::remove_if(s.scheduled_.begin(), s.scheduled_.end(), [&](const GameSession::ScheduledFunction& entry) { return entry.id == id; }),
                           s.scheduled_.end());
        return static_cast<int>(before - s.scheduled_.size());
    };
    if (has("clear")) {
        const int removed = drop();
        if (removed == 0) return fail(tr("commands.schedule.cleared.failure", {id}));
        result = removed;
        return say(tr("commands.schedule.cleared.success", {std::to_string(removed), id}));
    }
    const auto time = daycycle::parseTime(arg("time"));
    if (!time) return fail("Invalid time '" + arg("time") + "'");
    if (*time == 0) return fail(tr("commands.schedule.same_tick"));
    if (tagged ? s.functionTag(name).empty() : s.functionLines(name) == nullptr) {
        return fail(tr(tagged ? "arguments.function.tag.unknown" : "arguments.function.unknown", {name}));
    }
    if (!has("append")) drop();
    const long long when = s.gameTime_ + static_cast<long long>(*time);
    s.scheduled_.push_back({id, when});
    result = static_cast<int>(when % 2147483647LL);
    say(tr(tagged ? "commands.schedule.created.tag" : "commands.schedule.created.function", {name, std::to_string(*time), std::to_string(when)}));
}

// reload: the functions and tags are read again and #minecraft:load runs again (the rest of the data is read when the world opens).
void CommandRunner::reloadCommand() {
    say(tr("commands.reload.success"));
    s.functionCache_.clear();
    s.registryNames_.erase("minecraft:function");
    s.loadFunctionsRan_ = false;
}

// datapack list [available|enabled]: the packs this world has on, and those it could have. Turning one on or off needs the world reopened.
void CommandRunner::datapackCommand() {
    if (!has("list")) return fail("Falcon changes data packs when a world is opened: use Edit World or Create New World");
    const std::vector<DataPack> all = findDataPacks(s.services_.gameDir, s.savePath_.parent_path());
    std::vector<std::string> on, off;
    for (const DataPack& pack : all) {
        const bool enabled = pack.builtin || std::find(s.info_.dataPacks.begin(), s.info_.dataPacks.end(), pack.id) != s.info_.dataPacks.end();
        (enabled ? on : off).push_back("[" + pack.id + "]");
    }
    const auto report = [&](const std::vector<std::string>& packs, const std::string& key) {
        if (packs.empty()) return say(tr(key + ".none"));
        std::string list;
        for (const std::string& pack : packs) list += (list.empty() ? "" : ", ") + pack;
        say(tr(key + ".success", {std::to_string(packs.size()), list}));
    };
    if (!has("available")) report(on, "commands.datapack.list.enabled");
    if (!has("enabled")) report(off, "commands.datapack.list.available");
}

// The biomes an argument names: itself, or what the tag "#namespace:path" lists (ResourceOrTagArgument).
std::set<std::string> CommandRunner::biomesNamed(const std::string& text, int depth) const {
    if (text.empty() || text[0] != '#') return {"minecraft:" + stripNamespace(text)};
    std::set<std::string> out;
    const std::filesystem::path file = dataFile(s.dataRoot_, text.substr(1), "tags/worldgen/biome", ".json");
    std::ifstream in(file, std::ios::binary);
    if (depth > 8 || file.empty() || !in) return out;
    const nlohmann::json doc = nlohmann::json::parse(in, nullptr, false);
    if (!doc.is_object() || !doc.contains("values") || !doc["values"].is_array()) return out;
    for (const nlohmann::json& value : doc["values"]) {
        std::string id;
        if (value.is_string()) id = value.get<std::string>();
        else if (value.is_object() && value.contains("id") && value["id"].is_string()) id = value["id"].get<std::string>();
        if (!id.empty()) out.merge(biomesNamed(id, depth + 1));
    }
    return out;
}

// function <name> [<arguments> | with entity|block|storage <source> [<path>]]
void CommandRunner::functionCommand() {
    std::string name = arg("name");
    const bool tagged = !name.empty() && name[0] == '#';
    if (tagged) name.erase(0, 1);
    if (name.find(':') == std::string::npos) name = "minecraft:" + name;
    const std::vector<std::string> ids = tagged ? s.functionTag(name) : std::vector<std::string>{name};
    if (ids.empty()) return fail(tr("arguments.function.tag.unknown", {name}));

    std::optional<NbtTag> arguments;
    if (find("arguments") != nullptr) {
        arguments = parseSnbt(arg("arguments"));
        if (!arguments || arguments->type != NbtTag::Type::Compound) return fail(tr("commands.function.error.argument_not_compound", {arg("arguments")}));
    } else if (has("with")) {
        const std::string kind = has("block") ? "block" : has("entity") ? "entity" : "storage";
        const std::optional<DataTarget> source = dataTarget(kind, "source");
        if (!source) return;
        std::optional<NbtTag> data = dataOf(*source);
        if (!data) return;
        if (find("path") != nullptr) {
            const std::optional<NbtPath> path = parseNbtPath(arg("path"));
            const std::vector<const NbtTag*> found = path ? selectNbt(*data, *path) : std::vector<const NbtTag*>();
            if (found.empty()) return fail(tr("arguments.nbtpath.nothing_found", {arg("path")}));
            arguments = *found.front();
        } else {
            arguments = std::move(data);
        }
        if (arguments->type != NbtTag::Type::Compound) return fail(tr("commands.function.error.argument_not_compound", {toSnbt(*arguments)}));
    }

    int commands = 0, total = 0;
    bool returned = false;
    for (const std::string& id : ids) {
        const FunctionRun run = s.runFunction(id, arguments ? &*arguments : nullptr, selfIsPlayer, selfMob, origin);
        if (!run.error.empty()) {
            return fail(run.error == "arguments.function.unknown" ? tr(run.error, {id})
                        : run.argument.empty()                   ? tr(run.error, {id})
                                                                 : tr(run.error, {id, run.argument}));
        }
        commands += run.commands;
        if (run.hasReturn) {
            returned = true;
            if (run.returned) total += *run.returned;
        }
    }
    result = returned ? total : commands;
    const std::string count = std::to_string(ids.size());
    if (returned) {
        return say(ids.size() == 1 ? tr("commands.function.success.single.result", {std::to_string(total), ids.front()})
                                   : tr("commands.function.success.multiple.result", {count}));
    }
    say(ids.size() == 1 ? tr("commands.function.success.single", {std::to_string(commands), ids.front()})
                        : tr("commands.function.success.multiple", {std::to_string(commands), count}));
}

// return <value> | return fail ("return run <command>" is taken care of where the line is read).
void CommandRunner::returnCommand() {
    if (has("fail")) {
        failed = true;
        s.functionReturn_ = std::optional<int>();
        return;
    }
    result = std::atoi(arg("value").c_str());
    s.functionReturn_ = std::optional<int>(result);
}

}  // namespace falcon
