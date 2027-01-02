// /team and /teammsg (TeamCommand, TeamMsgCommand), with the team a name is written in (PlayerTeam.formatNameForTeam).

#include "command_runner.hpp"

#include <set>

namespace falcon {

namespace {

// ChatFormatting's sixteen colours, in the order of their codes.
constexpr const char* kColours[16] = {"black", "dark_blue", "dark_green", "dark_aqua", "dark_red", "dark_purple", "gold", "gray",
                                      "dark_gray", "blue", "green", "aqua", "red", "light_purple", "yellow", "white"};

}  // namespace

std::string GameSession::teamOf(const std::string& holder) const {
    for (const auto& [name, team] : teams_) {
        if (team.members.count(holder) != 0) return name;
    }
    return std::string();
}

// Entity.isInvisibleTo(player): a spectator sees every invisible entity, and so does a teammate when the team can see friendly invisibles
// (Team.canSeeFriendlyInvisibles, on by default). Everyone else does not see it.
bool GameSession::hiddenFromViewer(const std::string& holder) const {
    if (info_.gameType == 3) return false;
    const std::string mine = teamOf(services_.playerName);
    if (mine.empty() || mine != teamOf(holder)) return true;
    const auto team = teams_.find(mine);
    return team == teams_.end() || !team->second.seeFriendlyInvisibles;
}

std::string GameSession::teamedName(const std::string& holder) const {
    const auto found = teams_.find(teamOf(holder));
    if (found == teams_.end()) return holder;
    const Team& team = found->second;
    std::string colour;
    for (int i = 0; i < 16; ++i) {
        if (team.color == kColours[i]) colour = std::string(commandtext::kSection) + "0123456789abcdef"[i];
    }
    const std::string body = colour + team.prefix + colour + holder + colour + team.suffix;
    return colour.empty() && team.prefix.empty() && team.suffix.empty() ? holder : body + commandtext::kSection + "r";
}

void CommandRunner::teamCommand() {
    const auto shown = [&](const std::string& name) { return "[" + s.teams_[name].display + "]"; };
    if (has("add")) {
        const std::string name = arg("team");
        if (s.teams_.count(name) != 0) return fail(tr("commands.team.add.duplicate"));
        s.teams_[name].display = find("displayName") != nullptr ? plainText(component(arg("displayName"))) : name;
        return say(tr("commands.team.add.success", {shown(name)}));
    }
    if (has("list") && find("team") == nullptr) {
        if (s.teams_.empty()) return say(tr("commands.team.list.teams.empty"));
        std::string list;
        for (const auto& entry : s.teams_) list += (list.empty() ? "[" : ", [") + entry.second.display + "]";
        return say(tr("commands.team.list.teams.success", {std::to_string(s.teams_.size()), list}));
    }
    // Who the command names: the list after the team, or the one running it.
    const auto members = [&]() {
        if (find("members") != nullptr) return scoreHolders(arg("members"));
        return scoreHolders("@s");
    };
    if (has("leave")) {
        const std::vector<std::string> who = members();
        if (who.empty()) return;
        for (const std::string& holder : who) {
            for (auto& entry : s.teams_) entry.second.members.erase(holder);
        }
        return say(tr(who.size() == 1 ? "commands.team.leave.success.single" : "commands.team.leave.success.multiple",
                      {who.size() == 1 ? who.front() : std::to_string(who.size())}));
    }
    const std::string name = arg("team");
    const auto found = s.teams_.find(name);
    if (found == s.teams_.end()) return fail(tr("team.notFound", {name}));
    GameSession::Team& team = found->second;
    if (has("remove")) {
        const std::string was = shown(name);
        s.teams_.erase(found);
        return say(tr("commands.team.remove.success", {was}));
    }
    if (has("join")) {
        const std::vector<std::string> who = members();
        if (who.empty()) return;
        for (const std::string& holder : who) {
            for (auto& entry : s.teams_) entry.second.members.erase(holder);
            team.members.insert(holder);
        }
        return say(tr(who.size() == 1 ? "commands.team.join.success.single" : "commands.team.join.success.multiple",
                      {who.size() == 1 ? who.front() : std::to_string(who.size()), shown(name)}));
    }
    if (has("empty")) {
        if (team.members.empty()) return fail(tr("commands.team.empty.unchanged"));
        const std::size_t count = team.members.size();
        team.members.clear();
        return say(tr("commands.team.empty.success", {std::to_string(count), shown(name)}));
    }
    if (has("list")) {
        if (team.members.empty()) return say(tr("commands.team.list.members.empty", {shown(name)}));
        std::string list;
        for (const std::string& holder : team.members) list += (list.empty() ? "" : ", ") + holder;
        return say(tr("commands.team.list.members.success", {shown(name), std::to_string(team.members.size()), list}));
    }
    if (!has("modify")) return unsupported("/team with that form");
    if (has("displayName")) {
        const std::string next = plainText(component(arg("displayName")));
        if (next == team.display) return fail(tr("commands.team.option.name.unchanged"));
        team.display = next;
        return say(tr("commands.team.option.name.success", {shown(name)}));
    }
    if (has("color")) {
        const std::string next = has("reset") ? std::string() : arg("value");
        if (next == team.color) return fail(tr("commands.team.option.color.unchanged"));
        team.color = next;
        if (next.empty()) return say(tr("commands.team.option.color.clear.success", {shown(name)}));
        return say(tr("commands.team.option.color.success", {shown(name), next}));
    }
    if (has("prefix")) {
        team.prefix = plainText(component(arg("prefix")));
        return say(tr("commands.team.option.prefix.success", {team.prefix}));
    }
    if (has("suffix")) {
        team.suffix = plainText(component(arg("suffix")));
        return say(tr("commands.team.option.suffix.success", {team.suffix}));
    }
    if (has("friendlyFire") || has("seeFriendlyInvisibles")) {
        const bool fire = has("friendlyFire");
        const bool next = arg("allowed") == "true";
        bool& value = fire ? team.friendlyFire : team.seeFriendlyInvisibles;
        const std::string key = std::string("commands.team.option.") + (fire ? "friendlyfire" : "seeFriendlyInvisibles");
        if (value == next) return fail(tr(key + (next ? ".alreadyEnabled" : ".alreadyDisabled")));
        value = next;
        return say(tr(key + (next ? ".enabled" : ".disabled"), {shown(name)}));
    }
    // The three that are one word out of a few.
    const bool collision = has("collisionRule"), nametags = has("nametagVisibility");
    if (!collision && !nametags && !has("deathMessageVisibility")) return unsupported("/team modify with that option");
    const std::string option = collision ? "collisionRule" : nametags ? "nametagVisibility" : "deathMessageVisibility";
    std::string next;
    for (const std::string& word : literals) {
        if (word == "always" || word == "never" || word == "pushOtherTeams" || word == "pushOwnTeam" || word == "hideForOtherTeams" || word == "hideForOwnTeam") next = word;
    }
    std::string& value = collision ? team.collisionRule : nametags ? team.nametagVisibility : team.deathMessageVisibility;
    if (value == next) return fail(tr("commands.team.option." + option + ".unchanged"));
    value = next;
    say(tr("commands.team.option." + option + ".success", {shown(name), tr((collision ? "team.collision." : "team.visibility.") + next)}));
}

void CommandRunner::teamMessage() {
    const std::string holder = selfName.empty() ? s.services_.playerName : selfName;
    const auto found = s.teams_.find(s.teamOf(holder));
    if (found == s.teams_.end()) return fail(tr("commands.teammsg.failed.noteam"));
    s.addChatMessage(tr("chat.type.team.sent", {"[" + found->second.display + "]", s.teamedName(holder), resolveMessage(arg("message"))}));
}

}  // namespace falcon
