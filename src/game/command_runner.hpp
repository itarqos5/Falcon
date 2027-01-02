#pragma once

// The inside of the chat commands, shared by the game_commands*.cpp files: the parsed line (CommandRunner) with what every command
// needs to read its arguments, pick its targets and answer. Not part of the public headers.

#include "falcon/game/command_tree.hpp"
#include "falcon/game/game_rules.hpp"
#include "falcon/game/game_session.hpp"
#include "falcon/game/overlays.hpp"
#include "falcon/game/selector.hpp"
#include "falcon/game/snbt.hpp"
#include "falcon/game/text_component.hpp"
#include "falcon/world/tag_index.hpp"
#include "falcon/util/text_util.hpp"
#include "falcon/world/mob.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace falcon {

namespace commandtext {

// How far a position may be from zero vertically: the game's own bound, two million chunks up or down.
inline constexpr double kWorldEdge = 20'000'000.0;

inline constexpr const char* kSection = "\xC2\xA7";

inline std::string lowerCase(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

inline std::string stripNamespace(std::string s) {
    if (s.rfind("minecraft:", 0) == 0) s.erase(0, 10);
    return s;
}

// "Gave %s %s to %s" with its arguments: %s (and %1$s ...) in order.
inline std::string fill(std::string pattern, const std::vector<std::string>& args) {
    std::string out;
    std::size_t next = 0;
    for (std::size_t i = 0; i < pattern.size(); ++i) {
        if (pattern[i] != '%' || i + 1 >= pattern.size()) {
            out += pattern[i];
            continue;
        }
        if (pattern[i + 1] == '%') {
            out += '%';
            ++i;
        } else if (pattern[i + 1] == 's') {
            if (next < args.size()) out += args[next++];
            ++i;
        } else if (std::isdigit(static_cast<unsigned char>(pattern[i + 1])) && i + 3 < pattern.size() && pattern[i + 2] == '$' && pattern[i + 3] == 's') {
            const std::size_t n = static_cast<std::size_t>(pattern[i + 1] - '1');
            if (n < args.size()) out += args[n];
            i += 3;
        } else {
            out += pattern[i];
        }
    }
    return out;
}

inline std::string decimals(double v) {
    char buf[64];
    std::snprintf(buf, sizeof buf, "%f", v);
    return buf;
}

}  // namespace commandtext

using namespace commandtext;

struct CommandRunner {
    explicit CommandRunner(GameSession& session, std::string commandName = std::string()) : s(session), command(std::move(commandName)) {}

    GameSession& s;
    std::vector<std::string> literals;                       // the words typed as they are
    std::vector<std::pair<std::string, std::string>> args;   // argument node name -> its text
    std::string command;                                     // "give"
    // Who and where the command is run from: the player who typed it, or what /execute's `as` and `positioned` left. Relative ~ coordinates
    // and the distance selector are measured from here, and @s is this entity.
    bool selfIsPlayer = true;
    int selfMob = 0;
    std::string selfName;  // the executor's name when it is a mob ("Zombie"), empty for the player
    GameSession::CommandOrigin origin;

    // ---- output ----
    // BaseCommandBlock.shouldInformAdmins: a command block's answer reaches the operators only while command_block_output is on.
    [[nodiscard]] bool commandOutputShown() const { return !s.commandBlockRun_ || s.gameRuleOn("command_block_output"); }
    // A command's answer (sendSuccess): not shown while the game rule send_command_feedback is off. Failures always are.
    void say(const std::string& text) {
        if (s.quietCommands_ == 0 && s.gameRuleOn("send_command_feedback") && commandOutputShown()) s.addChatMessage(text);
    }
    bool failed = false;  // a command that failed has no result (/execute store keeps 0)
    void fail(const std::string& text) {
        failed = true;
        if (s.quietCommands_ == 0) s.addChatMessage(std::string(kSection) + "c" + text);
    }
    [[nodiscard]] std::string tr(const std::string& key, const std::vector<std::string>& values = {}) const { return fill(s.services_.language.get(key), values); }
    // An answer with one clickable, green part where the message has its first %s (ComponentUtils.copyOnClickText and the
    // coordinate links): `action` is a click_event action, `field` the name that action keeps its text under.
    void sayLink(const std::string& key, std::vector<std::string> values, std::size_t linked, const char* action, const char* field, const std::string& value,
                 const std::string& tooltip) {
        if (s.quietCommands_ != 0 || !s.gameRuleOn("send_command_feedback") || !commandOutputShown() || linked >= values.size()) return;
        const std::string shown = "[" + values[linked] + "]";
        values[linked] = "\x01";
        const std::string line = tr(key, values);
        const std::size_t at = line.find('\x01');
        if (at == std::string::npos) return;
        nlohmann::json link = {{"text", shown}, {"color", "green"}, {"click_event", {{"action", action}, {field, value}}}, {"hover_event", {{"action", "show_text"}, {"value", tr(tooltip)}}}};
        s.addChatComponent(nlohmann::json::array({line.substr(0, at), link, line.substr(at + 1)}).dump());
    }
    // A command Falcon does not carry out. The game part it would need is named rather than said to be missing: a player reading the chat learns which
    // place in the game it belongs to, and which ones are simply not reimplemented.
    void unsupported(const std::string& what) {
        std::string name = what.rfind("/", 0) == 0 ? what.substr(1) : what;
        if (const std::size_t space = name.find(' '); space != std::string::npos) name.erase(space);
        const char* needs = "a part of the game Falcon does not have";
        if (name == "scoreboard" || name == "team" || name == "teammsg" || name == "trigger" || name == "execute") needs = "that part of the scoreboard";
        else if (name == "datapack" || name == "function" || name == "reload" || name == "schedule" || name == "return" || name == "debug" || name == "jfr" ||
                 name == "perf" || name == "test") needs = "data packs and functions";
        else if (name == "worldborder") needs = "a world border";
        else if (name == "dialog") needs = "the windows a server keeps";
        else if (name == "whitelist" || name == "ban" || name == "ban-ip" || name == "banlist" || name == "pardon" || name == "pardon-ip" || name == "kick" ||
                 name == "op" || name == "deop" || name == "setidletimeout" || name == "stop" || name == "save-on" || name == "save-off" || name == "publish" ||
                 name == "unpublish" || name == "transfer" || name == "list") needs = "a server";
        else if (name == "waypoint") needs = "waypoints";
        else if (name == "test") needs = "the game test framework";
        else if (name == "ride" || name == "swing") needs = "an entity's own riding and animation";
        else if (name == "place") needs = "the feature and template placement";
        else if (name == "fillbiome") needs = "a biome over a whole volume";
        else if (name == "forceload") needs = "chunks a server keeps loaded";

        else if (name == "data" || name == "compute") needs = "the NBT of blocks and entities";
        else if (name == "fetchprofile" || name == "version" || name == "posteffect") needs = "what only a server knows";
        fail("Falcon cannot run " + what + " yet: it needs " + needs);
    }

    // ---- arguments ----
    [[nodiscard]] const std::string* find(const std::string& name) const {
        for (const auto& a : args) {
            if (a.first == name) return &a.second;
        }
        return nullptr;
    }
    [[nodiscard]] bool has(const std::string& literal) const { return std::find(literals.begin(), literals.end(), literal) != literals.end(); }
    [[nodiscard]] std::string arg(const std::string& name, const std::string& fallback = "") const {
        const std::string* v = find(name);
        return v != nullptr ? *v : fallback;
    }

    // ---- selectors ---- (game/selector.hpp reads and tests them)
    [[nodiscard]] static Selector selector(const std::string& text) { return parseSelector(text); }
    [[nodiscard]] bool selectorOk(const Selector& sel) {
        if (sel.failed()) fail(tr(sel.errorKey, {sel.errorArg}));
        return !sel.failed();
    }
    // The game's item and entity type tags, read when first asked for.
    mutable std::unique_ptr<TagIndex> tagIndex_;
    [[nodiscard]] const TagIndex& tags() const {
        if (!tagIndex_) tagIndex_ = std::make_unique<TagIndex>(s.dataRoot_, *s.registry_, itemRegistry());
        return *tagIndex_;
    }
    [[nodiscard]] bool inTypeTag(const std::string& tag, const std::string& type) const { return tags().contains(TagKind::EntityType, tag, type) == TagAnswer::In; }
    [[nodiscard]] SelectorSubject subject(const std::string& type, double x, double y, double z) const {
        SelectorSubject out;
        out.type = type;
        out.x = x;
        out.y = y;
        out.z = z;
        return out;
    }
    [[nodiscard]] SelectorSubject playerSubject() const {
        SelectorSubject out = subject("player", s.player_.x, s.player_.y, s.player_.z);
        out.player = true;
        out.name = s.services_.playerName;
        out.yaw = s.player_.yaw;
        out.pitch = s.player_.pitch;
        out.tags = &s.tags_;
        static const char* const kModes[] = {"survival", "creative", "adventure", "spectator"};
        out.gameMode = kModes[std::clamp(s.info_.gameType, 0, 3)];
        out.level = s.vitals_.level;
        out.score = scoreOf(s.services_.playerName);
        out.team = s.teamOf(s.services_.playerName);
        out.done = [this](const std::string& key) { return s.advancements_.count(key) != 0; };
        return out;
    }
    [[nodiscard]] SelectorSubject mobSubject(const Mob& m) const {
        SelectorSubject out = subject(m.species->id, m.x, m.y, m.z);
        out.name = m.customName.empty() ? tr("entity.minecraft." + std::string(m.species->id)) : m.customName;
        out.width = static_cast<double>(m.width);
        out.height = static_cast<double>(m.height);
        out.yaw = m.yaw;
        out.pitch = m.headPitch;
        out.score = scoreOf(mobHolder(m));
        out.team = s.teamOf(mobHolder(m));
        out.tags = &m.tags;
        out.mobId = m.id;
        return out;
    }
    // The name a mob's scores are kept under.
    [[nodiscard]] std::string mobHolder(const Mob& m) const {
        return (m.customName.empty() ? tr("entity.minecraft." + std::string(m.species->id)) : m.customName) + " #" + std::to_string(m.id);
    }
    [[nodiscard]] std::function<std::optional<int>(const std::string&)> scoreOf(const std::string& holder) const {
        return [this, holder](const std::string& objective) -> std::optional<int> {
            const auto found = s.objectives_.find(objective);
            if (found == s.objectives_.end()) return std::nullopt;
            const auto score = found->second.scores.find(holder);
            if (score == found->second.scores.end()) return std::nullopt;
            return score->second;
        };
    }
    [[nodiscard]] bool passes(const Selector& sel, const SelectorSubject& who) {
        const SelectorPoint from = selectorOrigin(sel, {origin.x, origin.y, origin.z});
        if (!selectorMatches(sel, who, from, [this](const std::string& tag, const std::string& type) { return inTypeTag(tag, type); })) return false;
        // nbt={...} reads the whole entity, so it is tested last, and only when it is asked for.
        for (const auto& [key, raw] : sel.options) {
            if (key != "nbt") continue;
            const bool negate = !raw.empty() && raw[0] == '!';
            const std::optional<NbtTag> filter = parseSnbt(negate ? raw.substr(1) : raw);
            DataTarget target;
            target.kind = "entity";
            target.entity.player = who.player;
            target.entity.mobId = who.mobId;
            const std::optional<NbtTag> data = filter ? dataOf(target) : std::nullopt;
            if (!filter || !data || nbtMatches(*filter, *data) == negate) return false;
        }
        // predicate=<id> (EntitySelectorOptions.predicate): a predicate of the data, tested with the entity as THIS_ENTITY; a ! in front inverts it.
        for (const auto& [key, raw] : sel.options) {
            if (key != "predicate") continue;
            const bool invert = !raw.empty() && raw[0] == '!';
            if (!selectorPredicate(invert ? raw.substr(1) : raw, invert, who)) return false;
        }
        return true;
    }

    // ---- who a command acts on ----
    // One thing a selector names: the player, or one of the world's mobs. Its place is what /execute's `at` and `positioned as` take.
    struct Target {
        bool player = true;
        int mobId = 0;
        double x = 0.0, y = 0.0, z = 0.0;
        float yaw = 0.0f, pitch = 0.0f;
        std::string name;
    };
    [[nodiscard]] std::vector<Target> targets(const std::string& text, bool report = true) {
        std::vector<Target> out;
        const Selector sel = selector(text);
        if (!selectorOk(sel)) return out;
        const auto playerTarget = [&] { return Target{true, 0, s.player_.x, s.player_.y, s.player_.z, s.player_.yaw, s.player_.pitch, s.services_.playerName}; };
        const auto mobTarget = [&](const Mob& m) {
            return Target{false, m.id, m.x, m.y, m.z, m.yaw, m.headPitch, m.customName.empty() ? tr("entity.minecraft." + std::string(m.species->id)) : m.customName};
        };
        if (sel.kind == 'N') {  // a name: the player's, or nothing
            if (lowerCase(sel.name) == lowerCase(s.services_.playerName)) out.push_back(playerTarget());
            else if (report) fail(tr("argument.entity.notfound.player"));
            return out;
        }
        if (sel.kind == 's') {  // this command's own executor (what /execute as left)
            if (selfIsPlayer) {
                if (passes(sel, playerSubject())) out.push_back(playerTarget());
            } else if (const Mob* m = s.mobSim_ != nullptr ? s.mobSim_->find(selfMob) : nullptr; m != nullptr && !m->dead()) {
                if (passes(sel, mobSubject(*m))) out.push_back(mobTarget(*m));
            }
            if (out.empty() && report) fail(tr("argument.entity.notfound.entity"));
            return out;
        }
        const bool wantsMobs = sel.kind == 'e' || sel.kind == 'n';
        if (passes(sel, playerSubject())) out.push_back(playerTarget());
        if (wantsMobs && s.mobSim_ != nullptr) {
            for (const Mob& m : s.mobSim_->mobs()) {
                if (!m.dead() && passes(sel, mobSubject(m))) out.push_back(mobTarget(m));
            }
        }
        arrange(sel, out);
        if (out.empty() && report) fail(tr(wantsMobs ? "argument.entity.notfound.entity" : "argument.entity.notfound.player"));
        return out;
    }
    // sort= and limit=, with each selector's own defaults: @p and @n are the nearest one, @r a random one.
    void arrange(const Selector& sel, std::vector<Target>& out) {
        std::string order = sel.kind == 'p' || sel.kind == 'n' ? "nearest" : sel.kind == 'r' ? "random" : "arbitrary";
        if (const std::string* sort = sel.option("sort")) order = *sort;
        const SelectorPoint from = selectorOrigin(sel, {origin.x, origin.y, origin.z});
        const auto d2 = [&](const Target& t) { return (t.x - from.x) * (t.x - from.x) + (t.y - from.y) * (t.y - from.y) + (t.z - from.z) * (t.z - from.z); };
        if (order == "nearest") std::stable_sort(out.begin(), out.end(), [&](const Target& a, const Target& b) { return d2(a) < d2(b); });
        else if (order == "furthest") std::stable_sort(out.begin(), out.end(), [&](const Target& a, const Target& b) { return d2(a) > d2(b); });
        else if (order == "random") {
            for (std::size_t i = out.size(); i > 1; --i) {
                const std::size_t j = std::min(i - 1, static_cast<std::size_t>(s.randomFloat() * static_cast<float>(i)));
                std::swap(out[i - 1], out[j]);
            }
        }
        std::size_t limit = sel.kind == 'p' || sel.kind == 'n' || sel.kind == 'r' ? 1 : out.size();
        if (const std::string* n = sel.option("limit")) limit = static_cast<std::size_t>(std::max(0, std::atoi(n->c_str())));
        if (out.size() > limit) out.resize(limit);
    }
    // ---- text components ----
    // The component an argument holds, with its selectors, scores and translations filled in; nullopt (and the message) when it does not read.
    [[nodiscard]] std::optional<std::string> componentJson(const std::string& text) {
        const std::optional<nlohmann::json> read = readComponent(text);
        if (!read) {
            fail(tr("argument.component.invalid", {text}));
            return std::nullopt;
        }
        ComponentContext context;
        context.translate = [this](const std::string& key) { return s.services_.language.get(key); };
        context.names = [this](const std::string& picked) {
            std::vector<std::string> out;
            for (const Target& t : targets(picked, false)) out.push_back(t.name);
            return out;
        };
        context.score = [this](const std::string& holder, const std::string& objective) {
            std::string name = holder;
            if (!holder.empty() && holder[0] == '@') {
                const std::vector<Target> picked = targets(holder, false);
                if (picked.empty()) return std::string();
                name = picked.front().player ? picked.front().name : picked.front().name + " #" + std::to_string(picked.front().mobId);
            } else if (holder == "*") {
                name = s.services_.playerName;  // (the reader of the message)
            }
            const std::optional<int> value = scoreOf(name)(objective);
            return value ? std::to_string(*value) : std::string();
        };
        return resolveComponent(*read, context).dump();
    }
    // The same as styled text (a title, a boss bar's name); the typed text itself when it is no component.
    [[nodiscard]] StyledText component(const std::string& text) {
        const std::optional<std::string> resolved = componentJson(text);
        return resolved ? parseChatComponentJson(*resolved) : plainStyledText(text);
    }

    // True if the selector picks the player; `report` prints the game's "No player was found" otherwise. When it picks only mobs the game's
    // error is that the command takes players and the selector holds other entities, which is what is said here too.
    bool picksPlayer(const std::string& text, bool report = true) {
        const std::vector<Target> picked = targets(text, report);
        for (const Target& t : picked) {
            if (t.player) return true;
        }
        if (!picked.empty() && report) fail(tr("argument.player.entities"));
        return false;
    }

    // ---- positions ----
    struct Pos {
        double x = 0, y = 0, z = 0;
        bool ok = true;
    };
    // Three words: absolute, ~ or ~n (relative to where the command runs from). `block`: whole blocks; otherwise the centre of the block for x and z when they are whole numbers.
    Pos position(const std::string& text, bool block) {
        Pos p;
        std::vector<std::string> words;
        std::size_t start = 0;
        while (start <= text.size()) {
            const std::size_t e = text.find(' ', start);
            words.push_back(text.substr(start, e == std::string::npos ? std::string::npos : e - start));
            if (e == std::string::npos) break;
            start = e + 1;
        }
        if (words.size() != 3) {
            p.ok = false;
            return p;
        }
        // ^left ^up ^forwards: along the way the command faces (LocalCoordinates.getPosition). All three or none.
        if (words[0].rfind('^', 0) == 0 || words[1].rfind('^', 0) == 0 || words[2].rfind('^', 0) == 0) {
            double offset[3] = {0.0, 0.0, 0.0};
            for (std::size_t i = 0; i < 3; ++i) {
                if (words[i].rfind('^', 0) != 0) {
                    fail(tr("argument.pos.mixed"));
                    p.ok = false;
                    return p;
                }
                offset[i] = words[i].size() > 1 ? std::atof(words[i].c_str() + 1) : 0.0;
            }
            constexpr double kRadians = 3.14159265358979323846 / 180.0;
            const double yaw = (static_cast<double>(origin.yaw) + 90.0) * kRadians;
            const double pitch = -static_cast<double>(origin.pitch) * kRadians;
            const double up = pitch + 90.0 * kRadians;
            const double f[3] = {std::cos(yaw) * std::cos(pitch), std::sin(pitch), std::sin(yaw) * std::cos(pitch)};
            const double u[3] = {std::cos(yaw) * std::cos(up), std::sin(up), std::sin(yaw) * std::cos(up)};
            const double l[3] = {-(f[1] * u[2] - f[2] * u[1]), -(f[2] * u[0] - f[0] * u[2]), -(f[0] * u[1] - f[1] * u[0])};
            p.x = origin.x + f[0] * offset[2] + u[0] * offset[1] + l[0] * offset[0];
            p.y = origin.y + f[1] * offset[2] + u[1] * offset[1] + l[1] * offset[0];
            p.z = origin.z + f[2] * offset[2] + u[2] * offset[1] + l[2] * offset[0];
            if (block) {
                p.x = std::floor(p.x);
                p.y = std::floor(p.y);
                p.z = std::floor(p.z);
            }
            return p;
        }
        const double base[3] = {block ? std::floor(origin.x) : origin.x, block ? std::floor(origin.y) : origin.y, block ? std::floor(origin.z) : origin.z};
        double* out[3] = {&p.x, &p.y, &p.z};
        for (int i = 0; i < 3; ++i) {
            const std::string& w = words[static_cast<std::size_t>(i)];
            if (!w.empty() && w[0] == '~') {
                *out[i] = base[i] + (w.size() > 1 ? std::atof(w.c_str() + 1) : 0.0);
            } else {
                *out[i] = std::atof(w.c_str());
                if (!block && (i == 0 || i == 2) && w.find('.') == std::string::npos) *out[i] += 0.5;
            }
        }
        if (block) {
            p.x = std::floor(p.x);
            p.y = std::floor(p.y);
            p.z = std::floor(p.z);
        }
        return p;
    }

    // ---- blocks ----
    // "oak_stairs[facing=east]{...}" -> a block state; the NBT part is ignored.
    [[nodiscard]] std::optional<Block> blockState(std::string text) const {
        const std::size_t nbt = text.find('{');
        if (nbt != std::string::npos) text.erase(nbt);
        return s.registry_->parse(text);
    }
    // A block predicate for /fill ... replace: an id (any state), an id with properties, or #tag.
    [[nodiscard]] bool matches(Block b, const std::string& filter) const {
        if (filter.empty()) return true;
        if (filter[0] == '#') return s.blockTags_ && s.blockTags_->contains(filter, static_cast<std::size_t>(s.registry_->state(b).block));
        const std::size_t bracket = filter.find('[');
        const std::string id = stripNamespace(filter.substr(0, bracket));
        if (s.registry_->type(b).name != id) return false;
        if (bracket == std::string::npos) return true;
        std::string props = filter.substr(bracket + 1);
        if (!props.empty() && props.back() == ']') props.pop_back();
        std::size_t start = 0;
        while (start < props.size()) {
            std::size_t comma = props.find(',', start);
            if (comma == std::string::npos) comma = props.size();
            const std::string pair = props.substr(start, comma - start);
            start = comma + 1;
            const std::size_t eq = pair.find('=');
            if (eq != std::string::npos && s.registry_->get(b, pair.substr(0, eq)) != pair.substr(eq + 1)) return false;
        }
        return true;
    }

    // ---- /data (game_commands_data.cpp) ----
    struct DataTarget {
        std::string kind;  // "entity", "block" or "storage"
        Target entity;
        std::array<int, 3> pos{0, 0, 0};
        std::string id;
    };
    [[nodiscard]] std::optional<DataTarget> dataTarget(const std::string& kind, const std::string& argument);
    [[nodiscard]] std::optional<NbtTag> dataOf(const DataTarget& target);
    bool setData(const DataTarget& target, const NbtTag& data);
    static int mergeNbt(NbtTag& into, const NbtTag& from);  // CompoundTag.merge; how many entries changed
    void dataCommand();
    [[nodiscard]] ItemStack* slotOf(const DataTarget& target, const std::string& name);  // for /item
    [[nodiscard]] bool dataMatches(const std::string& kind, const std::string& source, const std::string& path);

    int result = 1;  // what the command returns (/execute store, /return)

    // ---- /execute store ----
    struct Store {
        bool success = false;            // store success (1 or 0) rather than the result
        std::string kind;                // "score", "bossbar", "storage", "entity" or "block"
        std::string target, second;      // holders and objective; bar and "value"/"max"; accessor and path
        std::string type;                // byte, short, int, long, float or double
        double scale = 1.0;
    };
    void store(const Store& into, int value);

    [[nodiscard]] std::optional<ItemStack> itemArgument(const std::string& text);  // nullopt after saying why

    // An item predicate: an id, #tag or * (ItemPredicateArgument; the component tests after it are not read).
    [[nodiscard]] bool itemMatches(const ItemStack& stack, const std::string& predicate) const {
        const std::string named = predicate.substr(0, predicate.find_first_of("[{"));
        if (named.empty() || named == "*") return true;
        if (named[0] == '#') return tags().contains(TagKind::Item, named, stack.type().name) == TagAnswer::In;
        const auto item = itemRegistry().find(named);
        return item && stack.item == *item;
    }

    // ---- the commands ----
    void run();
    void give();
    void clear();
    void kill();
    void gamemode();
    bool moveTarget(const Target& t, double x, double y, double z);
    void turnTarget(const Target& t, float yaw, float pitch);
    bool askedRotation(const Target& t, double x, double y, double z, float& yaw, float& pitch);
    void teleport();
    void rotateCommand();
    void stopwatchCommand();
    void bossbarCommand();
    void scoreboardCommand();
    std::vector<std::string> scoreHolders(const std::string& text);
    void spreadPlayersCommand();
    void setblock();
    void fillBlocks();
    void fillBiomeCommand();
    void placeCommand();
    // /compute (game_commands_compute.cpp)
    // /dialog (game_commands_dialog.cpp)
    void dialogCommand();
    bool openDialog(const std::string& text);
    [[nodiscard]] std::shared_ptr<const struct Dialog> readDialog(const nlohmann::json& doc);
    [[nodiscard]] nlohmann::json dialogFile(const std::string& id, const char* folder) const;
    [[nodiscard]] std::vector<nlohmann::json> dialogsNamed(const nlohmann::json& field, int depth) const;
    [[nodiscard]] static nlohmann::json jsonOfNbt(const NbtTag& tag);
    void computeCommand();
    int computeInt(struct ComputeContext& context, const nlohmann::json& provider);
    float computeFloat(struct ComputeContext& context, const nlohmann::json& provider);
    nlohmann::json computeChoice(struct ComputeContext& context, const std::string& type, const nlohmann::json& provider);
    bool computeCondition(struct ComputeContext& context, const nlohmann::json& condition);
    [[nodiscard]] float computeRandom();
    // A selector's predicate=<id>, and the loot condition it is made of, tested with the entity (game_commands_compute.cpp).
    bool selectorPredicate(const std::string& id, bool invert, const SelectorSubject& who, int depth = 0);
    bool selectorCondition(const nlohmann::json& condition, const SelectorSubject& who, int depth);
    [[nodiscard]] std::optional<double> computeStored(const nlohmann::json& provider);
    void gamerule();
    void timeCommand();
    void experience();
    void difficulty();
    void summon();
    void spawnpoint(bool world);
    void help();
    void itemReplace();
    void messageCommands();
    [[nodiscard]] std::string resolveMessage(const std::string& text);
    void effectCommand();
    void enchant();
    void damageCommand();
    void particleCommand();
    void playSoundCommand();
    void stopSoundCommand();
    void cloneBlocks();
    void randomCommand();
    void tagCommand();
    void teamCommand();
    void functionCommand();
    void returnCommand();
    void scheduleCommand();
    [[nodiscard]] std::set<std::string> biomesNamed(const std::string& text, int depth = 0) const;
    void worldBorderCommand();
    void swingCommand();
    void versionCommand();
    void debugCommand();
    void forceloadCommand();
    void fetchProfileCommand();
    void waypointCommand();
    void postEffectCommand();
    void rideCommand();
    void reloadCommand();
    void datapackCommand();
    void teamMessage();
    void triggerCommand();
    void locateCommand();
    void titleCommand();
    void advancementCommand();
    void recipeCommand();
    void lootCommand();
    void attributeCommand();
    void tickCommand();
    void spectateCommand();
};

}  // namespace falcon
