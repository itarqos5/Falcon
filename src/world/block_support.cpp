#include "falcon/worldgen/data_ids.hpp"
#include "falcon/world/block_support.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <fstream>
#include <iterator>
#include <map>
#include <set>
#include <sstream>

namespace falcon {

namespace fs = std::filesystem;
using json = nlohmann::json;

namespace {

std::string stripNamespace(std::string name) {
    if (name.rfind("minecraft:", 0) == 0) name.erase(0, 10);
    return name;
}

// The blocks of a block tag, following `#minecraft:other_tag` references.
// data/minecraft/tags/block/<tag>.json, or the same under the tag's own namespace (a data pack's).
std::filesystem::path tagFile(const std::filesystem::path& minecraftDir, const std::string& tag) {
    if (tag.find(':') == std::string::npos) return minecraftDir / (tag + ".json");
    return worldgen::dataFile(minecraftDir.parent_path().parent_path().parent_path(), "tags/block", tag);
}

void collectTag(const fs::path& tagDir, const BlockRegistry& registry, const std::string& tag, std::vector<std::uint8_t>& out, std::set<std::string>& seen) {
    if (!seen.insert(tag).second) return;
    std::ifstream in(tagFile(tagDir, tag));
    if (!in) return;
    json doc = json::parse(in, nullptr, /*allow_exceptions=*/false);
    if (!doc.is_object() || !doc.contains("values") || !doc["values"].is_array()) return;
    for (const json& v : doc["values"]) {
        std::string id;
        if (v.is_string()) id = v.get<std::string>();
        else if (v.is_object() && v.contains("id") && v["id"].is_string()) id = v["id"].get<std::string>();
        if (id.empty()) continue;
        if (id[0] == '#') {
            collectTag(tagDir, registry, stripNamespace(id.substr(1)), out, seen);
        } else if (const auto block = registry.findBlock(id)) {
            out[static_cast<std::size_t>(*block)] = 1;
        }
    }
}

std::vector<std::uint8_t> tagBlocks(const fs::path& tagDir, const BlockRegistry& registry, const std::string& tag) {
    std::vector<std::uint8_t> out(registry.blocks().size(), 0);
    std::set<std::string> seen;
    collectTag(tagDir, registry, tag, out, seen);
    return out;
}

// Whether the block called `name` is one that rests on or hangs from something, and which way.
bool nameEnds(const std::string& name, std::string_view suffix) { return name.size() >= suffix.size() && name.compare(name.size() - suffix.size(), suffix.size(), suffix) == 0; }

// A class chain of block-behaviours.json: has("FlowerBlock") for ["FlowerBlock","VegetationBlock","Block"].
using HasClass = std::function<bool(const char*)>;

}  // namespace

std::shared_ptr<const BlockSupport> BlockSupport::loadFromGameData(const fs::path& dir, const BlockRegistry& registry, std::string& error,
                                                                 std::shared_ptr<const BlockBehaviours> behaviours) {
    std::ifstream in(dir / "block-behaviours.json", std::ios::binary);
    if (!in) {
        error = "block-behaviours.json is not in " + dir.string();
        return nullptr;
    }
    const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());

    auto out = std::shared_ptr<BlockSupport>(new BlockSupport());
    out->registry_ = &registry;
    out->behaviours_ = std::move(behaviours);
    const std::size_t n = registry.blocks().size();
    out->rule_.assign(n, Rule::None);
    out->supportTag_.assign(n, -1);
    out->doublePlant_.assign(n, 0);
    out->halfProperty_.assign(n, 0);
    out->partProperty_.assign(n, 0);
    out->torchKind_.assign(n, 0);
    out->joins_.assign(n, Join::None);
    out->snowLayer_.assign(n, 0);

    // Every block tag the rules read, loaded once at the end.
    std::map<std::string, std::int16_t> tagIds;
    std::vector<std::string> tagNames;
    const auto tagIndex = [&](const std::string& name) -> std::int16_t {
        if (name.empty()) return -1;
        const auto [it, inserted] = tagIds.emplace(name, static_cast<std::int16_t>(tagNames.size()));
        if (inserted) tagNames.push_back(name);
        return it->second;
    };

    // The class chain of each block: {"name":"minecraft:tall_grass","class":["DoublePlantBlock","VegetationBlock","Block"], ...
    // (a plain scan: the file is 2 MB and this runs when a world opens). The fields near the class name name the tag a few classes
    // built around (the stems, the nether fungi and roots).
    static const std::string kName = "{\"name\":\"minecraft:";
    std::size_t at = 0;
    while ((at = text.find(kName, at)) != std::string::npos) {
        at += kName.size();
        const std::size_t nameEnd = text.find('"', at);
        if (nameEnd == std::string::npos) break;
        const std::string name = text.substr(at, nameEnd - at);
        const std::size_t classAt = text.find("\"class\":[", nameEnd);
        const std::size_t classEnd = classAt == std::string::npos ? std::string::npos : text.find(']', classAt);
        if (classAt == std::string::npos || classEnd == std::string::npos) break;
        const std::string chain = text.substr(classAt + 9, classEnd - classAt - 9);
        const std::size_t nextAt = text.find(kName, classEnd);
        const std::string_view fields(text.data() + classEnd, (nextAt == std::string::npos ? text.size() : nextAt) - classEnd);
        at = classEnd;
        const auto block = registry.findBlock(name);
        if (!block) continue;
        const auto has = [&](const char* cls) { return chain.find(std::string("\"") + cls + "\"") != std::string::npos; };
        const auto fieldTag = [&](const char* key) -> std::string {
            const std::string needle = std::string("\"") + key + "\":\"#minecraft:";
            const std::size_t p = fields.find(needle);
            if (p == std::string_view::npos) return {};
            const std::size_t begin = p + needle.size();
            const std::size_t end = fields.find('"', begin);
            return end == std::string_view::npos ? std::string() : std::string(fields.substr(begin, end - begin));
        };
        const std::size_t i = static_cast<std::size_t>(*block);
        if (has("DoublePlantBlock")) out->doublePlant_[i] = 1;
        Rule rule = Rule::None;
        std::string tag;
        // The order matters: a subclass names the rule its own class (or the nearest base that overrides mayPlaceOn) has.
        if (has("SugarCaneBlock")) {
            rule = Rule::SugarCane;
            tag = "supports_sugar_cane";
        } else if (has("CactusBlock")) {
            rule = Rule::Cactus;
            tag = "supports_cactus";
        } else if (has("LilyPadBlock")) {
            rule = Rule::LilyPad;
            tag = "supports_lily_pad";
        } else if (has("TallSeagrassBlock")) {
            rule = Rule::TallSeagrass;
            tag = "cannot_support_seagrass";
        } else if (has("SeagrassBlock")) {
            rule = Rule::Seagrass;
            tag = "cannot_support_seagrass";
        } else if (has("SeaPickleBlock")) {
            rule = Rule::SeaPickle;
        } else if (has("BambooSaplingBlock") || has("BambooStalkBlock")) {
            rule = Rule::Tag;
            tag = "supports_bamboo";
        } else if (has("AttachedStemBlock")) {
            rule = Rule::Tag;
            tag = fieldTag("supportBlocks");
        } else if (has("StemBlock")) {
            rule = Rule::Tag;
            tag = fieldTag("stemSupportBlocks");
        } else if (has("PitcherCropBlock") || has("CropBlock")) {
            rule = Rule::Crops;
            tag = "supports_crops";
        } else if (has("SmallDripleafBlock")) {
            rule = Rule::SmallDripleaf;
            tag = "supports_small_dripleaf";
        } else if (has("BigDripleafStemBlock")) {
            rule = Rule::BigDripleafStem;
            tag = "supports_big_dripleaf";
        } else if (has("BigDripleafBlock")) {
            rule = Rule::BigDripleaf;
            tag = "supports_big_dripleaf";
        } else if (has("MangrovePropaguleBlock")) {
            rule = Rule::Mangrove;
            tag = "supports_mangrove_propagule";
        } else if (has("AzaleaBlock")) {
            rule = Rule::Tag;
            tag = "supports_azalea";
        } else if (has("CactusFlowerBlock")) {
            rule = Rule::CactusFlower;
            tag = "support_override_cactus_flower";
        } else if (has("LeafLitterBlock")) {
            rule = Rule::LeafLitter;
        } else if (has("MushroomBlock")) {
            rule = Rule::Mushroom;
            tag = "overrides_mushroom_light_requirement";
        } else if (has("NetherFungusBlock") || has("NetherRootsBlock")) {
            rule = Rule::Tag;
            tag = fieldTag("supportBlocks");
        } else if (has("NetherSproutsBlock")) {
            rule = Rule::Tag;
            tag = "supports_nether_sprouts";
        } else if (has("NetherWartBlock")) {
            rule = Rule::Tag;
            tag = "supports_nether_wart";
        } else if (has("WitherRoseBlock")) {
            rule = Rule::Tag;
            tag = "supports_wither_rose";
        } else if (has("DryVegetationBlock")) {
            rule = Rule::Tag;
            tag = "supports_dry_vegetation";
        } else if (has("VegetationBlock")) {
            rule = Rule::Tag;
            tag = "supports_vegetation";
        }
        if (rule == Rule::None) {
            if (name == "cocoa") rule = Rule::Cocoa;
            else if (name == "lever" || nameEnds(name, "_button")) rule = Rule::Attached;
            else if (name == "lantern" || nameEnds(name, "_lantern")) rule = name == "sea_lantern" || name == "jack_o_lantern" ? Rule::None : Rule::Hanging;
            else if (name == "ladder" || nameEnds(name, "_wall_banner") || (nameEnds(name, "_wall_sign") && !nameEnds(name, "_wall_hanging_sign"))) rule = Rule::Behind;
            else if (nameEnds(name, "_wall_hanging_sign")) rule = Rule::HangingWall;
            else if (name == "pointed_dripstone") rule = Rule::Speleothem;
            else if (name == "hanging_roots" || name == "spore_blossom" || name == "weeping_vines" || name == "weeping_vines_plant" || name == "cave_vines" ||
                     name == "cave_vines_plant")
                rule = Rule::Ceiling;
            // CeilingHangingSignBlock.canSurvive: it needs a sturdy face above it (a wall hanging sign is a different block, with walls beside it).
            else if (nameEnds(name, "_hanging_sign") && !nameEnds(name, "_wall_hanging_sign"))
                rule = Rule::Ceiling;
            else if (name == "repeater" || name == "comparator" || name == "rail" || nameEnds(name, "_rail") || nameEnds(name, "_pressure_plate") || nameEnds(name, "_carpet") ||
                     name == "leaf_litter" ||  // LeafLitterBlock.canSurvive: it lies on a face that is sturdy up; a leaf on air or water pops off
                     name == "twisting_vines" || name == "twisting_vines_plant" || name == "kelp" || name == "kelp_plant" || (nameEnds(name, "_door") && !nameEnds(name, "_trapdoor")) ||
                     (nameEnds(name, "_banner") && !nameEnds(name, "_wall_banner")) || (nameEnds(name, "_sign") && !nameEnds(name, "_hanging_sign")))
                rule = Rule::Floor;
        }
        out->rule_[i] = rule;
        out->supportTag_[i] = tagIndex(tag);
        if (has("SnowLayerBlock")) out->snowLayer_[i] = 1;
    }
    out->vegetationTag_ = tagIndex("supports_vegetation");
    out->sugarCaneSideTag_ = tagIndex("supports_sugar_cane_adjacently");
    out->hangingMangroveTag_ = tagIndex("supports_hanging_mangrove_propagule");
    out->cannotSupportSnowTag_ = tagIndex("cannot_support_snow_layer");
    out->supportOverrideSnowTag_ = tagIndex("support_override_snow_layer");
    const fs::path tagDir = dir / "data" / "minecraft" / "tags" / "block";
    out->tags_.resize(tagNames.size());
    for (std::size_t i = 0; i < tagNames.size(); ++i) out->tags_[i] = tagBlocks(tagDir, registry, tagNames[i]);
    for (std::size_t i = 0; i < n; ++i) {
        const std::string& blockName = registry.blocks()[i].name;
        if (blockName.size() >= 5 && blockName.compare(blockName.size() - 5, 5, "torch") == 0) out->torchKind_[i] = blockName.find("wall_torch") != std::string::npos ? 2 : 1;
        if (blockName.find("_bars") != std::string::npos) out->joins_[i] = Join::Bars;  // iron and copper bars: their four sides follow what they meet
        if (nameEnds(blockName, "_stairs")) out->joins_[i] = Join::Stairs;
        if (nameEnds(blockName, "_fence")) out->joins_[i] = Join::Fence;
        if (nameEnds(blockName, "_fence_gate")) out->joins_[i] = Join::Gate;
        if (nameEnds(blockName, "_wall")) out->joins_[i] = Join::Wall;
        if (blockName == "grass_block" || blockName == "podzol" || blockName == "mycelium") out->joins_[i] = Join::Snowy;
        if (blockName == "bell") out->joins_[i] = Join::Bell;
        if (blockName == "scaffolding") out->joins_[i] = Join::Scaffolding;
        if (blockName == "big_dripleaf") out->joins_[i] = Join::Growing;
        if (blockName == "pointed_dripstone") out->joins_[i] = Join::Dripstone;
        for (const char* grows : {"kelp", "kelp_plant", "twisting_vines", "twisting_vines_plant", "weeping_vines", "weeping_vines_plant", "cave_vines", "cave_vines_plant"}) {
            if (blockName == grows) out->joins_[i] = Join::Growing;
        }
        if (blockName == "vine" || blockName == "glow_lichen" || blockName == "sculk_vein" || blockName == "resin_clump") out->joins_[i] = Join::Clinging;
        if (blockName == "water" || blockName == "bubble_column") out->joins_[i] = Join::Water;
        if (blockName == "campfire" || blockName == "soul_campfire") out->joins_[i] = Join::Campfire;
        if (nameEnds(blockName, "_pane")) out->joins_[i] = Join::Bars;  // glass panes are IronBarsBlock too
        for (const BlockProperty& p : registry.blocks()[i].properties) {
            if (p.name == "half" && std::find(p.values.begin(), p.values.end(), "lower") != p.values.end()) out->halfProperty_[i] = 1;
            if (p.name == "part" && std::find(p.values.begin(), p.values.end(), "head") != p.values.end()) out->partProperty_[i] = 1;
        }
    }
    return out;
}

bool BlockSupport::isDoubleHalf(Block block) const {
    const int b = registry_->state(block).block;
    const std::size_t i = static_cast<std::size_t>(b);
    // Doors and tall plants use half=; beds use part=head/foot. Either way the other half is placed in the same action,
    // so the half that lands first must not pop itself before its partner is written.
    return halfProperty_[i] != 0 || (i < partProperty_.size() && partProperty_[i] != 0);
}

bool BlockSupport::isLowerHalf(Block block) const { return isDoubleHalf(block) && registry_->get(block, "half") == "lower"; }

bool BlockSupport::isDoublePlant(Block block) const {
    const std::size_t b = static_cast<std::size_t>(registry_->state(block).block);
    return b < doublePlant_.size() && doublePlant_[b] != 0;
}

Block BlockSupport::upperHalf(Block lower) const { return registry_->with(lower, "half", "upper"); }

bool BlockSupport::needsSoil(Block block) const {
    const std::size_t b = static_cast<std::size_t>(registry_->state(block).block);
    return b < rule_.size() && rule_[b] != Rule::None;
}

bool BlockSupport::canSurvive(Block block, int x, int y, int z, const Reader& at, const LightReader* light) const {
    const std::size_t index = static_cast<std::size_t>(registry_->state(block).block);
    // The upper half of a double block stands on its lower half; everything else on its soil.
    if (halfProperty_[index] != 0 && registry_->get(block, "half") == "upper") {
        const Block below = at(x, y - 1, z);
        return registry_->state(below).block == registry_->state(block).block && registry_->get(below, "half") == "lower";
    }
    if (torchKind_[index] != 0) {  // TorchBlock.canSurvive: a sturdy block below; WallTorchBlock: one behind (opposite to where it faces)
        int dx = 0, dy = 0, dz = 0;
        if (torchKind_[index] == 1) {
            dy = -1;
        } else {
            const std::string_view facing = registry_->get(block, "facing");
            dx = facing == "east" ? -1 : facing == "west" ? 1 : 0;
            dz = facing == "south" ? -1 : facing == "north" ? 1 : 0;
        }
        return isSupport(at(x + dx, y + dy, z + dz));
    }
    if (partProperty_[index] != 0) return isSupport(at(x, y - 1, z));  // a bed rests on a block that can hold it
    const Rule rule = rule_[index];
    if (rule == Rule::None) return true;
    const auto info = [&](int bx, int by, int bz) -> const StateInfo& { return registry_->state(at(bx, by, bz)); };
    const StateInfo& belowInfo = info(x, y - 1, z);
    const std::size_t belowBlock = static_cast<std::size_t>(belowInfo.block);
    const auto inTag = [&](std::int16_t tag, std::size_t b) {
        return tag >= 0 && static_cast<std::size_t>(tag) < tags_.size() && b < tags_[static_cast<std::size_t>(tag)].size() && tags_[static_cast<std::size_t>(tag)][b] != 0;
    };
    // A sturdy top face (isFaceSturdy UP): a full cube (the game's collision shapes of the plants' soils are all full cubes).
    const auto sturdyTop = [&](const StateInfo& s) { return s.has(kStateFullCollision) || s.has(kStateOpaqueCube); };
    const std::int16_t tag = supportTag_[index];
    switch (rule) {
        case Rule::Tag: return inTag(tag, belowBlock);
        case Rule::Crops: {
            if (light != nullptr && *light && (*light)(x, y, z) < 8) return false;  // CropBlock.hasSufficientLight
            return inTag(tag, belowBlock);
        }
        case Rule::CactusFlower: return inTag(tag, belowBlock) || sturdyTop(belowInfo);
        case Rule::LeafLitter: return sturdyTop(belowInfo);
        case Rule::LilyPad: {
            // (possibly a block of the tag below, with no fluid in the lily pad's own cell)
            const StateInfo& here = info(x, y, z);
            const bool fluidHere = here.has(kStateWater) || here.has(kStateLava);
            return (belowInfo.has(kStateWater) || inTag(tag, belowBlock)) && !fluidHere;
        }
        case Rule::Seagrass: return sturdyTop(belowInfo) && !inTag(tag, belowBlock);
        case Rule::TallSeagrass: {
            if (!sturdyTop(belowInfo) || inTag(tag, belowBlock)) return false;
            const StateInfo& here = info(x, y, z);
            return here.has(kStateWater) && here.fluidLevel == 0;  // a full water source
        }
        case Rule::SeaPickle: return belowInfo.has(kStateFullCollision) || belowInfo.has(kStateOpaqueCube);
        case Rule::SugarCane: {
            // SugarCaneBlock.canSurvive: on itself, or on supports_sugar_cane with water or supports_sugar_cane_adjacently beside the block below.
            if (belowInfo.block == static_cast<std::uint16_t>(index)) return true;
            if (!inTag(tag, belowBlock)) return false;
            static constexpr int kSides[4][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}};
            for (const auto& d : kSides) {
                const StateInfo& side = info(x + d[0], y - 1, z + d[1]);
                if (side.has(kStateWater) || inTag(sugarCaneSideTag_, static_cast<std::size_t>(side.block))) return true;
            }
            return false;
        }
        case Rule::Cactus: {
            static constexpr int kSides[4][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}};
            for (const auto& d : kSides) {
                const StateInfo& side = info(x + d[0], y, z + d[1]);
                if (side.has(kStateFullCollision) || side.has(kStateOpaqueCube) || side.has(kStateLava)) return false;
            }
            const bool belowOk = belowInfo.block == static_cast<std::uint16_t>(index) || inTag(tag, belowBlock);
            return belowOk && !info(x, y + 1, z).has(kStateLiquid);
        }
        case Rule::Mushroom: {
            // MushroomBlock.canSurvive: on overrides_mushroom_light_requirement, or below 13 light on a solid-render block.
            if (inTag(tag, belowBlock)) return true;
            const int brightness = light != nullptr && *light ? (*light)(x, y, z) : 0;
            return brightness < 13 && belowInfo.has(kStateOpaqueCube);
        }
        case Rule::BigDripleaf:
            return rule_[belowBlock] == Rule::BigDripleaf || rule_[belowBlock] == Rule::BigDripleafStem || inTag(tag, belowBlock);
        case Rule::BigDripleafStem: {
            const bool belowOk = rule_[belowBlock] == Rule::BigDripleafStem || inTag(tag, belowBlock);
            const std::size_t aboveBlock = static_cast<std::size_t>(info(x, y + 1, z).block);
            return belowOk && (rule_[aboveBlock] == Rule::BigDripleafStem || rule_[aboveBlock] == Rule::BigDripleaf);
        }
        case Rule::SmallDripleaf: {
            if (inTag(tag, belowBlock)) return true;
            // or in a water source (the cell above the block it stands on) on supports_vegetation
            const StateInfo& here = info(x, y, z);
            return here.has(kStateWater) && here.fluidLevel == 0 && inTag(vegetationTag_, belowBlock);
        }
        case Rule::Mangrove: {
            if (registry_->get(block, "hanging") == "true") {
                const std::size_t aboveBlock = static_cast<std::size_t>(info(x, y + 1, z).block);
                return inTag(hangingMangroveTag_, aboveBlock);
            }
            return inTag(tag, belowBlock);
        }
        case Rule::HangingWall: {
            // WallHangingSignBlock.canPlace: a wall on the side clockwise or counter-clockwise of its facing (canAttachTo): a sturdy face there, or
            // a wall hanging sign on the same axis. Clockwise of north is east, and so on round (Direction.getClockWise).
            const std::string_view facing = registry_->get(block, "facing");
            const int dx = facing == "east" ? 1 : facing == "west" ? -1 : 0;
            const int dz = facing == "south" ? 1 : facing == "north" ? -1 : 0;
            const bool alongX = dx != 0;
            const auto attachesTo = [&](int sx, int sz) {
                const Block beside = at(x + sx, y, z + sz);
                if (nameEnds(registry_->type(static_cast<int>(registry_->state(beside).block)).name, "_wall_hanging_sign")) {
                    const std::string_view besideFacing = registry_->get(beside, "facing");
                    return (besideFacing == "east" || besideFacing == "west") == alongX;
                }
                return isSupport(beside);
            };
            return attachesTo(-dz, dx) || attachesTo(dz, -dx);
        }
        case Rule::Speleothem: {
            // SpeleothemBlock.isValidSpeleothemPlacement: the block behind the tip (on the side it does not point to) is a solid face, or a dripstone
            // of the same block pointing the same way.
            const std::string_view way = registry_->get(block, "tip_direction");
            const Block behind = at(x, way == "down" ? y + 1 : y - 1, z);
            if (registry_->state(behind).block == registry_->state(block).block) return registry_->get(behind, "tip_direction") == way;
            return isSupport(behind);
        }
        case Rule::Floor:
        case Rule::Ceiling:
        case Rule::Behind:
        case Rule::Attached:
        case Rule::Hanging:
        case Rule::Cocoa: {
            const std::string_view facing = registry_->get(block, "facing");
            const int fx = facing == "east" ? 1 : facing == "west" ? -1 : 0, fz = facing == "south" ? 1 : facing == "north" ? -1 : 0;
            if (rule == Rule::Cocoa) {
                const std::string& log = registry_->type(at(x + fx, y, z + fz)).name;
                return log == "jungle_log" || log == "jungle_wood" || log == "stripped_jungle_log" || log == "stripped_jungle_wood";
            }
            const std::string_view face = registry_->get(block, "face");
            const bool below = rule == Rule::Floor || (rule == Rule::Attached && face == "floor") || (rule == Rule::Hanging && registry_->get(block, "hanging") != "true");
            const bool above = rule == Rule::Ceiling || (rule == Rule::Attached && face == "ceiling") || (rule == Rule::Hanging && !below);
            const StateInfo& on = below ? belowInfo : above ? info(x, y + 1, z) : info(x - fx, y, z - fz);
            return !on.has(kStateAir) && !(on.has(kStateLiquid));
        }
        case Rule::None: break;
    }
    return true;
}

Block BlockSupport::afterNeighborChange(Block block, int x, int y, int z, const Reader& at, const LightReader* light) const {
    if (registry_->isAir(block)) return block;
    const std::size_t index = static_cast<std::size_t>(registry_->state(block).block);
    if (partProperty_[index] != 0) {
        // The head and the foot of a bed stand beside each other, one block along the way the bed faces.
        const std::string_view facing = registry_->get(block, "facing");
        const int stepX = facing == "east" ? 1 : facing == "west" ? -1 : 0;
        const int stepZ = facing == "south" ? 1 : facing == "north" ? -1 : 0;
        const bool head = registry_->get(block, "part") == "head";
        const Block other = at(x + (head ? -stepX : stepX), y, z + (head ? -stepZ : stepZ));
        if (registry_->state(other).block != registry_->state(block).block || registry_->get(other, "part") == registry_->get(block, "part")) {
            return commonBlocks().air;
        }
        return canSurvive(block, x, y, z, at, light) ? block : commonBlocks().air;
    }
    if (halfProperty_[index] != 0) {
        // DoublePlantBlock.updateShape / DoorBlock.updateShape: each half needs the other one, of the same block; and the lower
        // half of a plant still needs its soil (VegetationBlock.updateShape).
        const bool lower = registry_->get(block, "half") == "lower";
        const Block other = at(x, y + (lower ? 1 : -1), z);
        // DoorBlock.updateShape: a door takes after its other half, whatever kind of door that has become (a wax or a stage of rust on one of them).
        if (nameEnds(registry_->type(block).name, "_door") && nameEnds(registry_->type(other).name, "_door") && registry_->get(other, "half") != registry_->get(block, "half")) {
            const Block same = registry_->with(other, "half", lower ? "lower" : "upper");
            return lower && !canSurvive(same, x, y, z, at, light) ? commonBlocks().air : same;
        }
        if (registry_->state(other).block != registry_->state(block).block || registry_->get(other, "half") == registry_->get(block, "half")) {
            return commonBlocks().air;
        }
        if (lower && rule_[index] != Rule::None && !canSurvive(block, x, y, z, at, light)) return commonBlocks().air;
        return block;
    }
    if (joins_[index] == Join::Bars || joins_[index] == Join::Fence) return connectedState(block, x, y, z, at);  // the arms follow what is beside them now
    if (joins_[index] == Join::Stairs) return stairsShaped(block, x, y, z, at);
    if (joins_[index] == Join::Wall) return wallShaped(block, x, y, z, at);
    // PointedDripstoneBlock.calculateDripstoneThickness: tip, frustum, middle and base along a spike; two tips that meet merge.
    // (A spike with nothing to hold it is left to BlockPhysics.)
    if (joins_[index] == Join::Dripstone) {
        const std::string_view way = registry_->get(block, "tip_direction");
        const int step = way == "down" ? -1 : 1;
        const Block front = at(x, y + step, z);
        const Block behind = at(x, y - step, z);
        const auto spike = [&](Block b) { return registry_->state(b).block == registry_->state(block).block; };
        if (!spike(behind) && !isSupport(behind)) return block;
        const char* thickness = "tip";
        if (spike(front) && registry_->get(front, "tip_direction") != way) {
            thickness = "tip_merge";
        } else if (spike(front)) {
            const std::string_view next = registry_->get(front, "thickness");
            if (next == "tip" || next == "tip_merge") thickness = "frustum";
            else thickness = spike(behind) && registry_->get(behind, "tip_direction") == way ? "middle" : "base";
        }
        return registry_->with(block, "thickness", thickness);
    }
    // GrowingPlantHeadBlock and GrowingPlantBodyBlock.updateShape: only the end of a kelp or hanging vine is its head.
    if (joins_[index] == Join::Growing) {
        std::string name = registry_->type(static_cast<int>(index)).name;
        // BigDripleafBlock.updateShape: a leaf with another put on top of it is a length of stem.
        if (name == "big_dripleaf") {
            const std::string& over = registry_->type(static_cast<int>(registry_->state(at(x, y + 1, z)).block)).name;
            if (over == "big_dripleaf" || over == "big_dripleaf_stem") {
                if (const auto stem = registry_->find("big_dripleaf_stem")) {
                    return registry_->with(registry_->with(*stem, "facing", registry_->get(block, "facing")), "waterlogged", registry_->get(block, "waterlogged"));
                }
            }
            return canSurvive(block, x, y, z, at, light) ? block : commonBlocks().air;
        }
        const bool body = name.ends_with("_plant");
        if (body) name.resize(name.size() - 6);
        const int way = name == "kelp" || name == "twisting_vines" ? 1 : -1;
        const std::string& next = registry_->type(static_cast<int>(registry_->state(at(x, y + way, z)).block)).name;
        const bool goesOn = next == name || next == name + "_plant";
        if (goesOn != body) {
            if (const auto other = registry_->find(goesOn ? name + "_plant" : name)) {
                Block turned = *other;
                if (!registry_->get(block, "berries").empty()) turned = registry_->with(turned, "berries", registry_->get(block, "berries"));
                block = turned;
            }
        }
        const std::size_t now = static_cast<std::size_t>(registry_->state(block).block);
        return rule_[now] != Rule::None && !canSurvive(block, x, y, z, at, light) ? commonBlocks().air : block;
    }
    // VineBlock and MultifaceBlock.updateShape: a face with nothing behind it goes (a vine's side may hang from the same side of the vine
    // above), and with no face left so does the block.
    if (joins_[index] == Join::Clinging) {
        static constexpr struct {
            const char* name;
            int dx, dy, dz;
        } kFaces[6] = {{"east", 1, 0, 0}, {"west", -1, 0, 0}, {"up", 0, 1, 0}, {"down", 0, -1, 0}, {"south", 0, 0, 1}, {"north", 0, 0, -1}};
        const bool vine = registry_->type(static_cast<int>(index)).name == "vine";
        Block out = block;
        bool any = false;
        for (const auto& face : kFaces) {
            if (registry_->get(block, face.name) != "true") continue;
            bool held = isSupport(at(x + face.dx, y + face.dy, z + face.dz));
            if (!held && vine && face.dy == 0) {
                const Block above = at(x, y + 1, z);
                held = registry_->state(above).block == registry_->state(block).block && registry_->get(above, face.name) == "true";
            }
            if (held) any = true;
            else out = registry_->with(out, face.name, "false");
        }
        return any ? out : commonBlocks().air;
    }
    // BubbleColumnBlock.updateColumn: a source of water over soul sand or magma (or over a column) bubbles, and stops when that goes.
    if (joins_[index] == Join::Water) {
        const Block under = at(x, y - 1, z);
        const std::string& below = registry_->type(static_cast<int>(registry_->state(under).block)).name;
        const bool column = registry_->type(static_cast<int>(index)).name == "bubble_column";
        if (!column && registry_->state(block).fluidLevel != 0) return block;
        if (below == "soul_sand" || below == "magma_block" || below == "bubble_column") {
            const auto bubbles = registry_->find("bubble_column");
            if (!bubbles) return block;
            const bool down = below == "magma_block" || (below == "bubble_column" && registry_->get(under, "drag") == "true");
            return registry_->with(*bubbles, "drag", down ? "true" : "false");
        }
        if (!column) return block;
        const auto water = registry_->find("water");
        return water ? *water : block;
    }
    // Scaffolding changes on its own tick (BlockPhysics::updateScaffolding), which drops it or lets it fall.
    if (joins_[index] == Join::Scaffolding) return block;
    // CampfireBlock.updateShape: on a bale of hay it is a signal fire.
    if (joins_[index] == Join::Campfire) {
        return registry_->with(block, "signal_fire", registry_->type(static_cast<int>(registry_->state(at(x, y - 1, z)).block)).name == "hay_block" ? "true" : "false");
    }
    // BellBlock.updateShape: it falls with what holds it, and a wall bell with walls both ways hangs between them.
    if (joins_[index] == Join::Bell) {
        const std::string_view attachment = registry_->get(block, "attachment");
        if (attachment == "floor") return isSupport(at(x, y - 1, z)) ? block : commonBlocks().air;
        if (attachment == "ceiling") return isSupport(at(x, y + 1, z)) ? block : commonBlocks().air;
        const std::string_view facing = registry_->get(block, "facing");
        const int dx = facing == "east" ? 1 : facing == "west" ? -1 : 0, dz = facing == "south" ? 1 : facing == "north" ? -1 : 0;
        const bool ahead = isSupport(at(x + dx, y, z + dz)), behind = isSupport(at(x - dx, y, z - dz));
        if (ahead && behind) return registry_->with(block, "attachment", "double_wall");
        if (ahead) return registry_->with(block, "attachment", "single_wall");
        if (!behind) return commonBlocks().air;
        const char* turned = facing == "east" ? "west" : facing == "west" ? "east" : facing == "south" ? "north" : "south";
        return registry_->with(registry_->with(block, "attachment", "single_wall"), "facing", turned);
    }
    // SnowyBlock.updateShape: the sides of grass, podzol and mycelium turn white under snow.
    if (joins_[index] == Join::Snowy) {
        const std::string& over = registry_->type(static_cast<int>(registry_->state(at(x, y + 1, z)).block)).name;
        return registry_->with(block, "snowy", over == "snow" || over == "snow_block" || over == "powder_snow" ? "true" : "false");
    }
    // FenceGateBlock.updateShape: a gate between walls sits three sixteenths lower.
    if (joins_[index] == Join::Gate) {
        const std::string_view facing = registry_->get(block, "facing");
        const bool alongZ = facing == "north" || facing == "south";
        const auto isWall = [&](int bx, int bz) {
            const std::size_t o = static_cast<std::size_t>(registry_->state(at(bx, y, bz)).block);
            return o < joins_.size() && joins_[o] == Join::Wall;
        };
        const bool inWall = alongZ ? isWall(x - 1, z) || isWall(x + 1, z) : isWall(x, z - 1) || isWall(x, z + 1);
        return registry_->with(block, "in_wall", inWall ? "true" : "false");
    }
    if (snowLayer_[index] != 0) {
        // SnowLayerBlock.canSurvive: the cell below must not be in cannot_support_snow_layer, and must be in support_override_snow_layer, have a
        // full collision face on top (a full block), or be a snow layer at its full eight layers. Removing the block under a snow layer drops the layer.
        const Block below = at(x, y - 1, z);
        const std::size_t b = static_cast<std::size_t>(registry_->state(below).block);
        const auto inSnowTag = [&](std::int16_t tag) { return tag >= 0 && static_cast<std::size_t>(tag) < tags_.size() && b < tags_[static_cast<std::size_t>(tag)].size() && tags_[static_cast<std::size_t>(tag)][b] != 0; };
        const bool cannot = inSnowTag(cannotSupportSnowTag_);
        const bool override = inSnowTag(supportOverrideSnowTag_);
        const bool same = b == index;
        int layers = 0;
        if (same) {
            const std::string_view written = registry_->get(below, "layers");
            char buffer[16] = {};
            const std::size_t len = std::min<std::size_t>(written.size(), sizeof(buffer) - 1);
            for (std::size_t i = 0; i < len; ++i) buffer[i] = written[i];
            layers = len == 0 ? 0 : std::atoi(buffer);
        }
        const bool fullBelow = registry_->state(below).has(kStateFullCollision);
        if (cannot || !(override || fullBelow || (same && layers == 8))) return commonBlocks().air;
        return block;
    }
    if ((rule_[index] != Rule::None || torchKind_[index] != 0) && !canSurvive(block, x, y, z, at, light)) return commonBlocks().air;
    return block;
}

bool BlockSupport::isTorch(Block block) const { return torchKind_[static_cast<std::size_t>(registry_->state(block).block)] != 0; }

// A full block holds a torch, the other half of a bed and anything hanging under it; a mod block says whether it does (a leaf-like block does not, even
// though it is drawn as a cube). A block of the game's is asked exactly what it was asked before: its full collision box.
bool BlockSupport::isSupport(Block block) const {
    const std::size_t index = static_cast<std::size_t>(registry_->state(block).block);
    if (behaviours_) {
        if (const ModBlockBehaviour* mod = behaviours_->modBlock(static_cast<int>(index)); mod != nullptr) return mod->supportsAttachments;
    }
    return registry_->state(block).has(kStateFullCollision);
}

bool BlockSupport::reaches(Join self, Block selfBlock, Block other, int dx, int dz) const {
    const std::size_t o = static_cast<std::size_t>(registry_->state(other).block);
    const Join theirs = o < joins_.size() ? joins_[o] : Join::None;
    const std::string& name = registry_->type(static_cast<int>(o)).name;
    // FenceBlock.isSameFence: wooden fences join wooden ones, nether brick joins only its own.
    if (self == Join::Fence && theirs == Join::Fence) {
        return (registry_->type(selfBlock).name == "nether_brick_fence") == (name == "nether_brick_fence");
    }
    // IronBarsBlock.attachsTo takes a wall too, and WallBlock.connectsTo takes walls and bars.
    if ((self == Join::Bars || self == Join::Wall) && (theirs == Join::Bars || theirs == Join::Wall)) return true;
    // Block.isExceptionForConnection: these are solid but nothing reaches for them.
    // FenceGateBlock.connectsToDirection: a fence meets a gate's end posts, which lie across the way the gate faces.
    if (theirs == Join::Gate) {
        const std::string_view facing = registry_->get(other, "facing");
        const bool gateAlongZ = facing == "north" || facing == "south";
        return (self == Join::Fence || self == Join::Wall) && (dx != 0 ? gateAlongZ : dz != 0 && !gateAlongZ);
    }
    if (nameEnds(name, "_leaves") || nameEnds(name, "shulker_box") || name == "barrier" || name == "melon" || name == "pumpkin" || name == "carved_pumpkin" ||
        name == "jack_o_lantern") {
        return false;
    }
    return isSupport(other);
}

Block BlockSupport::wallShaped(Block block, int x, int y, int z, const Reader& at) const {
    static constexpr const char* kName[4] = {"north", "east", "south", "west"};
    static constexpr int kStepX[4] = {0, 1, 0, -1};
    static constexpr int kStepZ[4] = {-1, 0, 1, 0};
    const Block above = at(x, y + 1, z);
    const std::size_t a = static_cast<std::size_t>(registry_->state(above).block);
    const Join top = a < joins_.size() ? joins_[a] : Join::None;
    const bool covered = registry_->state(above).has(kStateFullCollision);
    Block out = block;
    bool joined[4] = {};
    bool tall[4] = {};
    for (int i = 0; i < 4; ++i) {
        joined[i] = reaches(Join::Wall, block, at(x + kStepX[i], y, z + kStepZ[i]), kStepX[i], kStepZ[i]);
        // A side is tall where what stands above covers it: a full block, or a wall or a pane reaching the same way.
        bool over = covered;
        if (top == Join::Wall) over = over || registry_->get(above, kName[i]) != "none";
        if (top == Join::Bars) over = over || registry_->get(above, kName[i]) == "true";
        tall[i] = joined[i] && over;
        out = registry_->with(out, kName[i], !joined[i] ? "none" : tall[i] ? "tall" : "low");
    }
    // WallBlock.shouldRaisePost: a straight run has no post, unless something above wants one under it.
    bool post = true;
    const bool none = !joined[0] && !joined[1] && !joined[2] && !joined[3];
    const bool straight = joined[0] == joined[2] && joined[1] == joined[3] && !none;
    if (top == Join::Wall && registry_->get(above, "up") == "true") {
        post = true;
    } else if (straight) {
        const std::string& over = registry_->type(static_cast<int>(a)).name;
        const bool wants = over.find("torch") != std::string::npos || nameEnds(over, "_sign") || nameEnds(over, "_banner") || nameEnds(over, "_pressure_plate");
        post = !((tall[0] && tall[2]) || (tall[1] && tall[3])) && (wants || covered);
    }
    return registry_->with(out, "up", post ? "true" : "false");
}

Block BlockSupport::scaffoldingShaped(Block block, int x, int y, int z, const Reader& at) const {
    static constexpr int kSides[4][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}};
    const auto isScaffolding = [&](Block b) { return registry_->state(b).block == registry_->state(block).block; };
    const auto distanceOf = [&](Block b) { return std::atoi(std::string(registry_->get(b, "distance")).c_str()); };
    const Block below = at(x, y - 1, z);
    int distance = 7;
    if (isScaffolding(below)) distance = distanceOf(below);
    else if (isSupport(below)) distance = 0;
    for (const auto& side : kSides) {
        const Block beside = at(x + side[0], y, z + side[1]);
        if (isScaffolding(beside)) distance = std::min(distance, distanceOf(beside) + 1);
    }
    const Block out = registry_->with(block, "distance", std::to_string(std::min(distance, 7)));
    return registry_->with(out, "bottom", distance > 0 && !isScaffolding(below) ? "true" : "false");
}

Block BlockSupport::stairsShaped(Block block, int x, int y, int z, const Reader& at) const {
    // The four horizontal ways, clockwise: north, east, south, west.
    static constexpr const char* kName[4] = {"north", "east", "south", "west"};
    static constexpr int kStepX[4] = {0, 1, 0, -1};
    static constexpr int kStepZ[4] = {-1, 0, 1, 0};
    const auto wayOf = [&](Block b) {
        const std::string_view facing = registry_->get(b, "facing");
        for (int i = 0; i < 4; ++i) {
            if (facing == kName[i]) return i;
        }
        return 0;
    };
    const auto isStairs = [&](Block b) {
        const std::size_t i = static_cast<std::size_t>(registry_->state(b).block);
        return i < joins_.size() && joins_[i] == Join::Stairs;
    };
    const int facing = wayOf(block);
    const std::string_view half = registry_->get(block, "half");
    const auto sameHalf = [&](Block b) { return isStairs(b) && registry_->get(b, "half") == half; };
    // canTakeShape: not when the block on that side is a stair of the very same turn, which already makes the straight run.
    const auto canTake = [&](int side) {
        const Block other = at(x + kStepX[side], y, z + kStepZ[side]);
        return !sameHalf(other) || wayOf(other) != facing;
    };
    const int left = (facing + 3) % 4;
    const Block behind = at(x + kStepX[facing], y, z + kStepZ[facing]);
    if (sameHalf(behind)) {
        const int turn = wayOf(behind);
        if (turn % 2 != facing % 2 && canTake((turn + 2) % 4)) return registry_->with(block, "shape", turn == left ? "outer_left" : "outer_right");
    }
    const Block front = at(x - kStepX[facing], y, z - kStepZ[facing]);
    if (sameHalf(front)) {
        const int turn = wayOf(front);
        if (turn % 2 != facing % 2 && canTake(turn)) return registry_->with(block, "shape", turn == left ? "inner_left" : "inner_right");
    }
    return registry_->with(block, "shape", "straight");
}

// A bar reaches for the block beside it when that is another bar or has a solid face there, so a run of them draws joined and a bar
// put against stone meets it; nothing beside it leaves that side open. (Walls are in the same family in the game; Falcon follows the
// bars, whose model is exactly these four sides.)
Block BlockSupport::connectedState(Block block, int x, int y, int z, const Reader& at) const {
    const std::size_t index = static_cast<std::size_t>(registry_->state(block).block);
    if (index >= joins_.size() || (joins_[index] != Join::Bars && joins_[index] != Join::Fence)) return block;
    static constexpr struct {
        const char* name;
        int dx, dz;
    } kSides[4] = {{"north", 0, -1}, {"south", 0, 1}, {"east", 1, 0}, {"west", -1, 0}};
    Block out = block;
    for (const auto& side : kSides) {
        const bool joined = reaches(joins_[index], block, at(x + side.dx, y, z + side.dz), side.dx, side.dz);
        out = registry_->with(out, side.name, joined ? "true" : "false");
    }
    return out;
}

}  // namespace falcon
