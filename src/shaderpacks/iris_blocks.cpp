#include "falcon/shaderpacks/iris_programs.hpp"
#include "falcon/shaderpacks/iris_blocks.hpp"

#include "falcon/util/log.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <mutex>
#include <string_view>

namespace falcon {

std::uint16_t IrisBlockIds::of(Block block) const {
    const std::size_t index = static_cast<std::size_t>(blockRegistry().state(block).block);
    return index < byBlock.size() ? byBlock[index] : 0;
}

int IrisBlockIds::entityOf(const std::string& type) const {
    for (const auto& [name, id] : entities) {
        if (name == type) return id;
    }
    return -1;
}

namespace {

std::shared_ptr<const IrisBlockIds> g_ids;
std::mutex g_idsMutex;

std::string_view trim(std::string_view text) {
    while (!text.empty() && (text.front() == ' ' || text.front() == '\t' || text.front() == '\r' || text.front() == '\n')) text.remove_prefix(1);
    while (!text.empty() && (text.back() == ' ' || text.back() == '\t' || text.back() == '\r' || text.back() == '\n')) text.remove_suffix(1);
    return text;
}

// "minecraft:oak_log[axis=y]" -> "oak_log": the game's own registry name, without the properties a
// pack may write (an id belongs to the block, not to one of its states).
std::string blockName(std::string_view value) {
    const std::size_t open = value.find('[');
    if (open != std::string_view::npos) value = value.substr(0, open);
    value = trim(value);
    constexpr std::string_view kMinecraft = "minecraft:";
    if (value.rfind(kMinecraft, 0) == 0) value.remove_prefix(kMinecraft.size());
    return std::string(value);
}

// Looks the pack's names up in the registry that is installed now: the id of a block is the id of
// every one of its states.
std::shared_ptr<const IrisBlockIds> resolvedTable(IrisBlockIds ids) {
    ids.byBlock.assign(blockRegistry().blocks().size(), 0);
    for (const auto& [written, id] : ids.named) {
        // "redstone_torch:lit=true": a block has one id here, so a name written for a state counts when that is the block's default one
        // (Bliss lights "grass_block:snowy=true" differently, which must not reach every grass block).
        std::string_view name = written, states;
        if (const std::size_t equals = name.find('='); equals != std::string_view::npos) {
            if (const std::size_t colon = name.rfind(':', equals); colon != std::string_view::npos) {
                states = name.substr(colon + 1);
                name = name.substr(0, colon);
            }
        }
        const std::optional<int> block = blockRegistry().findBlock(name);
        if (!block) continue;
        bool applies = true;
        while (applies && !states.empty()) {
            const std::size_t colon = states.find(':');
            const std::string_view one = states.substr(0, colon);
            const std::size_t equals = one.find('=');
            applies = equals != std::string_view::npos && blockRegistry().get(blockRegistry().defaultState(*block), one.substr(0, equals)) == one.substr(equals + 1);
            states = colon == std::string_view::npos ? std::string_view() : states.substr(colon + 1);
        }
        if (applies) ids.byBlock[static_cast<std::size_t>(*block)] = id;
    }
    ids.resolved = true;
    const std::size_t named = static_cast<std::size_t>(std::count_if(ids.byBlock.begin(), ids.byBlock.end(), [](std::uint16_t id) { return id != 0; }));
    if (named > 0) log::line("shaders: '%s' names %zu blocks\n", ids.packName.c_str(), named);
    return std::make_shared<const IrisBlockIds>(std::move(ids));
}

}  // namespace

std::shared_ptr<const IrisBlockIds> readIrisBlockIds(const ShaderPacks& packs, const ShaderPackInfo& pack) {
    IrisBlockIds ids;
    ids.packName = pack.name;
    // (with its "#if MC_VERSION >= 11300" sections resolved: BSL's 1.12 names would otherwise take over the modern ones)
    const auto props = preprocessedProperties(packs, pack, "block.properties");
    if (!props) return std::make_shared<const IrisBlockIds>(std::move(ids));

    // A line the pack wraps with a trailing '\' goes on into the next one: BSL writes its longer
    // entries that way ("block.10500= \" and the names on the lines under it).
    std::vector<std::string> entries;
    {
        std::string pending;
        std::size_t pos = 0;
        while (pos <= props->size()) {
            const std::size_t end = props->find('\n', pos);
            std::string piece = props->substr(pos, end == std::string::npos ? std::string::npos : end - pos);
            pos = end == std::string::npos ? props->size() + 1 : end + 1;
            const std::string_view trimmed = trim(piece);
            constexpr std::string_view kWrap = "FALCON_WRAP";  // (see preprocessedProperties)
            if (trimmed.ends_with(kWrap)) {
                pending.append(trimmed.substr(0, trimmed.size() - kWrap.size()));
                pending.push_back(' ');
                continue;
            }
            if (trimmed.empty() && !pending.empty()) continue;  // (a directive that stood between the parts of an entry)
            pending.append(piece);
            entries.push_back(std::move(pending));
            pending.clear();
        }
        if (!pending.empty()) entries.push_back(std::move(pending));
    }

    std::vector<std::pair<std::string, std::uint16_t>> stateful;  // the names written for one state of a block
    for (std::string& entry : entries) {
        std::string_view line(entry);
        if (const std::size_t comment = line.find('#'); comment != std::string_view::npos) line = line.substr(0, comment);
        line = trim(line);
        if (line.empty()) continue;
        // Every entry is "block.<id>=<name> <name> ..."; the chunks are drawn with the block ids,
        // and the entity ids are kept for the entity programs (entityId).
        const std::size_t equals = line.find('=');
        if (equals == std::string_view::npos) continue;
        constexpr std::string_view kBlock = "block.";
        constexpr std::string_view kEntity = "entity.";
        const bool entity = line.rfind(kEntity, 0) == 0;
        if (!entity && line.rfind(kBlock, 0) != 0) continue;
        const std::size_t prefix = entity ? kEntity.size() : kBlock.size();
        const std::string idText(trim(line.substr(prefix, equals - prefix)));
        const int id = std::atoi(idText.c_str());
        if (id <= 0 || id > 0xFFFF) continue;  // (0 is "no id", which is what a block has by default)
        if (entity) {
            std::string_view names = line.substr(equals + 1);
            while (!names.empty() && (names.front() == ' ' || names.front() == '\t')) names.remove_prefix(1);
            std::size_t stop = 0;
            while (stop < names.size() && names[stop] != ' ' && names[stop] != '\t' && names[stop] != ',') ++stop;
            if (stop > 0) ids.entities.emplace_back(blockName(names.substr(0, stop)), id);
            continue;
        }

        std::string_view names = line.substr(equals + 1);
        std::size_t at = 0;
        while (at < names.size()) {
            while (at < names.size() && (names[at] == ' ' || names[at] == '\t' || names[at] == ',')) ++at;
            std::size_t stop = at;
            while (stop < names.size() && names[stop] != ' ' && names[stop] != '\t' && names[stop] != ',') ++stop;
            if (stop > at) {
                const std::string name = blockName(names.substr(at, stop - at));
                // (the last id given stays: names written for a state go in first, so a plain one wins)
                (name.find('=') == std::string::npos ? ids.named : stateful).emplace_back(name, static_cast<std::uint16_t>(id));
            }
            at = stop + 1;
        }
    }
    ids.named.insert(ids.named.begin(), stateful.begin(), stateful.end());
    // The pack is read before the game's blocks are (a pack is applied at startup): then the names
    // are looked up as soon as they are there, in resolveInstalledIrisBlockIds().
    if (ids.named.empty() || !hasBlockRegistry()) return std::make_shared<const IrisBlockIds>(std::move(ids));
    return resolvedTable(std::move(ids));
}

void installIrisBlockIds(std::shared_ptr<const IrisBlockIds> ids) {
    const std::lock_guard<std::mutex> lock(g_idsMutex);
    g_ids = std::move(ids);
}

std::shared_ptr<const IrisBlockIds> currentIrisBlockIds() {
    const std::lock_guard<std::mutex> lock(g_idsMutex);
    return g_ids;
}

void resolveInstalledIrisBlockIds() {
    const std::shared_ptr<const IrisBlockIds> current = currentIrisBlockIds();
    if (!current || current->resolved || current->named.empty() || !hasBlockRegistry()) return;
    installIrisBlockIds(resolvedTable(*current));
}

}  // namespace falcon
