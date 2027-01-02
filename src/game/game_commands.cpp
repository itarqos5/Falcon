// The commands of the game that Falcon can run: the typed text is parsed with the game's own command tree (command_tree.hpp), then the commands that mean something
// in a world without a server are carried out. The ones that need what Falcon does not have (scoreboards, teams, functions, the world border, ...) say so.
#include "command_runner.hpp"

#include "falcon/audio/sound_source.hpp"
#include "falcon/game/command_tree.hpp"
#include "falcon/game/game_rules.hpp"
#include "falcon/game/game_session.hpp"
#include "falcon/game/item_names.hpp"
#include "falcon/game/snbt.hpp"
#include "falcon/game/overlays.hpp"
#include "falcon/text/styled_text.hpp"
#include "falcon/util/log.hpp"
#include "falcon/util/text_util.hpp"
#include "falcon/world/block_containers.hpp"
#include "falcon/world/enchantments.hpp"
#include "falcon/world/loot.hpp"
#include "falcon/world/mob.hpp"
#include "falcon/world/recipes.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <map>
#include <set>
#include <sstream>

namespace falcon {

namespace {

// The name a biome is shown by ("Plains"): the game's own key for it, from the id with or without its namespace.
std::string biomeNameKey(const std::string& id) {
    const std::size_t colon = id.find(':');
    return "biome." + (colon == std::string::npos ? "minecraft." + id : id.substr(0, colon) + "." + id.substr(colon + 1));
}

// Every data/<namespace>/<folder>/**<extension> under `dataRoot`, as the id it is known by (with `prefix` in front: "#" for tags).
void listData(const std::filesystem::path& dataRoot, const std::string& folder, const char* extension, const char* prefix, std::vector<std::string>& into) {
    std::error_code error;
    for (const auto& space : std::filesystem::directory_iterator(dataRoot / "data", error)) {
        const std::filesystem::path root = space.path() / folder;
        for (std::filesystem::recursive_directory_iterator it(root, error), end; !error && it != end; it.increment(error)) {
            if (it->path().extension() != extension) continue;
            std::filesystem::path relative = it->path().lexically_relative(root);
            relative.replace_extension();
            into.push_back(prefix + space.path().filename().string() + ":" + relative.generic_string());
        }
        error.clear();
    }
}

// The ids in one registry of the game's own data (registries.json: mob effects, particles, sound events, attributes ...), fully qualified and sorted.
// Empty when that registry is not in the file (the biomes, enchantments and dimensions are not: their data is a folder each).
std::vector<std::string> gameRegistry(const std::filesystem::path& dataRoot, const std::string& registry) {
    std::vector<std::string> names;
    std::ifstream in(dataRoot / "registries.json", std::ios::binary);
    if (!in) return names;
    const nlohmann::json doc = nlohmann::json::parse(in, nullptr, false);
    if (!doc.is_object()) return names;
    const auto found = doc.find(registry);
    if (found == doc.end()) return names;
    const auto entries = found->find("entries");
    if (entries == found->end() || !entries->is_object()) return names;
    for (auto it = entries->begin(); it != entries->end(); ++it) names.push_back(it.key());
    std::sort(names.begin(), names.end());
    return names;
}

}  // namespace

// ---------------------------------------------------------------------------------------------------------------

void CommandRunner::run() {
    if (command == "give") return give();
    if (command == "clear") return clear();
    if (command == "kill") return kill();
    if (command == "gamemode") return gamemode();
    if (command == "defaultgamemode") {
        const std::string mode = arg("gamemode");
        say(tr("commands.defaultgamemode.success", {tr("gameMode." + mode)}));  // (a new world would start in it: Falcon keeps no such setting)
        return;
    }
    if (command == "teleport") return teleport();
    if (command == "rotate") return rotateCommand();
    if (command == "stopwatch") return stopwatchCommand();
    if (command == "bossbar") return bossbarCommand();
    if (command == "scoreboard") return scoreboardCommand();
    if (command == "spreadplayers") return spreadPlayersCommand();
    if (command == "setblock") return setblock();
    if (command == "fill") return fillBlocks();
    if (command == "fillbiome") return fillBiomeCommand();
    if (command == "place") return placeCommand();
    if (command == "compute") return computeCommand();
    if (command == "dialog") return dialogCommand();
    if (command == "gamerule") return gamerule();
    if (command == "experience") return experience();
    if (command == "difficulty") return difficulty();
    if (command == "summon") return summon();
    if (command == "setworldspawn") return spawnpoint(true);
    if (command == "spawnpoint") return spawnpoint(false);
    if (command == "help") return help();
    if (command == "item") return itemReplace();
    if (command == "say" || command == "me" || command == "msg" || command == "tellraw") return messageCommands();
    if (command == "seed") {
        const std::string seed = std::to_string(s.info_.seed);
        sayLink("commands.seed.success", {seed}, 0, "copy_to_clipboard", "value", seed, "chat.copy.click");
        return;
    }
    if (command == "list") {
        say(tr("commands.list.players", {"1", "8", s.services_.playerName}));
        return;
    }
    if (command == "save-all") {
        s.save();
        say(tr("commands.save.success"));
        return;
    }
    if (command == "save-off" || command == "save-on") {  // SaveOffCommand / SaveOnCommand: the periodic autosave only
        const bool off = command == "save-off";
        if (s.autosaveOff_ == off) return fail(tr(off ? "commands.save.alreadyOff" : "commands.save.alreadyOn"));
        s.autosaveOff_ = off;
        return say(tr(off ? "commands.save.disabled" : "commands.save.enabled"));
    }
    if (command == "swing") return swingCommand();
    if (command == "version") return versionCommand();
    if (command == "debug") return debugCommand();
    if (command == "forceload") return forceloadCommand();
    if (command == "fetchprofile") return fetchProfileCommand();
    if (command == "waypoint") return waypointCommand();
    if (command == "posteffect") return postEffectCommand();
    // Falcon's worlds are never open to others, which is what these three answer in a game that is not.
    if (command == "kick") return fail(tr("commands.kick.singleplayer.failed"));
    if (command == "publish") return fail(tr("commands.publish.failed"));
    if (command == "unpublish") return fail(tr("commands.unpublish.notPublished"));
    if (command == "ride") return rideCommand();
    if (command == "time") return timeCommand();
    if (command == "effect") return effectCommand();
    if (command == "enchant") return enchant();
    if (command == "damage") return damageCommand();
    if (command == "particle") return particleCommand();
    if (command == "playsound") return playSoundCommand();
    if (command == "stopsound") return stopSoundCommand();
    if (command == "clone") return cloneBlocks();
    if (command == "random") return randomCommand();
    if (command == "tag") return tagCommand();
    if (command == "data") return dataCommand();
    if (command == "function") return functionCommand();
    if (command == "return") return returnCommand();
    if (command == "schedule") return scheduleCommand();
    if (command == "worldborder") return worldBorderCommand();
    if (command == "reload") return reloadCommand();
    if (command == "datapack") return datapackCommand();
    if (command == "team") return teamCommand();
    if (command == "trigger") return triggerCommand();
    if (command == "teammsg" || command == "tm") return teamMessage();
    if (command == "locate") return locateCommand();
    if (command == "title") return titleCommand();
    if (command == "advancement") return advancementCommand();
    if (command == "recipe") return recipeCommand();
    if (command == "loot") return lootCommand();
    if (command == "attribute") return attributeCommand();
    if (command == "tick") return tickCommand();
    if (command == "spectate") return spectateCommand();
    if (command == "weather") {  // /weather clear | rain | thunder [duration] (WeatherCommand): the counts the cycle runs on are set, not just the drops the world draws
        const std::string what = has("thunder") ? "thunder" : has("rain") ? "rain" : has("clear") ? "clear" : std::string();
        if (what.empty()) return fail("Usage: /weather clear|rain|thunder [duration]");
        int ticks = 0;
        if (find("duration") != nullptr) {
            const auto parsed = daycycle::parseTime(arg("duration"));
            if (!parsed) return fail(timeArgumentError(arg("duration")));
            ticks = static_cast<int>(*parsed);
        }
        s.applyWeatherCommand(what, ticks);
        return say(tr("commands.weather.set." + what));
    }
    unsupported("/" + command);
}

void CommandRunner::give() {
    if (!picksPlayer(arg("targets"))) return;
    const std::optional<ItemStack> made = itemArgument(arg("item"));
    if (!made) return;
    const int count = find("count") != nullptr ? std::atoi(arg("count").c_str()) : 1;
    const int stackSize = made->maxStackSize();  // (CommandGive: the stack's own limit, which a max_stack_size component changes)
    if (count > stackSize * 100) return fail(tr("commands.give.failed.toomanyitems", {std::to_string(stackSize * 100), itemDisplayName(*made, s.services_.language)}));
    int left = count;
    while (left > 0) {
        ItemStack stack = made->copyWithCount(std::min(left, stackSize));
        left -= stack.count;
        s.inventory_.add(stack);
        if (!stack.isEmpty()) s.dropFromPlayer(stack);  // (what does not fit is thrown on the ground, as the game does)
    }
    result = count;
    say(tr("commands.give.success.single", {std::to_string(count), "[" + itemDisplayName(*made, s.services_.language) + "]", s.services_.playerName}));
}

void CommandRunner::clear() {
    if (find("targets") != nullptr && !picksPlayer(arg("targets"))) return;
    // An item predicate: an id, #tag or * (ItemPredicateArgument; the component tests after it are not read).
    const std::string filter = arg("item");
    const std::string named = filter.substr(0, filter.find_first_of("[{"));
    std::optional<Item> item;
    if (!named.empty() && named[0] != '#' && named != "*") {
        item = itemRegistry().find(named);
        if (!item) return fail("Unknown item '" + filter + "'");
    }
    const auto wanted = [&](const ItemStack& stack) {
        if (stack.isEmpty()) return false;
        if (item) return stack.item == *item;
        return named.empty() || named[0] != '#' || tags().contains(TagKind::Item, named, stack.type().name) == TagAnswer::In;
    };
    const int limit = find("maxCount") != nullptr ? std::atoi(arg("maxCount").c_str()) : -1;
    int total = 0;
    for (int slot = 0; slot < Inventory::kSize; ++slot) {
        const ItemStack& stack = s.inventory_.item(slot);
        if (wanted(stack)) total += stack.count;
    }
    // The game's own line for "nothing was taken": 26.3 has no failure message for /clear any more, so the test form's wording is what says it found none.
    if (total == 0) return say(tr("commands.clear.test.single", {"0", s.services_.playerName}));
    result = total;
    if (total == 0) failed = true;
    if (limit == 0) return say(tr("commands.clear.test.single", {std::to_string(total), s.services_.playerName}));
    int toRemove = limit < 0 ? total : std::min(limit, total), removed = 0;
    for (int slot = 0; slot < Inventory::kSize && toRemove > 0; ++slot) {
        ItemStack& stack = s.inventory_.item(slot);
        if (!wanted(stack)) continue;
        const int take = std::min(stack.count, toRemove);
        stack.shrink(take);
        if (stack.isEmpty()) stack = ItemStack();
        toRemove -= take;
        removed += take;
    }
    result = removed;
    say(tr("commands.clear.success.single", {std::to_string(removed), s.services_.playerName}));
}

void CommandRunner::kill() {
    const std::string text = find("targets") != nullptr ? arg("targets") : "@s";
    const Selector sel = selector(text);
    if (!selectorOk(sel)) return;
    int killed = 0;
    std::string lastName;
    const bool everything = sel.kind == 'e' || sel.kind == 'n';
    const int limit = sel.option("limit") != nullptr ? std::atoi(sel.option("limit")->c_str()) : sel.kind == 'n' ? 1 : 1 << 30;
    if (picksPlayer(text, false) && killed < limit) {
        if (!s.dead_) {
            s.vitals_.health = 0.0f;
            s.hurtCause_ = "genericKill";
            s.die();
        }
        ++killed;
        lastName = s.services_.playerName;
    }
    if (everything) {
        for (ItemEntity& item : s.itemEntities_.items()) {
            if (item.stack.isEmpty() || killed >= limit || !passes(sel, subject("item", item.x, item.y, item.z))) continue;
            item.stack = ItemStack();
            ++killed;
            lastName = tr("entity.minecraft.item");
        }
        if (s.physics_) {
            const int tnt = s.physics_->killTnt([&](const PrimedTnt& e) { return killed < limit && passes(sel, subject("tnt", e.x, e.y, e.z)); });
            killed += tnt;
            if (tnt > 0) lastName = tr("entity.minecraft.tnt");
            const int fallen = s.physics_->killFalling([&](const FallingBlock& e) { return killed < limit && passes(sel, subject("falling_block", e.x, e.y, e.z)); });
            killed += fallen;
            if (fallen > 0) lastName = tr("entity.minecraft.falling_block");
        }
        if (s.mobSim_) {  // the mobs: each is killed as a blow from nowhere would (drops and all)
            for (Mob& mob : s.mobSim_->mobs()) {
                if (mob.dead() || killed >= limit || !passes(sel, mobSubject(mob))) continue;
                if ((mob.species->traits & kMobCrystal) != 0) {  // Entity.kill on an end crystal is a removal (remove(KILLED)), not a hurt: no blast, no dragon reaction
                    mob.health = 0.0f;
                    mob.deathTime = 100;  // (gone at once, as Mobs::die leaves a crystal)
                    ++killed;
                    lastName = tr("entity.minecraft.end_crystal");
                    continue;
                }
                mob.invulnerable = 0;
                s.mobSim_->hurt(mob.id, 1.0e6f, mob.x, mob.z, 0.0f, false);
                ++killed;
                lastName = tr("entity.minecraft." + std::string(mob.species->id));
            }
        }
    }
    if (killed == 0) return fail(tr("argument.entity.notfound.entity"));
    result = killed;
    say(killed == 1 ? tr("commands.kill.success.single", {lastName}) : tr("commands.kill.success.multiple", {std::to_string(killed)}));
}

void CommandRunner::gamemode() {
    const std::string mode = arg("gamemode");
    const int type = mode == "survival" ? 0 : mode == "creative" ? 1 : mode == "adventure" ? 2 : 3;
    if (find("target") != nullptr && !picksPlayer(arg("target"))) return;
    s.setGameType(type);
    say(tr("commands.gamemode.success.self", {tr("gameMode." + mode)}));
}

// Where a target is after being moved: the player, or a mob of the world (false if it has gone since it was picked).
bool CommandRunner::moveTarget(const Target& t, double x, double y, double z) {
    if (t.player) {
        s.player_.setPosition(x, y, z);
        s.player_.vx = s.player_.vy = s.player_.vz = 0.0;
        s.player_.fallDistance = 0.0;
        s.holdForLoading();
        return true;
    }
    Mob* m = s.mobSim_ != nullptr ? s.mobSim_->find(t.mobId) : nullptr;
    if (m == nullptr || m->dead()) return false;
    m->x = m->xo = x;
    m->y = m->yo = y;
    m->z = m->zo = z;
    m->vx = m->vy = m->vz = 0.0;
    m->fallDistance = 0.0;
    m->path.clear();
    return true;
}

void CommandRunner::turnTarget(const Target& t, float yaw, float pitch) {
    pitch = std::clamp(pitch, -90.0f, 90.0f);
    if (t.player) {
        s.player_.yaw = yaw;
        s.player_.pitch = pitch;
    } else if (Mob* m = s.mobSim_ != nullptr ? s.mobSim_->find(t.mobId) : nullptr) {
        m->yaw = m->yawo = yaw;
        m->headYaw = 0.0f;
        m->headPitch = pitch;
    }
}

// The rotation a command asks for, for a target that stands at (x, y, z): "<yaw> <pitch>" (~ is what it has), "facing <pos>" or
// "facing entity <entity> [eyes|feet]" (Entity.lookAt, from the target's feet). False, with the yaw and pitch untouched, when none was asked for.
bool CommandRunner::askedRotation(const Target& t, double x, double y, double z, float& yaw, float& pitch) {
    if (const std::string* rotation = find("rotation")) {
        const std::size_t space = rotation->find(' ');
        const auto rel = [](const std::string& w, float base) {
            return !w.empty() && w[0] == '~' ? base + static_cast<float>(w.size() > 1 ? std::atof(w.c_str() + 1) : 0.0) : static_cast<float>(std::atof(w.c_str()));
        };
        yaw = rel(rotation->substr(0, space), t.yaw);
        pitch = rel(space == std::string::npos ? "~" : rotation->substr(space + 1), t.pitch);
        return true;
    }
    Pos at;
    if (const std::string* facing = find("facingLocation")) {
        at = position(*facing, false);
        if (!at.ok) return false;
    } else if (const std::string* entity = find("facingEntity")) {
        const std::vector<Target> seen = targets(*entity);
        if (seen.empty()) return false;
        const Target& other = seen.front();
        double eyes = 0.0;
        if (arg("facingAnchor") == "eyes") {
            if (other.player) eyes = s.player_.eyeHeight();
            else if (const Mob* m = s.mobSim_ != nullptr ? s.mobSim_->find(other.mobId) : nullptr) eyes = 0.85 * static_cast<double>(m->height);
        }
        at = {other.x, other.y + eyes, other.z, true};
    } else {
        return false;
    }
    constexpr double kDegrees = 180.0 / 3.14159265358979323846;
    const double dx = at.x - x, dy = at.y - y, dz = at.z - z;
    yaw = static_cast<float>(std::atan2(dz, dx) * kDegrees - 90.0);
    pitch = static_cast<float>(-std::atan2(dy, std::sqrt(dx * dx + dz * dz)) * kDegrees);
    return true;
}

void CommandRunner::teleport() {
    // teleport <location> | <destination> | <targets> <location> | <targets> <destination>, then optionally a rotation or "facing ..."
    const std::vector<Target> moved = targets(find("targets") != nullptr ? arg("targets") : "@s");
    if (moved.empty()) return;
    Pos where;
    std::string destination;
    if (find("location") != nullptr) {
        where = position(arg("location"), false);
        if (!where.ok) return;
    } else if (find("destination") != nullptr) {
        const std::vector<Target> to = targets(arg("destination"));
        if (to.empty()) return;
        where = {to.front().x, to.front().y, to.front().z, true};
        destination = to.front().name;
    } else {
        return fail("Nothing to teleport to");
    }
    // The bounds of a position are the game's own (Level.isInSpawnableBounds: twenty million blocks up or down), not the height of the terrain: what is
    // above the world is a place to fall from, and asking to go there is allowed.
    if (where.y < -kWorldEdge || where.y > kWorldEdge) return fail(tr("commands.teleport.invalidPosition"));
    for (const Target& t : moved) {
        float yaw = t.yaw, pitch = t.pitch;
        const bool turned = askedRotation(t, where.x, where.y, where.z, yaw, pitch);
        if (moveTarget(t, where.x, where.y, where.z) && turned) turnTarget(t, yaw, pitch);
    }
    const bool one = moved.size() == 1;
    const std::string who = one ? moved.front().name : std::to_string(moved.size());
    if (!destination.empty()) return say(tr(one ? "commands.teleport.success.entity.single" : "commands.teleport.success.entity.multiple", {who, destination}));
    say(tr(one ? "commands.teleport.success.location.single" : "commands.teleport.success.location.multiple",
           {who, decimals(where.x), decimals(where.y), decimals(where.z)}));
}

// rotate <target> <rotation> | <target> facing ... (RotateCommand).
void CommandRunner::rotateCommand() {
    const std::vector<Target> picked = targets(arg("target"));
    if (picked.empty()) return;
    const Target& t = picked.front();
    float yaw = t.yaw, pitch = t.pitch;
    if (!askedRotation(t, t.x, t.y, t.z, yaw, pitch)) return;
    turnTarget(t, yaw, pitch);
    say(tr("commands.rotate.success", {t.name}));
}

// spreadplayers <center> <spreadDistance> <maxRange> [under <maxHeight>] <respectTeams> <targets> (SpreadPlayersCommand): everyone picked is
// put at a random spot of the square round the centre, no two closer than spreadDistance, on the highest ground there that is not a liquid.
void CommandRunner::spreadPlayersCommand() {
    const std::vector<Target> picked = targets(arg("targets"));
    if (picked.empty()) return;
    const std::string center = arg("center");
    const std::size_t space = center.find(' ');
    const auto coordinate = [](const std::string& w, double base) {
        return !w.empty() && w[0] == '~' ? base + (w.size() > 1 ? std::atof(w.c_str() + 1) : 0.0) : std::atof(w.c_str());
    };
    const double cx = coordinate(center.substr(0, space), origin.x);
    const double cz = coordinate(space == std::string::npos ? "~" : center.substr(space + 1), origin.z);
    const double spread = std::atof(arg("spreadDistance").c_str());
    const double range = std::atof(arg("maxRange").c_str());
    const int top = find("maxHeight") != nullptr ? std::min(std::atoi(arg("maxHeight").c_str()), kMaxY - 1) : kMaxY - 1;
    if (top < kMinY) return fail(tr("commands.spreadplayers.failed.invalid.height", {std::to_string(top), std::to_string(kMinY)}));
    std::vector<std::array<double, 3>> spots;
    for (int attempt = 0; attempt < 10000 && spots.size() < picked.size(); ++attempt) {
        const int x = static_cast<int>(std::floor(cx + (static_cast<double>(s.randomFloat()) * 2.0 - 1.0) * range));
        const int z = static_cast<int>(std::floor(cz + (static_cast<double>(s.randomFloat()) * 2.0 - 1.0) * range));
        const bool crowded = std::any_of(spots.begin(), spots.end(), [&](const std::array<double, 3>& p) { return std::hypot(p[0] - (x + 0.5), p[2] - (z + 0.5)) < spread; });
        if (crowded || !s.renderer_.level().isLoaded(x, z)) continue;
        for (int y = top; y >= kMinY; --y) {
            const Block ground = s.renderer_.level().block(x, y, z);
            if (s.registry_->isAir(ground)) continue;
            if (!s.registry_->state(ground).has(kStateLiquid)) spots.push_back({x + 0.5, static_cast<double>(y + 1), z + 0.5});
            break;  // (the highest block of the column decides it)
        }
    }
    const std::string count = std::to_string(picked.size());
    if (spots.size() < picked.size()) return fail(tr("commands.spreadplayers.failed.entities", {count, decimals(cx), decimals(cz), decimals(spread)}));
    for (std::size_t i = 0; i < picked.size(); ++i) moveTarget(picked[i], spots[i][0], spots[i][1], spots[i][2]);
    say(tr("commands.spreadplayers.success.entities", {count, decimals(cx), decimals(cz), decimals(spread)}));
}

// stopwatch create|query|restart|remove <id> (StopwatchCommand): a clock of real seconds under a name.
void CommandRunner::stopwatchCommand() {
    std::string id = arg("id");
    if (id.find(':') == std::string::npos) id = "minecraft:" + id;
    const auto now = std::chrono::steady_clock::now();
    const auto found = s.stopwatches_.find(id);
    if (has("create")) {
        if (found != s.stopwatches_.end()) return fail(tr("commands.stopwatch.already_exists", {id}));
        s.stopwatches_[id] = now;
        return say(tr("commands.stopwatch.create.success", {id}));
    }
    if (found == s.stopwatches_.end()) return fail(tr("commands.stopwatch.does_not_exist", {id}));
    if (has("query")) {
        const double seconds = std::chrono::duration<double>(now - found->second).count();
        return say(tr("commands.stopwatch.query", {id, decimals(seconds)}));
    }
    if (has("restart")) {
        found->second = now;
        return say(tr("commands.stopwatch.restart.success", {id}));
    }
    s.stopwatches_.erase(found);
    say(tr("commands.stopwatch.remove.success", {id}));
}

// bossbar add|remove|list|get|set (BossBarCommands): bars of the world's own, drawn with the others at the top of the screen.
void CommandRunner::bossbarCommand() {
    if (has("list")) {
        if (s.customBossBars_.empty()) return say(tr("commands.bossbar.list.bars.none"));
        std::string list;
        for (const auto& entry : s.customBossBars_) list += (list.empty() ? "[" : ", [") + entry.first + "]";
        return say(tr("commands.bossbar.list.bars.some", {std::to_string(s.customBossBars_.size()), list}));
    }
    std::string id = arg("id");
    if (id.find(':') == std::string::npos) id = "minecraft:" + id;
    const std::string shown = "[" + id + "]";
    const auto found = s.customBossBars_.find(id);
    if (has("add")) {
        if (found != s.customBossBars_.end()) return fail(tr("commands.bossbar.create.failed", {id}));
        s.customBossBars_[id].name = component(arg("name"));
        return say(tr("commands.bossbar.create.success", {shown}));
    }
    if (found == s.customBossBars_.end()) return fail(tr("commands.bossbar.unknown", {id}));
    GameSession::CustomBossBar& bar = found->second;
    if (has("remove")) {
        s.overlays().bossBars().remove(id);
        s.customBossBars_.erase(found);
        return say(tr("commands.bossbar.remove.success", {shown}));
    }
    if (has("get")) {
        if (has("max")) return say(tr("commands.bossbar.get.max", {shown, std::to_string(bar.max)}));
        if (has("value")) return say(tr("commands.bossbar.get.value", {shown, std::to_string(bar.value)}));
        if (has("visible")) return say(tr(bar.visible ? "commands.bossbar.get.visible.visible" : "commands.bossbar.get.visible.hidden", {shown}));
        if (!bar.forPlayer) return say(tr("commands.bossbar.get.players.none", {shown}));
        return say(tr("commands.bossbar.get.players.some", {shown, "1", s.services_.playerName}));
    }
    std::string done;
    std::string detail;
    if (has("name")) {
        bar.name = component(arg("name"));
        done = "commands.bossbar.set.name.success";
    } else if (has("color")) {
        BossBarColor color = bar.color;
        for (const std::string& word : literals) {
            if (parseBossBarColor(word, color)) break;
        }
        if (color == bar.color) return fail(tr("commands.bossbar.set.color.unchanged"));
        bar.color = color;
        done = "commands.bossbar.set.color.success";
    } else if (has("style")) {
        BossBarStyle style = bar.style;
        for (const std::string& word : literals) {
            if (parseBossBarStyle(word, style)) break;
        }
        if (style == bar.style) return fail(tr("commands.bossbar.set.style.unchanged"));
        bar.style = style;
        done = "commands.bossbar.set.style.success";
    } else if (has("value")) {
        const int value = std::atoi(arg("value").c_str());
        if (value == bar.value) return fail(tr("commands.bossbar.set.value.unchanged"));
        bar.value = value;
        detail = std::to_string(value);
        done = "commands.bossbar.set.value.success";
    } else if (has("max")) {
        const int max = std::max(1, std::atoi(arg("max").c_str()));
        if (max == bar.max) return fail(tr("commands.bossbar.set.max.unchanged"));
        bar.max = max;
        detail = std::to_string(max);
        done = "commands.bossbar.set.max.success";
    } else if (has("visible")) {
        const bool visible = arg("visible") == "true";
        if (visible == bar.visible) return fail(tr(visible ? "commands.bossbar.set.visibility.unchanged.visible" : "commands.bossbar.set.visibility.unchanged.hidden"));
        bar.visible = visible;
        done = visible ? "commands.bossbar.set.visible.success.visible" : "commands.bossbar.set.visible.success.hidden";
    } else if (has("players")) {
        const bool wanted = find("targets") != nullptr && picksPlayer(arg("targets"), false);
        if (wanted == bar.forPlayer) return fail(tr("commands.bossbar.set.players.unchanged"));
        bar.forPlayer = wanted;
        s.showBossBar(id, bar);
        if (!wanted) return say(tr("commands.bossbar.set.players.success.none", {shown}));
        return say(tr("commands.bossbar.set.players.success.some", {shown, "1", s.services_.playerName}));
    } else {
        return unsupported("/bossbar with that form");
    }
    s.showBossBar(id, bar);  // (the bar on screen follows what the command left)
    say(tr(done, detail.empty() ? std::vector<std::string>{shown} : std::vector<std::string>{shown, detail}));
}

// Who a scoreboard argument names: "*" is every holder that has a score, a selector the player or mobs, anything else a made-up holder of that name.
std::vector<std::string> CommandRunner::scoreHolders(const std::string& text) {
    std::vector<std::string> names;
    if (text == "*") {
        std::set<std::string> all;
        for (const auto& objective : s.objectives_) {
            for (const auto& entry : objective.second.scores) all.insert(entry.first);
        }
        names.assign(all.begin(), all.end());
    } else if (!text.empty() && text[0] == '@') {
        for (const Target& t : targets(text)) names.push_back(t.player ? t.name : t.name + " #" + std::to_string(t.mobId));  // (mobHolder's form)
    } else if (!text.empty()) {
        names.push_back(text);
    }
    return names;
}

namespace {

// A "styled" number format, kept as \x01 and the style's formatting codes: the number is drawn after them. (A hex colour is not kept.)
std::string styledFormat(const std::string& text) {
    static constexpr const char* kColours[16] = {"black", "dark_blue", "dark_green", "dark_aqua", "dark_red", "dark_purple", "gold", "gray",
                                                 "dark_gray", "blue", "green", "aqua", "red", "light_purple", "yellow", "white"};
    std::string out = "\x01";
    const std::optional<NbtTag> style = parseSnbt(text);
    if (!style) return out;
    if (const NbtTag* colour = style->get("color")) {
        for (int i = 0; i < 16; ++i) {
            if (colour->text == kColours[i]) out += std::string(kSection) + "0123456789abcdef"[i];
        }
    }
    static constexpr std::pair<const char*, char> kFlags[5] = {{"bold", 'l'}, {"italic", 'o'}, {"underlined", 'n'}, {"strikethrough", 'm'}, {"obfuscated", 'k'}};
    for (const auto& [key, code] : kFlags) {
        const NbtTag* flag = style->get(key);
        if (flag != nullptr && (flag->isInteger() ? flag->integer != 0 : flag->real != 0.0)) out += std::string(kSection) + code;
    }
    return out;
}

}  // namespace

// scoreboard objectives add|list|remove|modify displayname, scoreboard players set|add|remove|get|list|reset|operation (ScoreboardCommand).
void CommandRunner::scoreboardCommand() {
    const auto componentText = [this](const std::string& text) { return plainText(component(text)); };
    const auto objectiveNamed = [&](const std::string& name) -> GameSession::Objective* {
        const auto found = s.objectives_.find(name);
        if (found != s.objectives_.end()) return &found->second;
        fail(tr("arguments.objective.notFound", {name}));
        return nullptr;
    };
    const auto shown = [](const GameSession::Objective& o) { return "[" + o.display + "]"; };
    if (has("objectives")) {
        const std::string name = arg("objective");
        if (has("add")) {
            if (s.objectives_.count(name) != 0) return fail(tr("commands.scoreboard.objectives.add.duplicate"));
            GameSession::Objective& made = s.objectives_[name];
            made.criteria = arg("criteria");
            made.display = find("displayName") != nullptr ? componentText(arg("displayName")) : name;
            return say(tr("commands.scoreboard.objectives.add.success", {shown(made)}));
        }
        if (has("list")) {
            if (s.objectives_.empty()) return say(tr("commands.scoreboard.objectives.list.empty"));
            std::string list;
            for (const auto& entry : s.objectives_) list += (list.empty() ? "" : ", ") + shown(entry.second);
            return say(tr("commands.scoreboard.objectives.list.success", {std::to_string(s.objectives_.size()), list}));
        }
        if (has("remove")) {
            GameSession::Objective* o = objectiveNamed(name);
            if (o == nullptr) return;
            const std::string was = shown(*o);
            s.objectives_.erase(name);
            if (s.sidebarObjective_ == name) s.sidebarObjective_.clear();
            return say(tr("commands.scoreboard.objectives.remove.success", {was}));
        }
        if (has("setdisplay")) {  // only the sidebar is drawn: the list and below_name need a player list and name tags of their own
            const std::string slot = has("sidebar") ? "sidebar" : arg("slot");
            const bool teamSlot = slot.rfind("sidebar.team.", 0) == 0;
            if (slot != "sidebar" && !teamSlot) return unsupported("/scoreboard setdisplay " + slot);
            std::string& shownThere = teamSlot ? s.teamSidebars_[slot.substr(13)] : s.sidebarObjective_;
            if (find("objective") == nullptr) {
                if (shownThere.empty()) return fail(tr("commands.scoreboard.objectives.display.alreadyEmpty"));
                shownThere.clear();
                return say(tr("commands.scoreboard.objectives.display.cleared", {slot}));
            }
            GameSession::Objective* o = objectiveNamed(name);
            if (o == nullptr) return;
            if (shownThere == name) return fail(tr("commands.scoreboard.objectives.display.alreadySet"));
            shownThere = name;
            return say(tr("commands.scoreboard.objectives.display.set", {slot, shown(*o)}));
        }
        if (has("modify") && has("displayname")) {
            GameSession::Objective* o = objectiveNamed(name);
            if (o == nullptr) return;
            o->display = componentText(arg("displayName"));
            return say(tr("commands.scoreboard.objectives.modify.displayname", {name, shown(*o)}));
        }
        if (has("modify") && has("numberformat")) {
            GameSession::Objective* o = objectiveNamed(name);
            if (o == nullptr) return;
            if (has("styled")) o->format = styledFormat(arg("style"));
            else if (has("fixed")) o->format = componentText(arg("contents"));
            else if (has("blank")) o->format = std::string();
            else o->format.reset();
            return say(tr(o->format ? "commands.scoreboard.objectives.modify.objectiveFormat.set" : "commands.scoreboard.objectives.modify.objectiveFormat.clear", {name}));
        }
        return unsupported("/scoreboard with that form");
    }
    if (has("display")) {  // players display name|numberformat <targets> <objective> [...]: nothing after the objective clears it
        const std::vector<std::string> holders = scoreHolders(arg("targets"));
        GameSession::Objective* o = objectiveNamed(arg("objective"));
        if (holders.empty() || o == nullptr) return;
        const bool naming = has("name");
        std::optional<std::string> value;
        if (has("styled")) value = styledFormat(arg("style"));
        else if (naming && find("name") != nullptr) value = componentText(arg("name"));
        else if (has("fixed")) value = componentText(arg("contents"));
        else if (has("blank")) value = std::string();
        std::map<std::string, std::string>& kept = naming ? o->names : o->formats;
        for (const std::string& holder : holders) {
            if (value) kept[holder] = *value;
            else kept.erase(holder);
        }
        const std::string key = std::string("commands.scoreboard.players.display.") + (naming ? "name." : "numberFormat.") + (value ? "set" : "clear") + ".success.";
        std::vector<std::string> values;
        if (naming && value) values.push_back(*value);
        if (holders.size() == 1) {
            values.push_back(holders.front());
            values.push_back(shown(*o));
            return say(tr(key + "single", values));
        }
        values.push_back(std::to_string(holders.size()));
        values.push_back(shown(*o));
        return say(tr(key + "multiple", values));
    }
    if (has("list")) {
        if (find("target") != nullptr) {
            const std::vector<std::string> names = scoreHolders(arg("target"));
            if (names.empty()) return;
            std::vector<std::string> lines;
            for (const auto& entry : s.objectives_) {
                const auto score = entry.second.scores.find(names.front());
                if (score != entry.second.scores.end()) lines.push_back(tr("commands.scoreboard.players.list.entity.entry", {shown(entry.second), std::to_string(score->second)}));
            }
            if (lines.empty()) return say(tr("commands.scoreboard.players.list.entity.empty", {names.front()}));
            say(tr("commands.scoreboard.players.list.entity.success", {names.front(), std::to_string(lines.size())}));
            for (const std::string& line : lines) say(line);
            return;
        }
        const std::vector<std::string> names = scoreHolders("*");
        if (names.empty()) return say(tr("commands.scoreboard.players.list.empty"));
        std::string list;
        for (const std::string& n : names) list += (list.empty() ? "" : ", ") + n;
        return say(tr("commands.scoreboard.players.list.success", {std::to_string(names.size()), list}));
    }
    if (has("get")) {
        GameSession::Objective* o = objectiveNamed(arg("objective"));
        const std::vector<std::string> names = scoreHolders(arg("target"));
        if (o == nullptr || names.empty()) return;
        const auto score = o->scores.find(names.front());
        if (score == o->scores.end()) return fail(tr("commands.scoreboard.players.get.null", {shown(*o), names.front()}));
        result = score->second;
        return say(tr("commands.scoreboard.players.get.success", {names.front(), std::to_string(score->second), shown(*o)}));
    }
    const std::vector<std::string> names = scoreHolders(arg("targets"));
    if (names.empty()) return;
    const bool one = names.size() == 1;
    const std::string who = one ? names.front() : std::to_string(names.size());
    if (has("reset")) {
        if (find("objective") == nullptr) {
            for (auto& entry : s.objectives_) {
                for (const std::string& n : names) entry.second.scores.erase(n);
            }
            return say(tr(one ? "commands.scoreboard.players.reset.all.single" : "commands.scoreboard.players.reset.all.multiple", {who}));
        }
        GameSession::Objective* o = objectiveNamed(arg("objective"));
        if (o == nullptr) return;
        for (const std::string& n : names) o->scores.erase(n);
        return say(tr(one ? "commands.scoreboard.players.reset.specific.single" : "commands.scoreboard.players.reset.specific.multiple", {shown(*o), who}));
    }
    if (has("operation")) {
        GameSession::Objective* target = objectiveNamed(arg("targetObjective"));
        GameSession::Objective* source = objectiveNamed(arg("sourceObjective"));
        if (target == nullptr || source == nullptr) return;
        const std::vector<std::string> sources = scoreHolders(arg("source"));
        const std::string op = arg("operation");
        int last = 0;
        for (const std::string& n : names) {
            for (const std::string& from : sources) {
                int& value = target->scores[n];
                int& other = source->scores[from];
                const long long a = value, b = other;
                if (op == "=") value = other;
                else if (op == "+=") value = static_cast<int>(a + b);
                else if (op == "-=") value = static_cast<int>(a - b);
                else if (op == "*=") value = static_cast<int>(a * b);
                else if ((op == "/=" || op == "%=") && b == 0) return fail(tr("arguments.operation.div0"));
                else if (op == "/=") value = static_cast<int>(a / b - ((a % b != 0 && (a < 0) != (b < 0)) ? 1 : 0));  // (Mth.floorDiv)
                else if (op == "%=") value = static_cast<int>((a % b + b) % b);                                        // (Mth.positiveModulo)
                else if (op == "<") value = std::min(value, other);
                else if (op == ">") value = std::max(value, other);
                else if (op == "><") std::swap(value, other);
                last = value;
            }
        }
        if (one) return say(tr("commands.scoreboard.players.operation.success.single", {shown(*target), who, std::to_string(last)}));
        return say(tr("commands.scoreboard.players.operation.success.multiple", {shown(*target), who}));
    }
    GameSession::Objective* o = objectiveNamed(arg("objective"));
    if (o == nullptr) return;
    if (has("enable")) {
        if (o->criteria != "trigger") return fail(tr("commands.scoreboard.players.enable.invalid"));
        int enabled = 0;
        for (const std::string& n : names) {
            o->scores[n];  // (an enabled holder has a score, zero if it had none)
            if (o->enabled.insert(n).second) ++enabled;
        }
        if (enabled == 0) return fail(tr("commands.scoreboard.players.enable.failed"));
        return say(tr(one ? "commands.scoreboard.players.enable.success.single" : "commands.scoreboard.players.enable.success.multiple", {shown(*o), who}));
    }
    const int amount = std::atoi(arg("score").c_str());
    int last = 0;
    if (has("set")) {
        for (const std::string& n : names) o->scores[n] = amount;
        return say(tr(one ? "commands.scoreboard.players.set.success.single" : "commands.scoreboard.players.set.success.multiple",
                      {shown(*o), who, std::to_string(amount)}));
    }
    const bool add = has("add");
    for (const std::string& n : names) {
        int& value = o->scores[n];
        value = static_cast<int>(add ? static_cast<long long>(value) + amount : static_cast<long long>(value) - amount);
        last = value;
    }
    const std::string key = std::string("commands.scoreboard.players.") + (add ? "add" : "remove") + (one ? ".success.single" : ".success.multiple");
    say(tr(key, {std::to_string(amount), shown(*o), who, std::to_string(last)}));
}

// trigger <objective> [add|set <value>] (TriggerCommand): the one score a player may change without being allowed to run commands.
void CommandRunner::triggerCommand() {
    const std::string name = arg("objective");
    const auto found = s.objectives_.find(name);
    if (found == s.objectives_.end()) return fail(tr("arguments.objective.notFound", {name}));
    GameSession::Objective& o = found->second;
    if (o.criteria != "trigger") return fail(tr("commands.trigger.failed.invalid"));
    const std::string holder = s.services_.playerName;
    if (o.enabled.erase(holder) == 0) return fail(tr("commands.trigger.failed.unprimed"));  // (using it disables it again)
    const std::string shown = "[" + o.display + "]";
    int& score = o.scores[holder];
    const std::string value = arg("value");
    if (has("set")) {
        score = std::atoi(value.c_str());
        return say(tr("commands.trigger.set.success", {shown, value}));
    }
    if (has("add")) {
        score = static_cast<int>(static_cast<long long>(score) + std::atoi(value.c_str()));
        return say(tr("commands.trigger.add.success", {shown, value}));
    }
    ++score;
    say(tr("commands.trigger.simple.success", {shown}));
}

void CommandRunner::store(const Store& into, int value) {
    if (into.kind == "score") {
        GameSession::Objective* o = nullptr;
        if (const auto found = s.objectives_.find(into.second); found != s.objectives_.end()) o = &found->second;
        if (o == nullptr) return fail(tr("arguments.objective.notFound", {into.second}));
        for (const std::string& holder : scoreHolders(into.target)) o->scores[holder] = value;
        return;
    }
    if (into.kind == "bossbar") {
        const std::string id = into.target.find(':') == std::string::npos ? "minecraft:" + into.target : into.target;
        const auto found = s.customBossBars_.find(id);
        if (found == s.customBossBars_.end()) return fail(tr("commands.bossbar.unknown", {id}));
        if (into.second == "max") found->second.max = std::max(1, value);
        else found->second.value = value;
        s.showBossBar(id, found->second);
        return;
    }
    args.emplace_back("storeTarget", into.target);
    const std::optional<DataTarget> target = dataTarget(into.kind, "storeTarget");
    args.pop_back();
    if (!target) return;
    std::optional<NbtTag> data = dataOf(*target);
    const std::optional<NbtPath> path = parseNbtPath(into.second);
    if (!data || !path) return;
    const double scaled = static_cast<double>(value) * into.scale;
    NbtTag tag;
    if (into.type == "float" || into.type == "double") {
        tag.type = into.type == "float" ? NbtTag::Type::Float : NbtTag::Type::Double;
        tag.real = scaled;
    } else {
        const NbtTag::Type type = into.type == "byte" ? NbtTag::Type::Byte : into.type == "short" ? NbtTag::Type::Short : into.type == "long" ? NbtTag::Type::Long : NbtTag::Type::Int;
        tag = NbtTag::ofInteger(type, static_cast<std::int64_t>(scaled));
    }
    if (setNbt(*data, *path, tag) != 0) setData(*target, *data);
}

void CommandRunner::setblock() {
    const Pos p = position(arg("pos"), true);
    if (!p.ok) return;
    const auto block = blockState(arg("block"));
    if (!block) return fail("Unknown block type '" + arg("block") + "'");
    const int x = static_cast<int>(p.x), y = static_cast<int>(p.y), z = static_cast<int>(p.z);
    if (y < kMinY || y >= kMaxY) return fail(tr("argument.pos.outofworld"));
    if (!s.renderer_.level().isLoaded(x, z)) return fail(tr("argument.pos.unloaded"));
    const Block old = s.renderer_.level().block(x, y, z);
    const std::string mode = has("destroy") ? "destroy" : has("keep") ? "keep" : "replace";
    if (mode == "keep" && !s.registry_->isAir(old)) return fail(tr("commands.setblock.failed"));
    // chest{Items:[...]}: what the block entity is to hold (BlockInput.place's tag).
    const std::string written = arg("block");
    const std::size_t brace = written.find('{');
    const std::optional<NbtTag> nbt = brace != std::string::npos ? parseSnbt(written.substr(brace)) : std::nullopt;
    if (brace != std::string::npos && (!nbt || nbt->type != NbtTag::Type::Compound)) return fail(tr("commands.setblock.failed"));
    if (mode == "destroy" && !s.registry_->isAir(old)) s.breakBlockAt(x, y, z, false);
    if (old == *block && mode != "destroy" && !nbt) return fail(tr("commands.setblock.failed"));
    s.setBlock(x, y, z, *block);
    if (nbt) {
        int slots = 0;
        const StorageKind kind = s.behaviours_ ? storageKindOf(*s.registry_, *s.behaviours_, *block, &slots) : storageKindOf(s.registry_->type(*block).name);
        if (kind != StorageKind::None) {
            const std::array<int, 3> at{x, y, z};
            if (kind == StorageKind::ModContainer) s.storages_.ensure(at, kind, slots);
            else s.storages_.ensure(at, kind);
            DataTarget target;
            target.kind = "block";
            target.pos = at;
            setData(target, *nbt);
        }
    }
    if (const Block placed = *block; s.support_ && s.support_->isLowerHalf(placed)) s.renderer_.setBlock(x, y + 1, z, s.support_->upperHalf(placed));  // (a tall plant or a door is two blocks)
    say(tr("commands.setblock.success", {std::to_string(x), std::to_string(y), std::to_string(z)}));
}

void CommandRunner::fillBlocks() {
    const Pos a = position(arg("from"), true), b = position(arg("to"), true);
    if (!a.ok || !b.ok) return;
    const auto block = blockState(arg("block"));
    if (!block) return fail("Unknown block type '" + arg("block") + "'");
    const int x0 = static_cast<int>(std::min(a.x, b.x)), x1 = static_cast<int>(std::max(a.x, b.x));
    const int y0 = static_cast<int>(std::min(a.y, b.y)), y1 = static_cast<int>(std::max(a.y, b.y));
    const int z0 = static_cast<int>(std::min(a.z, b.z)), z1 = static_cast<int>(std::max(a.z, b.z));
    if (y0 < kMinY || y1 >= kMaxY) return fail(tr("argument.pos.outofworld"));
    const long long volume = static_cast<long long>(x1 - x0 + 1) * (y1 - y0 + 1) * (z1 - z0 + 1);
    const std::string maxText = s.gameRules_.count("max_block_modifications") != 0 ? s.gameRules_.at("max_block_modifications") : "32768";
    if (volume > std::atoll(maxText.c_str())) return fail(tr("commands.fill.toobig", {maxText, std::to_string(volume)}));
    for (int x = x0; x <= x1; x += 16) {
        for (int z = z0; z <= z1; z += 16) {
            if (!s.renderer_.level().isLoaded(x, z) || !s.renderer_.level().isLoaded(std::min(x + 15, x1), std::min(z + 15, z1))) return fail(tr("argument.pos.unloaded"));
        }
    }
    const std::string mode = has("destroy") ? "destroy" : has("hollow") ? "hollow" : has("keep") ? "keep" : has("outline") ? "outline" : "replace";
    const std::string filter = arg("filter");
    const Block air = Block::Air;
    int changed = 0;
    s.renderer_.beginBatch();
    for (int y = y0; y <= y1; ++y) {
        for (int z = z0; z <= z1; ++z) {
            for (int x = x0; x <= x1; ++x) {
                const bool edge = x == x0 || x == x1 || y == y0 || y == y1 || z == z0 || z == z1;
                const Block old = s.renderer_.level().block(x, y, z);
                Block now = *block;
                if (mode == "hollow" && !edge) now = air;
                else if (mode == "outline" && !edge) continue;
                else if (mode == "keep" && !s.registry_->isAir(old)) continue;
                else if (mode == "replace" && !filter.empty() && !matches(old, filter)) continue;
                if (old == now) continue;
                if (mode == "destroy" && !s.registry_->isAir(old)) s.breakBlockAt(x, y, z, false);
                if (s.setBlock(x, y, z, now)) ++changed;
            }
        }
    }
    s.renderer_.endBatch();
    if (changed == 0) return fail(tr("commands.fill.failed"));
    result = changed;
    say(tr("commands.fill.success", {std::to_string(changed)}));
}

// /time set <time|marker>, add <time>, query <time|gametime|timeline>, pause, resume, rate <factor> (and the same after `of <clock>`: the Overworld's clock is the only one that runs)
void CommandRunner::timeCommand() {
    const std::string clock = "minecraft:overworld";
    if (has("pause")) {
        if (s.timePaused_) return fail(tr("commands.time.pause.already_paused", {clock}));
        s.timePaused_ = true;
        return say(tr("commands.time.pause", {clock}));
    }
    if (has("resume")) {
        if (!s.timePaused_) return fail(tr("commands.time.pause.already_running", {clock}));
        s.timePaused_ = false;
        return say(tr("commands.time.resume", {clock}));
    }
    if (has("rate")) {
        const double rate = std::atof(arg("rate").c_str());
        if (rate == s.timeRate_) return fail(tr("commands.time.rate.already_same", {clock, arg("rate")}));
        s.timeRate_ = rate;
        return say(tr("commands.time.rate", {clock, arg("rate")}));
    }
    if (has("query")) {
        if (has("gametime")) {
            result = static_cast<int>(s.gameTime_);
            return say(tr("commands.time.query.gametime", {std::to_string(s.gameTime_)}));
        }
        if (has("timeline")) {
            if (has("repetition")) return say(tr("commands.time.query.timeline.repetitions", {arg("timeline"), std::to_string(s.dayTime_ / daycycle::kTicksPerDay)}));
            return say(tr("commands.time.query.timeline", {arg("timeline"), std::to_string(s.dayTime_ % daycycle::kTicksPerDay)}));
        }
        // TimeCommand.queryTime: the clock's total ticks (not the time of day), as "Clock <clock> is at <ticks> tick(s)".
        result = static_cast<int>(s.dayTime_);
        return say(tr("commands.time.query.absolute", {clock, std::to_string(s.dayTime_)}));
    }
    long long ticks = 0;
    if (find("timemarker") != nullptr) {
        std::string marker = arg("timemarker");
        if (marker.rfind("minecraft:", 0) == 0) marker.erase(0, 10);
        if (marker == "day") ticks = 1000;
        else if (marker == "noon") ticks = 6000;
        else if (marker == "night") ticks = 13000;
        else if (marker == "midnight" || marker == "roll_village_siege") ticks = 18000;
        else if (marker == "wake_up_from_sleep") ticks = 0;
        else return fail(tr("commands.time.no_time_marker_found", {arg("timemarker"), clock}));
        // A marker is the next time of day that has it, not a day number: the day count stays.
        s.dayTime_ = s.dayTime_ - s.dayTime_ % daycycle::kTicksPerDay + ticks;
        if (s.dayTime_ < 0) s.dayTime_ = ticks;
        // TimeCommand.setTimeToTimeMarker: "Set <clock> to time marker <marker>".
        return say(tr("commands.time.set.time_marker", {clock, "minecraft:" + marker}));
    }
    const auto parsed = daycycle::parseTime(arg("time"));
    if (!parsed) return fail(timeArgumentError(arg("time")));
    ticks = *parsed;
    // TimeCommand.setTotalTicks: a set to the time the clock is at already fails (commands.time.set.already_at_time).
    if (!has("add") && s.dayTime_ == ticks) return fail(tr("commands.time.set.already_at_time", {clock, std::to_string(ticks)}));
    if (has("add")) s.dayTime_ += ticks;
    else s.dayTime_ = ticks;
    // TimeCommand.setTotalTicks / addTime: "Set <clock> to <ticks> tick(s)", with the clock's total after the change.
    say(tr("commands.time.set.absolute", {clock, std::to_string(s.dayTime_)}));
}

void CommandRunner::gamerule() {
    // gamerule <rule> [<value>]: the rule is the literal typed (with or without "minecraft:")
    std::string rule;
    for (const std::string& word : literals) {
        if (word != "gamerule") rule = stripNamespace(word);
    }
    if (defaultGameRules().count(rule) == 0) return fail("Unknown game rule '" + rule + "'");
    const std::string* value = find("value");
    if (value == nullptr) {
        const std::string now = s.gameRules_.count(rule) != 0 ? s.gameRules_.at(rule) : defaultGameRules().at(rule);
        return say(tr("commands.gamerule.query", {rule, now}));
    }
    // GameRulesCommand: a rule already at the value asked for is not changed, and that is a failure, not a success.
    const std::string current = s.gameRules_.count(rule) != 0 ? s.gameRules_.at(rule) : defaultGameRules().at(rule);
    if (current == *value) return fail(tr("commands.gamerule.not_set", {rule, *value}));
    s.gameRules_[rule] = *value;
    s.applyGameRule(rule, *value);
    say(tr("commands.gamerule.set", {rule, *value}));
}

namespace {
int xpForNextLevel(int level) { return level >= 30 ? 112 + (level - 30) * 9 : level >= 15 ? 37 + (level - 15) * 5 : 7 + level * 2; }
int pointsAtLevel(int level) {
    int total = 0;
    for (int l = 0; l < level; ++l) total += xpForNextLevel(l);
    return total;
}
}  // namespace

void CommandRunner::experience() {
    if (!picksPlayer(arg("target"))) return;
    const bool levels = has("levels");
    Vitals& v = s.vitals_;
    const int totalNow = pointsAtLevel(v.level) + static_cast<int>(v.progress * static_cast<float>(xpForNextLevel(v.level)));
    const auto setTotal = [&](int total) {
        total = std::max(total, 0);
        int level = 0;
        while (total >= xpForNextLevel(level)) total -= xpForNextLevel(level++);
        v.level = level;
        v.progress = static_cast<float>(total) / static_cast<float>(xpForNextLevel(level));
    };
    if (has("query")) {
        result = levels ? v.level : totalNow;
        return say(levels ? tr("commands.experience.query.levels", {s.services_.playerName, std::to_string(v.level)})
                          : tr("commands.experience.query.points", {s.services_.playerName, std::to_string(totalNow)}));
    }
    const int amount = std::atoi(arg("amount").c_str());
    if (has("set")) {
        if (amount < 0) return fail(tr("commands.experience.set.points.invalid"));
        if (levels) {
            v.level = amount;
            v.progress = 0.0f;
        } else {
            setTotal(amount);
        }
        return say(levels ? tr("commands.experience.set.levels.success.single", {std::to_string(amount), s.services_.playerName})
                          : tr("commands.experience.set.points.success.single", {std::to_string(amount), s.services_.playerName}));
    }
    if (levels) v.level = std::max(0, v.level + amount);
    else setTotal(totalNow + amount);
    say(levels ? tr("commands.experience.add.levels.success.single", {std::to_string(amount), s.services_.playerName})
               : tr("commands.experience.add.points.success.single", {std::to_string(amount), s.services_.playerName}));
}

void CommandRunner::difficulty() {
    static const char* kNames[] = {"peaceful", "easy", "normal", "hard"};
    std::string level;
    for (const std::string& word : literals) {
        for (const char* name : kNames) {
            if (word == name) level = word;
        }
    }
    if (level.empty()) return say(tr("commands.difficulty.query", {tr(std::string("options.difficulty.") + kNames[s.difficulty_])}));
    for (int i = 0; i < 4; ++i) {
        if (level != kNames[i]) continue;
        if (s.difficulty_ == i) return fail(tr("commands.difficulty.failure", {tr("options.difficulty." + level)}));
        s.setDifficulty(i);  // (a hardcore world stays Hard, as MinecraftServer.setDifficulty keeps it)
        result = i;
    }
    say(tr("commands.difficulty.success", {tr("options.difficulty." + level)}));
}

void CommandRunner::summon() {
    const std::string entity = stripNamespace(arg("entity"));
    Pos at = find("pos") != nullptr ? position(arg("pos"), false) : Pos{s.player_.x, s.player_.y, s.player_.z, true};
    if (!at.ok) return;
    if (std::abs(at.x) >= kWorldEdge * 1.5 || std::abs(at.z) >= kWorldEdge * 1.5 || std::abs(at.y) >= kWorldEdge) return fail(tr("commands.summon.invalidPosition"));
    const std::string nbt = arg("nbt");
    if (entity == "tnt") {
        // (EntityType.TNT is made whatever tnt_explodes says: with the rule off it just does not blow up)
        if (!s.physics_) return fail(tr("commands.summon.failed"));
        int fuse = 80;
        if (const std::size_t f = nbt.find("fuse:"); f != std::string::npos) fuse = std::atoi(nbt.c_str() + f + 5);
        s.physics_->spawnTnt(at.x, at.y, at.z, fuse);
    } else if (entity == "falling_block") {
        std::string name = "sand";
        if (const std::size_t n = nbt.find("Name:"); n != std::string::npos) {
            std::size_t q = nbt.find_first_of("\"'", n);
            if (q != std::string::npos) {
                const std::size_t e = nbt.find(nbt[q], q + 1);
                if (e != std::string::npos) name = nbt.substr(q + 1, e - q - 1);
            }
        }
        const auto block = s.registry_->find(name);
        if (!block || !s.physics_) return fail("Unknown block type '" + name + "'");
        s.physics_->spawnFalling(*block, at.x, at.y, at.z);
    } else if (entity == "item") {
        // {Item:{id:"...",count:n,components:{...}},Motion:[x,y,z],PickupDelay:n} (ItemEntity.readAdditionalSaveData); stone when none is given.
        const std::optional<NbtTag> given = nbt.empty() ? std::optional<NbtTag>(NbtTag::compound()) : parseSnbt(nbt);
        if (!given || given->type != NbtTag::Type::Compound) return fail(tr("commands.summon.failed"));
        std::string written = "stone";
        int count = 1;
        if (const NbtTag* item = given->get("Item")) {
            written = item->getString("id");
            count = std::max(1, static_cast<int>(item->getInt("count", 1)));
            if (const NbtTag* components = item->get("components"); components != nullptr && !components->fields.empty()) {
                std::string list;
                for (const auto& [name, value] : components->fields) list += (list.empty() ? "" : ",") + name + "=" + toSnbt(value);
                written += "[" + list + "]";
            }
        }
        const std::optional<ItemStack> made = itemArgument(written);
        if (!made) return;
        std::array<double, 3> motion{0.0, 0.0, 0.0};
        if (const NbtTag* list = given->get("Motion"); list != nullptr && list->items.size() == 3) {
            for (std::size_t n = 0; n < 3; ++n) motion[n] = std::atof(toSnbt(list->items[n]).c_str());
        }
        s.itemEntities_.spawn(made->copyWithCount(std::min(count, made->maxStackSize())), at.x, at.y, at.z, motion[0], motion[1], motion[2],
                              static_cast<int>(given->getInt("PickupDelay", 0)), s.randomFloat() * 6.2831855f);
    } else if (entity == "lightning_bolt") {
        // LightningBolt: it comes down on the block at its place, with the flash, the sounds, the fire it starts and what it does to the living.
        s.strikeLightning(static_cast<int>(std::floor(at.x)), static_cast<int>(std::floor(at.y)), static_cast<int>(std::floor(at.z)));
    } else if (entity == "area_effect_cloud") {
        s.summonAreaEffectCloud(at.x, at.y, at.z);
    } else if (entity == "breeze_wind_charge") {
        // BreezeWindCharge: a wind charge put down where the command is run, at rest, with no owner (no mob and no player is to blame for a burst). It bursts on
        // whatever it meets, as one the breeze shot does.
        if (!s.mobSim_) return fail(tr("commands.summon.failed"));
        s.mobSim_->shoot(Projectile::Kind::WindCharge, at.x, at.y, at.z, 0.0, 0.0, 0.0, 1.0f, 0);
    } else if (entity == "fishing_bobber") {
        // FishingHook.tick: a hook with no player to belong to is discarded on its first tick (getPlayerOwner null), so a bare summon leaves nothing.
    } else if (entity == "interaction" || entity == "marker" || entity == "ominous_item_spawner") {
        // Interaction and Marker draw nothing in the game, and an ominous item spawner shows only the item it holds, which a bare summon does not give it:
        // they are put down and not kept, since no selector of Falcon finds an entity of these kinds yet.
    } else if (entity == "experience_orb") {
        // ExperienceOrb.readAdditionalSaveData: {Value:n} is the experience it holds (none: 0). It is put down at rest, as the game's summon does.
        const std::optional<NbtTag> given = nbt.empty() ? std::optional<NbtTag>(NbtTag::compound()) : parseSnbt(nbt);
        if (!given || given->type != NbtTag::Type::Compound) return fail(tr("commands.summon.failed"));
        s.xpOrbs().spawn(static_cast<int>(given->getInt("Value", 0)), at.x, at.y, at.z, 0.0, 0.0, 0.0);
    } else if (s.mobSim_ && mobSpecies(entity) != nullptr) {
        if (s.difficulty_ == 0 && mobSpecies(entity)->kind == MobKind::Hostile) return fail(tr("commands.summon.failed.peaceful"));
        Mob* mob = s.mobSim_->spawn(entity, at.x, at.y, at.z, true);
        if (mob == nullptr) return fail(tr("commands.summon.failed"));
        mob->yaw = mob->yawo = s.randomFloat() * 360.0f - 180.0f;
        if (!nbt.empty()) {  // the entity's own tags over what it was made with (CustomName, Tags, Health, Age, Motion ...)
            const std::optional<NbtTag> given = parseSnbt(nbt);
            if (!given || given->type != NbtTag::Type::Compound) return fail(tr("commands.summon.failed"));
            DataTarget target;
            target.kind = "entity";
            target.entity = Target{false, mob->id, mob->x, mob->y, mob->z, mob->yaw, mob->headPitch, std::string()};
            std::optional<NbtTag> data = dataOf(target);
            if (!data) return;
            for (const auto& [key, value] : given->fields) {
                if (key == "CustomName" && value.type == NbtTag::Type::Compound) {  // a text component: its words are the name
                    data->put(key, NbtTag::ofString(plainText(component(toSnbt(value)))));
                } else {
                    data->put(key, value);
                }
            }
            data->put("PersistenceRequired", NbtTag::ofBool(true));
            setData(target, *data);
        }
    } else if (!s.summonBoat(entity, at.x, at.y, at.z)) {
        return fail("Falcon has no " + tr("entity.minecraft." + entity) + " yet");
    }
    say(tr("commands.summon.success", {tr("entity.minecraft." + entity)}));
}

void CommandRunner::spawnpoint(bool world) {
    Pos at = find("pos") != nullptr ? position(arg("pos"), true) : Pos{std::floor(s.player_.x), std::floor(s.player_.y), std::floor(s.player_.z), true};
    if (!at.ok) return;
    if (!world && find("targets") != nullptr && !picksPlayer(arg("targets"))) return;
    // The one spawn kept is the Overworld's (where a death sends the player home to).
    if (s.dimension_ != 0) return fail(tr("commands.setworldspawn.failure.not_overworld"));
    s.spawn_ = {at.x + 0.5, at.y, at.z + 0.5};
    s.spawnDimension_ = s.dimension_;
    s.spawnSet_ = true;
    s.personalSpawn_ = !world;
    s.spawnAnchor_ = s.spawnBed_ = false;
    if (world) s.worldSpawn_ = s.spawn_;
    s.spawnYaw_ = static_cast<float>(std::atof(arg("rotation").c_str()));  // ("yaw pitch": the yaw leads)
    const std::string rotation = arg("rotation");
    const std::string angle = rotation.empty() ? "0.0" : rotation.substr(0, rotation.find(' '));
    if (world) return say(tr("commands.setworldspawn.success", {std::to_string(static_cast<int>(at.x)), std::to_string(static_cast<int>(at.y)), std::to_string(static_cast<int>(at.z)), angle}));
    say(tr("commands.spawnpoint.success.single", {std::to_string(static_cast<int>(at.x)), std::to_string(static_cast<int>(at.y)), std::to_string(static_cast<int>(at.z)), angle, "minecraft:overworld", s.services_.playerName}));
}

void CommandRunner::help() {
    const CommandTree& tree = *s.commands_;
    if (const std::string* name = find("command")) {
        std::string first = stripNamespace(name->substr(0, name->find(' ')));
        const CommandNode* node = tree.resolve({first});
        if (node == nullptr || (node->restricted && !s.info_.allowCommands)) return fail(tr("commands.help.failed"));
        const CommandNode& target = tree.continuation(*node);
        for (const auto& child : target.children) {
            if (child->restricted && !s.info_.allowCommands) continue;
            say("/" + first + " " + child->usageText() + (child->children.empty() ? "" : " ..."));
        }
        return say(commandUsageLine(tree, *node, s.info_.allowCommands));
    }
    for (const auto& root : tree.root().children) {
        if (root->restricted && !s.info_.allowCommands) continue;
        say(commandUsageLine(tree, *root, s.info_.allowCommands));
    }
}

// The slot of a player, a mob or a container that a slot name means (SlotRanges); null when it has none of that name.
ItemStack* CommandRunner::slotOf(const DataTarget& target, const std::string& name) {
    const auto number = [&](const std::string& prefix) { return name.rfind(prefix, 0) == 0 && name.size() > prefix.size() ? std::atoi(name.c_str() + prefix.size()) : -1; };
    if (target.kind == "block") {
        BlockStorage* storage = s.storages_.find(target.pos);
        const int slot = number("container.");
        return storage != nullptr && slot >= 0 && slot < storage->items.size() ? &storage->items.item(slot) : nullptr;
    }
    if (!target.entity.player) {
        Mob* mob = s.mobSim_ != nullptr ? s.mobSim_->find(target.entity.mobId) : nullptr;
        if (mob == nullptr) return nullptr;
        const int slot = name == "weapon" || name == "weapon.mainhand" ? kMobHand
                         : name == "armor.head"                        ? kMobHead
                         : name == "armor.chest"                       ? kMobChest
                         : name == "armor.legs"                        ? kMobLegs
                         : name == "armor.feet"                        ? kMobFeet
                                                                       : -1;
        return slot >= 0 ? &mob->equipment[static_cast<std::size_t>(slot)] : nullptr;
    }
    int slot = -1;
    if (name == "weapon" || name == "weapon.mainhand") slot = s.inventory_.selected;
    else if (name == "weapon.offhand") slot = Inventory::kOffhand;
    else if (name == "armor.feet") slot = Inventory::kFeet;
    else if (name == "armor.legs") slot = Inventory::kLegs;
    else if (name == "armor.chest") slot = Inventory::kChest;
    else if (name == "armor.head") slot = Inventory::kHead;
    else if (const int h = number("hotbar."); h >= 0 && h < 9) slot = h;
    else if (const int i = number("inventory."); i >= 0 && i < 27) slot = 9 + i;
    else if (const int c = number("container."); c >= 0 && c < 36) slot = c;
    if (slot >= 0) return &s.inventory_.item(slot);
    const int ender = number("enderchest.");
    return ender >= 0 && ender < s.enderChest_.size() ? &s.enderChest_.item(ender) : nullptr;
}

// item replace|override entity|block <target> <slot> with <item> [<count>] | from entity|block <source> <slot> (ItemCommands)
void CommandRunner::itemReplace() {
    if (literals.size() < 3 || (!has("replace") && !has("override")) || (!has("with") && !has("from")) || find("modifier") != nullptr) {
        return unsupported("/item with that form");
    }
    const std::optional<DataTarget> target = dataTarget(literals[2], "target");
    if (!target) return;
    const std::string slotName = arg("slots");
    ItemStack stack;
    if (has("with")) {
        const std::optional<ItemStack> made = itemArgument(arg("item"));
        if (!made) return;
        const int count = find("count") != nullptr ? std::atoi(arg("count").c_str()) : 1;
        stack = made->copyWithCount(std::min(count, made->maxStackSize()));
    } else {
        const std::optional<DataTarget> source = dataTarget(literals.back(), "source");
        if (!source) return;
        const ItemStack* from = slotOf(*source, arg("sourceSlots"));
        if (from == nullptr) return fail(tr("commands.item.source.no_such_slot", {arg("sourceSlots")}));
        stack = *from;
    }
    ItemStack* slot = slotOf(*target, slotName);
    if (slot == nullptr) return fail(tr("commands.item.target.no_such_slot", {slotName}));
    *slot = stack;
    if (target->kind == "block") {
        if (BlockStorage* storage = s.storages_.find(target->pos)) storage->items.setChanged();
        return say(tr("commands.item.block.set.success", {std::to_string(target->pos[0]), std::to_string(target->pos[1]), std::to_string(target->pos[2]),
                                                          "[" + itemDisplayName(stack, s.services_.language) + "]"}));
    }
    say(tr("commands.item.entity.set.success.single", {target->entity.name, "[" + itemDisplayName(stack, s.services_.language) + "]"}));
}

// MessageArgument.Message.resolveComponent: a selector written in a message stands for the names of who it picks ("say hello @p"). Only with
// cheats on, as for anyone who may not use selectors the text stays as typed.
std::string CommandRunner::resolveMessage(const std::string& text) {
    if (!s.commandContext().cheats) return text;
    std::string out;
    std::size_t i = 0;
    while (i < text.size()) {
        if (text[i] != '@' || i + 1 >= text.size() || std::string("aeprsn").find(text[i + 1]) == std::string::npos) {
            out += text[i++];
            continue;
        }
        std::size_t end = i + 2;
        if (end < text.size() && text[end] == '[') {
            int depth = 0;
            char quote = 0;
            for (; end < text.size(); ++end) {
                const char ch = text[end];
                if (quote != 0) {
                    if (ch == '\\') ++end;
                    else if (ch == quote) quote = 0;
                    continue;
                }
                if (ch == '"' || ch == '\'') quote = ch;
                if (ch == '[' || ch == '{') ++depth;
                if ((ch == ']' || ch == '}') && --depth == 0) break;
            }
            if (end >= text.size()) {  // never closed: not a selector
                out += text.substr(i);
                break;
            }
            ++end;
        }
        std::string names;
        for (const Target& t : targets(text.substr(i, end - i), false)) names += (names.empty() ? "" : ", ") + t.name;
        out += names;
        i = end;
    }
    return out;
}

// (chat, not feedback: send_command_feedback does not silence these)
void CommandRunner::messageCommands() {
    // What the line is signed with: the player, or the mob /execute as made it say it.
    const std::string name = s.teamedName(selfName.empty() ? s.services_.playerName : selfName);
    if (command == "say") return s.addChatMessage(tr("chat.type.announcement", {name, resolveMessage(arg("message"))}));
    if (command == "me") return s.addChatMessage(tr("chat.type.emote", {name, resolveMessage(arg("action"))}));
    if (command == "msg") {
        if (!picksPlayer(arg("targets"))) return;
        s.addChatMessage(std::string(kSection) + "7" + kSection + "o" + tr("commands.message.display.outgoing", {name, resolveMessage(arg("message"))}));
        s.addChatMessage(std::string(kSection) + "7" + kSection + "o" + tr("commands.message.display.incoming", {name, resolveMessage(arg("message"))}));
        return;
    }
    if (command == "tellraw") {
        // The names in it are worked out for each reader; the colours and the click and hover events stay (TellRawCommand).
        if (!picksPlayer(arg("targets"))) return;
        if (const std::optional<std::string> resolved = componentJson(arg("message"))) s.addChatComponent(*resolved);
        return;
    }
    unsupported("/" + command);
}

// ---- /effect (EffectCommands) ---------------------------------------------------------------------------------
// effect clear [<targets>] [<effect>] and effect give <targets> <effect> [<seconds>|infinite] [<amplifier>] [<hideParticles>]. The player's effects are
// the session's (GameSession::addEffect), a mob's are the simulation's (Mobs::addEffect).
void CommandRunner::effectCommand() {
    const std::string named = stripNamespace(arg("effect"));
    if (has("clear")) {
        const std::vector<Target> picked = targets(find("targets") != nullptr ? arg("targets") : "@s");
        if (picked.empty()) return;
        int cleared = 0;
        std::string clearedName = s.services_.playerName;
        for (const Target& t : picked) {
            if (!t.player) {
                Mob* mob = s.mobSim_ != nullptr ? s.mobSim_->find(t.mobId) : nullptr;
                if (mob == nullptr) continue;
                const std::size_t had = mob->effects.size();
                const bool boosted = mob->effectLevel("health_boost") > 0;
                std::erase_if(mob->effects, [&](const Mob::Effect& e) { return named.empty() || e.id == named; });
                mob->settleEffects(boosted);
                if (mob->effects.size() == had) continue;
                clearedName = t.name;
                ++cleared;
                continue;
            }
            if (named.empty()) {
                if (s.activeEffects().empty()) continue;
                const std::vector<GameSession::ActiveEffect> running = s.activeEffects();
                for (const GameSession::ActiveEffect& e : running) s.removeEffect(e.id);
                ++cleared;
            } else {
                if (!s.hasEffect(named)) continue;
                s.removeEffect(named);
                ++cleared;
            }
        }
        if (cleared == 0) return fail(tr(named.empty() ? "commands.effect.clear.everything.failed" : "commands.effect.clear.specific.failed"));
        const std::string effectName = named.empty() ? std::string() : tr("effect.minecraft." + named);
        if (cleared == 1) {
            return say(tr(named.empty() ? "commands.effect.clear.everything.success.single" : "commands.effect.clear.specific.success.single",
                          {effectName, clearedName}));
        }
        return say(tr(named.empty() ? "commands.effect.clear.everything.success.multiple" : "commands.effect.clear.specific.success.multiple",
                      {effectName, std::to_string(cleared)}));
    }
    if (named.empty()) return fail("Usage: /effect give <targets> <effect> [<seconds>] [<amplifier>] [<hideParticles>]");
    const CommandContext context = s.commandContext();  // (the registry names the session reads once and keeps)
    const std::vector<std::string>& known = context.names("minecraft:mob_effect");
    // ResourceArgument.ERROR_UNKNOWN_RESOURCE: "Can't find element '<id>' of type '<registry>'" (minecraft:mob_effect).
    if (std::find(known.begin(), known.end(), "minecraft:" + named) == known.end()) {
        return fail(tr("argument.resource.not_found", {"minecraft:" + named, "minecraft:mob_effect"}));
    }
    const std::vector<Target> picked = targets(arg("targets"));
    if (picked.empty()) return;
    // Infinite (the game's -1) is kept as a duration long enough that no life of a world reaches its end.
    int duration = 20 * 60 * 60 * 24;  // (a day: EffectCommands' own default when no time is given)
    if (has("infinite")) duration = 1'000'000'000;
    else if (find("seconds") != nullptr) duration = std::max(1, std::atoi(arg("seconds").c_str())) * 20;
    const int amplifier = find("amplifier") != nullptr ? std::max(0, std::atoi(arg("amplifier").c_str())) : 0;
    const bool showIcon = arg("hideParticles") != "true";
    int given = 0;
    std::string givenTo = s.services_.playerName;
    for (const Target& t : picked) {
        if (t.player) {
            s.addEffect(named, duration, amplifier, showIcon);
        } else {
            if (s.mobSim_ == nullptr || s.mobSim_->find(t.mobId) == nullptr) continue;
            s.mobSim_->addEffect(t.mobId, named, duration, amplifier);
            givenTo = t.name;
        }
        ++given;
    }
    if (given == 0) return fail(tr("commands.effect.give.failed"));
    const std::string name = tr("effect.minecraft." + named) + (amplifier > 0 ? " " + tr("enchantment.level." + std::to_string(amplifier + 1)) : "");
    if (given == 1) return say(tr("commands.effect.give.success.single", {name, givenTo}));
    say(tr("commands.effect.give.success.multiple", {name, std::to_string(given)}));
}

// ---- /enchant (EnchantCommand) ----------------------------------------------------------------------------------
// enchant <targets> <enchantment> [<level>]: the enchantment goes on the item in the player's main hand, under the same rules the game keeps (the
// item must be one it supports, and the level no higher than its own maximum). A mob's is the one in its hand.
void CommandRunner::enchant() {
    const std::vector<Target> picked = targets(arg("targets"));
    if (picked.empty()) return;
    const Target& who = picked.front();
    const EnchantmentRegistry* registry = s.enchantments();
    const std::string id = "minecraft:" + stripNamespace(arg("enchantment"));
    const EnchantmentDef* def = registry != nullptr ? registry->find(id) : nullptr;
    if (def == nullptr) return fail(tr("argument.resource.not_found", {id, "minecraft:enchantment"}));  // ResourceArgument.ERROR_UNKNOWN_RESOURCE
    Mob* mob = !who.player && s.mobSim_ != nullptr ? s.mobSim_->find(who.mobId) : nullptr;
    if (!who.player && mob == nullptr) return fail(tr("commands.enchant.failed.entity", {who.name}));
    ItemStack& held = who.player ? s.inventory_.item(s.inventory_.selected) : mob->equipment[kMobHand];
    const std::string whoName = who.player ? s.services_.playerName : who.name;
    if (held.isEmpty()) return fail(tr("commands.enchant.failed.itemless", {whoName}));
    if (!def->supports(held.item)) {
        return fail(tr("commands.enchant.failed.incompatible", {"[" + itemDisplayName(held, s.services_.language) + "]"}));
    }
    const int level = find("level") != nullptr ? std::atoi(arg("level").c_str()) : 1;
    if (level > def->maxLevel) {
        return fail(tr("commands.enchant.failed.level",
                       {std::to_string(level), tr("enchantment.minecraft." + stripNamespace(id))}));
    }
    if (level <= enchantmentLevel(held, id)) return fail(tr("commands.enchant.failed"));
    applyEnchantment(held, id, level);
    say(tr("commands.enchant.success.single", {enchantmentDisplayName(id, level, s.services_.language, def->maxLevel), whoName}));
}

// ---- /damage (DamageCommand) ------------------------------------------------------------------------------------
// damage <target> <amount> [<damage type>] [at <pos>| by <entity> [from <cause>]]. The amount is in half hearts and goes in through the game's own
// hurt(): the armor, the absorption hearts and the half second of invulnerability all answer it. The damage type only decides what the protection
// family does (DamageKind): Falcon does not read the game's damage_type data for this.
void CommandRunner::damageCommand() {
    const std::vector<Target> picked = targets(arg("target"));
    if (picked.empty()) return;
    const float amount = static_cast<float>(std::atof(arg("amount").c_str()));
    std::string type = stripNamespace(arg("damageType"));
    DamageKind kind = DamageKind::Generic;
    if (type == "fire" || type == "on_fire" || type == "in_fire" || type == "lava" || type == "hot_floor") kind = DamageKind::Fire;
    else if (type == "explosion" || type == "player_explosion") kind = DamageKind::Explosion;
    else if (type == "arrow" || type == "mob_projectile" || type == "trident" || type == "fireball" || type == "thrown" || type == "spit") kind = DamageKind::Projectile;
    else if (type == "fall" || type == "fly_into_wall" || type == "stalagmite") kind = DamageKind::Fall;
    else if (type == "out_of_world" || type == "generic_kill") kind = DamageKind::OutOfWorld;
    // Who the blow came from, for the knockback a mob takes (the game's DamageSource.getSourcePosition).
    double fromX = origin.x, fromZ = origin.z;
    if (const std::string* at = find("location")) {
        const Pos p = position(*at, false);
        if (!p.ok) return;
        fromX = p.x;
        fromZ = p.z;
    } else if (find("entity") != nullptr) {
        const std::vector<Target> by = targets(arg("entity"), false);
        if (!by.empty()) {
            fromX = by.front().x;
            fromZ = by.front().z;
        }
    }
    // The damage type's message id (data/minecraft/damage_type): its own name in camel case but for a few.
    std::string cause;
    for (std::size_t i = 0; i < type.size(); ++i) {
        if (type[i] == '_' && i + 1 < type.size()) cause += static_cast<char>(std::toupper(static_cast<unsigned char>(type[++i])));
        else cause += type[i];
    }
    if (cause == "mobAttack" || cause == "playerAttack" || cause == "mobProjectile") cause = "mob";
    else if (cause == "enderPearl") cause = "fall";
    else if (cause.empty()) cause = "generic";
    int hit = 0;
    for (const Target& t : picked) {
        if (t.player) {
            if (s.hurt(amount, /*bypassCooldown=*/kind == DamageKind::OutOfWorld, /*bypassArmor=*/kind == DamageKind::OutOfWorld, kind, cause.c_str())) ++hit;
        } else if (s.mobSim_ != nullptr) {
            Mob* mob = s.mobSim_->find(t.mobId);
            if (mob == nullptr || mob->dead()) continue;
            mob->invulnerable = 0;
            if (s.mobSim_->hurt(mob->id, amount, fromX, fromZ, 0.0f, false, kind == DamageKind::OutOfWorld, 0, 0.0f, kind == DamageKind::OutOfWorld)) ++hit;
        }
    }
    if (hit == 0) return fail(tr("commands.damage.invulnerable"));
    const std::string name = picked.size() == 1 ? picked.front().name : std::to_string(hit) + " entities";
    say(tr("commands.damage.success", {decimals(amount), name}));
}

// ---- /particle (ParticleCommand) --------------------------------------------------------------------------------
namespace {

// The entries of a braced option list, split at the commas that are not inside a [list].
std::vector<std::string> optionEntries(const std::string& text) {
    std::vector<std::string> entries;
    std::string current;
    int depth = 0;
    for (const char c : text) {
        if (c == '[') ++depth;
        if (c == ']') --depth;
        if (c == ',' && depth == 0) {
            entries.push_back(current);
            current.clear();
            continue;
        }
        current.push_back(c);
    }
    if (!current.empty()) entries.push_back(current);
    return entries;
}

// "[1.0,0.0,0.0]" is the numbers in it; anything else is not a list of numbers and gives none.
std::vector<double> optionNumbers(std::string value) {
    if (!value.empty() && value.front() == '[') value.erase(0, 1);
    if (!value.empty() && value.back() == ']') value.pop_back();
    for (char& c : value) {
        if (c == ',') c = ' ';
    }
    std::vector<double> numbers;
    std::istringstream in(value);
    double number = 0.0;
    while (in >> number) numbers.push_back(number);
    return numbers;
}

// A colour the way the game's codecs take one (ExtraCodecs.RGB_COLOR_CODEC): a packed number (decimal or 0x hex), or [r, g, b] of 0 to 1.
std::array<float, 3> optionColour(const std::string& value) {
    if (!value.empty() && value.front() == '[') {
        const std::vector<double> n = optionNumbers(value);
        if (n.size() >= 3) return {static_cast<float>(n[0]), static_cast<float>(n[1]), static_cast<float>(n[2])};
        return {1.0f, 1.0f, 1.0f};
    }
    const long long packed = std::strtoll(value.c_str(), nullptr, 0);
    return {static_cast<float>((packed >> 16) & 255) / 255.0f, static_cast<float>((packed >> 8) & 255) / 255.0f, static_cast<float>(packed & 255) / 255.0f};
}

// The options in braces after a particle's name, in the game's own syntax (each type's codec): "dust{color:[1.0,0.0,0.0],scale:2}",
// "dust_color_transition{from_color:...,to_color:...,scale:1}", "entity_effect{color:...}" and "trail{target:[x,y,z],color:...,duration:20}". A key the type
// does not have is ignored, and a value the codec would refuse keeps its default.
ParticleOptions particleOptionsOf(const std::string& name, std::string braces) {
    ParticleOptions options;
    if (!braces.empty() && braces.front() == '{') braces.erase(0, 1);
    if (!braces.empty() && braces.back() == '}') braces.pop_back();
    for (const std::string& entry : optionEntries(braces)) {
        const std::size_t colon = entry.find(':');
        if (colon == std::string::npos) continue;
        const std::string key = entry.substr(0, colon);
        const std::string value = entry.substr(colon + 1);
        if (key == "color" || key == "from_color") {
            options.colour = optionColour(value);
        } else if (key == "to_color") {
            options.toColour = optionColour(value);
        } else if (key == "scale") {
            options.scale = std::clamp(static_cast<float>(std::atof(value.c_str())), 0.01f, 4.0f);  // (DustParticleOptions' codec: 0.01 to 4)
        } else if (key == "target") {
            const std::vector<double> n = optionNumbers(value);
            if (n.size() >= 3) options.target = {n[0], n[1], n[2]};
        } else if (key == "duration") {
            options.duration = std::max(0, std::atoi(value.c_str()));
        }
    }
    // Only the types that take options do; the others are drawn as they always were (the same list as the packet's, see particleOptionsOf in
    // game_session_remote.cpp).
    if (name != "dust" && name != "dust_color_transition" && name != "entity_effect" && name != "trail") return ParticleOptions();
    return options;
}

}  // namespace

// particle <name> [<pos> [<delta> <speed> <count>] [force|normal] [<viewers>]]. The pictures come from this game's own particles/*.json through the
// particle engine's sprite atlas, so a name its assets do not have is not drawn (the engine says so by taking none of them). The options a few particles
// take ("dust{color:...,scale:...}", "trail{target:...,duration:...}") are read as the game's codecs read them; "block{block_state:...}" is not.
void CommandRunner::particleCommand() {
    std::string name = arg("name");
    const std::size_t brace = name.find('{');
    const std::string braces = brace != std::string::npos ? name.substr(brace) : std::string();
    if (brace != std::string::npos) name.erase(brace);
    name = stripNamespace(name);
    const ParticleOptions options = particleOptionsOf(name, braces);
    Pos at{origin.x, origin.y, origin.z, true};
    if (find("pos") != nullptr) {
        at = position(arg("pos"), false);
        if (!at.ok) return;
    }
    // ParticleCommand's own defaults: no delta, no speed, count 0 (one particle, whose velocity is the speed times the box - zero - and the particle's
    // scatter on top). The server sends this as a level_particles packet, so the client scatters it exactly as ClientPacketListener.handleParticleEvent
    // does (GameSession::addLevelParticles: nextGaussian() * box and nextGaussian() * speed for DEFAULT).
    Pos delta{0.0, 0.0, 0.0, true};
    if (find("delta") != nullptr) {
        delta = position(arg("delta"), false);
        if (!delta.ok) return;
    }
    const float speed = find("speed") != nullptr ? static_cast<float>(std::atof(arg("speed").c_str())) : 0.0f;
    const int count = find("count") != nullptr ? std::min(4096, std::max(0, std::atoi(arg("count").c_str()))) : 0;
    const bool force = std::find(literals.begin(), literals.end(), "force") != literals.end();
    if (!s.particles().hasSprites(name)) return fail(tr("commands.particle.failed") + " (this game's assets have no particle '" + name + "')");
    s.addLevelParticles(name, at.x, at.y, at.z, delta.x, delta.y, delta.z, speed, speed, speed, count, 0, force, options);
    say(tr("commands.particle.success", {name}));
}

// ---- /playsound and /stopsound (PlaySoundCommand, StopSoundCommand) -----------------------------------------------
// playsound <sound> <source> <targets> [<pos> <volume> <pitch> <minVolume>]: the sound events are the game's own (sounds.json), and Falcon's sound
// system plays one by its event name, so the event id without its namespace is what is handed over.
void CommandRunner::playSoundCommand() {
    std::string event = stripNamespace(arg("sound"));
    // The source literal is one of the tree's own ("master", "block", "hostile", ...); it is read back from the literals typed.
    SoundSource source = SoundSource::Master;
    for (const std::string& word : literals) {
        for (int i = 0; i < kSoundSourceCount; ++i) {
            if (word == soundSourceName(static_cast<SoundSource>(i))) source = static_cast<SoundSource>(i);
        }
    }
    if (!picksPlayer(arg("targets"))) return;
    const float volume = find("volume") != nullptr ? static_cast<float>(std::atof(arg("volume").c_str())) : 1.0f;
    const float pitch = find("pitch") != nullptr ? static_cast<float>(std::atof(arg("pitch").c_str())) : 1.0f;
    std::array<double, 3> at{origin.x, origin.y, origin.z};
    if (find("pos") != nullptr) {
        const Pos p = position(arg("pos"), false);
        if (!p.ok) return;
        at = {p.x, p.y, p.z};
    }
    // PlaySoundCommand.playSound: a sound carries 16 blocks, more when louder than 1. Beyond that a minVolume has it played two blocks
    // from the listener towards where it was, at that volume; without one the command fails.
    const float minVolume = find("minVolume") != nullptr ? static_cast<float>(std::atof(arg("minVolume").c_str())) : 0.0f;
    const double reach = volume > 1.0f ? static_cast<double>(volume) * 16.0 : 16.0;
    const double dx = at[0] - s.player_.x, dy = at[1] - s.player_.y, dz = at[2] - s.player_.z;
    const double distance = std::sqrt(dx * dx + dy * dy + dz * dz);
    float heard = volume;
    if (distance > reach) {
        if (minVolume <= 0.0f) return fail(tr("commands.playsound.failed"));
        at = {s.player_.x + dx / distance * 2.0, s.player_.y + dy / distance * 2.0, s.player_.z + dz / distance * 2.0};
        heard = minVolume;
    }
    s.playWorldSound(event, source, heard, pitch, &at);
    say(tr("commands.playsound.success.single", {event, s.services_.playerName}));
}

// stopsound <targets> [<source>] [<sound>]: every voice of that category (or that one event) is stopped. The sound system keeps what it started, so
// a sound that is already gone is simply not found.
void CommandRunner::stopSoundCommand() {
    if (!picksPlayer(arg("targets"))) return;
    std::string source;
    for (const std::string& word : literals) {
        for (int i = 0; i < kSoundSourceCount; ++i) {
            if (word == soundSourceName(static_cast<SoundSource>(i))) source = word;
        }
    }
    const std::string event = find("sound") != nullptr ? stripNamespace(arg("sound")) : std::string();
    const int stopped = s.services_.sounds.stopWhere(event, source);
    result = stopped;  // (the game reports success whether or not anything was playing)
    if (!event.empty() && source.empty()) return say(tr("commands.stopsound.success.sourceless.sound", {event}));
    if (!event.empty()) return say(tr("commands.stopsound.success.source.sound", {event, source}));
    if (!source.empty()) return say(tr("commands.stopsound.success.source.any", {source}));
    say(tr("commands.stopsound.success.sourceless.any"));
}

// ---- /clone (CloneCommands) -------------------------------------------------------------------------------------
// clone <begin> <end> <destination> [replace|masked|filtered <filter>|strict ...] [normal|force|move]. The source box is read into memory first, so a
// copy that runs into itself is the game's overlap error rather than a half-copied box (unless "force"). What a chest or a furnace holds goes with
// its block, and what stood where a copy lands is cleared without spilling (Clearable.tryClear).
void CommandRunner::cloneBlocks() {
    const Pos begin = position(arg("begin"), true), end = position(arg("end"), true), dest = position(arg("destination"), true);
    if (!begin.ok || !end.ok || !dest.ok) return;
    if (find("targetDimension") != nullptr || find("sourceDimension") != nullptr) return fail("Falcon cannot clone between dimensions yet");
    if (has("strict")) return fail("Falcon cannot clone from another dimension's blocks with 'strict' yet (it compares block entities, which are not read here)");
    const int x0 = static_cast<int>(std::min(begin.x, end.x)), x1 = static_cast<int>(std::max(begin.x, end.x));
    const int y0 = static_cast<int>(std::min(begin.y, end.y)), y1 = static_cast<int>(std::max(begin.y, end.y));
    const int z0 = static_cast<int>(std::min(begin.z, end.z)), z1 = static_cast<int>(std::max(begin.z, end.z));
    const int dx = static_cast<int>(dest.x) - x0, dy = static_cast<int>(dest.y) - y0, dz = static_cast<int>(dest.z) - z0;
    if (y0 < kMinY || y1 >= kMaxY || y0 + dy < kMinY || y1 + dy >= kMaxY) return fail(tr("argument.pos.outofworld"));
    const long long volume = static_cast<long long>(x1 - x0 + 1) * (y1 - y0 + 1) * (z1 - z0 + 1);
    const std::string maxText = s.gameRules_.count("max_block_modifications") != 0 ? s.gameRules_.at("max_block_modifications") : "32768";
    if (volume > std::atoll(maxText.c_str())) return fail(tr("commands.clone.toobig", {maxText, std::to_string(volume)}));
    // The two boxes may not share a cell unless the command says "force" (CloneCommands: the copy would read what it had already written).
    const bool overlap = x0 + dx <= x1 && x1 + dx >= x0 && y0 + dy <= y1 && y1 + dy >= y0 && z0 + dz <= z1 && z1 + dz >= z0;
    if (overlap && !has("force")) return fail(tr("commands.clone.overlap"));
    for (int x = std::min(x0, x0 + dx); x <= std::max(x1, x1 + dx); x += 16) {
        for (int z = std::min(z0, z0 + dz); z <= std::max(z1, z1 + dz); z += 16) {
            if (!s.renderer_.level().isLoaded(x, z)) return fail(tr("argument.pos.unloaded"));
        }
    }
    const bool masked = has("masked"), filtered = has("filtered");
    const std::string filter = arg("filter");
    std::vector<Block> source(static_cast<std::size_t>(volume), Block::Air);
    std::size_t i = 0;
    for (int y = y0; y <= y1; ++y) {
        for (int z = z0; z <= z1; ++z) {
            for (int x = x0; x <= x1; ++x) source[i++] = s.renderer_.level().block(x, y, z);
        }
    }
    // The contents of the containers being copied, by their place in `source`.
    struct Held {
        StorageKind kind;
        std::vector<ItemStack> items;
        FurnaceState furnace;
    };
    std::map<std::size_t, Held> held;
    i = 0;
    for (int y = y0; y <= y1; ++y) {
        for (int z = z0; z <= z1; ++z) {
            for (int x = x0; x <= x1; ++x, ++i) {
                BlockStorage* storage = s.storages_.find({x, y, z});
                if (storage == nullptr || (masked && s.registry_->isAir(source[i])) || (filtered && !matches(source[i], filter))) continue;
                Held kept{storage->kind, {}, storage->furnace};
                for (int slot = 0; slot < storage->items.size(); ++slot) kept.items.push_back(storage->items.item(slot));
                held.emplace(i, std::move(kept));
            }
        }
    }
    const bool move = has("move");
    int changed = 0;
    s.renderer_.beginBatch();
    const auto copied = [&](Block b) { return !(masked && s.registry_->isAir(b)) && !(filtered && !matches(b, filter)); };
    // CloneCommands empties everything it moves before it places anything: clearing as it went would erase copies that landed on the source.
    if (move) {
        i = 0;
        for (int y = y0; y <= y1; ++y) {
            for (int z = z0; z <= z1; ++z) {
                for (int x = x0; x <= x1; ++x) {
                    if (!copied(source[i++])) continue;
                    s.storages_.take({x, y, z});  // (moved, not broken: nothing spills)
                    s.setBlock(x, y, z, Block::Air);
                }
            }
        }
    }
    i = 0;
    for (int y = y0; y <= y1; ++y) {
        for (int z = z0; z <= z1; ++z) {
            for (int x = x0; x <= x1; ++x) {
                const Block old = source[i++];
                if (!copied(old)) continue;
                const std::array<int, 3> to{x + dx, y + dy, z + dz};
                s.storages_.take(to);
                const bool placed = s.setBlock(to[0], to[1], to[2], old);
                const auto kept = held.find(i - 1);
                if (kept != held.end()) {
                    BlockStorage& made = s.storages_.ensure(to, kept->second.kind, static_cast<int>(kept->second.items.size()));
                    for (std::size_t slot = 0; slot < kept->second.items.size(); ++slot) made.items.item(static_cast<int>(slot)) = kept->second.items[slot];
                    made.furnace = kept->second.furnace;
                    made.items.setChanged();
                }
                if (placed || kept != held.end()) ++changed;
            }
        }
    }
    s.renderer_.endBatch();
    if (changed == 0) return fail(tr("commands.clone.failed"));
    result = changed;
    say(tr("commands.clone.success", {std::to_string(changed)}));
}

// ---- /random (RandomCommand) ------------------------------------------------------------------------------------
// random value <range> | random roll <range> [<sequence>]. The world has one sequence here (the session's own dice), so the sequence name is accepted
// and ignored; reset is not offered because there is no sequence state to reset.
void CommandRunner::randomCommand() {
    if (has("reset")) return fail("Falcon keeps no random sequences to reset");
    const std::string text = arg("range");
    double lo = 0.0, hi = 0.0;
    if (!parseCommandRange(text, true, lo, hi)) return fail("Invalid range '" + text + "'");
    // RandomCommand: a range on its own is both ends; "5.." is 5 to the largest integer.
    if (hi - lo + 1.0 >= 2147483647.0) return fail(tr("commands.random.error.range_too_large"));
    if (hi < lo) return fail(tr("commands.random.error.range_too_small"));
    const int value = static_cast<int>(lo) + static_cast<int>(s.randomFloat() * static_cast<float>(hi - lo + 1.0));
    result = value;
    if (has("roll")) return say(tr("commands.random.roll", {s.services_.playerName, std::to_string(value), std::to_string(static_cast<int>(lo)), std::to_string(static_cast<int>(hi))}));
    say(tr("commands.random.sample.success", {std::to_string(value)}));
}

// ---- /tag (TagCommand) ------------------------------------------------------------------------------------------
// tag <targets> add|remove <name> | tag <targets> list. The player's tags live on the session (GameSession::tags_), a mob's on the mob.
void CommandRunner::tagCommand() {
    const std::vector<Target> picked = targets(arg("targets"));
    if (picked.empty()) return;
    const auto tagsOf = [&](const Target& t) -> std::set<std::string>* {
        if (t.player) return &s.tags_;
        Mob* mob = s.mobSim_ != nullptr ? s.mobSim_->find(t.mobId) : nullptr;
        return mob != nullptr ? &mob->tags : nullptr;
    };
    const bool one = picked.size() == 1;
    const std::string who = one ? picked.front().name : std::to_string(picked.size());
    if (has("list")) {
        std::set<std::string> all;
        for (const Target& t : picked) {
            if (const std::set<std::string>* tags = tagsOf(t)) all.insert(tags->begin(), tags->end());
        }
        if (all.empty()) return say(tr(one ? "commands.tag.list.single.empty" : "commands.tag.list.multiple.empty", {who}));
        std::string list;
        for (const std::string& tag : all) list += (list.empty() ? "" : ", ") + tag;
        return say(tr(one ? "commands.tag.list.single.success" : "commands.tag.list.multiple.success", {who, std::to_string(all.size()), list}));
    }
    std::string name = arg("name");
    if (name.size() >= 2 && name.front() == '"' && name.back() == '"') name = name.substr(1, name.size() - 2);
    if (name.empty()) return fail("A tag needs a name");
    const bool add = has("add");
    if (!add && !has("remove")) return unsupported("/tag with that form");
    int changed = 0;
    for (const Target& t : picked) {
        std::set<std::string>* tags = tagsOf(t);
        if (tags == nullptr) continue;
        // Entity.addTag: no more than 1024 of them.
        if (add ? tags->size() < 1024 && tags->insert(name).second : tags->erase(name) != 0) ++changed;
    }
    if (changed == 0) return fail(tr(add ? "commands.tag.add.failed" : "commands.tag.remove.failed"));
    result = changed;
    say(tr(std::string("commands.tag.") + (add ? "add" : "remove") + (one ? ".success.single" : ".success.multiple"), {name, who}));
}

// ---- /locate (LocateCommand) ------------------------------------------------------------------------------------
// locate biome/structure: the same bounded nearest-site queries as LocateCommand.
void CommandRunner::locateCommand() {
    if (find("poi") != nullptr) return fail("Falcon cannot locate a point of interest: it keeps no points of interest");
    if (find("structure") != nullptr) {
        const std::string requested = stripNamespace(arg("structure"));
        const auto& dimension = s.dims_[static_cast<std::size_t>(s.dimension_)];
        if (dimension.structures == nullptr) return fail("Falcon has no structures in this dimension");
        if (std::find(dimension.structures->kinds().begin(), dimension.structures->kinds().end(), requested) == dimension.structures->kinds().end())
            return fail(tr("commands.locate.structure.invalid", {requested}));
        int x = 0, z = 0;
        if (!dimension.structures->nearestStructure(requested, static_cast<int>(std::floor(origin.x)), static_cast<int>(std::floor(origin.z)), &x, &z))
            return fail(tr("commands.locate.structure.not_found", {requested}));
        const double dx = static_cast<double>(x) - origin.x, dz = static_cast<double>(z) - origin.z;
        const std::string coordinates = std::to_string(x) + ", ~, " + std::to_string(z);
        return sayLink("commands.locate.structure.success", {requested, coordinates, std::to_string(static_cast<int>(std::sqrt(dx * dx + dz * dz)))}, 1,
                       "suggest_command", "command", "/tp @s " + std::to_string(x) + " ~ " + std::to_string(z), "chat.coordinates.tooltip");
    }
    const std::string asked = arg("biome");
    const bool tag = !asked.empty() && asked[0] == '#';
    const std::set<std::string> wanted = biomesNamed(asked);
    const std::string shownAs = tag ? asked : tr(biomeNameKey("minecraft:" + stripNamespace(asked)));
    if (wanted.empty()) return fail(tr("commands.locate.biome.not_found", {shownAs}));
    const auto generator = s.dims_[static_cast<std::size_t>(s.dimension_)].generator;
    if (generator == nullptr) return fail("Falcon has no biome map of this dimension");
    const int startX = static_cast<int>(std::floor(origin.x)), startZ = static_cast<int>(std::floor(origin.z));
    constexpr int kStep = 32;
    constexpr int kMaxRing = 6400 / kStep;  // 200 rings out: 6400 blocks
    for (int ring = 0; ring <= kMaxRing; ++ring) {
        for (int dz = -ring; dz <= ring; ++dz) {
            for (int dx = -ring; dx <= ring; ++dx) {
                if (ring != 0 && std::abs(dx) != ring && std::abs(dz) != ring) continue;  // (only the square's edge is new)
                const int x = startX + dx * kStep, z = startZ + dz * kStep;
                const int y = generator->surfaceHeightAt(x, z);
                const std::string here(generator->biomeNameAt(x, y, z));
                if (wanted.count(here) == 0) continue;
                const double distance = std::sqrt(static_cast<double>((x - origin.x) * (x - origin.x) + (z - origin.z) * (z - origin.z)));
                const std::string coordinates = std::to_string(x) + ", ~, " + std::to_string(z);
                return sayLink("commands.locate.biome.success", {tag ? asked + " (" + here + ")" : shownAs, coordinates, std::to_string(static_cast<int>(distance))}, 1,
                               "suggest_command", "command", "/tp @s " + std::to_string(x) + " ~ " + std::to_string(z), "chat.coordinates.tooltip");
            }
        }
    }
    fail(tr("commands.locate.biome.not_found", {shownAs}));
}

// ---- /title (TitleCommand) --------------------------------------------------------------------------------------
// title <targets> title|subtitle|actionbar <component> | clear | reset | times <fadeIn> <stay> <fadeOut>. The big text and the line above the hotbar
// are the overlays the session already draws (the HUD's own, the same ones a mod or a server puts there).
void CommandRunner::titleCommand() {
    if (!picksPlayer(arg("targets"))) return;
    Overlays& overlays = s.overlays();
    if (has("clear")) {
        overlays.clearTitles(true);
        return say(tr("commands.title.cleared.single", {s.services_.playerName}));
    }
    if (has("reset")) {
        overlays.setTitleTimes(TitleState::kDefaultFadeIn, TitleState::kDefaultStay, TitleState::kDefaultFadeOut);
        return say(tr("commands.title.reset.single", {s.services_.playerName}));
    }
    if (has("times")) {
        // TitleCommand.setTimes: each time is a TimeArgument.time() with a minimum of 0. A number that does not read or an unknown unit fails with the
        // argument's own message, and a negative count fails with argument.time.tick_count_too_low; nothing is set then. Units: none or t (ticks),
        // s (seconds), d (days), as TimeArgument.UNITS. ("day", "noon" are /time's words, not this argument's.)
        const char* names[3] = {"fadeIn", "stay", "fadeOut"};
        int ticks[3] = {0, 0, 0};
        for (int i = 0; i < 3; ++i) {
            const std::string text = arg(names[i]);
            char* end = nullptr;
            const double value = std::strtod(text.c_str(), &end);
            if (end == text.c_str()) return fail(timeArgumentError(text));
            const std::string unit(end);
            double factor = 0.0;
            if (unit.empty() || unit == "t") factor = 1.0;
            else if (unit == "s") factor = 20.0;
            else if (unit == "d") factor = static_cast<double>(daycycle::kTicksPerDay);
            else return fail(timeArgumentError(text));
            const long long rounded = std::llround(value * factor);
            if (rounded < 0) return fail(tr("argument.time.tick_count_too_low", {"0", std::to_string(rounded)}));
            ticks[i] = static_cast<int>(rounded);
        }
        overlays.setTitleTimes(ticks[0], ticks[1], ticks[2]);
        return say(tr("commands.title.times.single", {s.services_.playerName}));
    }
    const StyledText text = component(arg("title"));
    if (has("actionbar")) {
        overlays.showActionBar(text);
        return say(tr("commands.title.show.actionbar.single", {s.services_.playerName}));
    }
    if (has("subtitle")) {
        overlays.title().setSubtitle(text);  // Gui.setSubtitle: the subtitle alone does not restart anything
        return say(tr("commands.title.show.subtitle.single", {s.services_.playerName}));
    }
    if (has("title")) {
        overlays.title().show(text);
        return say(tr("commands.title.show.title.single", {s.services_.playerName}));
    }
    unsupported("/title with that form");
}

// ---- /advancement (AdvancementCommand) --------------------------------------------------------------------------
// advancement grant|revoke <targets> everything | only <id> | from <id> | through <id> | until <id>. The tree the screens draw is the one the
// command walks: a root, its parents and its children.
void CommandRunner::advancementCommand() {
    if (!picksPlayer(arg("targets"))) return;
    const AdvancementTree* tree = s.advancementTree();
    if (tree == nullptr) return fail("Falcon has not read the game's advancements");
    const bool grant = has("grant");
    if (!grant && !has("revoke")) return unsupported("/advancement with that form");
    if (find("criterion") != nullptr) {  // only <advancement> <criterion>: that one requirement, and the advancement when it was the last
        const std::string path = stripNamespace(arg("advancement")), criterion = arg("criterion");
        const int index = tree->indexOf(path);
        if (index < 0) return fail(tr("advancement.advancementNotFound", {"minecraft:" + path}));
        const AdvancementDef& def = tree->all()[static_cast<std::size_t>(index)];
        const std::string shownAs = "[" + tr(def.titleKey()) + "]";
        if (def.criteria.count(criterion) == 0) return fail(tr("commands.advancement.criterionNotFound", {shownAs, criterion}));
        const std::string key = path + "#" + criterion;
        const bool changes = grant ? s.advancements_.count(path) == 0 && s.advancements_.insert(key).second : s.advancements_.erase(key) != 0;
        const std::string message = std::string("commands.advancement.") + (grant ? "grant" : "revoke") + ".criterion.to.one.";
        if (!changes) return fail(tr(message + "failure", {criterion, shownAs, s.services_.playerName}));
        const bool met = std::all_of(def.requirements.begin(), def.requirements.end(), [&](const std::vector<std::string>& group) {
            return std::any_of(group.begin(), group.end(), [&](const std::string& name) { return s.advancements_.count(path + "#" + name) != 0; });
        });
        if (grant && met) s.advancements_.insert(path);
        if (!grant && !met) s.advancements_.erase(path);
        return say(tr(message + "success", {criterion, shownAs, s.services_.playerName}));
    }
    std::vector<std::string> ids;
    if (has("everything")) {
        for (const AdvancementDef& def : tree->all()) ids.push_back(def.id);
    } else {
        const std::string path = stripNamespace(arg("advancement"));
        const int index = tree->indexOf(path);
        if (index < 0) return fail(tr("advancement.advancementNotFound", {"minecraft:" + path}));  // (AdvancementArgument's error: "Unknown advancement '%s'")
        const AdvancementDef& def = tree->all()[static_cast<std::size_t>(index)];
        if (has("only")) ids.push_back(def.id);
        else if (has("until")) {  // the parents, not this one
            for (std::string parent = def.parent; !parent.empty();) {
                ids.push_back(parent);
                const int next = tree->indexOf(parent);
                parent = next >= 0 ? tree->all()[static_cast<std::size_t>(next)].parent : std::string();
            }
        } else {  // from/through: this one and its parents
            for (std::string id = def.id; !id.empty();) {
                ids.push_back(id);
                const int next = tree->indexOf(id);
                id = next >= 0 ? tree->all()[static_cast<std::size_t>(next)].parent : std::string();
            }
        }
    }
    int changed = 0;
    for (const std::string& id : ids) {
        if (grant) {
            if (s.advancements_.insert(id).second) ++changed;
        } else if (s.advancements_.erase(id) != 0) {
            ++changed;
        }
        // Its criteria go with it: a revoked advancement must not be given straight back for what was once met.
        const int index = tree->indexOf(id);
        if (index < 0) continue;
        for (const auto& entry : tree->all()[static_cast<std::size_t>(index)].criteria) {
            if (grant) s.advancements_.insert(id + "#" + entry.first);
            else s.advancements_.erase(id + "#" + entry.first);
        }
    }
    if (changed == 0) {
        return fail(tr(grant ? (ids.size() == 1 ? "commands.advancement.grant.one.to.one.failure" : "commands.advancement.grant.many.to.one.failure")
                             : (ids.size() == 1 ? "commands.advancement.revoke.one.to.one.failure" : "commands.advancement.revoke.many.to.one.failure"),
                     {std::to_string(ids.size()), s.services_.playerName}));
    }
    say(tr(grant ? (changed == 1 ? "commands.advancement.grant.one.to.one.success" : "commands.advancement.grant.many.to.one.success")
                 : (changed == 1 ? "commands.advancement.revoke.one.to.one.success" : "commands.advancement.revoke.many.to.one.success"),
          {std::to_string(changed), s.services_.playerName}));
}

// ---- /recipe (RecipeCommand) ------------------------------------------------------------------------------------
// recipe give|take <targets> <recipe|*>.
// Where it stops: the game remembers which recipes a player has unlocked, and its book shows those. Falcon's book works the set out the other way
// round (it lists a recipe once the inventory holds something it takes; see RecipeBook), so there is no list to write to: the ids are kept in the
// session and reported as the game would, and the page goes on listing the same recipes.
void CommandRunner::recipeCommand() {
    if (!picksPlayer(arg("targets"))) return;
    const RecipeManager* recipes = recipeManager();
    if (recipes == nullptr) return fail("Falcon has not read the game's recipes");
    std::vector<std::string> ids;
    if (arg("recipe") == "*") {
        for (const ShapedRecipe& r : recipes->shaped()) ids.push_back(r.id);
        for (const ShapelessRecipe& r : recipes->shapeless()) ids.push_back(r.id);
        for (const TransmuteRecipe& r : recipes->transmute()) ids.push_back(r.id);
        for (const CookingRecipe& r : recipes->cooking()) ids.push_back(r.id);
    } else {
        const std::string path = stripNamespace(arg("recipe"));
        ids.push_back(path);
    }
    const bool give = has("give");
    int changed = 0;
    for (const std::string& id : ids) {
        if (give) {
            if (s.recipesUnlocked_.insert(id).second) ++changed;
        } else if (s.recipesUnlocked_.erase(id) != 0) {
            ++changed;
        }
    }
    if (changed == 0) return fail(tr(give ? "commands.recipe.give.failed" : "commands.recipe.take.failed"));
    say(tr(give ? "commands.recipe.give.success.single" : "commands.recipe.take.success.single", {std::to_string(changed), s.services_.playerName}));
}

// ---- /loot (LootCommand) ----------------------------------------------------------------------------------------
// loot give <players> loot <table> | mine <pos> [<tool>|mainhand|offhand] | fish <table> <pos> [<tool>|mainhand|offhand] | kill <entity>.
// The tables are the game's own (data/minecraft/loot_table): a block's own table is the one its drops come from, and a path ("gameplay/fishing")
// is rolled through the same reader.
void CommandRunner::lootCommand() {
    const std::string where = literals.size() > 1 ? literals[1] : std::string();
    if (where == "give" && !picksPlayer(arg("players"))) return;
    if (s.loot_ == nullptr) return fail("Falcon has not read the game's loot tables");
    std::vector<ItemStack> drops;
    std::string shownTable;  // what the message names: the table that was rolled, or the block it was mined from
    const ItemStack hand = s.inventory_.item(s.inventory_.selected);
    if (has("kill")) {
        const std::vector<Target> killed = targets(arg("target"));
        if (killed.empty()) return;
        bool any = false;
        for (const Target& t : killed) {
            if (t.player) return fail("Falcon cannot loot a player: only mobs have a loot table here");
            const Mob* mob = s.mobSim_ != nullptr ? s.mobSim_->find(t.mobId) : nullptr;
            if (mob == nullptr || mob->species == nullptr || mob->baby()) continue;
            any = true;
            // The mob's own entity table, rolled as a death without a player's blow (LootParams of /loot kill: no killer).
            if (s.loot_ != nullptr) {
                for (ItemStack& stack : s.loot_->rollMob("entities/" + std::string(mob->species->id), mobLootOf(*mob, false, nullptr), s.rng_)) drops.push_back(std::move(stack));
            }
        }
        if (!any) return fail(tr("argument.entity.notfound.entity"));
    } else if (has("mine")) {
        const Pos p = position(arg("pos"), true);
        if (!p.ok) return;
        const int x = static_cast<int>(p.x), y = static_cast<int>(p.y), z = static_cast<int>(p.z);
        if (y < kMinY || y >= kMaxY) return fail(tr("argument.pos.outofworld"));
        if (!s.renderer_.level().isLoaded(x, z)) return fail(tr("argument.pos.unloaded"));
        const ItemStack tool = find("tool") != nullptr ? itemArgument(arg("tool")).value_or(ItemStack()) : hand;
        const Block source = s.renderer_.level().block(x, y, z);
        shownTable = "minecraft:" + s.registry_->type(source).name;
        drops = s.loot_->drops(source, tool, s.rng_, s.lootLuck());
    } else if (has("loot") || has("fish")) {
        std::string path = stripNamespace(arg("loot_table"));
        if (path.rfind("blocks/", 0) == 0) path.erase(0, 7);
        shownTable = path;
        drops = s.loot_->roll(path, s.rng_, s.lootLuck(), has("fish"), find("tool") != nullptr ? itemArgument(arg("tool")).value_or(ItemStack()) : hand);
    } else {
        return unsupported("/loot with that form");
    }
    if (drops.empty()) {
        return fail(tr(shownTable.empty() ? "commands.drop.no_loot_table" : "commands.drop.no_loot_table.block",
                       {shownTable.empty() ? std::string("this entity") : shownTable}));
    }
    const std::string shown = "[" + itemDisplayName(drops.front(), s.services_.language) + "]";
    // loot give <players> | spawn <pos> | insert <pos> | replace entity|block <target> <slot> [<count>] (LootCommand)
    int given = 0;
    for (const ItemStack& stack : drops) given += stack.count;
    if (where == "give") {
        for (ItemStack& stack : drops) {
            s.inventory_.add(stack);
            if (!stack.isEmpty()) s.dropFromPlayer(stack);
        }
    } else if (where == "spawn") {
        const Pos p = position(arg("targetPos"), false);
        if (!p.ok) return;
        for (const ItemStack& stack : drops) s.itemEntities_.spawn(stack, p.x, p.y, p.z, 0.0, 0.2, 0.0, 10, s.randomFloat() * 6.2831855f);
    } else if (where == "insert") {
        const std::optional<DataTarget> target = dataTarget("block", "targetPos");
        if (!target) return;
        BlockStorage* storage = s.storages_.find(target->pos);
        if (storage == nullptr) return fail(tr("commands.item.target.not_a_container", {std::to_string(target->pos[0]), std::to_string(target->pos[1]), std::to_string(target->pos[2])}));
        for (ItemStack& stack : drops) {
            // Onto stacks of the same item first, then into the empty slots; what does not fit is lost, as in the game.
            for (int i = 0; i < storage->items.size() && !stack.isEmpty(); ++i) {
                ItemStack& held = storage->items.item(i);
                if (held.isEmpty() || !isSameItemSameComponents(held, stack)) continue;
                const int moved = std::min(stack.count, held.maxStackSize() - held.count);
                if (moved <= 0) continue;
                held.count += moved;
                stack.count -= moved;
            }
            for (int i = 0; i < storage->items.size() && !stack.isEmpty(); ++i) {
                if (!storage->items.item(i).isEmpty()) continue;
                storage->items.item(i) = stack;
                stack = ItemStack();
            }
        }
        storage->items.setChanged();
    } else {
        const std::string kind = literals.size() > 2 ? literals[2] : std::string();
        const std::optional<DataTarget> target = dataTarget(kind, kind == "block" ? "targetPos" : "entities");
        if (!target) return;
        const std::string first = arg("slot");
        const std::size_t digits = first.find_last_not_of("0123456789");
        const std::string prefix = digits == std::string::npos ? std::string() : first.substr(0, digits + 1);
        const bool numbered = !prefix.empty() && prefix.back() == '.' && prefix.size() < first.size();
        const int start = numbered ? std::atoi(first.c_str() + prefix.size()) : 0;
        const int count = find("count") != nullptr ? std::atoi(arg("count").c_str()) : static_cast<int>(drops.size());
        // The slots from the one named on: each takes one of the drops, those past the last are emptied.
        for (int i = 0; i < count; ++i) {
            ItemStack* slot = slotOf(*target, numbered ? prefix + std::to_string(start + i) : first);
            if (slot == nullptr) {
                if (i == 0) return fail(tr("commands.item.target.no_such_slot", {first}));
                break;
            }
            *slot = i < static_cast<int>(drops.size()) ? drops[static_cast<std::size_t>(i)] : ItemStack();
            if (!numbered) break;
        }
        if (target->kind == "block") {
            if (BlockStorage* storage = s.storages_.find(target->pos)) storage->items.setChanged();
        }
    }
    if (!shownTable.empty()) return say(tr("commands.drop.success.single_with_table", {std::to_string(given), shown, shownTable}));
    say(tr("commands.drop.success.single", {std::to_string(given), shown}));
}

// ---- /attribute (AttributeCommand) ------------------------------------------------------------------------------
// attribute <target> <attribute> get [<scale>] | base get|set|reset ...
// The attributes Falcon simulates are the ones a PlayerAttributes holds (world/player.hpp); anything else is the game's "has no attribute". A
// command's modifiers sit beside the effects' and the gear's (GameSession::modifiedAttribute).
void CommandRunner::attributeCommand() {
    const std::string id = stripNamespace(arg("attribute"));
    if (id == "waypoint_transmit_range") {  // what makes a mob show on the locator bar
        const std::vector<Target> picked = targets(arg("target"));
        if (picked.empty()) return;
        Mob* m = picked.front().player || s.mobSim_ == nullptr ? nullptr : s.mobSim_->find(picked.front().mobId);
        if (!picked.front().player && m == nullptr) return;
        double& range = m != nullptr ? m->waypointRange : s.waypointRange_;
        const std::string name = m != nullptr ? picked.front().name : s.services_.playerName;
        const double scale = find("scale") != nullptr ? std::atof(arg("scale").c_str()) : 1.0;
        const char* key = "commands.attribute.value.get.success";
        if (has("modifier")) return fail("Falcon cannot add attribute modifiers from a command yet: the effects own them (see applyEffectAttributes)");
        if (has("base")) {
            key = "commands.attribute.base_value.get.success";
            if (has("set")) {
                range = std::clamp(std::atof(arg("value").c_str()), 0.0, 60000000.0);
                key = "commands.attribute.base_value.set.success";
            } else if (has("reset")) {
                range = m != nullptr ? 0.0 : 60000000.0;
                key = "commands.attribute.base_value.reset.success";
            }
        }
        result = static_cast<int>(range * scale);
        return say(tr(key, {"minecraft:" + id, name, decimals(range * scale)}));
    }
    if (!picksPlayer(arg("target"))) return;
    struct Named {
        const char* name;
        double PlayerAttributes::*field;
    };
    static const Named kFields[] = {
        {"movement_speed", &PlayerAttributes::movementSpeed}, {"sneaking_speed", &PlayerAttributes::sneakingSpeed},
        {"step_height", &PlayerAttributes::stepHeight},       {"jump_strength", &PlayerAttributes::jumpStrength},
        {"gravity", &PlayerAttributes::gravity},              {"safe_fall_distance", &PlayerAttributes::safeFallDistance},
        {"fall_damage_multiplier", &PlayerAttributes::fallDamageMultiplier}, {"air_drag_modifier", &PlayerAttributes::airDragModifier},
        {"friction_modifier", &PlayerAttributes::frictionModifier}, {"movement_efficiency", &PlayerAttributes::movementEfficiency},
        {"water_movement_efficiency", &PlayerAttributes::waterMovementEfficiency}, {"bounciness", &PlayerAttributes::bounciness},
    };
    double PlayerAttributes::*field = nullptr;
    for (const Named& f : kFields) {
        if (id == f.name) field = f.field;
    }
    const std::string shown = "minecraft:" + id;
    if (field == nullptr) return fail(tr("commands.attribute.failed.no_attribute", {s.services_.playerName, shown}));
    PlayerAttributes& attributes = s.player_.attributes;
    if (has("modifier")) {
        const std::string modifier = arg("id").find(':') == std::string::npos ? "minecraft:" + arg("id") : arg("id");
        auto& all = s.attributeModifiers_;
        const auto found = std::find_if(all.begin(), all.end(), [&](const auto& m) { return m.attribute == id && m.id == modifier; });
        const auto refresh = [&] { attributes.*field = s.modifiedAttribute(id, s.baseAttributes_.*field); };  // (the next tick adds the gear's and the effects')
        if (has("add")) {
            if (found != all.end()) return fail(tr("commands.attribute.failed.modifier_already_present", {modifier, shown, s.services_.playerName}));
            const int operation = has("add_multiplied_base") ? 1 : has("add_multiplied_total") ? 2 : 0;
            all.push_back({id, modifier, std::atof(arg("value").c_str()), operation});
            refresh();
            s.applyEffectAttributes();
            return say(tr("commands.attribute.modifier.add.success", {modifier, shown, s.services_.playerName}));
        }
        if (found == all.end()) return fail(tr("commands.attribute.failed.no_modifier", {shown, s.services_.playerName, modifier}));
        if (has("remove")) {
            all.erase(found);
            refresh();
            s.applyEffectAttributes();
            return say(tr("commands.attribute.modifier.remove.success", {modifier, shown, s.services_.playerName}));
        }
        const double of = find("scale") != nullptr ? std::atof(arg("scale").c_str()) : 1.0;
        result = static_cast<int>(found->amount * of);
        return say(tr("commands.attribute.modifier.value.get.success", {modifier, shown, s.services_.playerName, decimals(found->amount * of)}));
    }
    const double scale = find("scale") != nullptr ? std::atof(arg("scale").c_str()) : 1.0;
    const auto show = [&](double value, const char* key) { say(tr(key, {shown, s.services_.playerName, decimals(value * scale)})); };
    if (has("base")) {
        double& base = s.baseAttributes_.*field;
        if (has("set") || has("reset")) {
            base = has("set") ? std::atof(arg("value").c_str()) : PlayerAttributes{}.*field;
            attributes.*field = s.modifiedAttribute(id, base);
            s.applyEffectAttributes();
            return show(base, has("set") ? "commands.attribute.base_value.set.success" : "commands.attribute.base_value.reset.success");
        }
        return show(base, "commands.attribute.base_value.get.success");
    }
    show(attributes.*field, "commands.attribute.value.get.success");
}

// ---- /tick (TickCommand) ----------------------------------------------------------------------------------------
// tick freeze|unfreeze|step|sprint|rate|query. Freezing stops the world's ticks (the picture goes on being drawn); the rate is how many game ticks a
// second the world runs at. A sprint is the ticks of that many seconds run as fast as a frame can take them, which is what the game's sprint is for.
void CommandRunner::tickCommand() {
    const auto status = [&] {
        return s.tickFrozen_ ? tr("commands.tick.status.frozen") : tr("commands.tick.status.running");
    };
    if (has("freeze")) {
        s.tickFrozen_ = true;
        return say(tr("commands.tick.status.frozen"));
    }
    if (has("unfreeze")) {
        s.tickFrozen_ = false;
        s.tickSteps_ = 0;
        return say(tr("commands.tick.status.running"));
    }
    if (has("step")) {
        if (!s.tickFrozen_) return fail(tr("commands.tick.step.fail"));
        const auto parsed = daycycle::parseTime(arg("time"));
        if (!parsed) return fail(timeArgumentError(arg("time")));
        s.tickSteps_ += static_cast<int>(*parsed);
        return say(tr("commands.tick.step.success", {std::to_string(parsed ? *parsed : 0)}));
    }
    if (has("sprint")) {
        // SprintCommand: the ticks of that time run back to back. Here they are handed to the frames that follow (ten a frame, as any catch-up is),
        // so the report says the rate the world is set to rather than a rate measured over a sprint that is still going.
        if (has("stop")) {
            s.tickSteps_ = 0;
            return say(tr("commands.tick.sprint.stop.success"));
        }
        const auto parsed = daycycle::parseTime(arg("time"));
        if (!parsed) return fail(timeArgumentError(arg("time")));
        s.tickFrozen_ = true;  // (the ticks that run are the ones the sprint hands over)
        s.tickSteps_ += static_cast<int>(*parsed);
        return say(tr("commands.tick.sprint.report", {decimals(s.tickRate_), decimals(1000.0 / s.tickRate_)}));
    }
    if (has("rate")) {
        const double rate = std::atof(arg("rate").c_str());
        s.tickRate_ = std::clamp(rate, 1.0, 10000.0);
        return say(tr("commands.tick.rate.success", {decimals(s.tickRate_)}));
    }
    if (has("query")) {
        const double ms = s.frameMillis();
        if (s.tickFrozen_) return say(tr("commands.tick.status.frozen"));
        return say(tr("commands.tick.query.rate.running", {decimals(s.tickRate_), decimals(ms), decimals(1000.0 / s.tickRate_)}));
    }
    say(status());
}

// ---- /spectate (SpectateCommand) --------------------------------------------------------------------------------
// spectate [<player>] <target>: the camera rides on that mob (GameSession::spectateId_ follows it every tick), which is what the game's spectator
// does. Only a spectator may do it, and only mobs can be watched (there is one player here).
void CommandRunner::spectateCommand() {
    if (s.info_.gameType != 3) return fail(tr("commands.spectate.not_spectator", {s.services_.playerName}));
    if (find("player") != nullptr && !picksPlayer(arg("player"))) return;
    const std::vector<Target> picked = targets(arg("target"));
    if (picked.empty()) return;
    for (const Target& t : picked) {
        if (t.player) return fail(tr("commands.spectate.self"));
        const Mob* mob = s.mobSim_ != nullptr ? s.mobSim_->find(t.mobId) : nullptr;
        if (mob == nullptr || mob->dead() || mob->species == nullptr) return fail(tr("commands.spectate.cannot_spectate", {t.name}));
        s.spectateId_ = t.mobId;
        return say(tr("commands.spectate.success.started", {t.name}));
    }
}


// ---------------------------------------------------------------------------------------------------------------
// GameSession

CommandContext GameSession::commandContext() const {
    CommandContext c;
    c.playerName = services_.playerName;
    // A server's gamemaster can run the commands that need one, as on a cheats world; a function runs at that level whoever set it off.
    c.cheats = info_.allowCommands || permissionLevel_ >= 2 || functionDepth_ > 0;
    c.names = [this](const std::string& registry) -> const std::vector<std::string>& {
        // The falcon:* sets change as commands run, so they are not kept.
        const bool live = registry.rfind("falcon:", 0) == 0;
        auto it = registryNames_.find(registry);
        if (it != registryNames_.end() && !live) return it->second;
        std::vector<std::string> names;
        if (registry == "falcon:objective") {
            for (const auto& entry : objectives_) names.push_back(entry.first);
        } else if (registry == "minecraft:function") {
            listData(dataRoot_, "function", ".mcfunction", "", names);
            listData(dataRoot_, "tags/function", ".json", "#", names);
        } else if (registry == "falcon:bossbar") {
            for (const auto& entry : customBossBars_) names.push_back(entry.first);
        } else if (registry == "falcon:storage") {
            for (const auto& entry : storage_) names.push_back(entry.first);
        } else if (registry == "falcon:team") {
            for (const auto& entry : teams_) names.push_back(entry.first);
        } else if (registry == "falcon:score_holder") {
            std::set<std::string> holders{services_.playerName, "*", "@s", "@a", "@e"};
            for (const auto& entry : objectives_) {
                for (const auto& score : entry.second.scores) {
                    if (score.first.find(' ') == std::string::npos) holders.insert(score.first);
                }
            }
            names.assign(holders.begin(), holders.end());
        }
        else if (registry == "minecraft:item") {
            for (const ItemType& t : itemRegistry().items()) {
                if (t.name != "air") names.push_back("minecraft:" + t.name);
            }
        } else if (registry == "minecraft:block") {
            for (const BlockType& t : registry_->blocks()) {
                if (t.name != "air" || true) names.push_back("minecraft:" + t.name);
            }
        } else if (registry == "minecraft:entity_type") {
            names = {"minecraft:falling_block", "minecraft:item", "minecraft:tnt"};  // (what Falcon can summon)
        } else if (registry == "minecraft:mob_effect" || registry == "minecraft:particle_type" || registry == "minecraft:sound_event" ||
                   registry == "minecraft:attribute") {
            names = gameRegistry(dataRoot_, registry);
        } else if (registry == "minecraft:enchantment" && enchantments_ != nullptr) {
            for (const EnchantmentDef& def : enchantments_->all()) names.push_back(def.id);
        } else if (registry == "minecraft:recipe" && recipeManager() != nullptr) {
            const RecipeManager& recipes = *recipeManager();
            for (const ShapedRecipe& r : recipes.shaped()) names.push_back("minecraft:" + r.id);
            for (const ShapelessRecipe& r : recipes.shapeless()) names.push_back("minecraft:" + r.id);
            for (const TransmuteRecipe& r : recipes.transmute()) names.push_back("minecraft:" + r.id);
            for (const CookingRecipe& r : recipes.cooking()) names.push_back("minecraft:" + r.id);
        }
        // The registries data packs fill (biomes, structures, damage types ...) are the files themselves, and their tags.
        if (names.empty() && registry.rfind("minecraft:", 0) == 0) {
            const std::string folder = registry.substr(10);
            listData(dataRoot_, folder, ".json", "", names);
            listData(dataRoot_, "tags/" + folder, ".json", "#", names);
        }
        std::sort(names.begin(), names.end());
        std::vector<std::string>& kept = registryNames_[registry];
        kept = std::move(names);
        return kept;
    };
    return c;
}

void GameSession::applyGameRule(const std::string& rule, const std::string& value) {
    const bool on = value == "true";
    if (rule == "water_source_conversion") fluids_.setSourceConversion(on);
    if (rule == "lava_source_conversion") lavaFluids_.setSourceConversion(on);
    if (rule == "random_tick_speed" && physics_) physics_->setRandomTickSpeed(std::atoi(value.c_str()));
    if (rule == "spread_vines" && physics_) physics_->setSpreadVines(value == "true");
    else if (rule == "tnt_explodes" && physics_) physics_->setTntExplodes(on);
    else if (rule == "fire_spread_radius_around_player" && physics_) physics_->setFireSpreadRadius(std::atoi(value.c_str()));
    else if (rule == "max_snow_accumulation_height" && physics_) physics_->setMaxSnowAccumulationHeight(std::atoi(value.c_str()));
}

// CombatTracker.getDeathMessage: "death.attack.<id>" naming the one who did it, the ".player" wording when a mob had hit within the last five
// seconds and something else finished the job, and the fall's own line for a fall from high up. Told in the chat unless show_death_messages is off.
void GameSession::composeDeathMessage() {
    deathMessage_.clear();
    if (remote_) return;
    const bool recent = !attackerName_.empty() && gameTime_ - attackerTick_ < 100;
    const bool byMob = hurtCause_ == "mob" || hurtCause_ == "arrow" || hurtCause_ == "fireball" || hurtCause_ == "witherSkull" || hurtCause_ == "sting" || hurtCause_ == "indirectMagic";
    std::string key = "death.attack." + hurtCause_;
    if (hurtCause_ == "fall" && lastHurt_ > 5.0f) {  // FellFromLocation.getCurrentFellFromLocation: the climbable, else the water, else generic
        key = "death.fell.accident." + (!fellFrom_.empty() ? fellFrom_ : player_.inWater ? std::string("water") : std::string("generic"));
    }
    if (byMob && !recent) key = "death.attack.generic";
    else if (!byMob && recent && services_.language.get(key + ".player") != key + ".player") key += ".player";
    // DamageSource.getLocalizedDeathMessage for a bed or an anchor (bad_respawn_point): its ".message" form names the game as the killer, with
    // the ".link" text as the second argument in place of an attacker.
    const bool bed = hurtCause_ == "badRespawnPoint";
    if (bed) key += ".message";
    if (services_.language.get(key) == key) key = "death.attack.generic";
    // DamageSource.getLocalizedDeathMessage: an attacker holding a named item gets the ".item" form, with the item's name as a third argument.
    const bool withItem = recent && !attackerItem_.empty() && services_.language.get(key + ".item") != key + ".item";
    if (withItem) key += ".item";
    // (explosion.player: "%1$s was blown up by %2$s", the player being the one who lit the TNT)
    const std::string second = bed                                  ? services_.language.get("death.attack.badRespawnPoint.link")
                               : hurtCause_ == "explosion.player" ? services_.playerName
                               : recent                           ? attackerName_
                                                                  : std::string();
    deathMessage_ = fill(services_.language.get(key), {teamedName(services_.playerName), second, withItem ? attackerItem_ : std::string()});
    // PlayerTeam.Visibility: a team may keep its deaths to itself; the only reader here is the one who died.
    const auto team = teams_.find(teamOf(services_.playerName));
    const bool hidden = team != teams_.end() && (team->second.deathMessageVisibility == "never" || team->second.deathMessageVisibility == "hideForOwnTeam");
    attackerName_.clear();
    attackerItem_.clear();
    if (gameRuleOn("show_death_messages") && !hidden) addChatMessage(deathMessage_);
}

void GameSession::addChatComponent(const std::string& json) {
    static const bool logLines = std::getenv("FALCON_CHAT_LOG") != nullptr;
    if (logLines) falcon::log::line("chat %s\n", json.c_str());
    if (chatFont_ != nullptr) chat_.addMessageJson(json, *chatFont_, services_.options);
}

const std::map<std::string, std::string>& GameSession::knownGameRules() { return defaultGameRules(); }

std::string GameSession::gameRuleValue(const std::string& rule) const {
    const auto it = gameRules_.find(rule);
    if (it != gameRules_.end()) return it->second;
    const auto known = defaultGameRules().find(rule);
    return known != defaultGameRules().end() ? known->second : std::string();
}

void GameSession::setGameRule(const std::string& rule, const std::string& value) {
    if (defaultGameRules().count(rule) == 0) return;
    gameRules_[rule] = value;
    applyGameRule(rule, value);
}

// A new advancement: remembered, and told to the chat the way the game does ("<name> has made the advancement [Title]") unless the game rule says not to.
bool GameSession::grantAdvancement(const std::string& id) {
    if (!advancements_.insert(id).second) return false;
    if (gameRuleOn("show_advancement_messages")) {
        const std::string slash = id.find('/') == std::string::npos ? id : id.substr(0, id.find('/')) + "." + id.substr(id.find('/') + 1);
        const std::string title = services_.language.get("advancements." + slash + ".title");
        const int index = advancementTree_ ? advancementTree_->indexOf(id) : -1;
        const std::string frame = index >= 0 ? advancementTree_->all()[static_cast<std::size_t>(index)].frame : std::string("task");
        // PlayerAdvancements' announcement: "[Title]" in the frame's colour (AdvancementType.getChatColor), and pointing at it shows the title
        // and what was done for it (Advancement.decorateName).
        const char* colour = frame == "challenge" ? "dark_purple" : "green";
        const nlohmann::json name = {{"text", "[" + title + "]"},
                                     {"color", colour},
                                     {"hoverEvent", {{"action", "show_text"}, {"value", {{"text", title + "\n" + services_.language.get("advancements." + slash + ".description")}, {"color", colour}}}}}};
        std::string pattern = services_.language.get("chat.type.advancement." + frame);  // "%s has made the advancement %s"
        nlohmann::json parts = nlohmann::json::array();
        const std::size_t first = pattern.find("%s"), second = first == std::string::npos ? first : pattern.find("%s", first + 2);
        if (second != std::string::npos && chatFont_ != nullptr) {
            parts = {pattern.substr(0, first), services_.playerName, pattern.substr(first + 2, second - first - 2), name, pattern.substr(second + 2)};
            chat_.addMessageJson(nlohmann::json{{"text", ""}, {"extra", parts}}.dump(), *chatFont_, services_.options);
        } else {
            addChatMessage(fill(pattern, {services_.playerName, "[" + title + "]"}));
        }
    }
    // ClientAdvancements: the card comes up for it (AdvancementToast) unless its display says show_toast false, as the tabs' roots do.
    const int index = advancementTree_ ? advancementTree_->indexOf(id) : -1;
    if (index >= 0 && advancementTree_->all()[static_cast<std::size_t>(index)].showToast) {
        const AdvancementDef& def = advancementTree_->all()[static_cast<std::size_t>(index)];
        const std::size_t slash = id.find('/');
        const std::string key = slash == std::string::npos ? id : id.substr(0, slash) + "." + id.substr(slash + 1);
        // AdvancementType.getDisplayName: "Advancement Made!", "Goal Reached!" or "Challenge Complete!".
        const bool challenge = def.frame == "challenge";
        const std::string typeName = services_.language.get(challenge ? "advancements.toast.challenge" : def.frame == "goal" ? "advancements.toast.goal" : "advancements.toast.task");
        ItemStack icon;
        if (const auto item = itemRegistry().find(def.icon)) icon = ItemStack(*item, 1);
        advancementToasts_.add(typeName, services_.language.get("advancements." + key + ".title"), icon, challenge);
    }
    return true;
}

bool GameSession::gameRuleOn(const std::string& rule) const {
    const auto it = gameRules_.find(rule);
    if (it != gameRules_.end()) return it->second == "true";
    return defaultGameRules().count(rule) != 0 && defaultGameRules().at(rule) == "true";
}

void GameSession::runCommand(const std::string& text) {
    // A command typed in the chat runs as the player and from where the player stands.
    runCommandAs(text, true, 0, CommandOrigin{player_.x, player_.y, player_.z, player_.yaw, player_.pitch}, 0);
}

// One reading of /execute's modifiers, in the order they were typed: /execute's chain changes where a command runs from and which entity it runs as,
// and the command after `run` is run once for each of the frames the chain leaves (ExecuteCommand.performCommand's own loop).
// ServerPlayer.doTick and ServerStatsCounter.increment: health, food and the like follow the player; a statistic criterion
// ("minecraft.mined:minecraft.stone") counts up with its statistic from when the objective was made.
void GameSession::updateObjectives() {
    for (auto& [name, objective] : objectives_) {
        const std::string& criteria = objective.criteria;
        std::optional<int> value;
        if (criteria == "health") value = static_cast<int>(std::ceil(vitals_.health));
        else if (criteria == "food") value = vitals_.food;
        else if (criteria == "air") value = airSupply_;
        else if (criteria == "armor") value = static_cast<int>(armorPoints());
        else if (criteria == "level") value = vitals_.level;
        else if (criteria == "xp") value = pointsAtLevel(vitals_.level) + static_cast<int>(vitals_.progress * static_cast<float>(xpForNextLevel(vitals_.level)));
        if (value) {
            objective.scores[services_.playerName] = *value;
            continue;
        }
        std::string key;
        if (criteria == "totalKillCount") {
            key = "custom/mob_kills";
        } else if (const std::size_t colon = criteria.find(':'); colon != std::string::npos && criteria.rfind("minecraft.", 0) == 0) {
            std::string what = criteria.substr(colon + 1);
            if (what.rfind("minecraft.", 0) == 0) what.erase(0, 10);
            key = criteria.substr(10, colon - 10) + "/" + what;
        } else {
            continue;
        }
        const auto found = stats_.find(key);
        const std::int64_t total = found != stats_.end() ? found->second : 0;
        if (objective.statSeen >= 0 && total > objective.statSeen) {
            objective.scores[services_.playerName] += static_cast<int>(total - objective.statSeen);
        }
        objective.statSeen = total;
    }
}

std::optional<int> GameSession::runCommandAs(const std::string& text, bool selfIsPlayer, int selfMob, const CommandOrigin& typedOrigin, int depth) {
    if (!commands_) {
        addChatMessage(std::string(kSection) + "cThe game's command list is missing, so Falcon cannot run commands");
        return std::nullopt;
    }
    const CommandContext context = commandContext();
    const CommandParse parse = parseCommand(*commands_, context, text);
    if (!parse.complete) {
        // The game's own report: the error in red, then the command up to the mistake with a marker at it.
        const std::string message = parse.error.rfind("command.", 0) == 0 ? services_.language.get(parse.error) : parse.error;
        addChatMessage(std::string(kSection) + "c" + message);
        // (CommandSuggestions / Commands.performCommand: the last ten characters before the mistake, the rest underlined, then the marker)
        const std::string full = "/" + text;
        const std::size_t cursor = std::min(parse.errorAt + 1, full.size());
        const std::size_t from = cursor > 10 ? cursor - 10 : 0;
        std::string line = std::string(kSection) + "7" + (cursor > 10 ? "..." : "") + full.substr(from, cursor - from);
        if (cursor < full.size()) line += std::string(kSection) + "c" + kSection + "n" + full.substr(cursor);
        line += std::string(kSection) + "c" + kSection + "o" + services_.language.get("command.context.here");
        addChatMessage(line);
        return std::nullopt;
    }
    const CommandNode& first = *parse.parts.front().node;
    // A command may only be turned into another command a few times over: "execute run execute run execute ..." has to end somewhere.
    if (depth > 16) {
        addChatMessage(std::string(kSection) + "c/execute is nested too deeply");
        return std::nullopt;
    }
    // "return run <command>": the command's own result is what the function returns.
    if (first.name == "return") {
        for (const CommandPart& part : parse.parts) {
            if (!part.node->redirectsToRoot) continue;
            const std::optional<int> value = runCommandAs(part.end + 1 < text.size() ? text.substr(part.end + 1) : std::string(), selfIsPlayer, selfMob, typedOrigin, depth + 1);
            functionReturn_ = value;
            return value;
        }
    }
    if (first.name != "execute" || !first.redirect.empty()) {
        CommandRunner runner(*this);
        runner.selfIsPlayer = selfIsPlayer;
        runner.selfMob = selfMob;
        runner.origin = typedOrigin;
        if (!selfIsPlayer && mobSim_ != nullptr) {  // (what a mob says, or what a message that names its target calls it)
            if (const Mob* m = mobSim_->find(selfMob); m != nullptr && m->species != nullptr) runner.selfName = services_.language.get("entity.minecraft." + std::string(m->species->id));
        }
        for (const CommandPart& part : parse.parts) {
            const std::string word = text.substr(part.start, part.end - part.start);
            if (part.node->isArgument()) runner.args.emplace_back(part.node->name, word);
            else runner.literals.push_back(word);
        }
        runner.command = first.redirect.empty() ? first.name : first.redirect.front();
        runner.run();
        if (runner.failed) return std::nullopt;
        return runner.result;
    }

    // ---- /execute ----
    struct Frame {
        bool player = true;
        int mobId = 0;
        CommandOrigin origin;
        bool eyes = false;  // the origin is at the eyes (anchored eyes), not the feet
    };
    struct Term {
        std::string word;   // the text typed for it (a literal's own word, or an argument's value)
        std::string node;   // the node's name ("pos", "targets", "block" ...): what the modifier is, for an argument
        bool argument = false;
    };
    std::vector<Term> terms;
    std::size_t runAt = std::string::npos;  // where the command after "run" starts
    for (const CommandPart& part : parse.parts) {
        if (part.node->redirectsToRoot) {  // "run": a whole command follows
            runAt = part.end + 1;
            break;
        }
        terms.push_back({text.substr(part.start, part.end - part.start), part.node->name, part.node->isArgument()});
    }
    // What the chain may change. `frames` is who it runs as (and where); a mob is not the player, so its @s is itself.
    std::vector<Frame> frames = {Frame{selfIsPlayer, selfMob, typedOrigin, false}};
    CommandRunner probe(*this);  // (for the selectors' messages and their reading of the text)
    probe.selfIsPlayer = selfIsPlayer;
    probe.selfMob = selfMob;
    probe.origin = typedOrigin;
    const auto eyeHeight = [&](const Frame& f) {
        if (f.player) return Player::kEyeHeight;
        const Mob* m = mobSim_ != nullptr ? mobSim_->find(f.mobId) : nullptr;
        return m != nullptr ? m->eyeY() - m->y : static_cast<double>(Player::kEyeHeight);
    };
    std::vector<CommandRunner::Store> stores;
    for (std::size_t i = 1; i < terms.size();) {
        const std::string& word = terms[i].word;
        const auto argumentAt = [&](std::size_t index) -> std::string { return index < terms.size() && terms[index].argument ? terms[index].word : std::string(); };
        const auto wordAt = [&](std::size_t index) -> std::string { return index < terms.size() ? terms[index].word : std::string(); };
        const auto unsupportedModifier = [&](const std::string& what) { addChatMessage(std::string(kSection) + "cFalcon cannot run /execute " + what + " yet"); };
        if (word == "as" || word == "at") {
            probe.origin = frames.front().origin;
            probe.selfIsPlayer = frames.front().player;
            probe.selfMob = frames.front().mobId;
            const std::vector<CommandRunner::Target> picked = probe.targets(argumentAt(i + 1));
            if (picked.empty()) return std::nullopt;
            std::vector<Frame> next;
            for (const Frame& f : frames) {
                for (const CommandRunner::Target& t : picked) {
                    Frame made = f;
                    if (word == "as") {  // `as`: who runs it changes, not where
                        made.player = t.player;
                        made.mobId = t.mobId;
                    } else {  // `at`: the place and facing become the entity's, the runner stays
                        made.origin.x = t.x;
                        made.origin.y = t.y;
                        made.origin.z = t.z;
                        made.origin.yaw = t.yaw;
                        made.origin.pitch = t.pitch;
                    }
                    next.push_back(made);
                }
            }
            // ExecutionContext: a command that forks into more contexts than max_command_forks is given up.
            const int forks = std::atoi(gameRuleValue("max_command_forks").c_str());
            if (forks > 0 && next.size() > static_cast<std::size_t>(forks)) {
                addChatMessage(std::string(kSection) + "c" + fill(services_.language.get("command.forkLimit"), {std::to_string(forks)}));
                return std::nullopt;
            }
            frames = std::move(next);
            i += 2;
            continue;
        }
        if (word == "on") {  // "on vehicle|passengers|controller|owner|target": from the entity to the one related to it
            const std::string relation = wordAt(i + 1);
            if (relation != "vehicle" && relation != "passengers" && relation != "controller" && relation != "owner" && relation != "target") {
                unsupportedModifier("on " + relation);
                return std::nullopt;
            }
            std::vector<Frame> next;
            for (const Frame& f : frames) {
                const Mob* mob = !f.player && mobSim_ != nullptr ? mobSim_->find(f.mobId) : nullptr;
                Frame made = f;
                if (relation == "vehicle") {
                    if (!f.player || ridingMobId_ < 0) continue;
                    made.player = false;
                    made.mobId = ridingMobId_;
                } else {
                    // The only other entity a mob can be tied to is the player: ridden by them, tamed by them or after them.
                    const bool tied = mob != nullptr && (relation == "owner" ? mob->tamed : relation == "target" ? mob->target == 1 : ridingMobId_ == mob->id);
                    if (!tied) continue;
                    made.player = true;
                    made.mobId = -1;
                }
                next.push_back(made);
            }
            if (next.empty()) return std::nullopt;
            frames = std::move(next);
            i += 2;
            continue;
        }
        if (word == "positioned") {
            // "positioned <pos>" (the argument is the place), or "positioned as|over <targets|heightmap>" (a literal, then its argument).
            const bool direct = i + 1 < terms.size() && terms[i + 1].argument;
            const std::string what = i + 1 < terms.size() ? terms[i + 1].node : std::string();
            const std::string value = direct ? argumentAt(i + 1) : argumentAt(i + 2);
            const std::size_t used = direct ? 2 : 3;
            if (what == "pos") {
                probe.origin = frames.front().origin;
                const CommandRunner::Pos p = probe.position(value, false);
                if (!p.ok) return std::nullopt;
                for (Frame& f : frames) {
                    f.origin.x = p.x;
                    f.origin.y = p.y;
                    f.origin.z = p.z;
                }
            } else if (what == "as") {
                probe.origin = frames.front().origin;
                const std::vector<CommandRunner::Target> picked = probe.targets(value);
                if (picked.empty()) return std::nullopt;
                for (Frame& f : frames) {
                    f.origin.x = picked.front().x;
                    f.origin.y = picked.front().y;
                    f.origin.z = picked.front().z;
                }
            } else if (what == "over") {  // the top of the world's ground: the only heightmap Falcon has (world_surface, and the two that are nearly it)
                if (value != "world_surface" && value != "motion_blocking" && value != "motion_blocking_no_leaves" && value != "ocean_floor") {
                    unsupportedModifier("positioned over " + value);
                    return std::nullopt;
                }
                const auto generator = dims_[static_cast<std::size_t>(dimension_)].generator;
                if (generator == nullptr) {
                unsupportedModifier("positioned over (this dimension has no heightmap)");
                return std::nullopt;
            }
                for (Frame& f : frames) f.origin.y = generator->surfaceHeightAt(static_cast<int>(std::floor(f.origin.x)), static_cast<int>(std::floor(f.origin.z)));
            } else {
                unsupportedModifier("positioned " + what);
                return std::nullopt;
            }
            i += used;
            continue;
        }
        if (word == "rotated") {
            // "rotated <rotation>" (that argument is the facing), or "rotated as <targets>".
            const bool direct = i + 1 < terms.size() && terms[i + 1].argument;
            const std::string what = i + 1 < terms.size() ? terms[i + 1].node : std::string();
            const std::string value = direct ? argumentAt(i + 1) : argumentAt(i + 2);
            if (what == "rot") {  // "yaw pitch", read against the frame's own facing when it is ~
                const std::size_t space = value.find(' ');
                const std::string yawText = value.substr(0, space), pitchText = space == std::string::npos ? std::string("~") : value.substr(space + 1);
                const auto angle = [](const std::string& w, float base) { return !w.empty() && w[0] == '~' ? base + static_cast<float>(w.size() > 1 ? std::atof(w.c_str() + 1) : 0.0) : static_cast<float>(std::atof(w.c_str())); };
                for (Frame& f : frames) {
                    f.origin.yaw = angle(yawText, f.origin.yaw);
                    f.origin.pitch = std::clamp(angle(pitchText, f.origin.pitch), -90.0f, 90.0f);
                }
            } else if (what == "as") {
                probe.origin = frames.front().origin;
                const std::vector<CommandRunner::Target> picked = probe.targets(value);
                if (picked.empty()) return std::nullopt;
                for (Frame& f : frames) {
                    f.origin.yaw = picked.front().yaw;
                    f.origin.pitch = picked.front().pitch;
                }
            } else {
                unsupportedModifier("rotated " + what);
                return std::nullopt;
            }
            i += direct ? 2 : 3;
            continue;
        }
        if (word == "align") {  // the frame is put on the block corner along each axis it names
            const std::string axes = argumentAt(i + 1);
            for (Frame& f : frames) {
                if (axes.find('x') != std::string::npos) f.origin.x = std::floor(f.origin.x);
                if (axes.find('y') != std::string::npos) f.origin.y = std::floor(f.origin.y);
                if (axes.find('z') != std::string::npos) f.origin.z = std::floor(f.origin.z);
            }
            i += 2;
            continue;
        }
        if (word == "anchored") {  // the origin moves from the feet to the eyes (or back again)
            const std::string anchor = argumentAt(i + 1);
            for (Frame& f : frames) {
                const bool eyes = anchor == "eyes";
                if (eyes == f.eyes) continue;
                f.origin.y += eyes ? eyeHeight(f) : -eyeHeight(f);
                f.eyes = eyes;
            }
            i += 2;
            continue;
        }
        if (word == "facing") {
            const std::string what = i + 1 < terms.size() ? terms[i + 1].node : std::string();
            std::size_t used = 3;
            double tx = 0.0, ty = 0.0, tz = 0.0;
            if (what == "pos") {
                probe.origin = frames.front().origin;
                const CommandRunner::Pos p = probe.position(argumentAt(i + 2), false);
                if (!p.ok) return std::nullopt;
                tx = p.x;
                ty = p.y;
                tz = p.z;
            } else if (what == "entity") {
                probe.origin = frames.front().origin;
                const std::vector<CommandRunner::Target> picked = probe.targets(argumentAt(i + 2));
                if (picked.empty()) return std::nullopt;
                tx = picked.front().x;
                ty = picked.front().y + (argumentAt(i + 3) == "eyes" ? Player::kEyeHeight : 0.0);
                tz = picked.front().z;
                if (!argumentAt(i + 3).empty()) used = 4;
            } else {
                unsupportedModifier("facing " + what);
                return std::nullopt;
            }
            for (Frame& f : frames) {
                const double eye = f.origin.y + (f.eyes ? 0.0 : eyeHeight(f));
                const double dx = tx - f.origin.x, dy = ty - eye, dz = tz - f.origin.z;
                const double flat = std::sqrt(dx * dx + dz * dz);
                f.origin.yaw = static_cast<float>(std::atan2(-dx, dz) * 180.0 / 3.14159265358979323846);
                f.origin.pitch = std::clamp(static_cast<float>(-std::atan2(dy, flat) * 180.0 / 3.14159265358979323846), -90.0f, 90.0f);
            }
            i += used;
            continue;
        }
        if (word == "in") {
            const std::string dimension = stripNamespace(argumentAt(i + 1));
            const int wanted = dimension == "overworld" ? 0 : dimension == "the_nether" ? 1 : dimension == "the_end" ? 2 : -1;
            if (wanted < 0) {
                addChatMessage(std::string(kSection) + "cUnknown dimension '" + argumentAt(i + 1) + "'");
                return std::nullopt;
            }
            if (wanted != dimension_) {
                unsupportedModifier("in another dimension");
                return std::nullopt;
            }
            i += 2;
            continue;
        }
        if (word == "summon") {
            const std::string entity = stripNamespace(argumentAt(i + 1));
            if (frames.empty()) return std::nullopt;
            CommandRunner summoner(*this, "summon");
            summoner.args.emplace_back("entity", entity);
            summoner.origin = frames.front().origin;
            const std::string pos = std::to_string(frames.front().origin.x) + " " + std::to_string(frames.front().origin.y) + " " + std::to_string(frames.front().origin.z);
            summoner.args.emplace_back("pos", pos);
            summoner.summon();
            i += 2;
            continue;
        }
        if (word == "store") {  // store result|success score|bossbar|storage|entity|block ...: where the command's answer goes
            CommandRunner::Store into;
            into.success = wordAt(i + 1) == "success";
            into.kind = wordAt(i + 2);
            into.target = argumentAt(i + 3);
            into.second = wordAt(i + 4);
            std::size_t used = 5;
            if (into.kind == "storage" || into.kind == "entity" || into.kind == "block") {
                into.type = wordAt(i + 5);
                into.scale = std::atof(argumentAt(i + 6).c_str());
                used = 7;
            } else if (into.kind != "score" && into.kind != "bossbar") {
                unsupportedModifier("store " + into.kind);
                return std::nullopt;
            }
            stores.push_back(into);
            i += used;
            continue;
        }
        if (word == "if" || word == "unless") {
            const bool negate = word == "unless";
            const std::string what = i + 1 < terms.size() ? terms[i + 1].node : std::string();
            bool passed = false;
            std::size_t used = 0;
            probe.origin = frames.front().origin;
            if (what == "block") {  // if block <pos> <block predicate>
                const CommandRunner::Pos p = probe.position(argumentAt(i + 2), true);
                if (!p.ok) return std::nullopt;
                const int x = static_cast<int>(p.x), y = static_cast<int>(p.y), z = static_cast<int>(p.z);
                if (y < kMinY || y >= kMaxY || !renderer_.level().isLoaded(x, z)) passed = false;
                else passed = probe.matches(renderer_.level().block(x, y, z), argumentAt(i + 3));
                used = 4;
            } else if (what == "blocks") {  // if blocks <start> <end> <destination> all|masked
                const CommandRunner::Pos start = probe.position(argumentAt(i + 2), true), end = probe.position(argumentAt(i + 3), true);
                const CommandRunner::Pos dest = probe.position(argumentAt(i + 4), true);
                const std::string mode = wordAt(i + 5);  // "all" or "masked" (a literal)
                used = 6;
                if (!start.ok || !end.ok || !dest.ok) return std::nullopt;
                const int x0 = static_cast<int>(std::min(start.x, end.x)), x1 = static_cast<int>(std::max(start.x, end.x));
                const int y0 = static_cast<int>(std::min(start.y, end.y)), y1 = static_cast<int>(std::max(start.y, end.y));
                const int z0 = static_cast<int>(std::min(start.z, end.z)), z1 = static_cast<int>(std::max(start.z, end.z));
                const long long volume = static_cast<long long>(x1 - x0 + 1) * (y1 - y0 + 1) * (z1 - z0 + 1);
                if (volume > 32768) {
                addChatMessage(std::string(kSection) + "c" + fill(services_.language.get("execute.blocks.toobig"), {"32768", std::to_string(volume)}));
                return std::nullopt;
            }
                const int dx = static_cast<int>(dest.x) - x0, dy = static_cast<int>(dest.y) - y0, dz = static_cast<int>(dest.z) - z0;
                passed = true;
                for (int y = y0; y <= y1 && passed; ++y) {
                    for (int z = z0; z <= z1 && passed; ++z) {
                        for (int x = x0; x <= x1 && passed; ++x) {
                            const Block a = renderer_.level().block(x, y, z);
                            if (mode == "masked" && registry_->isAir(a)) continue;
                            if (a != renderer_.level().block(x + dx, y + dy, z + dz)) passed = false;
                        }
                    }
                }
            } else if (what == "score") {  // if score <holder> <objective> matches <range> | <op> <holder> <objective>
                probe.selfIsPlayer = frames.front().player;
                probe.selfMob = frames.front().mobId;
                const auto scoreAt = [&](std::size_t index) {
                    const std::vector<std::string> holders = probe.scoreHolders(argumentAt(index));
                    return holders.empty() ? std::optional<int>() : probe.scoreOf(holders.front())(argumentAt(index + 1));
                };
                const std::optional<int> left = scoreAt(i + 2);
                const std::string op = wordAt(i + 4);
                if (op == "matches") {
                    double lo = 0.0, hi = 0.0;
                    passed = left.has_value() && parseCommandRange(argumentAt(i + 5), true, lo, hi) && *left >= lo && *left <= hi;
                    used = 6;
                } else {
                    const std::optional<int> right = scoreAt(i + 5);
                    passed = left && right && (op == "<" ? *left < *right : op == "<=" ? *left <= *right : op == ">" ? *left > *right : op == ">=" ? *left >= *right : *left == *right);
                    used = 7;
                }
            } else if (what == "data") {  // if data block|entity|storage <source> <path>
                probe.selfIsPlayer = frames.front().player;
                probe.selfMob = frames.front().mobId;
                passed = probe.dataMatches(wordAt(i + 2), argumentAt(i + 3), argumentAt(i + 4));
                used = 5;
            } else if (what == "items") {  // if items block|entity <source> <slots> <item predicate> (ExecuteCommand.addIfItems)
                probe.selfIsPlayer = frames.front().player;
                probe.selfMob = frames.front().mobId;
                const std::string kind = wordAt(i + 2);
                CommandRunner::DataTarget source;
                source.kind = kind;
                if (kind == "block") {
                    const CommandRunner::Pos p = probe.position(argumentAt(i + 3), true);
                    if (!p.ok) return std::nullopt;
                    source.pos = {static_cast<int>(p.x), static_cast<int>(p.y), static_cast<int>(p.z)};
                } else {
                    const std::vector<CommandRunner::Target> picked = probe.targets(argumentAt(i + 3));
                    if (picked.empty()) return std::nullopt;
                    source.entity = picked.front();
                }
                // A slot name, or a group of them ("container.*").
                const std::string slots = argumentAt(i + 4), filter = argumentAt(i + 5);
                std::vector<std::string> names{slots};
                if (slots.size() > 2 && slots.ends_with(".*")) {
                    const std::string prefix = slots.substr(0, slots.size() - 1);
                    names.clear();
                    if (prefix == "armor.") names = {"armor.head", "armor.chest", "armor.legs", "armor.feet"};
                    else if (prefix == "weapon.") names = {"weapon.mainhand", "weapon.offhand"};
                    else for (int n = 0; n < 54; ++n) names.push_back(prefix + std::to_string(n));
                }
                int count = 0;
                for (const std::string& name : names) {
                    const ItemStack* stack = probe.slotOf(source, name);
                    if (stack != nullptr && !stack->isEmpty() && probe.itemMatches(*stack, filter)) count += stack->count;
                }
                passed = count > 0;
                used = 6;
            } else if (what == "function") {  // if function <name|#tag>: one of them returns a value other than 0
                std::string name = argumentAt(i + 2);
                const bool tagged = !name.empty() && name[0] == '#';
                if (tagged) name.erase(0, 1);
                if (name.find(':') == std::string::npos) name = "minecraft:" + name;
                const Frame& from = frames.front();
                for (const std::string& id : tagged ? functionTag(name) : std::vector<std::string>{name}) {
                    const FunctionRun run = runFunction(id, nullptr, from.player, from.mobId, from.origin);
                    if (run.hasReturn && run.returned && *run.returned != 0) passed = true;
                }
                used = 3;
            } else if (what == "entity") {
                passed = !probe.targets(argumentAt(i + 2), false).empty();
                used = 3;
            } else if (what == "dimension") {
                const std::string dimension = stripNamespace(argumentAt(i + 2));
                passed = (dimension == "overworld" && dimension_ == 0) || (dimension == "the_nether" && dimension_ == 1) || (dimension == "the_end" && dimension_ == 2);
                used = 3;
            } else if (what == "loaded") {
                const CommandRunner::Pos p = probe.position(argumentAt(i + 2), true);
                if (!p.ok) return std::nullopt;
                passed = renderer_.level().isLoaded(static_cast<int>(p.x), static_cast<int>(p.z));
                used = 3;
            } else if (what == "biome") {
                const CommandRunner::Pos p = probe.position(argumentAt(i + 2), true);
                if (!p.ok) return std::nullopt;
                const auto generator = dims_[static_cast<std::size_t>(dimension_)].generator;
                const std::set<std::string> wanted = probe.biomesNamed(argumentAt(i + 3));
                passed = generator != nullptr && wanted.count(std::string(generator->biomeNameAt(static_cast<int>(p.x), static_cast<int>(p.y), static_cast<int>(p.z)))) != 0;
                used = 4;
            } else {
                unsupportedModifier(word + " " + what);
                return std::nullopt;
            }
            if (passed == negate) {  // the test did not pass: nothing after it runs (ExecuteCommand.ifUnless)
                for (const CommandRunner::Store& into : stores) probe.store(into, 0);
                if (runAt == std::string::npos && quietCommands_ == 0) addChatMessage(services_.language.get("execute.conditional.fail"));  // (an /execute that only tests says so)
                return std::nullopt;
            }
            i += used;
            continue;
        }
        if (word == "run") return std::nullopt;  // (never reached: the part with redirectsToRoot ends the walk)
        unsupportedModifier(word);
        return std::nullopt;
    }
    if (runAt == std::string::npos || runAt >= text.size()) {
        if (quietCommands_ == 0) addChatMessage(services_.language.get("execute.conditional.pass"));  // (the chain was all tests, and they held)
        for (const CommandRunner::Store& into : stores) probe.store(into, 1);
        return 1;
    }
    const std::string sub = text.substr(runAt);
    std::optional<int> last;
    for (const Frame& frame : frames) {
        const std::optional<int> value = runCommandAs(sub, frame.player, frame.mobId, frame.origin, depth + 1);
        if (value) last = value;
        for (const CommandRunner::Store& into : stores) probe.store(into, !value ? 0 : into.success ? 1 : *value);
        if (functionReturn_) break;  // ("run return" ends the function for the frames left too)
    }
    return last;
}

}  // namespace falcon
