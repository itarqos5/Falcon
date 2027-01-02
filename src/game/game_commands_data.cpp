// /data (DataCommands): the NBT of the player, a mob, a container block or a command storage, read, merged, removed and modified.

#include "command_runner.hpp"

#include "falcon/game/snbt.hpp"
#include "falcon/world/block_containers.hpp"
#include "falcon/world/world_save.hpp"

#include <algorithm>
#include <cstdint>
#include <string_view>

namespace falcon {

namespace {

NbtTag intTag(std::int64_t v) { return NbtTag::ofInteger(NbtTag::Type::Int, v); }

NbtTag realTag(NbtTag::Type type, double v) {
    NbtTag out;
    out.type = type;
    out.real = v;
    return out;
}

NbtTag doubles(double x, double y, double z) {
    return NbtTag::ofList({realTag(NbtTag::Type::Double, x), realTag(NbtTag::Type::Double, y), realTag(NbtTag::Type::Double, z)});
}

NbtTag floats(float a, float b) { return NbtTag::ofList({realTag(NbtTag::Type::Float, a), realTag(NbtTag::Type::Float, b)}); }

NbtTag strings(const std::set<std::string>& values) {
    std::vector<NbtTag> out;
    for (const std::string& value : values) out.push_back(NbtTag::ofString(value));
    return NbtTag::ofList(std::move(out));
}

NbtTag slotted(const ItemStack& stack, int slot) {
    NbtTag out = stackToNbt(stack);
    out.put("Slot", NbtTag::ofInteger(NbtTag::Type::Byte, slot));
    return out;
}

double numberOf(const NbtTag& tag) { return tag.isInteger() ? static_cast<double>(tag.integer) : tag.real; }

// The text of a string source: a string as it is, a number as SNBT writes it (DataCommands.stringifyTag).
std::optional<std::string> textOf(const NbtTag& tag) {
    if (tag.type == NbtTag::Type::String) return tag.text;
    if (tag.isNumber()) return toSnbt(tag);
    return std::nullopt;
}

}  // namespace

// What an accessor names: its NBT, and how the answers about it are worded.
std::optional<NbtTag> CommandRunner::dataOf(const DataTarget& target) {
    NbtTag out = NbtTag::compound();
    if (target.kind == "storage") {
        const auto found = s.storage_.find(target.id);
        return found != s.storage_.end() ? found->second : out;
    }
    if (target.kind == "block") {
        BlockStorage* storage = s.storages_.find(target.pos);
        if (storage == nullptr) {
            fail(tr("commands.data.block.invalid"));
            return std::nullopt;
        }
        std::vector<NbtTag> items;
        for (int slot = 0; slot < storage->items.size(); ++slot) {
            if (!storage->items.item(slot).isEmpty()) items.push_back(slotted(storage->items.item(slot), slot));
        }
        out.put("x", intTag(target.pos[0])).put("y", intTag(target.pos[1])).put("z", intTag(target.pos[2]));
        out.put("Items", NbtTag::ofList(std::move(items)));
        return out;
    }
    if (target.entity.player) {
        out.put("Pos", doubles(s.player_.x, s.player_.y, s.player_.z));
        out.put("Motion", doubles(s.player_.vx, s.player_.vy, s.player_.vz));
        out.put("Rotation", floats(s.player_.yaw, s.player_.pitch));
        out.put("OnGround", NbtTag::ofBool(s.player_.onGround));
        out.put("Health", realTag(NbtTag::Type::Float, s.vitals_.health));
        out.put("foodLevel", intTag(s.vitals_.food));
        out.put("foodSaturationLevel", realTag(NbtTag::Type::Float, s.vitals_.saturation));
        out.put("XpLevel", intTag(s.vitals_.level));
        out.put("XpP", realTag(NbtTag::Type::Float, s.vitals_.progress));
        out.put("playerGameType", intTag(s.info_.gameType));
        out.put("SelectedItemSlot", intTag(s.inventory_.selected));
        out.put("Dimension", NbtTag::ofString(s.dimension_ == 1 ? "minecraft:the_nether" : s.dimension_ == 2 ? "minecraft:the_end" : "minecraft:overworld"));
        out.put("Tags", strings(s.tags_));
        std::vector<NbtTag> items;
        for (int slot = 0; slot < 36; ++slot) {
            if (!s.inventory_.item(slot).isEmpty()) items.push_back(slotted(s.inventory_.item(slot), slot));
        }
        out.put("Inventory", NbtTag::ofList(std::move(items)));
        if (!s.inventory_.item(s.inventory_.selected).isEmpty()) out.put("SelectedItem", stackToNbt(s.inventory_.item(s.inventory_.selected)));
        return out;
    }
    const Mob* mob = s.mobSim_ != nullptr ? s.mobSim_->find(target.entity.mobId) : nullptr;
    if (mob == nullptr) {
        fail(tr("argument.entity.notfound.entity"));
        return std::nullopt;
    }
    out.put("Pos", doubles(mob->x, mob->y, mob->z));
    out.put("Motion", doubles(mob->vx, mob->vy, mob->vz));
    out.put("Rotation", floats(mob->yaw, mob->headPitch));
    out.put("OnGround", NbtTag::ofBool(mob->onGround));
    out.put("Health", realTag(NbtTag::Type::Float, mob->health));
    out.put("Age", intTag(mob->growingAge));
    out.put("Fire", NbtTag::ofInteger(NbtTag::Type::Short, mob->burn));
    out.put("PersistenceRequired", NbtTag::ofBool(mob->persistent));
    out.put("Tags", strings(mob->tags));
    if (mob->charged) out.put("powered", NbtTag::ofBool(true));
    if (!mob->customName.empty()) out.put("CustomName", NbtTag::ofString(mob->customName));
    return out;
}

// Writes what changed back. A player's data cannot be written (DataCommands: commands.data.entity.invalid).
bool CommandRunner::setData(const DataTarget& target, const NbtTag& data) {
    if (target.kind == "storage") {
        s.storage_[target.id] = data;
        return true;
    }
    if (target.kind == "block") {
        BlockStorage* storage = s.storages_.find(target.pos);
        if (storage == nullptr) {
            fail(tr("commands.data.block.invalid"));
            return false;
        }
        for (int slot = 0; slot < storage->items.size(); ++slot) storage->items.item(slot) = ItemStack();
        if (const NbtTag* items = data.get("Items"); items != nullptr) {
            for (const NbtTag& entry : items->items) {
                const int slot = static_cast<int>(entry.getInt("Slot"));
                if (slot >= 0 && slot < storage->items.size()) storage->items.item(slot) = stackFromNbt(entry);
            }
        }
        storage->items.setChanged();
        return true;
    }
    Mob* mob = !target.entity.player && s.mobSim_ != nullptr ? s.mobSim_->find(target.entity.mobId) : nullptr;
    if (mob == nullptr) {
        fail(tr("commands.data.entity.invalid"));
        return false;
    }
    const auto three = [&](const char* key, double& a, double& b, double& c) {
        const NbtTag* list = data.get(key);
        if (list == nullptr || list->items.size() != 3) return;
        a = numberOf(list->items[0]);
        b = numberOf(list->items[1]);
        c = numberOf(list->items[2]);
    };
    three("Pos", mob->x, mob->y, mob->z);
    three("Motion", mob->vx, mob->vy, mob->vz);
    if (const NbtTag* rotation = data.get("Rotation"); rotation != nullptr && rotation->items.size() == 2) {
        mob->yaw = static_cast<float>(numberOf(rotation->items[0]));
        mob->headPitch = static_cast<float>(numberOf(rotation->items[1]));
    }
    mob->health = static_cast<float>(data.getDouble("Health", static_cast<double>(mob->health)));
    mob->growingAge = static_cast<int>(data.getInt("Age", mob->growingAge));
    mob->burn = static_cast<int>(data.getInt("Fire", mob->burn));
    mob->persistent = data.getBool("PersistenceRequired", mob->persistent);
    mob->charged = data.getBool("powered", mob->charged);
    mob->tags.clear();
    if (const NbtTag* tags = data.get("Tags"); tags != nullptr) {
        for (const NbtTag& tag : tags->items) mob->tags.insert(tag.text);
    }
    mob->customName = data.getString("CustomName");
    if (!mob->customName.empty()) mob->persistent = true;
    // Rabbit.readAdditionalSaveData: RabbitType (brown 0 to black 5 as variants 1 to 6, the killer bunny 99 as variant 7), so a summon with
    // {RabbitType:99} makes the killer bunny. Its species is the hostile copy; any other type puts the passive rabbit back.
    if (std::string_view(mob->species->id) == "rabbit" && data.get("RabbitType") != nullptr) {
        const int type = static_cast<int>(data.getInt("RabbitType", -1));
        if (type >= 0) {
            mob->variant = type == 99 ? 7 : std::min(type, 5) + 1;
            mob->species = mob->variant == 7 ? killerRabbitSpecies() : mobSpecies("rabbit");
        }
    }
    applyKillerRabbit(*mob);
    return true;
}

// The accessor after a command's words: "entity <target>", "block <pos>" or "storage <id>", with that argument's name.
std::optional<CommandRunner::DataTarget> CommandRunner::dataTarget(const std::string& kind, const std::string& argument) {
    DataTarget out;
    out.kind = kind;
    if (kind == "storage") {
        out.id = arg(argument);
        if (out.id.find(':') == std::string::npos) out.id = "minecraft:" + out.id;
        return out;
    }
    if (kind == "block") {
        const Pos p = position(arg(argument), true);
        if (!p.ok) return std::nullopt;
        out.pos = {static_cast<int>(p.x), static_cast<int>(p.y), static_cast<int>(p.z)};
        return out;
    }
    const std::vector<Target> picked = targets(arg(argument));
    if (picked.empty()) return std::nullopt;
    if (picked.size() > 1) {
        fail(tr("argument.entity.toomany"));
        return std::nullopt;
    }
    out.entity = picked.front();
    return out;
}

// /execute if data: whether the path reaches anything. The argument is found by its text, not by name, as /execute keeps its own.
bool CommandRunner::dataMatches(const std::string& kind, const std::string& source, const std::string& path) {
    args.emplace_back("executeSource", source);
    const std::optional<DataTarget> target = dataTarget(kind, "executeSource");
    args.pop_back();
    if (!target) return false;
    const std::optional<NbtTag> data = dataOf(*target);
    const std::optional<NbtPath> steps = parseNbtPath(path);
    return data && steps && !selectNbt(*data, *steps).empty();
}

void CommandRunner::dataCommand() {
    if (literals.size() < 3) return unsupported("/data with that form");
    const std::string operation = literals[1];
    const std::optional<DataTarget> target = dataTarget(literals[2], "target");
    if (!target) return;
    std::optional<NbtTag> data = dataOf(*target);
    if (!data) return;
    const std::string prefix = "commands.data." + target->kind;
    const auto where = [&](std::vector<std::string> before) {
        if (target->kind == "block") {
            for (const int part : target->pos) before.push_back(std::to_string(part));
        } else {
            before.push_back(target->kind == "storage" ? target->id : target->entity.name);
        }
        return before;
    };
    const auto pathArg = [&](const std::string& name) -> std::optional<NbtPath> {
        std::optional<NbtPath> path = parseNbtPath(arg(name));
        if (!path) fail(tr("arguments.nbtpath.node.invalid"));
        return path;
    };

    if (operation == "get") {
        if (find("path") == nullptr) {
            std::vector<std::string> values = where({});
            values.push_back(toSnbt(*data));
            return say(tr(prefix + ".query", values));
        }
        const std::optional<NbtPath> path = pathArg("path");
        if (!path) return;
        const std::vector<const NbtTag*> found = selectNbt(*data, *path);
        if (found.empty()) return fail(tr("commands.data.get.unknown", {arg("path")}));
        if (found.size() > 1) return fail(tr("commands.data.get.multiple"));
        const NbtTag& tag = *found.front();
        if (find("scale") != nullptr) {
            if (!tag.isNumber()) return fail(tr("commands.data.get.invalid", {arg("path")}));
            const double scale = std::atof(arg("scale").c_str());
            result = static_cast<int>(std::floor(numberOf(tag) * scale));
            std::vector<std::string> values = {arg("path")};
            values = where(values);
            values.push_back(decimals(scale));
            values.push_back(std::to_string(result));
            return say(tr(prefix + ".get", values));
        }
        // The result is what the tag counts: a number's floor, a list's or a compound's size, a string's length.
        result = tag.isNumber()                        ? static_cast<int>(std::floor(numberOf(tag)))
                 : tag.type == NbtTag::Type::List      ? static_cast<int>(tag.items.size())
                 : tag.type == NbtTag::Type::Compound  ? static_cast<int>(tag.fields.size())
                 : tag.type == NbtTag::Type::String    ? static_cast<int>(tag.text.size())
                                                       : static_cast<int>(tag.numbers.size());
        std::vector<std::string> values = where({});
        values.push_back(toSnbt(tag));
        return say(tr(prefix + ".query", values));
    }

    if (target->kind == "entity" && target->entity.player) return fail(tr("commands.data.entity.invalid"));
    int changed = 0;
    if (operation == "merge") {
        const std::optional<NbtTag> tag = parseSnbt(arg("nbt"));
        if (!tag || tag->type != NbtTag::Type::Compound) return fail(tr("commands.data.modify.expected_object", {arg("nbt")}));
        changed = mergeNbt(*data, *tag);
    } else if (operation == "remove") {
        const std::optional<NbtPath> path = pathArg("path");
        if (!path) return;
        changed = removeNbt(*data, *path);
    } else if (operation == "modify") {
        const std::optional<NbtPath> path = pathArg("targetPath");
        if (!path) return;
        std::vector<NbtTag> sources;
        if (has("value")) {
            const std::optional<NbtTag> tag = parseSnbt(arg("value"));
            if (!tag) return fail(tr("commands.data.modify.expected_value", {arg("value")}));
            sources.push_back(*tag);
        } else if (has("from") || has("string")) {
            // The source's kind is the last accessor word typed.
            std::string kind;
            for (std::size_t i = 3; i < literals.size(); ++i) {
                if (literals[i] == "block" || literals[i] == "entity" || literals[i] == "storage") kind = literals[i];
            }
            const std::optional<DataTarget> from = dataTarget(kind, "source");
            if (!from) return;
            const std::optional<NbtTag> other = dataOf(*from);
            if (!other) return;
            if (find("sourcePath") != nullptr) {
                const std::optional<NbtPath> sourcePath = pathArg("sourcePath");
                if (!sourcePath) return;
                for (const NbtTag* tag : selectNbt(*other, *sourcePath)) sources.push_back(*tag);
            } else {
                sources.push_back(*other);
            }
            if (sources.empty()) return fail(tr("commands.data.get.unknown", {arg("sourcePath")}));
            if (has("string")) {
                for (NbtTag& tag : sources) {
                    const std::optional<std::string> text = textOf(tag);
                    if (!text) return fail(tr("commands.data.modify.expected_value", {toSnbt(tag)}));
                    const int length = static_cast<int>(text->size());
                    const auto at = [&](const char* name, int fallback) {
                        if (find(name) == nullptr) return fallback;
                        const int i = std::atoi(arg(name).c_str());
                        return i < 0 ? i + length : i;
                    };
                    const int start = at("start", 0), end = at("end", length);
                    if (start < 0 || end > length || start > end) {
                        return fail(tr("commands.data.modify.invalid_substring", {std::to_string(start), std::to_string(end)}));
                    }
                    tag = NbtTag::ofString(text->substr(static_cast<std::size_t>(start), static_cast<std::size_t>(end - start)));
                }
            }
        } else {
            return unsupported("/data modify with that source");
        }
        if (has("set")) {
            changed = setNbt(*data, *path, sources.back());
        } else if (has("merge")) {
            for (NbtTag* tag : reachNbt(*data, *path, false)) {
                for (const NbtTag& source : sources) changed += mergeNbt(*tag, source);
            }
            if (changed == 0 && reachNbt(*data, *path, false).empty()) changed = setNbt(*data, *path, sources.back());
        } else {
            const bool insert = has("insert"), prepend = has("prepend");
            for (NbtTag* list : reachNbt(*data, *path, true)) {
                if (list->type != NbtTag::Type::List) return fail(tr("commands.data.modify.expected_list", {toSnbt(*list)}));
                const int size = static_cast<int>(list->items.size());
                int at = prepend ? 0 : size;
                if (insert) {
                    const int index = std::atoi(arg("index").c_str());
                    at = index < 0 ? size + index + 1 : index;
                    if (at < 0 || at > size) return fail(tr("commands.data.modify.invalid_index", {std::to_string(index)}));
                }
                list->items.insert(list->items.begin() + at, sources.begin(), sources.end());
                changed += static_cast<int>(sources.size());
            }
        }
    } else {
        return unsupported("/data " + operation);
    }
    if (changed == 0) return fail(tr("commands.data.merge.failed"));
    if (!setData(*target, *data)) return;
    result = changed;
    say(tr(prefix + ".modified", where({})));
}

int CommandRunner::mergeNbt(NbtTag& into, const NbtTag& from) {
    if (into.type != NbtTag::Type::Compound || from.type != NbtTag::Type::Compound) return 0;
    int changed = 0;
    for (const auto& [name, value] : from.fields) {
        const NbtTag* old = into.get(name);
        if (old != nullptr && old->type == NbtTag::Type::Compound && value.type == NbtTag::Type::Compound) {
            NbtTag child = *old;
            const int inner = mergeNbt(child, value);
            if (inner != 0) into.put(name, std::move(child));
            changed += inner;
        } else if (old == nullptr || !sameNbt(*old, value)) {
            into.put(name, value);
            ++changed;
        }
    }
    return changed;
}

// swing [<targets>] [mainhand|offhand] (SwingCommand). Only the player has an arm to swing here.
void CommandRunner::swingCommand() {
    if (find("targets") != nullptr && !picksPlayer(arg("targets"), false)) return fail(tr("commands.swing.failed.notliving"));
    s.swingArm(has("offhand"));
    say(tr("commands.swing.success.single", {s.services_.playerName}));
}

// ride <target> mount <vehicle> | ride <target> dismount (RideCommand): the player on and off a mob.
void CommandRunner::rideCommand() {
    if (!picksPlayer(arg("target"))) return;
    const std::string rider = s.services_.playerName;
    const auto mobName = [&](int id) {
        const Mob* mob = s.mobSim_ != nullptr ? s.mobSim_->find(id) : nullptr;
        return mob != nullptr ? mobSubject(*mob).name : std::string();
    };
    if (has("dismount")) {
        if (s.ridingMobId_ < 0) return fail(tr("commands.ride.not_riding", {rider}));
        const std::string vehicle = mobName(s.ridingMobId_);
        s.dismountMob();
        return say(tr("commands.ride.dismount.success", {rider, vehicle}));
    }
    const std::vector<Target> picked = targets(arg("vehicle"));
    if (picked.empty()) return;
    if (picked.front().player) return fail(tr("commands.ride.mount.failure.cant_ride_players"));
    if (s.ridingMobId_ >= 0) return fail(tr("commands.ride.already_riding", {rider, mobName(s.ridingMobId_)}));
    s.boardMob(picked.front().mobId);
    if (s.ridingMobId_ < 0) return fail(tr("commands.ride.mount.failure.generic", {rider, picked.front().name}));
    say(tr("commands.ride.mount.success", {rider, mobName(s.ridingMobId_)}));
}

}  // namespace falcon
