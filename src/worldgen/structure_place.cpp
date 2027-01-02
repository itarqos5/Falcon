#include "falcon/worldgen/data_ids.hpp"
#include "falcon/worldgen/structure_place.hpp"

#include "falcon/util/log.hpp"
#include "falcon/world/block_tags.hpp"
#include "falcon/worldgen/java_random.hpp"

#include <filesystem>
#include <fstream>
#include <mutex>
#include <unordered_map>

namespace falcon::worldgen {
namespace {

namespace fs = std::filesystem;

std::string withoutNamespace(const std::string& id) { return id.rfind("minecraft:", 0) == 0 ? id.substr(10) : id; }

std::mutex& libraryMutex() {
    static std::mutex mutex;
    return mutex;
}

std::unordered_map<std::string, std::unique_ptr<TemplateLibrary>>& libraryMap() {
    static std::unordered_map<std::string, std::unique_ptr<TemplateLibrary>> map;
    return map;
}

std::mutex& cacheMutex() {
    static std::mutex mutex;
    return mutex;
}

std::unordered_map<std::string, std::shared_ptr<const StructureTemplate>>& fileCache() {
    static std::unordered_map<std::string, std::shared_ptr<const StructureTemplate>> cache;
    return cache;
}

}  // namespace

std::shared_ptr<const StructureTemplate> TemplateLibrary::get(const std::string& id) const {
    const std::string key = dataRoot_ + '\n' + withoutNamespace(id);
    {
        std::lock_guard<std::mutex> lock(cacheMutex());
        const auto it = fileCache().find(key);
        if (it != fileCache().end()) return it->second;
    }
    auto read = StructureTemplate::readFile(dataRoot_, "structure/" + withoutNamespace(id) + ".nbt");
    std::shared_ptr<const StructureTemplate> templ;
    if (read && !read->empty()) templ = std::make_shared<const StructureTemplate>(std::move(*read));
    std::lock_guard<std::mutex> lock(cacheMutex());
    fileCache().emplace(key, templ);
    return templ;
}

TemplateLibrary& templateLibrary(const std::string& dataRoot) {
    std::lock_guard<std::mutex> lock(libraryMutex());
    std::unique_ptr<TemplateLibrary>& slot = libraryMap()[dataRoot];
    if (!slot) slot = std::make_unique<TemplateLibrary>(dataRoot);
    return *slot;
}

// ---- processors -------------------------------------------------------------------------------------------------------------

namespace {

TemplateProcessors::Step readProcessor(const nlohmann::json& processor, const BlockRegistry& registry) {
    TemplateProcessors::Step step;
    const std::string type = withoutNamespace(processor.value("processor_type", std::string{}));
    if (type == "block_rot") {
        step.kind = TemplateProcessors::Step::Kind::BlockRot;
        step.integrity = processor.value("integrity", 1.0f);
        return step;
    }
    if (type == "protected_blocks") {
        step.kind = TemplateProcessors::Step::Kind::ProtectedBlocks;
        step.protectedTag = processor.value("value", std::string{});
        return step;
    }
    if (type == "capped") {
        const auto delegate = processor.find("delegate");
        if (delegate != processor.end()) step = readProcessor(*delegate, registry);
        step.kind = TemplateProcessors::Step::Kind::Capped;
        const auto limit = processor.find("limit");
        step.limit = limit != processor.end() && limit->is_number() ? limit->get<int>() : 0;
        return step;
    }
    step.kind = TemplateProcessors::Step::Kind::RuleList;
    if (type != "rule") {
        static std::mutex notedMutex;
        static std::unordered_map<std::string, bool> noted;
        bool first = false;
        {
            std::lock_guard<std::mutex> lock(notedMutex);
            first = noted.emplace(type, true).second;
        }
        if (first) falcon::log::line("structure templates: the %s processor is not ported\n", type.c_str());
        return step;
    }
    for (const nlohmann::json& ruleJson : processor.value("rules", nlohmann::json::array())) {
        TemplateProcessors::Rule rule;
        const nlohmann::json predicate = ruleJson.value("input_predicate", nlohmann::json::object());
        const std::string predicateType = withoutNamespace(predicate.value("predicate_type", std::string{}));
        if (predicateType == "block_match") {
            rule.input = TemplateProcessors::Rule::Input::BlockMatch;
            rule.inputBlock = withoutNamespace(predicate.value("block", std::string{}));
        } else if (predicateType == "random_block_match") {
            rule.input = TemplateProcessors::Rule::Input::RandomBlockMatch;
            rule.inputBlock = withoutNamespace(predicate.value("block", std::string{}));
            rule.probability = predicate.value("probability", 1.0f);
        } else if (predicateType == "tag_match" && withoutNamespace(predicate.value("tag", std::string{})) == "trail_ruins_replaceable") {
            rule.input = TemplateProcessors::Rule::Input::BlockMatch;  // (the tag's one block)
            rule.inputBlock = "gravel";
        } else if (predicateType != "always_true") {
            continue;  // (a predicate this port does not know: the rule never matches)
        }
        const nlohmann::json locationPredicate = ruleJson.value("location_predicate", nlohmann::json::object());
        const std::string locationType = withoutNamespace(locationPredicate.value("predicate_type", std::string{}));
        if (locationType == "block_match") {
            rule.locationBlock = withoutNamespace(locationPredicate.value("block", std::string{}));
        } else if (locationType != "always_true") {
            continue;
        }
        if (!ruleJson.contains("output_state")) continue;
        const nlohmann::json& output = ruleJson["output_state"];
        // (the data writes a plain id or {id, properties}; the second form is turned into the state string the registry speaks)
        if (output.is_object()) {
            std::string text = output.value("id", std::string{});
            const auto properties = output.find("properties");
            if (properties != output.end() && properties->is_object()) {
                text += '[';
                bool first = true;
                for (const auto& [key, value] : properties->items()) {
                    if (!first) text += ',';
                    first = false;
                    text += key + "=" + (value.is_string() ? value.get<std::string>() : value.dump());
                }
                text += ']';
            }
            rule.output = registry.parse(text).value_or(Block::Air);
        } else {
            rule.output = registry.parse(output.get<std::string>()).value_or(Block::Air);
        }
        if (const auto modifier = ruleJson.find("block_entity_modifier"); modifier != ruleJson.end() && modifier->is_object() && withoutNamespace(modifier->value("type", std::string{})) == "append_loot") {
            rule.appendLoot = withoutNamespace(modifier->value("loot_table", std::string{}));
        }
        step.rules.push_back(std::move(rule));
    }
    return step;
}

TemplateProcessors readProcessorList(const nlohmann::json& list, const BlockRegistry& registry) {
    TemplateProcessors out;
    std::vector<nlohmann::json> entries;
    if (list.is_array()) {
        entries.assign(list.begin(), list.end());
    } else if (list.is_object()) {
        entries = list.value("processors", nlohmann::json::array()).get<std::vector<nlohmann::json>>();
    }
    for (const nlohmann::json& processor : entries) out.steps.push_back(readProcessor(processor, registry));
    return out;
}

}  // namespace

TemplateProcessors readProcessorListNamed(const std::string& dataRoot, const std::string& name, const BlockRegistry& registry) {
    TemplateProcessors out;
    const fs::path path = dataFile(fs::path(dataRoot) / "data", "worldgen/processor_list", name);
    std::ifstream in(path, std::ios::binary);
    if (!in) return out;
    nlohmann::json doc = nlohmann::json::parse(in, nullptr, false, true);
    if (doc.is_discarded() || !doc.is_object()) return out;
    return readProcessorList(doc, registry);
}

TemplateProcessors readProcessors(const std::string& dataRoot, const nlohmann::json& field, const BlockRegistry& registry) {
    if (field.is_string()) return readProcessorListNamed(dataRoot, field.get<std::string>(), registry);
    return readProcessorList(field, registry);
}

// ---- placing ------------------------------------------------------------------------------------------------------------------

std::array<int, 3> rotateAboutCorner(int x, int y, int z, int rotation) {
    switch (rotation & 3) {
        case 1: return {-z, y, x};   // CLOCKWISE_90
        case 2: return {-x, y, -z};  // CLOCKWISE_180
        case 3: return {z, y, -x};   // COUNTERCLOCKWISE_90
        default: return {x, y, z};
    }
}

std::array<int, 3> zeroPositionOffset(const std::array<int, 3>& size, int rotation) {
    switch (rotation & 3) {
        case 1: return {size[2], 0, 0};
        case 2: return {size[0] - 1, 0, size[2] - 1};
        case 3: return {0, 0, size[0] - 1};
        default: return {0, 0, 0};
    }
}

std::int64_t positionSeed(int x, int y, int z) {
    std::int64_t seed = static_cast<std::int64_t>(static_cast<std::int32_t>(x * 3129871)) ^ (static_cast<std::int64_t>(z) * 116129781LL) ^ static_cast<std::int64_t>(y);
    seed = seed * seed * 42317861LL + seed * 11LL;
    return seed >> 16;
}

// Mirror.FRONT_BACK, which is the mirror the game's structures use: it flips the x axis, so a state's east and west swap and
// a stair's handedness turns over (Mirror.getRotation is a half turn for the blocks that face along that axis).
Block mirrorBlockState(const BlockRegistry& registry, Block state, bool leftRight) {
    Block out = state;
    if (const std::string_view hinge = registry.get(out, "hinge"); !hinge.empty()) out = registry.with(out, "hinge", hinge == "left" ? "right" : "left");
    if (leftRight) {  // north and south change places; a stair's shape turns with it only when it faces into the mirror
        if (const std::string_view facing = registry.get(out, "facing"); facing == "north" || facing == "south") {
            out = registry.with(out, "facing", facing == "north" ? "south" : "north");
            const std::string_view shape = registry.get(out, "shape");
            if (shape == "inner_left") out = registry.with(out, "shape", "inner_right");
            else if (shape == "inner_right") out = registry.with(out, "shape", "inner_left");
            else if (shape == "outer_left") out = registry.with(out, "shape", "outer_right");
            else if (shape == "outer_right") out = registry.with(out, "shape", "outer_left");
        }
        const std::string north(registry.get(out, "north")), south(registry.get(out, "south"));
        if (!north.empty() && !south.empty()) {
            out = registry.with(out, "north", south);
            out = registry.with(out, "south", north);
        }
        return out;
    }
    if (const std::string_view facing = registry.get(out, "facing"); facing == "east" || facing == "west") {
        out = registry.with(out, "facing", facing == "east" ? "west" : "east");
    }
    if (const std::string_view shape = registry.get(out, "shape"); !shape.empty()) {
        if (shape == "inner_left") out = registry.with(out, "shape", "inner_right");
        else if (shape == "inner_right") out = registry.with(out, "shape", "inner_left");
        else if (shape == "outer_left") out = registry.with(out, "shape", "outer_right");
        else if (shape == "outer_right") out = registry.with(out, "shape", "outer_left");
    }
    // The four-way blocks (iron bars, walls, fences): the east and west connections swap.
    const std::string_view east = registry.get(out, "east"), west = registry.get(out, "west");
    if (!east.empty() && !west.empty()) {
        out = registry.with(out, "east", std::string(west));
        out = registry.with(out, "west", std::string(east));
    }
    return out;
}

namespace {
bool endsWith(const std::string& name, std::string_view end) { return name.size() >= end.size() && name.compare(name.size() - end.size(), end.size(), end) == 0; }

// Block.withPropertiesOf, for the properties a stair, slab or wall carries.
Block withPropertiesOf(const BlockRegistry& registry, const std::string& name, Block from) {
    Block made = registry.parse(name).value_or(Block::Air);
    if (made == Block::Air) return from;
    for (const char* key : {"facing", "half", "shape", "type", "north", "east", "south", "west", "up", "waterlogged"}) {
        const std::string value(registry.get(from, key));
        if (!value.empty()) made = registry.with(made, key, value);
    }
    return made;
}

// BlockAgeProcessor: stone bricks crack, moss over or wear to stairs; stairs, slabs and walls moss over or wear away; obsidian weeps.
Block aged(const BlockRegistry& registry, Block state, float mossiness, JavaRandom& random) {
    const std::string name = registry.type(state).name;
    const auto block = [&](const char* id) { return registry.parse(id).value_or(state); };
    const auto facingStairs = [&](const char* id) {  // getRandomFacingStairs: Direction.Plane.HORIZONTAL, then Half.values
        static constexpr const char* kFacings[4] = {"north", "east", "south", "west"};
        const char* facing = kFacings[random.nextInt(4)];
        const char* half = random.nextInt(2) == 0 ? "top" : "bottom";
        return registry.with(registry.with(block(id), "facing", facing), "half", half);
    };
    const auto pick = [&](const std::array<Block, 2>& plain, const std::array<Block, 2>& mossy) {
        const bool moss = random.nextFloat() < mossiness;
        return (moss ? mossy : plain)[static_cast<std::size_t>(random.nextInt(2))];
    };
    if (name == "stone_bricks" || name == "stone" || name == "chiseled_stone_bricks") {
        if (random.nextFloat() >= 0.5f) return state;
        const std::array<Block, 2> plain{block("cracked_stone_bricks"), facingStairs("stone_brick_stairs")};
        const std::array<Block, 2> mossy{block("mossy_stone_bricks"), facingStairs("mossy_stone_brick_stairs")};
        return pick(plain, mossy);
    }
    if (endsWith(name, "_stairs")) {
        if (random.nextFloat() >= 0.5f) return state;
        return pick({block("stone_slab"), block("stone_brick_slab")}, {withPropertiesOf(registry, "mossy_stone_brick_stairs", state), block("mossy_stone_brick_slab")});
    }
    if (endsWith(name, "_slab")) return random.nextFloat() < mossiness ? withPropertiesOf(registry, "mossy_stone_brick_slab", state) : state;
    if (endsWith(name, "_wall")) return random.nextFloat() < mossiness ? withPropertiesOf(registry, "mossy_stone_brick_wall", state) : state;
    if (name == "obsidian") return random.nextFloat() < 0.15f ? block("crying_obsidian") : state;
    return state;
}

// BlackstoneReplaceProcessor: a Nether portal's masonry is blackstone.
Block blackstoned(const BlockRegistry& registry, Block state) {
    static const std::pair<const char*, const char*> kReplaced[] = {
        {"cobblestone", "blackstone"}, {"mossy_cobblestone", "blackstone"}, {"stone", "polished_blackstone"}, {"stone_bricks", "polished_blackstone_bricks"},
        {"mossy_stone_bricks", "polished_blackstone_bricks"}, {"cobblestone_stairs", "blackstone_stairs"}, {"mossy_cobblestone_stairs", "blackstone_stairs"},
        {"stone_stairs", "polished_blackstone_stairs"}, {"stone_brick_stairs", "polished_blackstone_brick_stairs"}, {"mossy_stone_brick_stairs", "polished_blackstone_brick_stairs"},
        {"cobblestone_slab", "blackstone_slab"}, {"mossy_cobblestone_slab", "blackstone_slab"}, {"smooth_stone_slab", "polished_blackstone_slab"},
        {"stone_slab", "polished_blackstone_slab"}, {"stone_brick_slab", "polished_blackstone_brick_slab"}, {"mossy_stone_brick_slab", "polished_blackstone_brick_slab"},
        {"stone_brick_wall", "polished_blackstone_brick_wall"}, {"mossy_stone_brick_wall", "polished_blackstone_brick_wall"}, {"cobblestone_wall", "blackstone_wall"},
        {"mossy_cobblestone_wall", "blackstone_wall"}, {"chiseled_stone_bricks", "chiseled_polished_blackstone"}, {"cracked_stone_bricks", "cracked_polished_blackstone_bricks"},
        {"iron_bars", "iron_chain"}};
    const std::string name = registry.type(state).name;
    for (const auto& [from, to] : kReplaced) {
        if (name == from) return withPropertiesOf(registry, to, state);
    }
    return state;
}

NbtTag lootTag(const std::string& table) {
    NbtTag tag = NbtTag::compound();
    tag.put("LootTable", NbtTag::ofString(table));
    return tag;
}
}  // namespace

std::string bannerEntry(const NbtTag& blockEntity) {
    const NbtTag* patterns = blockEntity.get("patterns");
    if (patterns == nullptr || patterns->items.empty()) return {};
    std::string layers;
    for (const NbtTag& layer : patterns->items) {
        layers += (layers.empty() ? "" : ",") + std::string("{pattern:\"") + layer.getString("pattern") + "\",color:\"" + layer.getString("color") + "\"}";
    }
    // (an outpost's banner carries the ominous name in its components, which the dropped item keeps: the loot table's copy_components)
    std::string named;
    if (const NbtTag* components = blockEntity.get("components")) {
        if (const NbtTag* name = components->get("minecraft:item_name"); name != nullptr && name->getString("translate") == "block.minecraft.ominous_banner") {
            named = ",minecraft:item_name:{translate:\"block.minecraft.ominous_banner\"},minecraft:rarity:\"uncommon\"";
        }
    }
    return "banner:{minecraft:banner_patterns:[" + layers + "]" + named + "}";
}

PlacementStats placeTemplate(const StructureTemplate& templ, const TemplateProcessors& processors, const BlockRegistry& registry, const BlockTags* tags, int zeroX,
                             int zeroY, int zeroZ, int rotation, const PlacementTarget& target, int mirror, int palette) {
    PlacementStats stats;
    const int quarter = rotation & 3;
    bool capped = false;
    for (const TemplateProcessors::Step& step : processors.steps) capped = capped || step.kind == TemplateProcessors::Step::Kind::Capped;
    struct Written {
        int x, y, z;
        Block state;  // before the turn, as the processors see it
    };
    std::vector<Written> written;
    // StructurePlaceSettings.getRandomPalette: a template with several palettes (a shipwreck's eight woods) places the one the
    // caller drew for this piece.
    const std::vector<std::string>& states = templ.allPalettes.size() > 1 ? templ.allPalettes[static_cast<std::size_t>(palette) % templ.allPalettes.size()] : templ.palette;
    for (const StructureTemplate::Block& block : templ.blocks) {
        // StructureTemplate.transform mirrors the position before it turns it (Mirror.FRONT_BACK: x = -x).
        const int bx = mirror == 2 ? -block.x : block.x;
        const int bz = mirror == 1 ? -block.z : block.z;
        const std::array<int, 3> local = rotateAboutCorner(bx, block.y, bz, quarter);
        const int x = zeroX + local[0], y = zeroY + local[1], z = zeroZ + local[2];
        const std::string& paletteText = states[block.palette];
        // BlockIgnoreProcessor.STRUCTURE_BLOCK: a structure block is never placed.
        if (paletteText.rfind("minecraft:structure_block", 0) == 0) continue;
        Block state = registry.parse(paletteText).value_or(Block::Air);
        if (paletteText.rfind("minecraft:jigsaw", 0) == 0) {
            // (a final_state of structure_void places nothing: JigsawReplacementProcessor returns no block)
            // JigsawReplacementProcessor: the connector is replaced by its block entity's final_state (air when the file
            // does not write one), and the element's own processors then run on that state.
            state = Block::Air;
            if (block.tag >= 0) {
                const std::string finalState = templ.tags[static_cast<std::size_t>(block.tag)].getString("final_state");
                if (finalState == "minecraft:structure_void") continue;
                if (!finalState.empty() && finalState != "minecraft:air") state = registry.parse(finalState).value_or(Block::Air);
            }
        }
        bool dropped = false;
        const std::string* appended = nullptr;  // the loot table a rule gave the block (RuleBlockEntityModifier)
        JavaRandom positionDice;  // (made when a rule first needs it: RuleProcessor's RandomSource.create(Mth.getSeed(pos)))
        bool haveDice = false;
        for (const TemplateProcessors::Step& step : processors.steps) {
            if (step.kind == TemplateProcessors::Step::Kind::BlockRot) {
                // BlockRotProcessor draws from settings.getRandom(pos): the feature's own stream when one was set (the
                // fossil sets it), else a random seeded with the block's position (every structure piece).
                const float roll = target.nextFloat ? target.nextFloat() : JavaRandom(positionSeed(x, y, z)).nextFloat();
                if (roll > step.integrity) dropped = true;
            } else if (step.kind == TemplateProcessors::Step::Kind::ProtectedBlocks) {
                if (tags != nullptr && target.existing && !step.protectedTag.empty()) {
                    const Block existing = target.existing(x, y, z);
                    if (tags->contains(step.protectedTag, registry.state(existing).block)) dropped = true;
                }
            } else if (step.kind == TemplateProcessors::Step::Kind::BlockAge) {
                JavaRandom random(positionSeed(x, y, z));
                state = aged(registry, state, step.mossiness, random);
            } else if (step.kind == TemplateProcessors::Step::Kind::Blackstone) {
                state = blackstoned(registry, state);
            } else if (step.kind == TemplateProcessors::Step::Kind::RuleList) {
                if (step.rules.empty()) continue;
                if (!haveDice) {
                    positionDice = JavaRandom(positionSeed(x, y, z));
                    haveDice = true;
                }
                const std::string stateName = registry.type(state).name;
                for (const TemplateProcessors::Rule& rule : step.rules) {
                    // ProcessorRule.test: the input predicate first (a random_block_match draws only when the block
                    // matches), then the location predicate -- both share the block's random.
                    if (rule.input != TemplateProcessors::Rule::Input::Any && rule.inputBlock != stateName) continue;
                    if (rule.input == TemplateProcessors::Rule::Input::RandomBlockMatch && !(positionDice.nextFloat() < rule.probability)) continue;
                    if (!rule.locationBlock.empty() && target.existing && rule.locationBlock != registry.type(target.existing(x, y, z)).name) continue;
                    state = rule.output;
                    if (!rule.appendLoot.empty()) appended = &rule.appendLoot;
                    break;
                }
            }
            if (dropped) break;
        }
        if (dropped || (processors.ignoreAir && state == Block::Air)) continue;
        if (capped) written.push_back({x, y, z, state});
        // StructurePlaceSettings' processors run on the template's own state; the world state written is the mirrored and
        // turned one (Mirror then Rotation, as the game orders them).
        if (mirror != 0) state = mirrorBlockState(registry, state, mirror == 1);
        const Block placedState = rotateBlockState(registry, state, quarter);
        target.set(x, y, z, placedState);
        if (appended != nullptr && target.setBlockEntity) target.setBlockEntity(x, y, z, lootTag(*appended));
        // A block entity's NBT travels with the block it was written on; a jigsaw connector's NBT belongs to the connector.
        if (block.tag >= 0 && target.setBlockEntity && paletteText.rfind("minecraft:jigsaw", 0) != 0 && !registry.isAir(placedState)) {
            target.setBlockEntity(x, y, z, templ.tags[static_cast<std::size_t>(block.tag)]);
        }
        ++stats.placed;
        if (stats.maxX < stats.minX) {
            stats.minX = stats.maxX = x;
            stats.minY = stats.maxY = y;
            stats.minZ = stats.maxZ = z;
        } else {
            stats.minX = std::min(stats.minX, x);
            stats.minY = std::min(stats.minY, y);
            stats.minZ = std::min(stats.minZ, z);
            stats.maxX = std::max(stats.maxX, x);
            stats.maxY = std::max(stats.maxY, y);
            stats.maxZ = std::max(stats.maxZ, z);
        }
    }
    // CappedProcessor.finalizeProcessing: the piece's blocks in an order shuffled by the level seed at the piece's
    // position, the delegate run on each until `limit` of them have changed. A changed block is set a second time.
    for (const TemplateProcessors::Step& step : processors.steps) {
        if (step.kind != TemplateProcessors::Step::Kind::Capped || written.empty()) continue;
        JavaRandom root(target.levelSeed);
        const std::int64_t factory = root.nextLong();
        JavaRandom random(positionSeed(zeroX, zeroY, zeroZ) ^ factory);
        std::vector<std::size_t> order(written.size());
        for (std::size_t i = 0; i < order.size(); ++i) order[i] = i;
        for (std::size_t i = order.size(); i > 1; --i) std::swap(order[i - 1], order[static_cast<std::size_t>(random.nextInt(static_cast<std::int32_t>(i)))]);
        int changed = 0;
        for (const std::size_t index : order) {
            if (changed >= step.limit) break;
            const Written& block = written[index];
            const std::string name = registry.type(block.state).name;
            JavaRandom dice(positionSeed(block.x, block.y, block.z));
            for (const TemplateProcessors::Rule& rule : step.rules) {
                if (rule.input != TemplateProcessors::Rule::Input::Any && rule.inputBlock != name) continue;
                if (rule.input == TemplateProcessors::Rule::Input::RandomBlockMatch && !(dice.nextFloat() < rule.probability)) continue;
                if (rule.output != block.state) {
                    target.set(block.x, block.y, block.z, rule.output);
                    if (!rule.appendLoot.empty() && target.setBlockEntity) target.setBlockEntity(block.x, block.y, block.z, lootTag(rule.appendLoot));
                    ++changed;
                }
                break;
            }
        }
    }
    return stats;
}

}  // namespace falcon::worldgen
