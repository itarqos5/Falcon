#include "falcon/render/mob_renderer.hpp"

#include "falcon/assets/image.hpp"
#include "falcon/render/player_body.hpp"
#include "falcon/assets/resource_manager.hpp"
#include "falcon/shaderpacks/iris_blocks.hpp"
#include "falcon/util/log.hpp"
#include "falcon/world/breeding.hpp"

#include "entity_draw.hpp"
#include "mob_anim.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

namespace falcon {

namespace {

using namespace entity_draw;

// What the game gives each type of mob: the model (entity-models.json, "minecraft:<model>#main"), the picture (textures/entity/<texture>.png), how its parts move (a: a biped that
// holds its arms out, as a zombie does; b: a biped; q: a quadruped; s: only the head turns; B: a boat; A: an arrow, which flies pointing the way it goes), the size it is drawn at and the size of its box (what
// can be hit). Every row was checked against the game's own files.
struct MobSpec {
    const char* type;
    const char* model;
    const char* texture;
    char kind;
    float scale;
    float width;
    float height;
};

constexpr MobSpec kMobs[] = {
    {"zombie", "zombie", "zombie/zombie", 'a', 1.0f, 0.6f, 1.95f},
    {"giant", "giant", "zombie/zombie", 'a', 1.0f, 3.6f, 12.0f},
    {"husk", "husk", "zombie/husk", 'a', 1.0f, 0.6f, 1.95f},
    {"drowned", "drowned", "zombie/drowned", 'a', 1.0f, 0.6f, 1.95f},
    {"zombified_piglin", "zombified_piglin", "piglin/zombified_piglin", 'a', 1.0f, 0.6f, 1.95f},
    {"zombie_villager", "zombie_villager", "zombie_villager/zombie_villager", 'a', 1.0f, 0.6f, 1.95f},
    {"skeleton", "skeleton", "skeleton/skeleton", 'b', 1.0f, 0.6f, 1.99f},
    {"stray", "stray", "skeleton/stray", 'b', 1.0f, 0.6f, 1.99f},
    {"bogged", "bogged", "skeleton/bogged", 'b', 1.0f, 0.6f, 1.99f},
    {"parched", "parched", "skeleton/parched", 'b', 1.0f, 0.6f, 1.99f},
    {"wither_skeleton", "wither_skeleton", "skeleton/wither_skeleton", 'b', 1.0f, 0.7f, 2.4f},
    {"piglin", "piglin", "piglin/piglin", 'b', 1.0f, 0.6f, 1.95f},
    {"piglin_brute", "piglin_brute", "piglin/piglin_brute", 'b', 1.0f, 0.6f, 1.95f},
    {"enderman", "enderman", "enderman/enderman", 'b', 1.0f, 0.6f, 2.9f},
    {"villager", "villager", "villager/villager", 'b', 1.0f, 0.6f, 1.95f},
    {"wandering_trader", "wandering_trader", "wandering_trader/wandering_trader", 'b', 1.0f, 0.6f, 1.95f},
    {"pillager", "pillager", "illager/pillager", 'b', 1.0f, 0.6f, 1.95f},
    {"vindicator", "vindicator", "illager/vindicator", 'b', 1.0f, 0.6f, 1.95f},
    {"evoker", "evoker", "illager/evoker", 'b', 1.0f, 0.6f, 1.95f},
    {"illusioner", "illusioner", "illager/illusioner", 'b', 1.0f, 0.6f, 1.95f},
    {"witch", "witch", "witch/witch", 'b', 1.0f, 0.6f, 1.95f},
    {"iron_golem", "iron_golem", "iron_golem/iron_golem", 'b', 1.0f, 1.4f, 2.7f},
    // (The 26.3 entity-model table has no copper golem yet: use the iron golem's body with the copper
    // textures, rather than the fallback cube that looked like a block of copper.)
    {"copper_golem", "iron_golem/iron_golem", "copper_golem/copper_golem", 'b', 1.0f, 0.49f, 0.98f},
    {"creeper", "creeper", "creeper/creeper", 'q', 1.0f, 0.6f, 1.7f},
    {"pig", "pig", "pig/pig_temperate", 'q', 1.0f, 0.9f, 0.9f},
    {"cow", "cow", "cow/cow_temperate", 'q', 1.0f, 0.9f, 1.4f},
    {"mooshroom", "mooshroom", "cow/mooshroom_red", 'q', 1.0f, 0.9f, 1.4f},
    {"sheep", "sheep", "sheep/sheep", 'q', 1.0f, 0.9f, 1.3f},
    {"wolf", "wolf", "wolf/wolf", 'q', 1.0f, 0.6f, 0.85f},
    {"horse", "horse", "horse/horse_brown", 'q', 1.0f, 1.3964844f, 1.6f},
    {"skeleton_horse", "skeleton_horse", "horse/horse_skeleton", 'q', 1.0f, 1.3964844f, 1.6f},
    {"zombie_horse", "zombie_horse", "horse/horse_zombie", 'q', 1.0f, 1.3964844f, 1.6f},
    {"ravager", "ravager", "illager/ravager", 'q', 1.0f, 1.95f, 2.2f},
    {"zoglin", "zoglin", "hoglin/zoglin", 'q', 1.0f, 1.3964844f, 1.4f},
    {"camel", "camel", "camel/camel", 'q', 1.0f, 1.7f, 2.375f},
    {"camel_husk", "camel", "camel/camel_husk", 'q', 1.0f, 1.7f, 2.375f},
    {"armadillo", "armadillo", "armadillo/armadillo", 'q', 1.0f, 0.7f, 0.65f},
    {"sniffer", "sniffer", "sniffer/sniffer", 's', 1.0f, 1.9f, 1.75f},
    {"allay", "allay", "allay/allay", 's', 1.0f, 0.35f, 0.6f},
    {"breeze", "breeze", "breeze/breeze", 's', 1.0f, 0.6f, 1.77f},
    {"creaking", "creaking", "creaking/creaking", 'b', 1.0f, 0.9f, 2.7f},
    {"donkey", "donkey", "horse/donkey", 'q', 1.0f, 1.3964844f, 1.5f},
    {"mule", "mule", "horse/mule", 'q', 1.0f, 1.3964844f, 1.6f},
    {"goat", "goat", "goat/goat", 'q', 1.0f, 0.9f, 1.3f},
    {"fox", "fox", "fox/fox", 'q', 1.0f, 0.6f, 0.7f},
    {"ocelot", "ocelot", "cat/ocelot", 'q', 1.0f, 0.6f, 0.7f},
    {"cat", "cat", "cat/cat_tabby", 'q', 1.0f, 0.6f, 0.7f},
    {"llama", "llama", "llama/llama_brown", 'q', 1.0f, 0.9f, 1.87f},
    {"trader_llama", "trader_llama", "llama/llama_brown", 'q', 1.0f, 0.9f, 1.87f},
    {"polar_bear", "polar_bear", "bear/polarbear", 'q', 1.0f, 1.4f, 1.4f},
    {"panda", "panda", "panda/panda", 'q', 1.0f, 1.3f, 1.25f},
    {"hoglin", "hoglin", "hoglin/hoglin", 'q', 1.0f, 1.3964844f, 1.4f},
    {"chicken", "chicken", "chicken/chicken_temperate", 'b', 1.0f, 0.4f, 0.7f},
    {"rabbit", "rabbit", "rabbit/rabbit_brown", 's', 1.0f, 0.49f, 0.6f},
    {"spider", "spider", "spider/spider", 's', 1.0f, 1.4f, 0.9f},
    {"cave_spider", "cave_spider", "spider/cave_spider", 's', 1.0f, 0.7f, 0.5f},
    {"bat", "bat", "bat/bat", 's', 1.0f, 0.5f, 0.9f},
    {"blaze", "blaze", "blaze/blaze", 's', 1.0f, 0.6f, 1.8f},
    {"ghast", "ghast", "ghast/ghast", 's', 1.0f, 4.0f, 4.0f},
    {"happy_ghast", "happy_ghast", "ghast/happy_ghast", 's', 1.0f, 4.0f, 4.0f},
    {"cod", "cod", "fish/cod", 's', 1.0f, 0.5f, 0.3f},
    {"salmon", "salmon", "fish/salmon", 's', 1.0f, 0.7f, 0.4f},
    {"pufferfish", "pufferfish_small", "fish/pufferfish", 's', 1.0f, 0.35f, 0.35f},
    {"tropical_fish", "tropical_fish_small", "fish/tropical_a", 's', 1.0f, 0.5f, 0.4f},
    {"snow_golem", "snow_golem", "snow_golem/snow_golem", 's', 1.0f, 0.7f, 1.9f},
    {"silverfish", "silverfish", "silverfish/silverfish", 's', 1.0f, 0.4f, 0.3f},
    {"endermite", "endermite", "endermite/endermite", 's', 1.0f, 0.4f, 0.3f},
    {"slime", "slime", "slime/slime", 's', 1.0f, 0.52f, 0.52f},  // (the smallest: a bigger one is drawn and boxed by its size)
    {"cushion", "cushion", "cushion/white_cushion", 's', 1.0f, 1.0f, 0.25f},
    {"mannequin", "player", "player/wide/steve", 'b', 0.9375f, 0.6f, 1.8f},
    {"sulfur_cube", "sulfur_cube", "sulfur_cube/sulfur_cube_inner", 's', 1.0f, 0.98f, 0.98f},
    {"magma_cube", "magma_cube", "slime/magmacube", 's', 1.0f, 0.52f, 0.52f},
    {"squid", "squid", "squid/squid", 's', 1.0f, 0.8f, 0.8f},
    {"glow_squid", "glow_squid", "squid/glow_squid", 's', 1.0f, 0.8f, 0.8f},
    {"dolphin", "dolphin", "dolphin/dolphin", 's', 1.0f, 0.9f, 0.6f},
    {"nautilus", "nautilus", "nautilus/nautilus", 's', 1.0f, 0.875f, 0.95f},
    {"zombie_nautilus", "zombie_nautilus", "nautilus/zombie_nautilus", 's', 1.0f, 0.875f, 0.95f},
    {"tadpole", "tadpole", "tadpole/tadpole", 's', 1.0f, 0.4f, 0.3f},
    {"axolotl", "axolotl", "axolotl/axolotl_lucy", 's', 1.0f, 0.75f, 0.42f},
    {"frog", "frog", "frog/frog_temperate", 's', 1.0f, 0.5f, 0.5f},
    {"wither", "wither", "wither/wither", 's', 1.0f, 0.9f, 3.5f},
    {"wither_skull", "wither_skull", "wither/wither", 'A', 1.0f, 0.3125f, 0.3125f},
    {"vex", "vex", "illager/vex", 's', 1.0f, 0.4f, 0.8f},
    {"shulker", "shulker", "shulker/shulker", 's', 1.0f, 1.0f, 1.0f},
    {"shulker_bullet", "shulker_bullet", "shulker/spark", 'A', 1.0f, 0.3125f, 0.3125f},
    {"guardian", "guardian", "guardian/guardian", 's', 1.0f, 0.85f, 0.85f},
    {"elder_guardian", "elder_guardian", "guardian/guardian_elder", 's', 1.0f, 1.9975f, 1.9975f},
    {"turtle", "turtle", "turtle/turtle", 's', 1.0f, 1.2f, 0.4f},
    {"parrot", "parrot", "parrot/parrot_red_blue", 's', 1.0f, 0.5f, 0.9f},
    {"bee", "bee", "bee/bee", 's', 1.0f, 0.55f, 0.5f},
    {"strider", "strider", "strider/strider", 's', 1.0f, 0.9f, 1.7f},
    {"phantom", "phantom", "phantom/phantom", 's', 1.0f, 0.9f, 0.5f},
    {"warden", "warden", "warden/warden", 'b', 1.0f, 0.9f, 2.9f},
    {"oak_boat", "boat/oak", "boat/oak", 'B', 1.0f, 1.375f, 0.5625f},
    {"oak_chest_boat", "chest_boat/oak", "chest_boat/oak", 'B', 1.0f, 1.375f, 0.5625f},
    {"spruce_boat", "boat/spruce", "boat/spruce", 'B', 1.0f, 1.375f, 0.5625f},
    {"spruce_chest_boat", "chest_boat/spruce", "chest_boat/spruce", 'B', 1.0f, 1.375f, 0.5625f},
    {"birch_boat", "boat/birch", "boat/birch", 'B', 1.0f, 1.375f, 0.5625f},
    {"birch_chest_boat", "chest_boat/birch", "chest_boat/birch", 'B', 1.0f, 1.375f, 0.5625f},
    {"jungle_boat", "boat/jungle", "boat/jungle", 'B', 1.0f, 1.375f, 0.5625f},
    {"jungle_chest_boat", "chest_boat/jungle", "chest_boat/jungle", 'B', 1.0f, 1.375f, 0.5625f},
    {"acacia_boat", "boat/acacia", "boat/acacia", 'B', 1.0f, 1.375f, 0.5625f},
    {"acacia_chest_boat", "chest_boat/acacia", "chest_boat/acacia", 'B', 1.0f, 1.375f, 0.5625f},
    {"dark_oak_boat", "boat/dark_oak", "boat/dark_oak", 'B', 1.0f, 1.375f, 0.5625f},
    {"dark_oak_chest_boat", "chest_boat/dark_oak", "chest_boat/dark_oak", 'B', 1.0f, 1.375f, 0.5625f},
    {"mangrove_boat", "boat/mangrove", "boat/mangrove", 'B', 1.0f, 1.375f, 0.5625f},
    {"mangrove_chest_boat", "chest_boat/mangrove", "chest_boat/mangrove", 'B', 1.0f, 1.375f, 0.5625f},
    {"cherry_boat", "boat/cherry", "boat/cherry", 'B', 1.0f, 1.375f, 0.5625f},
    {"cherry_chest_boat", "chest_boat/cherry", "chest_boat/cherry", 'B', 1.0f, 1.375f, 0.5625f},
    {"pale_oak_boat", "boat/pale_oak", "boat/pale_oak", 'B', 1.0f, 1.375f, 0.5625f},
    {"pale_oak_chest_boat", "chest_boat/pale_oak", "chest_boat/pale_oak", 'B', 1.0f, 1.375f, 0.5625f},
    {"poplar_boat", "boat/poplar", "boat/poplar", 'B', 1.0f, 1.375f, 0.5625f},
    {"poplar_chest_boat", "chest_boat/poplar", "chest_boat/poplar", 'B', 1.0f, 1.375f, 0.5625f},
    {"bamboo_raft", "boat/bamboo", "boat/bamboo", 'B', 1.0f, 1.375f, 0.5625f},
    {"bamboo_chest_raft", "chest_boat/bamboo", "chest_boat/bamboo", 'B', 1.0f, 1.375f, 0.5625f},
    {"minecart", "minecart", "minecart/minecart", 'M', 1.0f, 0.98f, 0.7f},
    {"chest_minecart", "chest_minecart", "minecart/minecart", 'M', 1.0f, 0.98f, 0.7f},
    {"furnace_minecart", "furnace_minecart", "minecart/minecart", 'M', 1.0f, 0.98f, 0.7f},
    {"hopper_minecart", "hopper_minecart", "minecart/minecart", 'M', 1.0f, 0.98f, 0.7f},
    {"tnt_minecart", "tnt_minecart", "minecart/minecart", 'M', 1.0f, 0.98f, 0.7f},
    {"spawner_minecart", "spawner_minecart", "minecart/minecart", 'M', 1.0f, 0.98f, 0.7f},
    {"command_block_minecart", "command_block_minecart", "minecart/minecart", 'M', 1.0f, 0.98f, 0.7f},
    {"armor_stand", "armor_stand", "armorstand/armorstand", 'S', 1.0f, 0.5f, 1.975f},
    {"ender_dragon", "ender_dragon", "enderdragon/dragon", 'D', 1.0f, 16.0f, 8.0f},
    {"end_crystal", "end_crystal", "end_crystal/end_crystal", 'C', 1.0f, 2.0f, 2.0f},
    {"arrow", "arrow", "projectiles/arrow", 'A', 1.0f, 0.5f, 0.5f},
    {"spectral_arrow", "arrow", "projectiles/arrow_spectral", 'A', 1.0f, 0.5f, 0.5f},
    {"llama_spit", "llama_spit", "llama/llama_spit", 'A', 1.0f, 0.5f, 0.5f},
    // An evoker's fang, raised out of the ground: no pose of its own (the game lifts it as it comes up, which the shot's own countdown is for here).
    {"evoker_fangs", "evoker_fangs", "illager/evoker_fangs", 's', 1.0f, 0.5f, 0.8f},
};

const MobSpec* specOf(const std::string& type) {
    for (const MobSpec& spec : kMobs) {
        if (type == spec.type) return &spec;
    }
    return nullptr;
}

// EnderDragonModel.setupAnim: the wings, jaw and legs move with the flap time; the neck, head and tail are laid out segment by segment along the
// path it has flown.
void poseDragon(EntityPart& model, const MobPose& pose) {
    constexpr float kRad = kPi / 180.0f;
    const DragonFlightHistory& flight = *pose.flight;
    const auto history = [&](int delay) { return flight.get(delay, pose.flightPartial); };
    const auto wrap = [](float degrees) { return static_cast<float>(std::remainder(static_cast<double>(degrees), 360.0)); };
    const auto headPartOffset = [&](int part, const DragonFlightHistory::Sample& body, const DragonFlightHistory::Sample& point) {
        // EnderDragonRenderState.getHeadPartYOffset
        if (pose.dragonLanding) return static_cast<float>(static_cast<double>(part) / std::max(pose.eggDistanceSq / 4.0, 1.0));
        if (pose.dragonSitting) return static_cast<float>(part);
        if (part == 6) return 0.0f;
        return static_cast<float>(point.y - body.y);
    };
    const auto rotate = [&model](const char* name, float x) {
        if (EntityPart* part = model.find(name)) part->rotation[0] = x;
    };
    const float flap = pose.flapTime * 2.0f * kPi;
    rotate("jaw", (std::sin(flap) + 1.0f) * 0.2f);
    float bounce = std::sin(flap - 1.0f) + 1.0f;
    bounce = (bounce * bounce + bounce * 2.0f) * 0.05f;
    model.offset[1] = (bounce - 2.0f) * 16.0f;
    model.offset[2] = -48.0f;
    model.rotation[0] = bounce * 2.0f * kRad;

    DragonFlightHistory::Sample start = history(6);
    const float turn = wrap(history(5).yRot - history(10).yRot);
    const float rot = wrap(history(5).yRot + turn / 2.0f);
    const auto layOut = [&](EntityPart& part, float x, float y, float z) {
        part.offset = {x, y, z};
    };
    float x = 0.0f, y = 20.0f, z = -12.0f;  // (neck0's own place)
    for (int i = 0; i < 5; ++i) {
        const DragonFlightHistory::Sample point = history(5 - i);
        const float yRot = wrap(point.yRot - start.yRot) * kRad * 1.5f;
        const float xRot = std::cos(static_cast<float>(i) * 0.45f + flap) * 0.15f + headPartOffset(i, start, point) * kRad * 1.5f * 5.0f;
        if (EntityPart* neck = model.find("neck" + std::to_string(i))) {
            neck->rotation = {xRot, yRot, -wrap(point.yRot - rot) * kRad * 1.5f};
            layOut(*neck, x, y, z);
        }
        x -= std::sin(yRot) * std::cos(xRot) * 10.0f;
        y += std::sin(xRot) * 10.0f;
        z -= std::cos(yRot) * std::cos(xRot) * 10.0f;
    }
    const DragonFlightHistory::Sample current = history(0);
    if (EntityPart* head = model.find("head")) {
        layOut(*head, x, y, z);
        head->rotation = {wrap(headPartOffset(6, start, current)) * kRad * 1.5f * 5.0f, wrap(current.yRot - start.yRot) * kRad, -wrap(current.yRot - rot) * kRad};
    }
    if (EntityPart* body = model.find("body")) body->rotation[2] = -turn * 1.5f * kRad;
    const float wingX = 0.125f - std::cos(flap) * 0.2f, wingZ = -(std::sin(flap) + 0.125f) * 0.8f, tip = (std::sin(flap + 2.0f) + 0.5f) * 0.75f;
    if (EntityPart* part = model.find("left_wing")) part->rotation = {wingX, -0.25f, wingZ};
    if (EntityPart* part = model.find("left_wing_tip")) part->rotation[2] = tip;
    if (EntityPart* part = model.find("right_wing")) part->rotation = {wingX, 0.25f, -wingZ};
    if (EntityPart* part = model.find("right_wing_tip")) part->rotation[2] = -tip;
    for (const std::string side : {"left_", "right_"}) {
        rotate((side + "hind_leg").c_str(), 1.0f + bounce * 0.1f);
        rotate((side + "hind_leg_tip").c_str(), 0.5f + bounce * 0.1f);
        rotate((side + "hind_foot").c_str(), 0.75f + bounce * 0.1f);
        rotate((side + "front_leg").c_str(), 1.3f + bounce * 0.1f);
        rotate((side + "front_leg_tip").c_str(), -0.5f - bounce * 0.1f);
        rotate((side + "front_foot").c_str(), 0.75f + bounce * 0.1f);
    }
    float tailXRot = 0.0f;
    x = 0.0f, y = 10.0f, z = 60.0f;  // (tail0's own place)
    start = history(11);
    for (int i = 0; i < 12; ++i) {
        const DragonFlightHistory::Sample point = history(12 + i);
        tailXRot += std::sin(static_cast<float>(i) * 0.45f + flap) * 0.05f;
        const float yRot = (wrap(point.yRot - start.yRot) * 1.5f + 180.0f) * kRad;
        const float xRot = tailXRot + static_cast<float>(point.y - start.y) * kRad * 1.5f * 5.0f;
        if (EntityPart* tail = model.find("tail" + std::to_string(i))) {
            tail->rotation = {xRot, yRot, wrap(point.yRot - rot) * kRad * 1.5f};
            layOut(*tail, x, y, z);
        }
        y += std::sin(xRot) * 10.0f;
        z -= std::cos(yRot) * std::cos(xRot) * 10.0f;
        x -= std::sin(yRot) * std::cos(xRot) * 10.0f;
    }
}

// The pictures of the types that come in several looks.
std::string variantPicture(const std::string& type, int variant, const char* usual) {
    if (type == "copper_golem") {  // CopperGolemOxidationLevels: the picture of each weathering stage (copper, exposed, weathered, oxidized)
        static const char* const kStages[4] = {"", "_exposed", "_weathered", "_oxidized"};
        return std::string(usual) + kStages[std::clamp(variant, 0, 3)];
    }
    if (type == "axolotl") {
        static const char* const kColours[5] = {"lucy", "wild", "gold", "cyan", "blue"};
        return std::string("axolotl/axolotl_") + kColours[std::clamp(variant, 0, 4)];
    }
    // (1-based lists, in the order rollLook numbers them; 0 keeps the usual picture)
    const auto pick = [&](const char* folder, std::initializer_list<const char*> names) {
        return variant >= 1 && variant <= static_cast<int>(names.size()) ? std::string(folder) + names.begin()[variant - 1] : std::string(usual);
    };
    if (type == "pig") return pick("pig/pig_", {"temperate", "warm", "cold"});
    if (type == "cow") return pick("cow/cow_", {"temperate", "warm", "cold"});
    if (type == "chicken") return pick("chicken/chicken_", {"temperate", "warm", "cold"});
    if (type == "rabbit") return pick("rabbit/rabbit_", {"brown", "white", "white_splotched", "gold", "salt", "black", "caerbannog"});  // (7: the killer bunny)
    if (type == "cat") return pick("cat/cat_", {"tabby", "black", "red", "siamese", "british_shorthair", "calico", "persian", "ragdoll", "white", "jellie", "all_black"});
    if (type == "parrot") return pick("parrot/parrot_", {"red_blue", "blue", "green", "yellow_blue", "grey"});
    // (Panda.Gene ids 1..6 after the normal one: PandaRenderer.TEXTURES; a baby has its own names, in load)
    if (type == "panda") return pick("panda/panda_", {"lazy", "worried", "playful", "brown", "weak", "aggressive"});
    if (type == "fox") return pick("fox/fox_", {"snow"});
    if (type == "wolf") return pick("wolf/wolf_", {"ashen", "black", "chestnut", "rusty", "spotted", "striped", "woods", "snowy"});
    if (type == "wither" && variant == 1) return "wither/wither_invulnerable";
    if (type == "vex" && variant == 1) return "illager/vex_charging";
    if (type == "cushion") {
        static const char* const kColours[16] = {"white", "orange", "magenta", "light_blue", "yellow", "lime", "pink", "gray",
                                                 "light_gray", "cyan", "purple", "blue", "brown", "green", "red", "black"};
        return std::string("cushion/") + kColours[std::clamp(variant, 0, 15)] + "_cushion";
    }
    if (type == "zombie_nautilus") return variant == 1 ? "nautilus/zombie_nautilus_coral" : usual;
    if (type == "frog") return variant == 1 ? "frog/frog_warm" : variant == 2 ? "frog/frog_cold" : usual;
    if (type == "mooshroom") return variant == 1 ? "cow/mooshroom_brown" : usual;  // (MushroomCow: red is the usual, brown is the other variant)
    return usual;
}

// One face of a block worn or grown by a mob: four corners in the block's own 0..1 space, the picture's top left first, going round.
void blockFace(std::vector<Vertex>& out, const Xf& place, const std::array<V3, 4>& corners, float shade) {
    constexpr float kUv[4][2] = {{0, 0}, {0, 1}, {1, 1}, {1, 0}};
    std::array<Vertex, 4> v;
    for (std::size_t i = 0; i < 4; ++i) {
        const V3 p = apply(place, corners[i]);
        v[i] = {static_cast<float>(p.x), static_cast<float>(p.y), static_cast<float>(p.z), kUv[i][0], kUv[i][1], shade};
    }
    out.insert(out.end(), {v[0], v[1], v[2], v[0], v[2], v[3]});
}

// The skulls a mob can wear on its head (SkullBlock items): the item, the game's skull model, and the picture it is drawn with.
struct WornSkull {
    const char* item;
    const char* model;
    const char* picture;
};
constexpr WornSkull kWornSkulls[] = {
    {"zombie_head", "zombie_head", "zombie/zombie"},
    {"skeleton_skull", "skeleton_skull", "skeleton/skeleton"},
    {"wither_skeleton_skull", "wither_skeleton_skull", "skeleton/wither_skeleton"},
    {"creeper_head", "creeper_head", "creeper/creeper"},
    {"piglin_head", "piglin_head", "piglin/piglin"},
    {"dragon_head", "dragon_skull", "enderdragon/dragon"},
};

bool isIllager(const std::string& type) { return type == "vindicator" || type == "evoker" || type == "illusioner" || type == "pillager"; }

// IllagerModel.setupAnim's arm poses, and which arms show: the folded pair, or the two that move.
void poseIllager(const std::string& type, EntityPart& model, const MobPose& pose) {
    EntityPart* right = model.find("right_arm");
    EntityPart* left = model.find("left_arm");
    const bool casting = pose.casting && (type == "evoker" || type == "illusioner");
    const bool crossbow = type == "pillager" && pose.mainHand == "crossbow";
    const bool apart = casting || pose.aggressive || type == "pillager";  // (a pillager never folds them)
    const float age = static_cast<float>(pose.ageTicks);
    if (apart && right != nullptr && left != nullptr) {
        if (casting) {  // SPELLCASTING: both raised and waving
            right->rotation = {std::cos(age * 0.6662f) * 0.25f, 0.0f, 2.3561945f};
            left->rotation = {std::cos(age * 0.6662f) * 0.25f, 0.0f, -2.3561945f};
        } else if (crossbow && pose.aggressive) {  // CROSSBOW_HOLD (AnimationUtils.animateCrossbowHold)
            const float yaw = pose.headYaw * kDegrees, pitch = pose.headPitch * kDegrees;
            right->rotation = {-kPi / 2.0f + pitch + 0.1f, -0.3f + yaw, 0.0f};
            left->rotation = {-1.5f + pitch, 0.6f + yaw, 0.0f};
        } else if (pose.aggressive && !pose.mainHand.empty()) {  // ATTACKING with a weapon (AnimationUtils.swingWeaponDown, between blows)
            right->rotation = {-1.8849558f + std::cos(age * 0.09f) * 0.15f, -kPi / 20.0f, 0.0f};
            left->rotation = {std::cos(age * 0.19f) * 0.5f, kPi / 20.0f, 0.0f};
        }
    }
    std::erase_if(model.children, [apart](const EntityPart& c) { return apart ? c.name == "arms" : c.name == "right_arm" || c.name == "left_arm"; });
}

// A layer of a model (a sheep's fleece) follows the limbs of the body: every part takes the pose of the part of the same name.
void copyPose(EntityPart& dst, EntityPart& whole) {
    for (EntityPart& part : dst.children) {
        if (const EntityPart* src = whole.find(part.name)) {
            part.offset = src->offset;
            part.rotation = src->rotation;
            part.scale = src->scale;
        }
        copyPose(part, whole);  // (a horse's head turns inside its head_parts)
    }
}

// PartDefinition.clearRecursively: the cubes of every part under this one are dropped (the part itself keeps its own).
void clearDescendants(EntityPart& part) {
    for (EntityPart& child : part.children) {
        child.polygons.clear();
        clearDescendants(child);
    }
}

// PartDefinition.retainExactParts on a posed model: a listed part keeps its own cubes and loses those under it; every other part loses its own
// cubes and is looked into. This is how a layer of the warden's model keeps only some of its parts (WardenModel.create*Layer).
void retainExactParts(EntityPart& part, const std::vector<std::string>& keep) {
    for (EntityPart& child : part.children) {
        if (std::find(keep.begin(), keep.end(), child.name) != keep.end()) {
            clearDescendants(child);
        } else {
            child.polygons.clear();
            retainExactParts(child, keep);
        }
    }
}

// The armour picture of an item's material: the name it is made of, as the game's own files call the folder of pictures
// ("golden_helmet" is gold, a turtle shell's is the scute, "leather" also gets the plain overlay drawn on top of the dyed colour).
std::string armorMaterial(const std::string& item) {
    const std::size_t cut = item.rfind('_');
    std::string material = cut == std::string::npos ? item : item.substr(0, cut);
    if (material == "golden") material = "gold";
    if (material == "turtle") material = "turtle_scute";
    return material;
}

// A 3 x 3 rotation, row by row. EndCrystalModel turns its glass with quaternions (Axis.rotationDegrees and Quaternionf.rotateAxis), which are not the
// Euler angles a model part holds: these two compose them, and decompose the result into the Rz * Ry * Rx that partTransform() builds.
using Mat3 = std::array<double, 9>;

Mat3 multiply(const Mat3& a, const Mat3& b) {
    Mat3 out{};
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c) {
            out[static_cast<std::size_t>(r * 3 + c)] = a[static_cast<std::size_t>(r * 3 + 0)] * b[static_cast<std::size_t>(0 + c)] + a[static_cast<std::size_t>(r * 3 + 1)] * b[static_cast<std::size_t>(3 + c)] +
                                                       a[static_cast<std::size_t>(r * 3 + 2)] * b[static_cast<std::size_t>(6 + c)];
        }
    }
    return out;
}

Mat3 rotationAboutY(double radians) {
    const double c = std::cos(radians), s = std::sin(radians);
    return {c, 0.0, s, 0.0, 1.0, 0.0, -s, 0.0, c};
}

// Quaternionf.rotationAxis / Axis.rotateAxis: Rodrigues' formula about a unit axis.
Mat3 rotationAbout(std::array<double, 3> axis, double radians) {
    const double c = std::cos(radians), s = std::sin(radians), t = 1.0 - c;
    const double x = axis[0], y = axis[1], z = axis[2];
    return {t * x * x + c, t * x * y - s * z, t * x * z + s * y, t * x * y + s * z, t * y * y + c, t * y * z - s * x, t * x * z - s * y, t * y * z + s * x, t * z * z + c};
}

void setEuler(EntityPart& part, const Mat3& m) {
    part.rotation[0] = static_cast<float>(std::asin(std::clamp(-m[6], -1.0, 1.0)));  // (x first, then y, then z: Quaternionf.rotationZYX)
    part.rotation[1] = static_cast<float>(std::atan2(m[7], m[8]));
    part.rotation[2] = static_cast<float>(std::atan2(m[3], m[0]));
}

// A run of a model's triangles through the pack's gbuffers_entities program: the standard Iris stream
// (camera-relative position, uv, colour, light map) instead of this renderer's own shader. True when
// the pack drew it, false when it has no such program (the caller then draws with shader_).
bool drawThroughPack(IrisPipeline* pack, const std::vector<Vertex>& list, const Texture2D& texture, float r, float g, float b, float alpha,
                     int sky, int block, const char* entityType, bool hurt) {
    if (pack == nullptr || !pack->objectActive(IrisObject::Entities) || list.empty()) return false;
    std::vector<IrisCloudVertex> stream;
    stream.reserve(list.size());
    for (const Vertex& v : list) {
        IrisCloudVertex point{};
        point.position[0] = v.x;
        point.position[1] = v.y;
        point.position[2] = v.z;
        point.uv[0] = v.u;
        point.uv[1] = v.v;
        // (the model's own face directions are not kept: a pack's entity program lights by the model's
        // colour and the light map, which is what the game's own entity shader does)
        point.normal[0] = 0.0f;
        point.normal[1] = 1.0f;
        point.normal[2] = 0.0f;
        point.color[0] = r * v.shade;
        point.color[1] = g * v.shade;
        point.color[2] = b * v.shade;
        point.color[3] = alpha;
        point.light[0] = static_cast<float>(std::clamp(block, 0, 15)) * (1.0f / 15.0f);
        point.light[1] = static_cast<float>(std::clamp(sky, 0, 15)) * (1.0f / 15.0f);
        stream.push_back(point);
    }
    // The id the pack gives this entity in shaders/block.properties ("entity.10001=minecraft:zombie"),
    // or -1 for one it does not name.
    int id = -1;
    if (const auto ids = currentIrisBlockIds(); ids != nullptr) id = ids->entityOf(entityType);
    return pack->drawObjects(IrisObject::Entities, texture.id(), stream.data(), stream.size(), id, gl::TRIANGLES, hurt);
}

}  // namespace

std::uint32_t sheepWoolTint(int dye, bool jeb, double ageTicks) {
    // ColorLerper.getModifiedColor (brightness 0.75 for Type.SHEEP): each channel of the dye's diffuse colour times 0.75, floored; DyeColor.WHITE is
    // the fixed -1644826, which is 0xE6E6E6.
    const auto modified = [](int index) -> std::uint32_t {
        if (index == kSheepWoolWhite) return 0xE6E6E6u;
        const std::uint32_t src = kAnimalDyes[static_cast<std::size_t>(std::clamp(index, 0, static_cast<int>(kAnimalDyes.size()) - 1))].color;
        std::uint32_t out = 0;
        for (const int shift : {16, 8, 0}) {
            const int channel = static_cast<int>((src >> shift) & 0xFFu);
            out |= static_cast<std::uint32_t>(std::clamp(static_cast<int>(std::floor(static_cast<float>(channel) * 0.75f)), 0, 255)) << shift;
        }
        return out;
    };
    if (!jeb) return modified(dye);
    // ColorLerper.getLerpedColor: the colour of this 25-tick slot, and the next one, blended by how far through the slot the age is (Mth.lerpInt
    // per channel, in DyeColor order, wrapping after the last dye).
    const int tickCount = static_cast<int>(std::floor(ageTicks));
    const float fraction = static_cast<float>(ageTicks - std::floor(ageTicks));
    const int slot = tickCount / 25;
    const std::uint32_t from = modified(slot % 16), to = modified((slot + 1) % 16);
    const float step = (static_cast<float>(tickCount % 25) + fraction) / 25.0f;
    std::uint32_t out = 0;
    for (const int shift : {16, 8, 0}) {
        const int a = static_cast<int>((from >> shift) & 0xFFu), b = static_cast<int>((to >> shift) & 0xFFu);
        out |= static_cast<std::uint32_t>(std::clamp(a + static_cast<int>(std::floor(step * static_cast<float>(b - a))), 0, 255)) << shift;
    }
    return out;
}

bool MobRenderer::supports(const std::string& type) { return specOf(type) != nullptr; }

bool MobRenderer::sizeOf(const std::string& type, float& width, float& height) {
    const MobSpec* spec = specOf(type);
    if (spec == nullptr) return false;
    width = spec->width;
    height = spec->height;
    return true;
}

bool MobRenderer::attackable(const std::string& type) {
    const MobSpec* spec = specOf(type);
    return spec != nullptr && spec->kind != 'A';  // (an arrow in the air is not something to hit)
}

std::vector<std::string> MobRenderer::supportedTypes() {
    std::vector<std::string> out;
    for (const MobSpec& spec : kMobs) out.emplace_back(spec.type);
    return out;
}

std::unique_ptr<MobRenderer> MobRenderer::create(const ResourceManager& resources, const std::filesystem::path& gameDataDir, std::string&) {
    auto out = std::unique_ptr<MobRenderer>(new MobRenderer());
    out->resources_ = &resources;
    out->dataDir_ = gameDataDir;
    out->shader_ = ShaderProgram("mob", kVertex, kFragment);
    out->uProj_ = out->shader_.uniform("uProj");
    out->uLight_ = out->shader_.uniform("uLight");
    out->uSkin_ = out->shader_.uniform("uSkin");
    out->uTint_ = out->shader_.uniform("uTint");
    out->uHurt_ = out->shader_.uniform("uHurt");
    out->uFogColor_ = out->shader_.uniform("uFogColor");
    out->uFogRange_ = out->shader_.uniform("uFogRange");
    out->uEnvFog_ = out->shader_.uniform("uEnvFog");
    gl::GenVertexArrays(1, &out->vao_);
    gl::GenBuffers(1, &out->vbo_);
    gl::BindVertexArray(out->vao_);
    gl::BindBuffer(gl::ARRAY_BUFFER, out->vbo_);
    gl::EnableVertexAttribArray(0);
    gl::VertexAttribPointer(0, 3, gl::FLOAT, 0, sizeof(Vertex), nullptr);
    gl::EnableVertexAttribArray(1);
    gl::VertexAttribPointer(1, 2, gl::FLOAT, 0, sizeof(Vertex), reinterpret_cast<const void*>(3 * sizeof(float)));
    gl::EnableVertexAttribArray(2);
    gl::VertexAttribPointer(2, 1, gl::FLOAT, 0, sizeof(Vertex), reinterpret_cast<const void*>(5 * sizeof(float)));
    gl::BindVertexArray(0);
    return out;
}

MobRenderer::~MobRenderer() {
    if (vao_ != 0) gl::DeleteVertexArrays(1, &vao_);
    if (vbo_ != 0) gl::DeleteBuffers(1, &vbo_);
}

// One armour layer of a mob's model, read the first time a mob of that type wears that piece: the game's "minecraft:<model>#helmet" (or #chestplate,
// #leggings, #boots), a model of its own whose parts are posed like the body's. Null for a type the game's file has no layer for, and for every kind
// of model that is not a person-shaped one (a sheep wears no helmet).
const EntityPart* MobRenderer::armorLayer(Loaded& loaded, const std::string& type, std::size_t piece, const std::string& armorItem) {
    if (piece >= 4 || armorItem.empty()) return nullptr;
    if (!loaded.armorTried[piece]) {
        static const char* const kLayerNames[4] = {"helmet", "chestplate", "leggings", "boots"};
        loaded.armorTried[piece] = true;
        const MobSpec* spec = specOf(type);
        if (spec != nullptr && (loaded.kind == 'a' || loaded.kind == 'b')) {
            std::string error;
            const std::string key = std::string("minecraft:") + spec->model + "#" + kLayerNames[piece];
            if (auto model = loadEntityModel(dataDir_, key, error)) loaded.armorLayers[piece] = std::move(*model);
        }
    }
    return loaded.armorLayers[piece] ? &*loaded.armorLayers[piece] : nullptr;
}

// The picture of an armour layer ("humanoid" or "humanoid_leggings") for a material ("iron"), read the first time it is worn. The same pictures the
// player's own armour is drawn with (src/render/player_body.cpp) — a zombie in an iron chestplate wears the player's iron.
const Texture2D* MobRenderer::armorTexture(const std::string& layer, const std::string& material) {
    const std::string key = layer + "/" + material;
    auto it = armorTextures_.find(key);
    if (it == armorTextures_.end()) {
        std::unique_ptr<Texture2D> texture;
        if (resources_ != nullptr) {
            const auto bytes = resources_->readBytes(ResourceLocation("minecraft", "textures/entity/equipment/" + key + ".png"));
            if (const auto image = bytes ? decodePng(*bytes) : std::nullopt) texture = std::make_unique<Texture2D>(*image, FilterMode::Nearest);
        }
        it = armorTextures_.emplace(key, std::move(texture)).first;
    }
    return it->second.get();
}

int MobRenderer::villagerHat(const std::string& path) {
    const auto found = villagerHats_.find(path);
    if (found != villagerHats_.end()) return found->second;
    int hat = 0;
    if (const auto text = resources_->readText(ResourceLocation("minecraft", "textures/entity/" + path + ".png.mcmeta"))) {
        const nlohmann::json meta = nlohmann::json::parse(*text, nullptr, false);
        if (meta.is_object() && meta.contains("villager") && meta["villager"].is_object()) {
            const std::string value = meta["villager"].value("hat", std::string());
            hat = value == "full" ? 2 : value == "partial" ? 1 : 0;
        }
    }
    villagerHats_.emplace(path, hat);
    return hat;
}

const Texture2D* MobRenderer::blockPicture(const std::string& name) {
    const std::string key = "block/" + name;
    auto it = armorTextures_.find(key);
    if (it == armorTextures_.end()) {
        std::unique_ptr<Texture2D> texture;
        const auto bytes = resources_->readBytes(ResourceLocation("minecraft", "textures/" + key + ".png"));
        if (const auto image = bytes ? decodePng(*bytes) : std::nullopt) texture = std::make_unique<Texture2D>(*image, FilterMode::Nearest);
        it = armorTextures_.emplace(key, std::move(texture)).first;
    }
    return it->second.get();
}

const Texture2D* MobRenderer::entityPicture(const std::string& path, bool baby) {
    const std::string key = "entity/" + path + (baby ? "_baby" : "");
    auto it = armorTextures_.find(key);
    if (it == armorTextures_.end()) {
        std::unique_ptr<Texture2D> texture;
        if (resources_ != nullptr) {
            const auto bytes = resources_->readBytes(ResourceLocation("minecraft", "textures/" + key + ".png"));
            if (const auto image = bytes ? decodePng(*bytes) : std::nullopt) texture = std::make_unique<Texture2D>(*image, FilterMode::Nearest);
        }
        it = armorTextures_.emplace(key, std::move(texture)).first;
    }
    return it->second.get();
}

// The model and the picture of a type, read the first time one is wanted (a type whose files are missing is remembered as not drawable). A baby has a
// model and a picture of its own (the game's entity-model "<model>_baby" and textures "<name>_baby.png", a wolf pup's head too big for its body), and
// is drawn at half the size.
MobRenderer::Loaded& MobRenderer::load(const std::string& type, bool baby, int variant, bool toast) {
    toast = toast && type == "rabbit";
    const std::string key = (baby ? type + "#baby" : type) + (variant != 0 ? "#" + std::to_string(variant) : std::string()) + (toast ? "#toast" : "");
    const auto found = loaded_.find(key);
    if (found != loaded_.end()) return found->second;
    Loaded& entry = loaded_[key];
    const MobSpec* spec = specOf(type);
    if (spec == nullptr) return entry;
    const auto readPicture = [&](const std::string& path) {
        const auto bytes = resources_->readBytes(ResourceLocation("minecraft", path));
        return bytes ? decodePng(*bytes) : std::nullopt;
    };
    std::string error;
    std::optional<EntityPart> model;
    // A warm or cold farm animal has a shape of its own where the game gives it one (the cold pig's coat, the warm cow's horns).
    const bool farm = type == "pig" || type == "cow" || type == "chicken";
    if (farm && variant >= 2) {
        const std::string shaped = std::string(variant == 2 ? "minecraft:warm_" : "minecraft:cold_") + spec->model + (baby ? "_baby#main" : "#main");
        model = loadEntityModel(dataDir_, shaped, error);
    }
    // TropicalFishRenderer: a small or a large body by the pattern's base (the low byte of the packed variant: 0 small, 1 large).
    const bool tropicalLarge = type == "tropical_fish" && (variant & 0xFF) == 1;
    if (type == "tropical_fish") model = loadEntityModel(dataDir_, tropicalLarge ? "minecraft:tropical_fish_large#main" : "minecraft:tropical_fish_small#main", error);
    if (type == "zombie_nautilus" && variant == 1) model = loadEntityModel(dataDir_, "minecraft:zombie_nautilus_coral#main", error);
    if (type == "sulfur_cube") model = loadEntityModel(dataDir_, baby ? "minecraft:sulfur_cube_small#inner" : "minecraft:sulfur_cube#inner", error);  // (SulfurCubeInnerLayer)
    if (type == "mannequin" && variant == 1) model = loadEntityModel(dataDir_, "minecraft:player_slim#main", error);
    if (!model && baby) model = loadEntityModel(dataDir_, std::string("minecraft:") + spec->model + "_baby#main", error);
    if (!model) model = loadEntityModel(dataDir_, std::string("minecraft:") + spec->model + "#main", error);
    if (!model) return entry;
    const std::string picture = type == "tropical_fish" ? std::string(tropicalLarge ? "fish/tropical_b" : "fish/tropical_a")
                                : toast                  ? std::string("rabbit/rabbit_toast")  // (its baby is rabbit_toast_baby, as the game's TOAST_BABY)
                                                         : variantPicture(type, variant, spec->texture);
    std::optional<Image> image;
    if (baby && type == "panda") {  // PandaRenderer.BABY_TEXTURES: a baby's names are not the adult's with "_baby" added (lazy_panda_baby, brown_panda_baby ...)
        static const char* const kBabyNames[7] = {"panda_baby", "lazy_panda_baby", "worried_panda_baby", "playful_panda_baby", "brown_panda_baby", "weak_panda_baby", "aggressive_panda_baby"};
        image = readPicture(std::string("textures/entity/panda/") + kBabyNames[std::clamp(variant, 0, 6)] + ".png");
    } else if (baby) {
        image = readPicture("textures/entity/" + picture + "_baby.png");
    }
    if (!image) image = readPicture("textures/entity/" + picture + ".png");
    if (!image || image->empty()) return entry;
    entry.model = std::move(*model);
    entry.texture = std::make_unique<Texture2D>(*image, FilterMode::Nearest);
    entry.kind = spec->kind;
    entry.scale = spec->scale;
    if (type == "tropical_fish") {  // TropicalFishPatternLayer: the pattern's picture (tropical_a_pattern_N, tropical_b_ for a large base) and its own model of the body
        const int patternIndex = (variant >> 8) & 0xFF;  // Pattern.getPackedId: the pattern's index, above the base's id
        std::string patternError;
        const auto patternImage = readPicture(std::string("textures/entity/fish/tropical_") + (tropicalLarge ? "b" : "a") + "_pattern_" + std::to_string(patternIndex + 1) + ".png");
        if (auto patternModel = loadEntityModel(dataDir_, tropicalLarge ? "minecraft:tropical_fish_large#pattern" : "minecraft:tropical_fish_small#pattern", patternError); patternModel && patternImage && !patternImage->empty()) {
            entry.pattern = std::move(*patternModel);
            entry.patternTexture = std::make_unique<Texture2D>(*patternImage, FilterMode::Nearest);
        }
    }
    if (type == "armor_stand") {  // the small stand has a model of its own
        std::string smallError;
        if (auto small = loadEntityModel(dataDir_, "minecraft:armor_stand_small#main", smallError)) entry.small = std::move(*small);
    }
    if (type.ends_with("_boat")) {  // (a raft has none: it sits on top of the water)
        std::string patchError;
        if (auto patch = loadEntityModel(dataDir_, "minecraft:boat#water_patch", patchError)) {
            Image white;
            white.width = white.height = 1;
            white.rgba = {255, 255, 255, 255};
            entry.waterPatch = std::move(*patch);
            entry.patchTexture = std::make_unique<Texture2D>(white, FilterMode::Nearest);
        }
    }
    if (type == "wolf") {  // WolfRenderer.getTextureLocation: tame, else angry, else wild
        const std::string angryPath = "textures/entity/" + (variant != 0 ? picture : std::string("wolf/wolf")) + "_angry" + (baby ? "_baby" : "") + ".png";
        if (auto angryImage = readPicture(angryPath); angryImage && !angryImage->empty()) entry.angryTexture = std::make_unique<Texture2D>(*angryImage, FilterMode::Nearest);
    }
    if (type == "wolf") {  // a tamed wolf wears its variant's tame picture (entity/wolf/wolf_tame)
        const std::string tamePath = std::string("textures/entity/") + (variant != 0 ? picture + "_tame" : std::string("wolf/wolf_tame")) + (baby ? "_baby" : "") + ".png";
        if (auto tameImage = readPicture(tamePath); tameImage && !tameImage->empty()) entry.tameTexture = std::make_unique<Texture2D>(*tameImage, FilterMode::Nearest);
    }
    if (type == "ghast") {  // GhastRenderer.getTextureLocation: ghast_shooting.png while isCharging, else ghast.png
        if (auto shootingImage = readPicture("textures/entity/ghast/ghast_shooting.png"); shootingImage && !shootingImage->empty()) entry.shootingTexture = std::make_unique<Texture2D>(*shootingImage, FilterMode::Nearest);
    }
    if (type == "strider") {  // StriderRenderer.getTextureLocation: the cold one
        const std::string coldPath = std::string("textures/entity/strider/strider_cold") + (baby ? "_baby" : "") + ".png";
        if (auto coldImage = readPicture(coldPath); coldImage && !coldImage->empty()) entry.tameTexture = std::make_unique<Texture2D>(*coldImage, FilterMode::Nearest);
    }
    if (type == "wolf" || type == "cat") {  // WolfCollarLayer, CatCollarLayer
        const std::string collarPath = "textures/entity/" + type + "/" + type + "_collar" + (baby ? "_baby" : "") + ".png";
        if (auto image2 = readPicture(collarPath); image2 && !image2->empty()) entry.collarTexture = std::make_unique<Texture2D>(*image2, FilterMode::Nearest);
    }
    if (type == "ender_dragon") {
        auto base = readPicture("textures/entity/enderdragon/dragon.png"), mask = readPicture("textures/entity/enderdragon/dragon_exploding.png");
        if (base && mask && base->width == mask->width && base->height == mask->height) {
            entry.dissolveBase = std::move(*base);
            entry.dissolveMask = std::move(*mask);
        }
    }
    if (type == "sheep") {  // the fleece: a second model with its own (grey) picture, which is coloured by the sheep's dye
        std::string woolError;
        const std::string woolPicture = baby ? "textures/entity/sheep/sheep_wool_baby.png" : "textures/entity/sheep/sheep_wool.png";
        const auto woolImage = readPicture(woolPicture);
        if (auto wool = loadEntityModel(dataDir_, baby ? "minecraft:sheep_baby#wool" : "minecraft:sheep#wool", woolError); wool && woolImage && !woolImage->empty()) {
            entry.wool = std::move(*wool);
            entry.woolTexture = std::make_unique<Texture2D>(*woolImage, FilterMode::Nearest);
        }
    }
    if (type == "sheep" && !baby) {  // SheepWoolUndercoatLayer: the fur under the fleece (no baby one), dyed with the fleece
        std::string undercoatError;
        const auto undercoatImage = readPicture("textures/entity/sheep/sheep_wool_undercoat.png");
        if (auto undercoat = loadEntityModel(dataDir_, "minecraft:sheep#wool_undercoat", undercoatError); undercoat && undercoatImage && !undercoatImage->empty()) {
            entry.undercoat = std::move(*undercoat);
            entry.undercoatTexture = std::make_unique<Texture2D>(*undercoatImage, FilterMode::Nearest);
        }
    }
    if (!baby && (type == "horse" || type == "donkey" || type == "mule" || type == "pig" || type == "strider" || type == "camel" || type == "camel_husk" || type == "nautilus" || type == "zombie_nautilus")) {  // SimpleEquipmentLayer: the saddle (CamelRenderer: camel#saddle)
        std::string saddleError;
        const std::string wears = type == "zombie_nautilus" ? std::string("nautilus") : type;
        const auto saddleImage = readPicture("textures/entity/equipment/" + wears + "_saddle/saddle.png");
        if (auto saddle = loadEntityModel(dataDir_, "minecraft:" + wears + "#saddle", saddleError); saddle && saddleImage && !saddleImage->empty()) {
            entry.saddle = std::move(*saddle);
            entry.saddleTexture = std::make_unique<Texture2D>(*saddleImage, FilterMode::Nearest);
        }
    }
    if (!baby && type == "happy_ghast") {  // HappyGhastRenderer: the harness over the body (SimpleEquipmentLayer, a picture by its colour) and the ropes (RopesLayer)
        std::string harnessError, ropesError;
        if (auto harness = loadEntityModel(dataDir_, "minecraft:happy_ghast_harness#main", harnessError)) entry.harness = std::move(*harness);
        if (auto ropes = loadEntityModel(dataDir_, "minecraft:happy_ghast_ropes#main", ropesError)) entry.ropes = std::move(*ropes);
        if (const auto ropesImage = readPicture("textures/entity/ghast/happy_ghast_ropes.png"); ropesImage && !ropesImage->empty()) {
            entry.ropesTexture = std::make_unique<Texture2D>(*ropesImage, FilterMode::Nearest);
        }
        static const char* const kColours[16] = {"white", "orange", "magenta", "light_blue", "yellow", "lime", "pink", "gray",
                                                 "light_gray", "cyan", "purple", "blue", "brown", "green", "red", "black"};
        for (const char* colour : kColours) {
            const std::string name = std::string(colour) + "_harness";
            const auto harness = readPicture("textures/entity/equipment/happy_ghast_body/" + name + ".png");
            entry.harnessTextures[name] = harness && !harness->empty() ? std::make_unique<Texture2D>(*harness, FilterMode::Nearest) : nullptr;
        }
    }
    if (type == "breeze") {  // the whirl under it is a second model with its own picture (BreezeWindLayer)
        std::string windError;
        auto wind = loadEntityModel(dataDir_, "minecraft:breeze#wind", windError);
        const auto windImage = readPicture("textures/entity/breeze/breeze_wind.png");
        if (wind && windImage && !windImage->empty()) {
            std::erase_if(wind->children, [](const EntityPart& part) { return part.name != "wind_body"; });
            entry.outer = std::move(*wind);
            entry.outerTexture = std::make_unique<Texture2D>(*windImage, FilterMode::Nearest);
        }
    }
    if (type == "creeper") {  // the inflated model the charge is drawn on (CreeperPowerLayer)
        std::string chargeError;
        auto armor = loadEntityModel(dataDir_, "minecraft:creeper#armor", chargeError);
        const auto image = readPicture("textures/entity/creeper/creeper_armor.png");
        if (armor && image && !image->empty()) {
            entry.charge = std::move(*armor);
            entry.chargeTexture = std::make_unique<Texture2D>(*image, FilterMode::Nearest);
            entry.chargeTexture->bind(0);  // (its picture slides round: it has to repeat)
            gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_WRAP_S, static_cast<gl::GLint>(gl::REPEAT));
            gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_WRAP_T, static_cast<gl::GLint>(gl::REPEAT));
        }
    }
    if (type == "wither") {  // WitherArmorLayer (an EnergySwirlLayer): the swirl over a wither at half health, from its own model and picture
        std::string armorError;
        auto armor = loadEntityModel(dataDir_, "minecraft:wither#armor", armorError);
        const auto image = readPicture("textures/entity/wither/wither_armor.png");
        if (armor && image && !image->empty()) {
            entry.charge = std::move(*armor);
            entry.chargeTexture = std::make_unique<Texture2D>(*image, FilterMode::Nearest);
            entry.chargeTexture->bind(0);  // (the swirl slides round: it has to repeat)
            gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_WRAP_S, static_cast<gl::GLint>(gl::REPEAT));
            gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_WRAP_T, static_cast<gl::GLint>(gl::REPEAT));
        }
    }
    if (type == "sulfur_cube") {  // the shell (SulfurCubeRenderer's own model), with its own picture
        std::string outerError;
        const auto shell = readPicture(baby ? "textures/entity/sulfur_cube/sulfur_cube_outer_small.png" : "textures/entity/sulfur_cube/sulfur_cube_outer.png");
        if (auto outer = loadEntityModel(dataDir_, baby ? "minecraft:sulfur_cube_small#main" : "minecraft:sulfur_cube#main", outerError); outer && shell && !shell->empty()) {
            entry.outer = std::move(*outer);
            entry.outerTexture = std::make_unique<Texture2D>(*shell, FilterMode::Nearest);
        }
    }
    if (type == "slime") {  // the see-through shell round the little one (SlimeOuterLayer)
        std::string outerError;
        if (auto outer = loadEntityModel(dataDir_, "minecraft:slime#outer", outerError)) entry.outer = std::move(*outer);
    }
    // The clothes over a skeleton kind or a drowned (SkeletonClothingLayer, DrownedOuterLayer): a second, slightly larger model.
    if (type == "drowned" || type == "stray" || type == "bogged") {
        const std::string clothes = type == "drowned" ? std::string("zombie/drowned_outer_layer") + (baby ? "_baby" : "") : "skeleton/" + type + "_overlay";
        std::string clothesError;
        auto outer = loadEntityModel(dataDir_, "minecraft:" + type + (baby && type == "drowned" ? "_baby" : "") + "#outer", clothesError);
        const auto clothesImage = readPicture("textures/entity/" + clothes + ".png");
        if (outer && clothesImage && !clothesImage->empty()) {
            entry.clothes = std::move(*outer);
            entry.clothesTexture = std::make_unique<Texture2D>(*clothesImage, FilterMode::Nearest);
        }
    }
    if (type == "villager" || type == "zombie_villager") {  // a layer that covers the hat is drawn on the model without one
        std::string noHatError;
        if (auto bare = loadEntityModel(dataDir_, "minecraft:" + type + (baby ? "_baby" : "") + "_no_hat#main", noHatError)) entry.clothes = std::move(*bare);
    }
    const std::string eyes = type == "enderman" ? "enderman/enderman_eyes"
                             : type == "spider" || type == "cave_spider" ? "spider/spider_eyes"
                             : type == "phantom" ? "phantom/phantom_eyes" : type == "ender_dragon" ? "enderdragon/dragon_eyes"
                             : type == "breeze" ? "breeze/breeze_eyes" : type == "creaking" ? "creaking/creaking_eyes"
                             : type == "copper_golem" ? std::string("copper_golem/copper_golem_eyes") + (variant == 1 ? "_exposed" : variant == 2 ? "_weathered" : variant == 3 ? "_oxidized" : "")
                                                      : "";
    if (!eyes.empty()) {
        if (const auto eyesImage = readPicture("textures/entity/" + eyes + ".png"); eyesImage && !eyesImage->empty()) {
            entry.eyesTexture = std::make_unique<Texture2D>(*eyesImage, FilterMode::Nearest);
        }
    }
    if (type == "warden") {  // WardenRenderer: the bioluminescent picture and the two pulsating spots
        const char* glowPictures[3] = {"warden/warden_bioluminescent_layer", "warden/warden_pulsating_spots_1", "warden/warden_pulsating_spots_2"};
        for (std::size_t i = 0; i < 3; ++i) {
            if (const auto glowImage = readPicture(std::string("textures/entity/") + glowPictures[i] + ".png"); glowImage && !glowImage->empty()) {
                entry.wardenGlow[i] = std::make_unique<Texture2D>(*glowImage, FilterMode::Nearest);
            }
        }
        if (const auto heartImage = readPicture("textures/entity/warden/warden_heart.png"); heartImage && !heartImage->empty()) {
            entry.wardenHeart = std::make_unique<Texture2D>(*heartImage, FilterMode::Nearest);
        }
    }
    entry.ok = true;
    return entry;
}

void MobRenderer::render(const Matrix4f& viewProj, const std::array<double, 3>& cam, const std::string& type, const MobPose& pose,
                         const std::array<float, 3>& fogColor, const std::array<float, 2>& fogRange, const std::array<float, 2>& envFog, MobHands* hands) {
    Loaded& loaded = load(type, pose.baby, pose.variant, pose.toast);
    if (!loaded.ok) return;
    EntityPart model = loaded.kind == 'S' && (pose.standFlags & 1) != 0 && loaded.small ? *loaded.small : loaded.model;  // posed on a copy
    if (loaded.kind == 'S') {  // ArmorStandModel.setupAnim: every part turned as the pose says; the sticks follow the body; arms and the base plate only when the flags say so
        const auto turn = [&](const char* name, const std::array<float, 3>& degrees) {
            if (EntityPart* part = model.find(name)) part->rotation = {degrees[0] * kDegrees, degrees[1] * kDegrees, degrees[2] * kDegrees};
        };
        turn("head", pose.standPose[0]);
        turn("body", pose.standPose[1]);
        turn("left_arm", pose.standPose[2]);
        turn("right_arm", pose.standPose[3]);
        turn("left_leg", pose.standPose[4]);
        turn("right_leg", pose.standPose[5]);
        for (const char* stick : {"right_body_stick", "left_body_stick", "shoulder_stick"}) turn(stick, pose.standPose[1]);
        const bool arms = (pose.standFlags & 4) != 0, plate = (pose.standFlags & 8) == 0;
        model.children.erase(std::remove_if(model.children.begin(), model.children.end(), [&](const EntityPart& c) { return (!arms && (c.name == "left_arm" || c.name == "right_arm")) || (!plate && c.name == "base_plate"); }),
                             model.children.end());
    }
    const float p = pose.walkPosition * 0.6662f, s = pose.walkSpeed;
    if (loaded.kind == 'a' || loaded.kind == 'b' || loaded.kind == 'q' || loaded.kind == 's') {
        if (EntityPart* head = model.find("head")) {
            head->rotation[1] = pose.headYaw * kDegrees;
            head->rotation[0] = pose.headPitch * kDegrees;
        }
    }
    if (loaded.kind == 'D' && pose.flight != nullptr) poseDragon(model, pose);
    if (loaded.kind == 'C') {  // EndCrystalModel.setupAnim: the base keeps its place; the glasses turn about Y, and about the diagonal (a third of a turn), and the outer one bobs on the base
        const double age = pose.ageTicks;
        const double f = age * 3.0;                                                              // (the game's f: ageInTicks * 3, degrees)
        const double g = std::sin(age * 0.2) / 2.0 + 0.5;                                        // EndCrystalRenderer.getY
        const double bob = (0.4 * (g * g + g) - 1.4) * 16.0 * 0.5;                               // (it is in blocks; the model is in sixteenths)
        const double s45 = std::sin(kPi / 4.0);
        const Mat3 tilt = rotationAbout({s45, 0.0, s45}, static_cast<double>(kPi) / 3.0);        // Quaternionf.rotateAxis(kPi/3, SIN_45, 0, SIN_45)
        const Mat3 spin = rotationAboutY(f * static_cast<double>(kDegrees));
        if (EntityPart* part = model.find("outer_glass")) {  // Axis.YP.rotationDegrees(f).rotateAxis(...): turned about Y, then about the diagonal
            part->offset[1] = 24.0f + static_cast<float>(bob);
            setEuler(*part, multiply(spin, tilt));
        }
        if (EntityPart* part = model.find("base"); part != nullptr && pose.crystalHidesBase) part->polygons.clear();
        if (EntityPart* part = model.find("inner_glass")) setEuler(*part, multiply(tilt, spin));
        if (EntityPart* part = model.find("cube")) setEuler(*part, multiply(tilt, spin));
    }
    if (loaded.kind == 'B') {  // BoatModel.setupAnim (animatePaddle): each oar is turned by how far it has rowed (the right one keeps its own quarter turn round)
        const auto paddle = [&model](const char* name, float rowing, bool right) {
            EntityPart* part = model.find(name);
            if (part == nullptr) return;
            const auto lerp = [](float t, float from, float to) { return from + std::clamp(t, 0.0f, 1.0f) * (to - from); };
            part->rotation[0] = lerp((std::sin(-rowing) + 1.0f) / 2.0f, -kPi / 3.0f, -kPi / 12.0f);
            const float sweep = lerp((std::sin(-rowing + 1.0f) + 1.0f) / 2.0f, -kPi / 4.0f, kPi / 4.0f);
            part->rotation[1] = right ? kPi - sweep : sweep;
        };
        paddle("left_paddle", pose.paddleRowing[0], false);
        paddle("right_paddle", pose.paddleRowing[1], true);
    }
    if (type == "chicken") {  // ChickenModel.setupAnim: each wing hangs out by the beat, (sin(flap) + 1) * flapSpeed: the right one up, the left one down
        const float beat = (std::sin(pose.chickenFlap) + 1.0f) * pose.chickenFlapSpeed;
        if (EntityPart* wing = model.find("right_wing")) wing->rotation[2] = beat;
        if (EntityPart* wing = model.find("left_wing")) wing->rotation[2] = -beat;
    }
    if (type == "spider" || type == "cave_spider") {  // SpiderModel.setupAnim: four pairs of legs. Each pair turns on Y by -cos(2p + k) * 0.4 * s and lifts on Z by |sin(p + k) * 0.4| * s,
        // k being 0, pi, pi/2 and 3pi/2 from the back pair to the front. The right leg of a pair takes the swing, the left one the opposite of it.
        const char* right[4] = {"right_hind_leg", "right_middle_hind_leg", "right_middle_front_leg", "right_front_leg"};
        const char* left[4] = {"left_hind_leg", "left_middle_hind_leg", "left_middle_front_leg", "left_front_leg"};
        const float phase[4] = {0.0f, kPi, kPi / 2.0f, 3.0f * kPi / 2.0f};
        for (int i = 0; i < 4; ++i) {
            const float turn = -std::cos(2.0f * p + phase[i]) * 0.4f * s;
            const float lift = std::abs(std::sin(p + phase[i]) * 0.4f) * s;
            if (EntityPart* leg = model.find(right[i])) {
                leg->rotation[1] += turn;
                leg->rotation[2] += lift;
            }
            if (EntityPart* leg = model.find(left[i])) {
                leg->rotation[1] -= turn;
                leg->rotation[2] -= lift;
            }
        }
    }
    if (type == "wolf") {  // WolfModel.setupAnim: the tail swings with the walk (not while angry), and Wolf.getTailAngle sets how it is held
        float tailAngle = 0.62831855f;  // a wild wolf's tail
        if (pose.angry) tailAngle = 1.5393804f;
        else if (pose.tamed) tailAngle = (0.55f - (1.0f - pose.healthFraction) * 0.4f) * kPi;  // a tamed wolf's tail lifts as it loses health
        if (EntityPart* tail = model.find("tail")) {
            tail->rotation[1] = pose.angry ? 0.0f : std::cos(p) * 1.4f * s;
            tail->rotation[0] = tailAngle;
        }
    }
    if (type == "sheep" && pose.eatTick > 0) {  // SheepModel.setupAnim while it grazes: Sheep.getHeadEatPositionScale sinks the head, getHeadEatAngleScale sets its pitch
        const int t = pose.eatTick;
        const float d = pose.eatPartial;
        float dip = 1.0f;  // (4 to 36 ticks in, the head stays down)
        if (t < 4) dip = (static_cast<float>(t) - d) / 4.0f;
        else if (t > 36) dip = (40.0f - static_cast<float>(t) + d) / 4.0f;
        float angle = 0.62831855f;  // (the graze's start and end hold this pitch)
        if (t > 4 && t <= 36) angle = 0.62831855f + 0.21991149f * std::sin(28.7f * ((static_cast<float>(t) - 4.0f - d) / 32.0f));
        if (EntityPart* head = model.find("head")) {
            head->offset[1] += dip * 9.0f * (pose.baby ? 0.5f : 1.0f);  // (a lamb's head is at its age scale, as the game's is)
            head->rotation[0] = angle;
        }
    }
    if (type == "blaze") {  // BlazeModel.setupAnim: twelve rods in three rings, each on a circle round the body that turns with the age. The game assigns
        // each rod's x, y and z outright (not added to the base), so they are set here the same way.
        const float age = static_cast<float>(pose.ageTicks);
        auto rod = [&](int i, float y, float radius, float angle) {
            if (EntityPart* part = model.find(("part" + std::to_string(i)).c_str())) {
                part->offset[0] = radius * std::cos(angle);
                part->offset[1] = y;
                part->offset[2] = radius * std::sin(angle);
            }
        };
        float turn = age * kPi * -0.1f;  // the inner ring of four, 9 pixels out, bobbing 2 pixels below the middle
        for (int i = 0; i < 4; ++i, turn += kPi / 2.0f) rod(i, -2.0f + std::cos((static_cast<float>(i) * 2.0f + age) * 0.25f), 9.0f, turn);
        turn = kPi / 4.0f + age * kPi * 0.03f;  // the middle ring, 7 pixels out, 2 pixels above
        for (int i = 4; i < 8; ++i, turn += kPi / 2.0f) rod(i, 2.0f + std::cos((static_cast<float>(i) * 2.0f + age) * 0.25f), 7.0f, turn);
        turn = 0.47123894f + age * kPi * -0.05f;  // the outer ring, 5 pixels out, 11 pixels up and rising and falling slowly
        for (int i = 8; i < 12; ++i, turn += kPi / 2.0f) rod(i, 11.0f + std::cos((static_cast<float>(i) * 1.5f + age) * 0.5f), 5.0f, turn);
    }
    if (type == "ghast") {  // GhastModel.setupAnim (animateTentacles): the nine tentacles sway, each a little behind the last: 0.2 * sin(0.3 * age + i) + 0.4
        const float age = static_cast<float>(pose.ageTicks);
        for (int i = 0; i < 9; ++i) {
            if (EntityPart* tentacle = model.find(("tentacle" + std::to_string(i)).c_str())) tentacle->rotation[0] = std::sin(age * 0.3f + static_cast<float>(i)) * 0.2f + 0.4f;
        }
    }
    if (type == "phantom") {  // PhantomModel.setupAnim: the wings beat on flapTime (the id times 3, Phantom.getUniqueFlapTickOffset, plus the age)
        // at 7.448451 degrees a tick, each wing folds 16 degrees either way (the two tips alike), and the tail bobs at twice the beat.
        const float flap = (static_cast<float>(pose.entityId * 3) + static_cast<float>(pose.ageTicks)) * 7.448451f * kDegrees;
        const float wing = std::cos(flap) * 16.0f * kDegrees;
        const float tail = -(5.0f + std::cos(flap * 2.0f) * 5.0f) * kDegrees;
        if (EntityPart* part = model.find("left_wing_base")) part->rotation[2] = wing;
        if (EntityPart* part = model.find("left_wing_tip")) part->rotation[2] = wing;
        if (EntityPart* part = model.find("right_wing_base")) part->rotation[2] = -wing;
        if (EntityPart* part = model.find("right_wing_tip")) part->rotation[2] = -wing;
        if (EntityPart* part = model.find("tail_base")) part->rotation[0] = tail;
        if (EntityPart* part = model.find("tail_tip")) part->rotation[0] = tail;
    }
    if (type == "vex") {  // VexModel.setupAnim (the uncharged pose; a charging vex, variant 1, has its arms set by the hand's charge, which is not drawn)
        const float age = static_cast<float>(pose.ageTicks);
        const bool charging = pose.variant == 1;
        const float arm = 0.62831855f + std::cos(age * 5.5f * kDegrees) * 0.1f;
        if (!charging) {
            if (EntityPart* part = model.find("right_arm")) part->rotation[2] = arm;
            if (EntityPart* part = model.find("left_arm")) part->rotation[2] = -arm;
        }
        if (EntityPart* part = model.find("body")) part->rotation[0] = charging ? 0.0f : 0.15707964f;
        const float sweep = 1.0995574f + std::cos(age * 45.836624f * kDegrees) * kDegrees * 16.2f;  // the wings beat on the yaw, 16.2 degrees either way
        if (EntityPart* part = model.find("left_wing")) { part->rotation = {0.47123888f, sweep, -0.47123888f}; }
        if (EntityPart* part = model.find("right_wing")) { part->rotation = {0.47123888f, -sweep, 0.47123888f}; }
    }
    if (type == "strider") {  // StriderModel.setupAnim's legs and rocking body: the same whether it is ridden or not (only the body's own turn differs, and is left out)
        // The walk position is taken raw; the speed is capped at a quarter (Math.min(speed, 0.25)).
        const float pos = pose.walkPosition, speed = std::min(pose.walkSpeed, 0.25f);
        if (EntityPart* part = model.find("body")) part->rotation[2] = 0.1f * std::sin(pos * 1.5f) * 4.0f * speed;
        if (EntityPart* leg = model.find("left_leg")) {
            leg->rotation[0] = std::sin(pos * 1.5f * 0.5f) * 2.0f * speed;
            leg->rotation[2] = 0.17453292f * std::cos(pos * 1.5f * 0.5f) * speed;
        }
        if (EntityPart* leg = model.find("right_leg")) {
            leg->rotation[0] = std::sin(pos * 1.5f * 0.5f + kPi) * 2.0f * speed;
            leg->rotation[2] = 0.17453292f * std::cos(pos * 1.5f * 0.5f + kPi) * speed;
        }
    }
    if (type == "bee" && !pose.onGround) {  // BeeModel.setupAnim in the air: the wings beat on the age, the legs fold to a quarter turn, and a calm bee's bone bobs
        const float age = static_cast<float>(pose.ageTicks);
        EntityPart* rightWing = model.find("right_wing");
        EntityPart* leftWing = model.find("left_wing");
        const float beat = std::cos(age * 120.32113f * kDegrees) * kPi * 0.15f;
        if (rightWing != nullptr) { rightWing->rotation[1] = 0.0f; rightWing->rotation[2] = beat; }
        if (leftWing != nullptr && rightWing != nullptr) {
            leftWing->rotation = {rightWing->rotation[0], 0.0f, -beat};
        }
        for (const char* leg : {"front_legs", "middle_legs", "back_legs"}) {
            if (EntityPart* part = model.find(leg)) part->rotation[0] = 0.7853982f;
        }
        if (!pose.angry) {  // BeeModel.bobUpAndDown(cos(0.18 * age), age): the bone tilts and rises and falls; the legs follow
            const float bob = std::cos(age * 0.18f);
            if (EntityPart* bone = model.find("bone")) {
                bone->rotation[0] = 0.1f + bob * kPi * 0.025f;
                bone->offset[1] -= bob * 0.9f;
            }
            if (EntityPart* part = model.find("front_legs")) part->rotation[0] = -bob * kPi * 0.1f + 0.3926991f;
            if (EntityPart* part = model.find("back_legs")) part->rotation[0] = -bob * kPi * 0.05f + 0.7853982f;
        }
    }
    if (type == "turtle") {  // TurtleModel.setupAnim, laying an egg left out (Falcon keeps no such state): on land the front legs turn and the hind legs
        // sway at five times the raw walk position, and in the water the hind legs and front flippers paddle. Falcon takes 'on land' as standing on the ground.
        const float pos = pose.walkPosition, speed = pose.walkSpeed;
        if (pose.onGround) {
            const float wave = std::cos(pos * 5.0f);
            if (EntityPart* leg = model.find("right_front_leg")) leg->rotation[1] = -wave * 8.0f * speed;
            if (EntityPart* leg = model.find("left_front_leg")) leg->rotation[1] = wave * 8.0f * speed;
            if (EntityPart* leg = model.find("right_hind_leg")) leg->rotation[1] = -wave * 3.0f * speed;
            if (EntityPart* leg = model.find("left_hind_leg")) leg->rotation[1] = wave * 3.0f * speed;
        } else {
            const float stroke = std::cos(pos * 0.6662f * 0.6f) * (0.5f * speed);
            if (EntityPart* leg = model.find("right_hind_leg")) leg->rotation[0] = stroke;
            if (EntityPart* leg = model.find("left_hind_leg")) leg->rotation[0] = -stroke;
            if (EntityPart* leg = model.find("right_front_leg")) leg->rotation[2] = -stroke;
            if (EntityPart* leg = model.find("left_front_leg")) leg->rotation[2] = stroke;
        }
    }
    const float swingA = std::cos(p) * 1.4f * s, swingB = std::cos(p + kPi) * 1.4f * s;
    if (loaded.kind == 'q') {  // QuadrupedModel.setupAnim: the legs on a diagonal go together
        // (an adult camel is not a quadruped: CamelModel's walk is the keyed one in mob_anim.cpp, so the legs are not swung here)
        const bool keyedCamel = (type == "camel" || type == "camel_husk") && !pose.baby;
        if (!keyedCamel) {
            if (EntityPart* leg = model.find("right_hind_leg")) leg->rotation[0] = swingA;
            if (EntityPart* leg = model.find("left_hind_leg")) leg->rotation[0] = swingB;
            if (EntityPart* leg = model.find("right_front_leg")) leg->rotation[0] = swingB;
            if (EntityPart* leg = model.find("left_front_leg")) leg->rotation[0] = swingA;
        }
        if (type == "hoglin") {  // HoglinModel.setupAnim's walk, on the raw walk position: the ears flap with the stride, and the legs step in pairs at 1.2 times
            // the stride (each hind leg copies the front leg across from it). The headbutt is not drawn: it needs an attack timer Falcon does not keep.
            const float pos = pose.walkPosition, speed = pose.walkSpeed;
            if (EntityPart* ear = model.find("right_ear")) ear->rotation[2] = -0.6981317f - speed * std::sin(pos);
            if (EntityPart* ear = model.find("left_ear")) ear->rotation[2] = 0.6981317f + speed * std::sin(pos);
            const float rightFront = std::cos(pos) * 1.2f * speed, leftFront = std::cos(pos + kPi) * 1.2f * speed;
            if (EntityPart* leg = model.find("right_front_leg")) leg->rotation[0] = rightFront;
            if (EntityPart* leg = model.find("left_front_leg")) leg->rotation[0] = leftFront;
            if (EntityPart* leg = model.find("right_hind_leg")) leg->rotation[0] = leftFront;
            if (EntityPart* leg = model.find("left_hind_leg")) leg->rotation[0] = rightFront;
        }
        if (type == "wolf" && pose.sitting) {  // WolfModel.setSittingPose (the walk does not run while it sits): the body tips up on its hind legs, which fold under,
            // and the front legs stand straight. The game's ageScale is 1 here: a lamb is drawn as the grown model at half size (see the scale).
            if (EntityPart* part = model.find("body")) { part->offset[1] += 4.0f; part->offset[2] -= 2.0f; part->rotation[0] = 0.7853982f; }
            if (EntityPart* part = model.find("tail")) { part->offset[1] += 9.0f; part->offset[2] -= 2.0f; }
            for (const char* name : {"right_hind_leg", "left_hind_leg"}) {
                if (EntityPart* part = model.find(name)) { part->offset[1] += 6.7f; part->offset[2] -= 5.0f; part->rotation[0] = 4.712389f; }
            }
            if (EntityPart* part = model.find("right_front_leg")) { part->offset[0] += 0.01f; part->offset[1] += 1.0f; part->rotation[0] = 5.811947f; }
            if (EntityPart* part = model.find("left_front_leg")) { part->offset[0] -= 0.01f; part->offset[1] += 1.0f; part->rotation[0] = 5.811947f; }
        }
        // AdultCatModel (AbstractFelineModel and AdultFelineModel.setupAnim, the part lying down on a bed): the head turns and drops, the front
        // legs reach, the hind legs fold under, and the tail lies out; the relaxed head then tips back. The adult's age scale is 1; a kitten is not drawn so.
        if (type == "cat" && !pose.baby && pose.lieDown > 0.0f) {
            const float lie = pose.lieDown;
            if (EntityPart* part = model.find("head")) {
                part->rotation[2] += (-1.2707963f - part->rotation[2]) * lie;
                part->rotation[1] += (1.2707963f - part->rotation[1]) * lie;
            }
            if (EntityPart* part = model.find("left_front_leg")) part->rotation[0] = -1.2707963f;
            if (EntityPart* part = model.find("right_front_leg")) {
                part->rotation[0] = -0.47079635f;
                part->rotation[2] = -0.2f;
                part->offset[0] += 1.0f;
            }
            if (EntityPart* part = model.find("left_hind_leg")) part->rotation[0] = -0.4f;
            if (EntityPart* part = model.find("right_hind_leg")) {
                part->rotation[0] = 0.5f;
                part->rotation[2] = -0.5f;
                part->offset[0] += 0.8f;
                part->offset[1] += 2.0f;
            }
            if (EntityPart* part = model.find("tail1")) part->rotation[0] += (0.8f - part->rotation[0]) * pose.lieDownTail;
            if (EntityPart* part = model.find("tail2")) part->rotation[0] += (-0.4f - part->rotation[0]) * pose.lieDownTail;
        }
        if (type == "cat" && !pose.baby && pose.relaxOne > 0.0f) {
            if (EntityPart* part = model.find("head")) part->rotation[0] += (-0.58177644f - part->rotation[0]) * pose.relaxOne;
        }
    } else if ((loaded.kind == 'a' || loaded.kind == 'b') && type != "creaking" && type != "copper_golem") {  // HumanoidModel.setupAnim (a creaking and a copper golem have their own models: mob_anim.cpp's walks)
        if (EntityPart* leg = model.find("right_leg")) leg->rotation[0] = swingA;
        if (EntityPart* leg = model.find("left_leg")) leg->rotation[0] = swingB;
        if (type == "iron_golem") {  // IronGolemModel.setupAnim's walk: Mth.triangleWave of the walk position, 13 long, swings the arms and legs, scaled by the speed
            // (an offered flower raises the right arm instead, which is not drawn here; an attack is not simulated, so it does not take the arms either)
            const float pos = pose.walkPosition, speed = pose.walkSpeed;
            const float wave = (std::abs(std::fmod(pos, 13.0f) - 6.5f) - 3.25f) / 3.25f;  // Mth.triangleWave(pos, 13)
            if (!pose.flowerOffered) {
                if (EntityPart* arm = model.find("right_arm")) arm->rotation[0] = (-0.2f + 1.5f * wave) * speed;
                if (EntityPart* arm = model.find("left_arm")) arm->rotation[0] = (-0.2f - 1.5f * wave) * speed;
            }
            if (EntityPart* leg = model.find("right_leg")) { leg->rotation[0] = -1.5f * wave * speed; leg->rotation[1] = 0.0f; }
            if (EntityPart* leg = model.find("left_leg")) { leg->rotation[0] = 1.5f * wave * speed; leg->rotation[1] = 0.0f; }
        }
        // HumanoidModel's BOW_AND_ARROW hold (AbstractSkeleton: aggressive with a bow): both arms level with the head, the right one turned -0.1 and the
        // left 0.5 radians from its look, and both raised by pi/2 less the head's pitch.
        if ((type == "skeleton" || type == "stray" || type == "bogged" || type == "parched") && pose.aggressive && pose.mainHand == "bow") {
            const float yaw = pose.headYaw * kDegrees, pitch = pose.headPitch * kDegrees;
            if (EntityPart* arm = model.find("right_arm")) { arm->rotation[0] = -kPi / 2.0f + pitch; arm->rotation[1] = yaw - 0.1f; }
            if (EntityPart* arm = model.find("left_arm")) { arm->rotation[0] = -kPi / 2.0f + pitch; arm->rotation[1] = yaw + 0.5f; }
        }
        if (type == "witch") {  // WitchModel.setupAnim: the legs swing at half stride, and the nose sways with the age, at 0.01 * (entityId % 10) a tick, 4.5 degrees
            if (EntityPart* leg = model.find("right_leg")) leg->rotation[0] *= 0.5f;
            if (EntityPart* leg = model.find("left_leg")) leg->rotation[0] *= 0.5f;
            const float pace = 0.01f * static_cast<float>(pose.entityId % 10);
            if (EntityPart* nose = model.find("nose")) nose->rotation[0] = std::sin(static_cast<float>(pose.ageTicks) * pace) * 4.5f * kDegrees;
        }
        if (type == "villager") {  // VillagerModel.setupAnim: the legs swing at half the humanoid stride, and their pivots are set to y = 0 each frame
            if (EntityPart* leg = model.find("right_leg")) { leg->rotation[0] *= 0.5f; leg->offset[1] = 0.0f; }
            if (EntityPart* leg = model.find("left_leg")) { leg->rotation[0] *= 0.5f; leg->offset[1] = 0.0f; }
        }
        EntityPart* rightArm = model.find("right_arm");
        EntityPart* leftArm = model.find("left_arm");
        const float age = static_cast<float>(pose.ageTicks);
        if (loaded.kind == 'a') {  // AnimationUtils.animateZombieArms: out in front, with the little drift of the arms
            if (rightArm != nullptr) {
                rightArm->rotation[0] = -kPi / 2.0f + std::sin(age * 0.067f) * 0.05f;
                rightArm->rotation[1] = -0.1f;
                rightArm->rotation[2] = std::cos(age * 0.09f) * 0.05f + 0.05f;
            }
            if (leftArm != nullptr) {
                leftArm->rotation[0] = -kPi / 2.0f - std::sin(age * 0.067f) * 0.05f;
                leftArm->rotation[1] = 0.1f;
                leftArm->rotation[2] = -(std::cos(age * 0.09f) * 0.05f + 0.05f);
            }
        } else {
            if (rightArm != nullptr) rightArm->rotation[0] = std::cos(p + kPi) * 2.0f * s * 0.5f;
            if (leftArm != nullptr) leftArm->rotation[0] = std::cos(p) * 2.0f * s * 0.5f;
        }
        if (type == "skeleton" || type == "stray" || type == "bogged" || type == "wither_skeleton") {  // AbstractSkeletonModel.holdWeaponHigh / poseRightArm: a bow is held out in front
            if (pose.mainHand == "bow") {
                if (rightArm != nullptr) { rightArm->rotation[0] = -kPi / 2.0f; rightArm->rotation[1] = 0.0f; rightArm->rotation[2] = 0.0f; }
                if (leftArm != nullptr) { leftArm->rotation[0] = -kPi / 2.0f; leftArm->rotation[1] = 0.3f; leftArm->rotation[2] = 0.0f; }
            }
        }
        if (type == "drowned" && pose.aggressive && pose.mainHand == "trident") {  // HumanoidModel.poseRightArm, THROW_TRIDENT (DrownedRenderer): the arm is cocked back from its walk swing, with no turn. animateZombieArms leaves a throwing arm alone, so this comes after the zombie arms above.
            if (rightArm != nullptr) {
                const float walkSwing = std::cos(p + kPi) * 2.0f * s * 0.5f;
                rightArm->rotation[0] = walkSwing * 0.5f - kPi;
                rightArm->rotation[1] = 0.0f;
            }
        }
    }
    if (isIllager(type)) poseIllager(type, model, pose);
    animateMobModel(type, model, pose);
    if (type == "enderman") {  // EndermanModel.setupAnim, after HumanoidModel's walk: each limb's swing is halved, and kept within 0.4 radians either way
        for (const char* name : {"right_arm", "left_arm", "right_leg", "left_leg"}) {
            if (EntityPart* limb = model.find(name)) limb->rotation[0] = std::clamp(limb->rotation[0] * 0.5f, -0.4f, 0.4f);
        }
    }
    if (type == "enderman" && pose.carrying) {  // EndermanModel.setupAnim: both arms forward under the block
        if (EntityPart* arm = model.find("right_arm")) arm->rotation = {-0.5f, arm->rotation[1], 0.05f};
        if (EntityPart* arm = model.find("left_arm")) arm->rotation = {-0.5f, arm->rotation[1], -0.05f};
    }
    if (type == "enderman" && pose.creepy) {  // EndermanModel.setupAnim, isCreepy: the head drops 5 and the hat is lifted 5 in its place, so the hat stays put
        if (EntityPart* head = model.find("head")) head->offset[1] -= 5.0f;
        if (EntityPart* hat = model.find("hat")) hat->offset[1] += 5.0f;
    }
    if (type == "mannequin" && pose.stance == 1) {  // HumanoidModel.setupAnim, crouching
        if (EntityPart* body = model.find("body")) {
            body->rotation[0] = 0.5f;
            body->offset[1] += 3.2f;
        }
        if (EntityPart* head = model.find("head")) head->offset[1] += 4.2f;
        for (const char* name : {"right_arm", "left_arm"}) {
            if (EntityPart* arm = model.find(name)) {
                arm->rotation[0] += 0.4f;
                arm->offset[1] += 3.2f;
            }
        }
        for (const char* name : {"right_leg", "left_leg"}) {
            if (EntityPart* leg = model.find(name)) {
                leg->offset[1] += 0.2f;
                leg->offset[2] += 4.0f;
            }
        }
    }
    if (type == "sulfur_cube" && pose.carrying) model.children.clear();  // (the block takes the inside's place)
    // (a baby is drawn at half its species' size: AgeableMob's scale, which the game applies to the whole model, the 1.501 drop included)
    // (SulfurCubeRenderer.scale: its size, halved again when grown, comes to one either way; the cube sits 0.9175 or 1.1775 up in its own space)
    const double k = type == "sulfur_cube" ? 1.0 : static_cast<double>(loaded.scale) * static_cast<double>(pose.scale);
    const double drop = type == "sulfur_cube" ? -1.501 + (pose.baby ? 1.1775 : 0.9175) : type == "cushion" ? -0.25 : -1.501;  // (CushionRenderer lifts it a quarter block)
    Xf entity;
    if (loaded.kind == 'B') {  // BoatRenderer: up by 0.375, turned about Y, rocking where it was hit, the model's y-down mirrored space flipped, and a quarter turn
        entity = mul(scaling({-1.0, -1.0, 1.0}), rotY(90.0 * static_cast<double>(kDegrees)));
        entity = mul(rotX(static_cast<double>(pose.boatShake) * static_cast<double>(kDegrees)), entity);
        entity = mul(rotY((180.0 - static_cast<double>(pose.bodyYaw)) * static_cast<double>(kDegrees)), entity);
        entity = mul(translation({0.0, 0.375, 0.0}), entity);
    } else if (loaded.kind == 'M') {  // AbstractMinecartRenderer: up by 0.375, turned about Y along the rail, tilted on a slope, the model's mirrored space flipped
        entity = mul(rotZ(-static_cast<double>(pose.headPitch) * static_cast<double>(kDegrees)), scaling({-1.0, -1.0, 1.0}));
        entity = mul(rotY((180.0 - static_cast<double>(pose.bodyYaw)) * static_cast<double>(kDegrees)), entity);
        entity = mul(translation({0.0, 0.375, 0.0}), entity);
    } else if (loaded.kind == 'A') {  // ArrowRenderer: turned about Y (the yaw less a quarter turn) and tilted about Z (the pitch, up being positive): its length is along its flight
        entity = mul(rotY((static_cast<double>(pose.bodyYaw) - 90.0) * static_cast<double>(kDegrees)), rotZ(static_cast<double>(pose.headPitch) * static_cast<double>(kDegrees)));
        if (type == "llama_spit") entity = mul(translation({0.0, 0.15, 0.0}), entity);  // LlamaSpitRenderer: lifted 0.15 before it is turned
    } else if (loaded.kind == 'D' && pose.flight != nullptr) {  // EnderDragonRenderer.submit: turned to where it headed seven ticks ago, pitched with its climb
        const float heading = pose.flight->get(7, pose.flightPartial).yRot;
        const float climb = static_cast<float>(pose.flight->get(5, pose.flightPartial).y - pose.flight->get(10, pose.flightPartial).y);
        entity = mul(translation({0.0, 0.0, 1.0}), mul(scaling({-1.0, -1.0, 1.0}), translation({0.0, -1.501, 0.0})));
        entity = mul(rotY(-static_cast<double>(heading) * static_cast<double>(kDegrees)), mul(rotX(static_cast<double>(climb) * 10.0 * static_cast<double>(kDegrees)), entity));
    } else if (loaded.kind == 'C') {  // EndCrystalRenderer.submit: the model twice its size, half a block down (not a living entity's mirrored, dropped space)
        entity = mul(scaling({2.0, 2.0, 2.0}), translation({0.0, -0.5, 0.0}));
    } else {  // LivingEntityRenderer: turned about Y, the model's y-down mirrored space flipped, dropped by 1.501 (and the size of the type)
        double sx = 1.0, sy = 1.0;
        if (pose.swell > 0.0f) {  // CreeperRenderer.scale: it swells and shivers
            const float g = std::clamp(pose.swell, 0.0f, 1.0f);
            const double shiver = 1.0 + static_cast<double>(std::sin(g * 100.0f) * g * 0.01f);
            const double f = static_cast<double>(g * g * g * g);
            sx = (1.0 + f * 0.4) * shiver;
            sy = (1.0 + f * 0.1) / shiver;
        }
        entity = mul(scaling({-k * sx, -k * sy, k * sx}), translation({0.0, drop, 0.0}));
        if (type == "mannequin" && pose.stance >= 2) {  // lying flat: swimming and gliding on its front, asleep on its back
            entity = mul(translation({0.0, 0.2, 0.0}), mul(rotX((pose.stance == 4 ? 90.0 : -90.0) * static_cast<double>(kDegrees)), entity));
        }
        if (pose.death > 0.0f && loaded.kind != 'D') {  // Down on its side over the first second
            const float f = std::min(std::sqrt(std::min((pose.death - 1.0f) / 20.0f * 1.6f, 1.6f)), 1.0f);
            entity = mul(rotZ(static_cast<double>(f) * 90.0 * static_cast<double>(kDegrees)), entity);
        }
        if (pose.sleeping) {  // LivingEntityRenderer.setupRotations (SLEEPING): turned to the bed's facing, laid on its back (the flip, 90 degrees), turned along it
            entity = mul(rotY(270.0 * static_cast<double>(kDegrees)), entity);
            entity = mul(rotZ(90.0 * static_cast<double>(kDegrees)), entity);
            entity = mul(rotY(static_cast<double>(pose.sleepYaw) * static_cast<double>(kDegrees)), entity);
            // LivingEntityRenderer.submit: moved toward the foot of the bed by the eye height less 0.1 (1.62 - 0.1, as the player's 1.52)
            entity = mul(translation({-static_cast<double>(pose.bedStepX) * 1.52, 0.0, -static_cast<double>(pose.bedStepZ) * 1.52}), entity);
        } else {
            if (pose.upsideDown && pose.death <= 0.0f) {  // LivingEntityRenderer.setupRotations (isUpsideDown, a Dinnerbone or Grumm): lifted by its height and a tenth
                // over the size, then turned over about Z, before it is turned to face its way
                const MobSpec* spec = specOf(type);
                const double boxHeight = spec != nullptr ? static_cast<double>(spec->height) * static_cast<double>(pose.scale) : 1.95 * static_cast<double>(pose.scale);
                entity = mul(rotZ(180.0 * static_cast<double>(kDegrees)), entity);
                entity = mul(translation({0.0, (boxHeight + 0.1) / static_cast<double>(pose.scale), 0.0}), entity);
            }
            // LivingEntityRenderer.setupRotations: a body that is shaking is turned by cos(floor(age) * 3.25) * pi * 0.4 (the game adds it to its body rotation as it is).
            double shake = 0.0;
            if (pose.shaking) shake = std::cos(std::floor(pose.ageTicks) * 3.25) * 3.14159265358979 * 0.4;
            entity = mul(rotY((180.0 - static_cast<double>(pose.bodyYaw) - shake) * static_cast<double>(kDegrees)), entity);
        }
    }
    {  // (the outside transform, if any: the model as its renderer has it is turned and moved by it, then placed in the world)
        Xf outsideXf = translation({pose.outside[3], pose.outside[7], pose.outside[11]});
        for (int r = 0; r < 3; ++r) {
            for (int c = 0; c < 3; ++c) outsideXf.m[r][c] = pose.outside[static_cast<std::size_t>(r * 4 + c)];
        }
        entity = mul(outsideXf, entity);
    }
    entity = mul(translation({pose.position[0] - cam[0], pose.position[1] - cam[1], pose.position[2] - cam[2]}), entity);
    if (hands != nullptr) {
        // CarriedBlockLayer: in front of the enderman's middle, tipped, turned and half the size.
        const double deg = static_cast<double>(kDegrees);
        const Xf held = mul(entity, mul(translation({0.0, 0.6875, -0.75}),
                        mul(rotX(20.0 * deg), mul(rotY(45.0 * deg), mul(translation({0.25, 0.1875, 0.25}), mul(scaling({-0.5, -0.5, 0.5}), rotY(90.0 * deg)))))));
        for (int c = 0; c < 3; ++c) {
            for (int r = 0; r < 3; ++r) hands->carried[static_cast<std::size_t>(c * 4 + r)] = held.m[r][c];
        }
        hands->carried[12] = held.t.x;
        hands->carried[13] = held.t.y;
        hands->carried[14] = held.t.z;
        hands->carried[15] = 1.0;
        if (type == "sulfur_cube") {  // SulfurCubeInnerLayer: the block in the middle, turned over
            const double half = pose.baby ? 0.5 : 1.0;
            const Xf inside = mul(entity, mul(rotX(180.0 * deg), mul(scaling({half, half, half}), translation({-0.5, -0.518, -0.5}))));
            for (int c = 0; c < 3; ++c) {
                for (int r = 0; r < 3; ++r) hands->carried[static_cast<std::size_t>(c * 4 + r)] = inside.m[r][c];
            }
            hands->carried[12] = inside.t.x;
            hands->carried[13] = inside.t.y;
            hands->carried[14] = inside.t.z;
        }
    }
    if (hands != nullptr) {  // where the arms are, in the same form PlayerBodyRenderer hands its own over: what a held item is placed from
        const auto column = [](const Xf& f, std::array<double, 16>& out) {
            for (int c = 0; c < 3; ++c) {
                for (int r = 0; r < 3; ++r) out[static_cast<std::size_t>(c * 4 + r)] = f.m[r][c];
                out[static_cast<std::size_t>(c * 4 + 3)] = 0.0;
            }
            out[12] = f.t.x;
            out[13] = f.t.y;
            out[14] = f.t.z;
            out[15] = 1.0;
        };
        const Xf root = mul(entity, partTransform(model));
        if (const EntityPart* rightArm = model.find("right_arm")) {
            if (type == "allay") {  // AllayModel.translateToHand (ItemInHandLayer): the body's space, not the arm's pivot: a sixteenth up, three forward, the right arm's X turn, 0.7 of the size, a sixteenth to the side
                Xf body;
                if (findPartWorld(model, Xf{}, entity, "body", body)) {
                    Xf at = mul(body, translation({0.0, 0.0625, 0.1875}));
                    at = mul(at, rotX(static_cast<double>(rightArm->rotation[0])));
                    at = mul(at, scaling({0.7, 0.7, 0.7}));
                    at = mul(at, translation({0.0625, 0.0, 0.0}));
                    column(at, hands->right);
                }
            } else if (type == "vex") {  // VexModel.translateToHand: the arm's own space (root, body, arm), 0.55 of the size, then down and out a little (offsetStackPosition)
                Xf arm;
                if (findPartWorld(model, Xf{}, entity, "right_arm", arm)) {
                    Xf at = mul(arm, scaling({0.55, 0.55, 0.55}));
                    at = mul(at, translation({0.046875, -0.15625, 0.078125}));
                    column(at, hands->right);
                }
            } else if (type == "skeleton" || type == "stray" || type == "bogged" || type == "parched" || type == "wither_skeleton") {
                // SkeletonModel.translateToHand: the right arm's pivot is a pixel further out (part.x += 1) for the item, then its own transform
                EntityPart arm = *rightArm;
                arm.offset[0] += 1.0f;
                column(mul(root, partTransform(arm)), hands->right);
            } else {
                column(mul(root, partTransform(*rightArm)), hands->right);
            }
            hands->valid = true;
        }
        if (const EntityPart* leftArm = model.find("left_arm")) column(mul(root, partTransform(*leftArm)), hands->left);
        // FoxHeldItemLayer: the item sits in the mouth, on the head's pivot, turned with the head (yRot is the head's turn against the body and xRot
        // the look's pitch, which is what the game's render state holds), then tipped a quarter over. A fox's head roll and its sleep are not known
        // here, so the roll is at rest and the fox is awake.
        if (type == "fox") {
            if (const EntityPart* head = model.find("head")) {
                Xf at = mul(root, translation({head->offset[0] / 16.0, head->offset[1] / 16.0, head->offset[2] / 16.0}));
                if (pose.baby) at = mul(at, scaling({0.75, 0.75, 0.75}));
                at = mul(at, rotY(static_cast<double>(pose.headYaw * kDegrees)));
                at = mul(at, rotX(static_cast<double>(pose.headPitch * kDegrees)));
                const V3 mouthAt = pose.baby ? V3{0.06, 0.26, -0.5} : V3{0.06, 0.27, -0.5};
                at = mul(at, translation(mouthAt));
                at = mul(at, rotX(kPi / 2.0));
                column(at, hands->mouth);
                hands->mouthValid = true;
            }
        }
        // PandaHoldsItemLayer: while a panda sits (and is not scared) its item is held out in front of it, at the entity's own space; while it eats,
        // the item moves with its chewing (the sine of its age, at 0.6 a tick).
        if (type == "panda" && pose.sitting) {
            double y = 1.4, z = -0.6;
            if (pose.eating) {
                const double chew = std::sin(static_cast<double>(pose.ageTicks) * 0.6);
                z -= 0.2 * chew + 0.2;
                y -= 0.09 * chew;
            }
            column(mul(entity, translation({0.1, y, z})), hands->mouth);
            hands->mouthValid = true;
        }
        // IronGolemFlowerLayer: the poppy, a block at half size, in the right arm (IronGolemModel.getFlowerHoldingArm), held out and tipped a quarter over.
        if (type == "iron_golem" && pose.flowerOffered) {
            if (const EntityPart* arm = model.find("right_arm")) {
                Xf at = mul(root, partTransform(*arm));
                at = mul(at, translation({-1.1875, 1.0625, -0.9375}));
                at = mul(at, translation({0.5, 0.5, 0.5}));
                at = mul(at, scaling({0.5, 0.5, 0.5}));
                at = mul(at, rotX(-kPi / 2.0));
                at = mul(at, translation({-0.5, -0.5, -0.5}));
                column(at, hands->flower);
                hands->flowerValid = true;
            }
        }
    }
    const std::array<bool, 7> all = {true, true, true, true, true, true, true};
    std::vector<Vertex> vertices;
    vertices.reserve(1024);
    collect(model, Xf{}, entity, all, vertices);
    if (vertices.empty()) return;

    gl::Enable(gl::DEPTH_TEST);
    gl::Disable(gl::CULL_FACE);
    gl::Disable(gl::BLEND);
    // The game's own shader is set up inside the draw: a run the pack drew leaves this one unbound.
    const auto bindShader = [&] {
        shader_.use();
        gl::UniformMatrix4fv(uProj_, 1, 0, viewProj.m.data());
        const bool glows = type == "glow_squid";  // (GlowSquidRenderer lights it by itself)
        gl::Uniform3f(uLight_, glows ? 1.0f : pose.light[0], glows ? 1.0f : pose.light[1], glows ? 1.0f : pose.light[2]);
        gl::Uniform1i(uSkin_, 0);
        if (uFogColor_ >= 0) gl::Uniform3f(uFogColor_, fogColor[0], fogColor[1], fogColor[2]);
        if (uFogRange_ >= 0) gl::Uniform2f(uFogRange_, fogRange[0], fogRange[1]);
        if (uEnvFog_ >= 0) gl::Uniform2f(uEnvFog_, envFog[0], envFog[1]);
        // The game's red over a mob that was hit (OverlayTexture: 30% red, as long as its hurt time runs, and while it dies).
        gl::Uniform1f(uHurt_, pose.hurt > 0.0f ? 1.0f : 0.0f);
        gl::BindVertexArray(vao_);
        gl::BindBuffer(gl::ARRAY_BUFFER, vbo_);
    };
    const auto draw = [&](const std::vector<Vertex>& list, const Texture2D& texture, float r, float g, float b) {
        if (list.empty()) return;
        // A pack with gbuffers_entities draws the mob itself (and its armour and fleece).
        if (drawThroughPack(pack_, list, texture, r, g, b, 1.0f, pose.skyLight, pose.blockLight, type.c_str(), pose.hurt > 0.0f)) return;
        bindShader();
        texture.bind(0);
        gl::Uniform3f(uTint_, r, g, b);
        gl::BufferData(gl::ARRAY_BUFFER, static_cast<gl::GLsizeiptr>(list.size() * sizeof(Vertex)), list.data(), gl::STREAM_DRAW);
        gl::DrawArrays(gl::TRIANGLES, 0, static_cast<gl::GLsizei>(list.size()));
    };
    // The glowing outline (Entity.isCurrentlyGlowing, the game's outline pass): the mob's shape again, 4 percent larger about its feet, in white (the
    // colour of no team), drawn with no depth test so it shows through walls. The mob is drawn over it as usual, so only the rim is seen. Only the
    // faces that look at the viewer are drawn (the back faces are culled), which makes a filled silhouette that the mob covers.
    if (pose.glowing) {
        constexpr double kGrow = 1.04;
        if (hookTexture_ == nullptr) {  // (a white pixel, as the other flat shapes use)
            Image white;
            white.width = white.height = 1;
            white.rgba = {255, 255, 255, 255};
            hookTexture_ = std::make_unique<Texture2D>(white, FilterMode::Nearest);
        }
        const V3 feet = entity.t;
        const Xf grown = mul(translation(feet), mul(scaling({kGrow, kGrow, kGrow}), mul(translation({-feet.x, -feet.y, -feet.z}), entity)));
        std::vector<Vertex> shell;
        collect(model, Xf{}, grown, all, shell);
        if (!shell.empty()) {
            gl::Enable(gl::CULL_FACE);
            gl::CullFace(gl::BACK);
            gl::Disable(gl::DEPTH_TEST);
            bindShader();
            gl::Uniform3f(uLight_, 1.0f, 1.0f, 1.0f);
            hookTexture_->bind(0);
            gl::Uniform3f(uTint_, 1.0f, 1.0f, 1.0f);
            gl::BufferData(gl::ARRAY_BUFFER, static_cast<gl::GLsizeiptr>(shell.size() * sizeof(Vertex)), shell.data(), gl::STREAM_DRAW);
            gl::DrawArrays(gl::TRIANGLES, 0, static_cast<gl::GLsizei>(shell.size()));
            gl::Enable(gl::DEPTH_TEST);
            gl::Disable(gl::CULL_FACE);
        }
    }
    // A tamed wolf wears the tame picture of its variant rather than the wild one.
    const Texture2D* coat = pose.coat.empty() ? nullptr : entityPicture(pose.coat, pose.baby);
    const Texture2D& skin = coat != nullptr ? *coat : pose.skin != nullptr ? *pose.skin : pose.shooting && loaded.shootingTexture ? *loaded.shootingTexture : pose.tamed && loaded.tameTexture ? *loaded.tameTexture : pose.angry && loaded.angryTexture ? *loaded.angryTexture : *loaded.texture;
    // TropicalFishRenderer.getModelTint: the whole body takes the base colour (the game's TEXTURE_TINT_COLORS, which are kAnimalDyes' colours).
    const std::uint32_t tint = type == "tropical_fish" ? kAnimalDyes[(pose.variant >> 16) & 0xF].color : 0xFFFFFFu;
    const Texture2D* body = &skin;
    if (pose.dragonDeathTime > 0.0f && !loaded.dissolveBase.empty()) {
        const float gone = std::min(pose.dragonDeathTime / 200.0f, 1.0f);
        const int step = static_cast<int>(gone * 100.0f);
        if (step != loaded.dissolveStep) {
            loaded.dissolveStep = step;
            Image image = loaded.dissolveBase;
            for (std::size_t i = 3; i < image.rgba.size(); i += 4) {
                if (static_cast<float>(loaded.dissolveMask.rgba[i]) <= gone * 255.0f) image.rgba[i] = 0;
            }
            loaded.dissolve = std::make_unique<Texture2D>(image, FilterMode::Nearest);
        }
        body = loaded.dissolve.get();
    }
    // WolfRenderer.getModelTint: a wet wolf's body is greyed by its wet shade (ARGB.colorFromFloat(1, shade, shade, shade)).
    const float wet = type == "wolf" ? pose.wetShade : 1.0f;
    // LivingEntityRenderer.submit: an invisible body is not drawn. One the viewer can see is drawn at 15% alpha (the game's forceTransparent, 0x26 of
    // white). The shader has no alpha, so it is added to what is behind at 15% brightness: a faint shape of the same colours.
    if (!pose.invisible) {
        draw(vertices, *body, static_cast<float>((tint >> 16) & 0xFFu) / 255.0f * wet, static_cast<float>((tint >> 8) & 0xFFu) / 255.0f * wet,
             static_cast<float>(tint & 0xFFu) / 255.0f * wet);
    } else if (!pose.invisibleToViewer) {
        constexpr float kSeen = 0.15f;
        gl::Enable(gl::BLEND);
        gl::BlendFuncSeparate(gl::ONE, gl::ONE, gl::ZERO, gl::ONE);
        draw(vertices, *body, static_cast<float>((tint >> 16) & 0xFFu) / 255.0f * wet * kSeen, static_cast<float>((tint >> 8) & 0xFFu) / 255.0f * wet * kSeen,
             static_cast<float>(tint & 0xFFu) / 255.0f * wet * kSeen);
        gl::BlendFuncSeparate(gl::SRC_ALPHA, gl::ONE_MINUS_SRC_ALPHA, gl::SRC_ALPHA, gl::ONE_MINUS_SRC_ALPHA);
        gl::Disable(gl::BLEND);
    }
    // The layers below are the game's coloured-cutout layers (RenderLayer.coloredCutoutModelCopyLayerRender) and the others that check isInvisible:
    // none of them is drawn on an invisible mob unless it glows. The armour (HumanoidArmorLayer) and what it holds are not among them.
    if (loaded.pattern && loaded.patternTexture && !pose.invisible) {  // TropicalFishPatternLayer: the pattern over the body, in the pattern colour (coloredCutoutModelCopyLayerRender)
        EntityPart layer = *loaded.pattern;
        copyPose(layer, model);
        std::vector<Vertex> list;
        collect(layer, Xf{}, entity, all, list);
        const std::uint32_t dye = kAnimalDyes[(pose.variant >> 24) & 0xF].color;
        draw(list, *loaded.patternTexture, static_cast<float>((dye >> 16) & 0xFFu) / 255.0f, static_cast<float>((dye >> 8) & 0xFFu) / 255.0f, static_cast<float>(dye & 0xFFu) / 255.0f);
    }
    if (loaded.clothes && loaded.clothesTexture && !pose.invisible) {
        EntityPart clothes = *loaded.clothes;
        copyPose(clothes, model);
        std::vector<Vertex> list;
        collect(clothes, Xf{}, entity, all, list);
        draw(list, *loaded.clothesTexture, 1.0f, 1.0f, 1.0f);
    }
    if ((type == "villager" || type == "zombie_villager") && !pose.invisible) {  // VillagerProfessionLayer: the biome's clothes, the profession's, then the level's badge
        const std::string root = type + "/";
        const std::string biome = pose.villagerType.empty() ? std::string("plains") : pose.villagerType;
        const std::string typePath = root + (pose.baby ? "baby/" : "type/") + biome;
        const bool job = !pose.baby && !pose.profession.empty() && pose.profession != "none";
        const std::string jobPath = root + "profession/" + pose.profession;
        const int typeHat = villagerHat(root + "type/" + biome), jobHat = job ? villagerHat(jobPath) : 0;
        const bool keepHat = jobHat == 0 || (jobHat == 1 && typeHat != 2);
        if (const Texture2D* clothes = entityPicture(typePath, false)) {
            if (!keepHat && loaded.clothes) {
                EntityPart bare = *loaded.clothes;
                copyPose(bare, model);
                std::vector<Vertex> list;
                collect(bare, Xf{}, entity, all, list);
                draw(list, *clothes, 1.0f, 1.0f, 1.0f);
            } else {
                draw(vertices, *clothes, 1.0f, 1.0f, 1.0f);
            }
        }
        if (job) {
            if (const Texture2D* work = entityPicture(jobPath, false)) draw(vertices, *work, 1.0f, 1.0f, 1.0f);
            static const char* const kBadges[5] = {"stone", "iron", "gold", "emerald", "diamond"};
            if (pose.profession != "nitwit") {
                const int level = std::clamp(pose.professionLevel, 1, 5);
                if (const Texture2D* badge = entityPicture(root + "profession_level/" + kBadges[level - 1], false)) draw(vertices, *badge, 1.0f, 1.0f, 1.0f);
            }
        }
    }
    // What grows on a mob or sits on it: blocks, placed by the game's own numbers.
    const double deg = static_cast<double>(kDegrees);
    const Xf centre = translation({-0.5, -0.5, -0.5});
    if (type == "mooshroom" && !pose.baby && !pose.invisible) {  // MushroomCowMushroomLayer: two on its back, one on its head
        if (const Texture2D* mushroom = blockPicture("red_mushroom")) {
            const auto placed = [&](const Xf& at) { return mul(at, mul(scaling({-1.0, -1.0, 1.0}), centre)); };
            std::vector<Xf> places;
            places.push_back(placed(mul(entity, mul(translation({0.2, -0.35, 0.5}), rotY(-48.0 * deg)))));
            places.push_back(placed(mul(entity, mul(translation({0.2, -0.35, 0.5}), mul(rotY(42.0 * deg), mul(translation({0.1, 0.0, -0.6}), rotY(-48.0 * deg)))))));
            if (const EntityPart* head = model.find("head")) {
                const Xf neck = mul(entity, mul(partTransform(model), partTransform(*head)));
                places.push_back(placed(mul(neck, mul(translation({0.0, -0.7, -0.2}), rotY(-78.0 * deg)))));
            }
            std::vector<Vertex> list;
            constexpr double a = 0.05, b = 0.95;  // block/cross: two upright planes on the diagonals
            for (const Xf& place : places) {
                blockFace(list, place, {V3{a, 1, a}, V3{a, 0, a}, V3{b, 0, b}, V3{b, 1, b}}, 1.0f);
                blockFace(list, place, {V3{a, 1, b}, V3{a, 0, b}, V3{b, 0, a}, V3{b, 1, a}}, 1.0f);
            }
            draw(list, *mushroom, 1.0f, 1.0f, 1.0f);
        }
    }
    if (type == "snow_golem" && !pose.sheared && !pose.invisible) {  // SnowGolemHeadLayer: a carved pumpkin, its face to the front
        const EntityPart* head = model.find("head");
        const Texture2D* face = blockPicture("carved_pumpkin");
        const Texture2D* side = blockPicture("pumpkin_side");
        const Texture2D* top = blockPicture("pumpkin_top");
        if (head != nullptr && face != nullptr && side != nullptr && top != nullptr) {
            const Xf place = mul(entity, mul(partTransform(model), mul(partTransform(*head),
                             mul(translation({0.0, -0.34375, 0.0}), mul(rotY(180.0 * deg), mul(scaling({0.625, -0.625, -0.625}), centre))))));
            std::vector<Vertex> front, sides, ends;
            blockFace(front, place, {V3{1, 1, 0}, V3{1, 0, 0}, V3{0, 0, 0}, V3{0, 1, 0}}, 0.8f);  // north
            blockFace(sides, place, {V3{0, 1, 1}, V3{0, 0, 1}, V3{1, 0, 1}, V3{1, 1, 1}}, 0.8f);  // south
            blockFace(sides, place, {V3{0, 1, 0}, V3{0, 0, 0}, V3{0, 0, 1}, V3{0, 1, 1}}, 0.65f); // west
            blockFace(sides, place, {V3{1, 1, 1}, V3{1, 0, 1}, V3{1, 0, 0}, V3{1, 1, 0}}, 0.65f); // east
            blockFace(ends, place, {V3{0, 1, 0}, V3{0, 1, 1}, V3{1, 1, 1}, V3{1, 1, 0}}, 1.0f);   // up
            blockFace(ends, place, {V3{0, 0, 1}, V3{0, 0, 0}, V3{1, 0, 0}, V3{1, 0, 1}}, 0.55f);  // down
            draw(front, *face, 1.0f, 1.0f, 1.0f);
            draw(sides, *side, 1.0f, 1.0f, 1.0f);
            draw(ends, *top, 1.0f, 1.0f, 1.0f);
        }
    }
    if (type == "iron_golem" && pose.healthFraction < 0.75f && !pose.invisible) {  // IronGolemCrackinessLayer (Crackiness.GOLEM)
        const char* level = pose.healthFraction < 0.25f ? "high" : pose.healthFraction < 0.5f ? "medium" : "low";
        if (const Texture2D* cracks = entityPicture(std::string("iron_golem/iron_golem_crackiness_") + level, false)) draw(vertices, *cracks, 1.0f, 1.0f, 1.0f);
    }
    // EyesLayer: the same model again, unlit. A creaking's eyes (LivingEntityEmissiveLayer) are drawn only while it is active (state.eyesGlowing).
    if (loaded.eyesTexture && !pose.invisible && (type != "creaking" || pose.eyesGlowing)) {
        // A breeze's eyes are a model of their own (BreezeModel.createEyesLayer keeps only the head's "eyes" part): the head's eyes alone,
        // in the head's place in the body.
        std::vector<Vertex> eyeVertices;
        if (type == "breeze") {  // the chain body -> head -> eyes is kept, so the eyes keep their place; the rest goes
            const auto keepChild = [](EntityPart& part, const char* name) {
                part.children.erase(std::remove_if(part.children.begin(), part.children.end(), [name](const EntityPart& c) { return c.name != name; }),
                                    part.children.end());
            };
            EntityPart eyesOnly = model;
            keepChild(eyesOnly, "body");
            if (EntityPart* bodyPart = eyesOnly.find("body")) keepChild(*bodyPart, "head");
            if (EntityPart* head = eyesOnly.find("head")) keepChild(*head, "eyes");
            collect(eyesOnly, Xf{}, entity, all, eyeVertices);
        }
        const std::vector<Vertex>& eyeList = type == "breeze" ? eyeVertices : vertices;
        if (!eyeList.empty() && !drawThroughPack(pack_, eyeList, *loaded.eyesTexture, 1.0f, 1.0f, 1.0f, 1.0f, 15, 15, type.c_str(), false)) {
            bindShader();
            gl::Uniform3f(uLight_, 1.0f, 1.0f, 1.0f);
            loaded.eyesTexture->bind(0);
            gl::Uniform3f(uTint_, 1.0f, 1.0f, 1.0f);
            gl::BufferData(gl::ARRAY_BUFFER, static_cast<gl::GLsizeiptr>(eyeList.size() * sizeof(Vertex)), eyeList.data(), gl::STREAM_DRAW);
            gl::DrawArrays(gl::TRIANGLES, 0, static_cast<gl::GLsizei>(eyeList.size()));
        }
    }
    if (type == "warden") {  // WardenRenderer's glowing layers over the posed body: the bioluminescent one always, the two pulsating spots by the cos of the age
        // (the emissive layer's alpha, which is added on top here). Each layer keeps only the parts its own model keeps.
        const float age = pose.ageTicks;
        const float spotsA = std::max(0.0f, std::cos(age * 0.045f) * 0.25f);
        const float spotsB = std::max(0.0f, std::cos(age * 0.045f + 3.14159265f) * 0.25f);
        const auto glow = [&](const Texture2D* texture, float alpha, const std::vector<std::string>& keep) {
            if (texture == nullptr || alpha <= 0.0f) return;
            EntityPart part = model;
            retainExactParts(part, keep);
            std::vector<Vertex> list;
            collect(part, Xf{}, entity, all, list);
            if (list.empty()) return;
            bindShader();
            gl::Uniform3f(uLight_, 1.0f, 1.0f, 1.0f);
            if (uFogColor_ >= 0) gl::Uniform3f(uFogColor_, 0.0f, 0.0f, 0.0f);  // (fog fades what is added to nothing)
            texture->bind(0);
            gl::Uniform3f(uTint_, alpha, alpha, alpha);
            gl::Enable(gl::BLEND);
            gl::BlendFuncSeparate(gl::ONE, gl::ONE, gl::ZERO, gl::ONE);
            gl::BufferData(gl::ARRAY_BUFFER, static_cast<gl::GLsizeiptr>(list.size() * sizeof(Vertex)), list.data(), gl::STREAM_DRAW);
            gl::DrawArrays(gl::TRIANGLES, 0, static_cast<gl::GLsizei>(list.size()));
            gl::BlendFuncSeparate(gl::SRC_ALPHA, gl::ONE_MINUS_SRC_ALPHA, gl::SRC_ALPHA, gl::ONE_MINUS_SRC_ALPHA);
            gl::Disable(gl::BLEND);
        };
        const std::vector<std::string> bioluminescent{"head", "left_arm", "right_arm", "left_leg", "right_leg"};
        const std::vector<std::string> spots{"body", "head", "left_arm", "right_arm", "left_leg", "right_leg"};
        glow(loaded.wardenGlow[0].get(), 1.0f, bioluminescent);
        glow(loaded.wardenGlow[1].get(), spotsA, spots);
        glow(loaded.wardenGlow[2].get(), spotsB, spots);
        // The tendrils (WardenRenderer's tendrils layer, the main picture, by Warden.getTendrilAnimation) and the heart on the chest (the heart layer,
        // the heart picture, by Warden.getHeartAnimation): both fade with their own 10 ticks, and the tendrils are posed by the warden's model.
        glow(loaded.texture.get(), pose.tendril, {"left_tendril", "right_tendril"});
        glow(loaded.wardenHeart.get(), pose.heart, {"body"});
    }
    if (!pose.markings.empty() && !pose.invisible) {  // HorseMarkingLayer
        if (const Texture2D* markings = entityPicture(pose.markings, pose.baby)) draw(vertices, *markings, 1.0f, 1.0f, 1.0f);
    }
    if (pose.tamed && loaded.collarTexture && !pose.invisible) {  // the same model again with the collar's picture, in its dye
        draw(vertices, *loaded.collarTexture, static_cast<float>((pose.collarColor >> 16) & 0xFFu) / 255.0f, static_cast<float>((pose.collarColor >> 8) & 0xFFu) / 255.0f,
             static_cast<float>(pose.collarColor & 0xFFu) / 255.0f);
    }
    // A skull on the head (HumanoidHeadLayer for a SkullBlock): the game's skull model, posed by the body's head, with the skull's own picture. A
    // carved pumpkin or a player's head is not drawn here (its picture is not a plain one).
    for (const WornSkull& skull : kWornSkulls) {
        if (pose.armor[0] != skull.item) continue;
        const Texture2D* picture = entityPicture(std::string(skull.picture), false);
        auto found = skullModels_.find(skull.model);
        if (found == skullModels_.end()) {
            std::string error;
            found = skullModels_.emplace(skull.model, loadEntityModel(dataDir_, std::string("minecraft:") + skull.model + "#main", error)).first;
        }
        if (picture != nullptr && found->second) {
            EntityPart worn = *found->second;
            copyPose(worn, model);
            std::vector<Vertex> list;
            collect(worn, Xf{}, entity, all, list);
            draw(list, *picture, 1.0f, 1.0f, 1.0f);
        }
        break;
    }
    // The enchantment glint of a worn piece (HumanoidArmorLayer with an enchanted item: RenderTypes.ARMOR_CUTOUT_NO_CULL_GLINT). The game adds the
    // glint to the lit colour as (GlintAlpha * glint)^2 (entity.fsh: color.rgb += glint * glint), which is what the blend below does: source colour times
    // source colour, added to what is there. The glint is not lit, and it is drawn on the piece's own faces, so it shows where the piece does.
    const auto drawGlint = [&](const std::vector<Vertex>& list) {
        if (list.empty()) return;
        if (!glintTried_) {
            glintTried_ = true;
            if (resources_ != nullptr) {
                const auto bytes = resources_->readBytes(ResourceLocation("minecraft", "textures/misc/enchanted_glint_armor.png"));
                if (const auto image = bytes ? decodePng(*bytes) : std::nullopt) {
                    glintTexture_ = std::make_unique<Texture2D>(*image, FilterMode::Linear);
                    glintTexture_->bind(0);  // (the glint slides round: it has to repeat)
                    gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_WRAP_S, static_cast<gl::GLint>(gl::REPEAT));
                    gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_WRAP_T, static_cast<gl::GLint>(gl::REPEAT));
                }
            }
        }
        if (!glintTexture_) return;
        const std::vector<Vertex> glint = glintVertices(list, pose.glintSpeed);
        bindShader();
        gl::Uniform3f(uLight_, 1.0f, 1.0f, 1.0f);
        gl::Uniform1f(uHurt_, 0.0f);  // (the red of a hit is not on the glint)
        gl::Uniform3f(uTint_, pose.glintStrength, pose.glintStrength, pose.glintStrength);  // GlintAlpha
        glintTexture_->bind(0);
        gl::Enable(gl::BLEND);
        gl::BlendFuncSeparate(gl::SRC_COLOR, gl::ONE, gl::ZERO, gl::ONE);
        gl::BufferData(gl::ARRAY_BUFFER, static_cast<gl::GLsizeiptr>(glint.size() * sizeof(Vertex)), glint.data(), gl::STREAM_DRAW);
        gl::DrawArrays(gl::TRIANGLES, 0, static_cast<gl::GLsizei>(glint.size()));
        gl::BlendFuncSeparate(gl::SRC_ALPHA, gl::ONE_MINUS_SRC_ALPHA, gl::SRC_ALPHA, gl::ONE_MINUS_SRC_ALPHA);
        gl::Disable(gl::BLEND);
    };
    // What it wears (HumanoidArmorLayer): each piece is the model's own armour layer in the body's pose, drawn with the picture of its material —
    // leather in the game's undyed brown with a plain overlay on top, as the player's is. A type whose model has no such layer simply wears nothing.
    for (std::size_t piece = 0; piece < 4; ++piece) {
        const std::string& armorItem = pose.armor[piece];
        if (armorItem.empty()) continue;
        const EntityPart* layer = armorLayer(loaded, type, piece, armorItem);
        if (layer == nullptr) continue;
        const std::string material = armorMaterial(armorItem);
        const std::string picture = piece == 2 ? "humanoid_leggings" : "humanoid";  // (the leggings have a sheet of their own)
        const Texture2D* texture = armorTexture(picture, material);
        if (texture == nullptr) continue;
        EntityPart worn = *layer;
        copyPose(worn, model);
        std::vector<Vertex> list;
        collect(worn, Xf{}, entity, all, list);
        const bool leather = material == "leather";
        // HumanoidArmorLayer: dyed leather takes its dye (DyedItemColor); undyed leather is 0xA06540.
        const std::uint32_t leatherColour = pose.armorTint[piece] >= 0 ? static_cast<std::uint32_t>(pose.armorTint[piece]) : 0xA06540u;
        draw(list, *texture, leather ? static_cast<float>((leatherColour >> 16) & 0xFFu) / 255.0f : 1.0f, leather ? static_cast<float>((leatherColour >> 8) & 0xFFu) / 255.0f : 1.0f,
             leather ? static_cast<float>(leatherColour & 0xFFu) / 255.0f : 1.0f);
        if (leather) {
            if (const Texture2D* overlay = armorTexture(picture, "leather_overlay")) draw(list, *overlay, 1.0f, 1.0f, 1.0f);
        }
        if (pose.armorGlint[piece]) drawGlint(list);
        // EquipmentLayerRenderer: a trimmed piece has its trim drawn over it, on the same model (the player's trim, from the same pictures).
        const std::string& wornTrim = pose.armorTrim[piece];
        const std::size_t trimSlash = wornTrim.find('/');
        if (trimSlash != std::string::npos) {
            const std::string trimKey = "trim/" + picture + "/" + wornTrim;
            auto trimFound = armorTextures_.find(trimKey);
            if (trimFound == armorTextures_.end()) {
                std::unique_ptr<Texture2D> made;
                if (resources_ != nullptr) made = armorTrimTexture(*resources_, picture, wornTrim.substr(0, trimSlash), wornTrim.substr(trimSlash + 1));
                trimFound = armorTextures_.emplace(trimKey, std::move(made)).first;
            }
            if (trimFound->second) draw(list, *trimFound->second, 1.0f, 1.0f, 1.0f);
        }
    }
    // WingsLayer: an armour stand, or a HumanoidMobRenderer mob (a zombie, a skeleton, a piglin), with an elytra in its chest slot has its wings out. The layer
    // does not pose them, so they are the model's own pose, drawn from the body's root with the layer's 0.125 forward (the player's wings are drawn the same way).
    const bool humanoidBody = type == "zombie" || type == "husk" || type == "drowned" || type == "zombie_villager" || type == "zombified_piglin" || type == "skeleton" ||
                              type == "stray" || type == "bogged" || type == "parched" || type == "wither_skeleton" || type == "piglin" || type == "piglin_brute";
    if ((type == "armor_stand" || humanoidBody) && pose.armor[1] == "elytra") {
        if (!elytraTried_) {  // ELYTRA and ELYTRA_BABY are two models: WingsLayer takes the baby's for a baby
            elytraTried_ = true;
            std::string error;
            elytraModel_ = loadEntityModel(dataDir_, "minecraft:elytra#main", error);
        }
        if (pose.baby && !elytraBabyTried_) {
            elytraBabyTried_ = true;
            std::string error;
            elytraBabyModel_ = loadEntityModel(dataDir_, "minecraft:elytra_baby#main", error);
        }
        const std::optional<EntityPart>& wingModel = pose.baby ? elytraBabyModel_ : elytraModel_;
        const Texture2D* wingTexture = entityPicture("equipment/wings/elytra", false);
        if (wingModel && wingTexture != nullptr) {
            EntityPart wings = *wingModel;
            std::vector<Vertex> list;
            collect(wings, Xf{}, mul(entity, translation({0.0, 0.0, 0.125})), all, list);
            draw(list, *wingTexture, 1.0f, 1.0f, 1.0f);
        }
    }
    // HorseArmorModel, WolfArmorLayer's model for a wolf, or NautilusArmorModel (NautilusRenderer's NAUTILUS_BODY layer): drawn like any armour layer.
    if (!pose.bodyArmor.empty() && (type == "horse" || type == "wolf" || type == "nautilus") && !pose.baby) {
        if (!loaded.bodyArmorTried) {
            loaded.bodyArmorTried = true;
            std::string error;
            const char* armorModel = type == "wolf" ? "minecraft:wolf_armor#main" : type == "nautilus" ? "minecraft:nautilus_armor#main" : "minecraft:horse_armor#main";
            if (auto layer = loadEntityModel(dataDir_, armorModel, error)) loaded.bodyArmor = std::move(*layer);
        }
        const Texture2D* texture = armorTexture(type == "wolf" ? "wolf_body" : type == "nautilus" ? "nautilus_body" : "horse_body", pose.bodyArmor);
        if (loaded.bodyArmor && texture != nullptr) {
            EntityPart worn = *loaded.bodyArmor;
            copyPose(worn, model);
            std::vector<Vertex> list;
            collect(worn, Xf{}, entity, all, list);
            const bool leather = pose.bodyArmor == "leather";
            draw(list, *texture, leather ? 0.627f : 1.0f, leather ? 0.396f : 1.0f, leather ? 0.251f : 1.0f);
            if (leather) {
                if (const Texture2D* overlay = armorTexture("horse_body", "leather_overlay")) draw(list, *overlay, 1.0f, 1.0f, 1.0f);
            }
            // WolfArmorLayer.maybeRenderCracks: the picture of the armour's crackiness, over the armour itself.
            if (type == "wolf" && pose.armorCracks >= 1 && pose.armorCracks <= 3) {
                if (!loaded.armorCracksTried) {
                    loaded.armorCracksTried = true;
                    static const char* const kCracks[3] = {"low", "medium", "high"};
                    for (std::size_t i = 0; resources_ != nullptr && i < 3; ++i) {
                        const auto bytes = resources_->readBytes(ResourceLocation("minecraft", std::string("textures/entity/wolf/wolf_armor_crackiness_") + kCracks[i] + ".png"));
                        if (const auto image = bytes ? decodePng(*bytes) : std::nullopt; image && !image->empty()) loaded.armorCrackTextures[i] = std::make_unique<Texture2D>(*image, FilterMode::Nearest);
                    }
                }
                if (const Texture2D* cracks = loaded.armorCrackTextures[static_cast<std::size_t>(pose.armorCracks - 1)].get(); cracks != nullptr) draw(list, *cracks, 1.0f, 1.0f, 1.0f);
            }
        }
    }
    // LlamaDecorLayer: an adult llama's carpet (its dye's llama_body texture), then a trader llama's own striped decor, which every trader wears (baby included).
    const bool carpet = type == "llama" && !pose.bodyArmor.empty() && !pose.baby;
    const bool trader = type == "trader_llama";
    if (carpet || trader) {
        if (!loaded.decorTried) {
            loaded.decorTried = true;
            std::string error;
            if (auto layer = loadEntityModel(dataDir_, pose.baby ? "minecraft:llama_baby#decor" : "minecraft:llama#decor", error)) loaded.decor = std::move(*layer);
        }
        if (loaded.decor) {
            EntityPart worn = *loaded.decor;
            copyPose(worn, model);
            std::vector<Vertex> list;
            collect(worn, Xf{}, entity, all, list);
            if (carpet) {
                if (const Texture2D* texture = armorTexture("llama_body", pose.bodyArmor)) draw(list, *texture, 1.0f, 1.0f, 1.0f);
            }
            if (trader) {
                if (const Texture2D* texture = armorTexture("llama_body", pose.baby ? "trader_llama_baby" : "trader_llama")) draw(list, *texture, 1.0f, 1.0f, 1.0f);
            }
        }
    }
    if (pose.saddled && loaded.saddle && loaded.saddleTexture) {
        EntityPart saddle = *loaded.saddle;
        copyPose(saddle, model);
        if (!pose.ridden) {  // EquineSaddleModel: the reins hang only from a rider's hands
            if (EntityPart* headParts = saddle.find("head_parts")) {
                headParts->children.erase(std::remove_if(headParts->children.begin(), headParts->children.end(),
                                                         [](const EntityPart& c) { return c.name == "left_saddle_line" || c.name == "right_saddle_line"; }),
                                          headParts->children.end());
            }
        }
        std::vector<Vertex> list;
        collect(saddle, Xf{}, entity, all, list);
        draw(list, *loaded.saddleTexture, 1.0f, 1.0f, 1.0f);
    }
    // SimpleEquipmentLayer (the body slot of a happy ghast): the harness, in the colour of the item worn (pose.bodyArmor is its name), and the ropes to
    // the lead (RopesLayer: drawn when something is leashed to it, and it wears a harness).
    if (type == "happy_ghast" && !pose.baby && loaded.harness && !pose.bodyArmor.empty() && !pose.invisible) {
        const auto picture = loaded.harnessTextures.find(pose.bodyArmor);
        if (picture != loaded.harnessTextures.end() && picture->second) {
            EntityPart harness = *loaded.harness;
            copyPose(harness, model);
            std::vector<Vertex> list;
            collect(harness, Xf{}, entity, all, list);
            draw(list, *picture->second, 1.0f, 1.0f, 1.0f);
        }
    }
    if (type == "happy_ghast" && pose.ghastRopes && !pose.baby && loaded.ropes && loaded.ropesTexture) {
        EntityPart ropes = *loaded.ropes;
        copyPose(ropes, model);
        std::vector<Vertex> list;
        collect(ropes, Xf{}, entity, all, list);
        draw(list, *loaded.ropesTexture, 1.0f, 1.0f, 1.0f);
    }
    // SheepWoolUndercoatLayer: the fur is drawn whether or not the sheep is shorn, and only in a dye: an undyed sheep (DyeColor.WHITE) has none.
    if (loaded.undercoat && loaded.undercoatTexture && pose.woolUndercoat && !pose.invisible) {
        EntityPart undercoat = *loaded.undercoat;
        copyPose(undercoat, model);
        std::vector<Vertex> list;
        collect(undercoat, Xf{}, entity, all, list);
        draw(list, *loaded.undercoatTexture, static_cast<float>((pose.woolColor >> 16) & 0xFFu) / 255.0f, static_cast<float>((pose.woolColor >> 8) & 0xFFu) / 255.0f,
             static_cast<float>(pose.woolColor & 0xFFu) / 255.0f);
    }
    if (loaded.wool && loaded.woolTexture && !pose.sheared && !pose.invisible) {  // (a shorn sheep has nothing on its back to draw)
        EntityPart fleece = *loaded.wool;
        copyPose(fleece, model);
        std::vector<Vertex> list;
        collect(fleece, Xf{}, entity, all, list);
        // The fleece is tinted with the sheep's colour (SheepWoolLayer: SheepRenderState.getWoolColor, the dye at three quarters, see sheepWoolTint).
        const float red = static_cast<float>((pose.woolColor >> 16) & 0xFFu) / 255.0f;
        const float green = static_cast<float>((pose.woolColor >> 8) & 0xFFu) / 255.0f;
        const float blue = static_cast<float>(pose.woolColor & 0xFFu) / 255.0f;
        draw(list, *loaded.woolTexture, red, green, blue);
    }
    if (loaded.outer && !pose.invisible) {
        std::vector<Vertex> list;
        collect(*loaded.outer, Xf{}, entity, all, list);
        gl::Enable(gl::BLEND);
        // (the shader writes an opaque alpha, so the shell is mixed by its own colour: what is behind shows through, tinted)
        gl::BlendFuncSeparate(gl::SRC_COLOR, gl::ONE_MINUS_SRC_COLOR, gl::ONE, gl::ZERO);
        const bool holding = type == "sulfur_cube" && pose.carrying;
        if (holding) gl::DepthMask(gl::FALSE_);  // (the block is drawn after the mob, and has to show through)
        draw(list, loaded.outerTexture ? *loaded.outerTexture : *loaded.texture, 1.0f, 1.0f, 1.0f);
        if (holding) gl::DepthMask(gl::TRUE_);
        gl::BlendFuncSeparate(gl::SRC_ALPHA, gl::ONE_MINUS_SRC_ALPHA, gl::SRC_ALPHA, gl::ONE_MINUS_SRC_ALPHA);
        gl::Disable(gl::BLEND);
    }
    // CreeperPowerLayer when charged; WitherArmorLayer when the wither is at or under half health (WitherBoss.isPowered).
    const bool swirled = type == "wither" ? pose.healthFraction <= 0.5f : pose.charged;
    if (swirled && loaded.charge && loaded.chargeTexture) {
        // RenderTypes.energySwirl: added onto what is there, at half grey, unlit, the picture sliding 0.01 of itself a tick
        // (a wither's sideways by cos(age * 0.02) * 3 instead: EnergySwirlLayer.xOffset).
        EntityPart armor = *loaded.charge;
        copyPose(armor, model);
        std::vector<Vertex> list;
        collect(armor, Xf{}, entity, all, list);
        const float slide = static_cast<float>(std::fmod(pose.ageTicks * 0.01, 1.0));
        const float slideU = type == "wither" ? static_cast<float>(std::fmod(std::cos(pose.ageTicks * 0.02) * 3.0, 1.0)) : slide;
        for (Vertex& v : list) v.u += slideU, v.v += slide;
        if (!list.empty()) {
            bindShader();
            gl::Uniform3f(uLight_, 1.0f, 1.0f, 1.0f);
            if (uFogColor_ >= 0) gl::Uniform3f(uFogColor_, 0.0f, 0.0f, 0.0f);  // (fog fades what is added to nothing)
            loaded.chargeTexture->bind(0);
            gl::Uniform3f(uTint_, 0.5f, 0.5f, 0.5f);
            gl::Enable(gl::BLEND);
            gl::BlendFuncSeparate(gl::ONE, gl::ONE, gl::ZERO, gl::ONE);
            gl::BufferData(gl::ARRAY_BUFFER, static_cast<gl::GLsizeiptr>(list.size() * sizeof(Vertex)), list.data(), gl::STREAM_DRAW);
            gl::DrawArrays(gl::TRIANGLES, 0, static_cast<gl::GLsizei>(list.size()));
            gl::BlendFuncSeparate(gl::SRC_ALPHA, gl::ONE_MINUS_SRC_ALPHA, gl::SRC_ALPHA, gl::ONE_MINUS_SRC_ALPHA);
            gl::Disable(gl::BLEND);
        }
    }
    // RenderTypes.waterMask: the inside of the hull goes into the depth buffer only, so the water drawn after the entities stops at it.
    if (loaded.waterPatch && !pose.boatUnderwater) {
        std::vector<Vertex> list;
        collect(*loaded.waterPatch, Xf{}, entity, all, list);
        if (!list.empty()) {
            bindShader();
            loaded.patchTexture->bind(0);
            gl::Enable(gl::BLEND);
            gl::BlendFuncSeparate(gl::ZERO, gl::ONE, gl::ZERO, gl::ONE);
            gl::BufferData(gl::ARRAY_BUFFER, static_cast<gl::GLsizeiptr>(list.size() * sizeof(Vertex)), list.data(), gl::STREAM_DRAW);
            gl::DrawArrays(gl::TRIANGLES, 0, static_cast<gl::GLsizei>(list.size()));
            gl::BlendFuncSeparate(gl::SRC_ALPHA, gl::ONE_MINUS_SRC_ALPHA, gl::SRC_ALPHA, gl::ONE_MINUS_SRC_ALPHA);
            gl::Disable(gl::BLEND);
        }
    }
    gl::BindVertexArray(0);
}

// A mod's own model box, posed the way LivingEntityRenderer poses a mob: the model's y-down space flipped and the feet dropped to the ground (the
// translation is 1.501 blocks, and it is scaled with everything else, so a half-size model still stands on its feet), turned about the vertical axis,
// and then put where the entity is. The box itself comes in the game's own model space, so a model lifted out of the game's format goes in as it is.
void MobRenderer::renderModPart(const Matrix4f& viewProj, const std::array<double, 3>& cam, const EntityPart& part, const Texture2D& texture, const std::array<double, 3>& position,
                                float yaw, float scale, const std::array<float, 3>& tint, const std::array<float, 3>& light, float hurt, const std::array<float, 3>& fogColor,
                                const std::array<float, 2>& fogRange, const std::array<float, 2>& envFog) {
    const double k = static_cast<double>(scale);
    Xf entity = mul(scaling({-k, -k, k}), translation({0.0, -1.501, 0.0}));
    entity = mul(rotY((180.0 - static_cast<double>(yaw)) * static_cast<double>(kDegrees)), entity);
    entity = mul(translation({position[0] - cam[0], position[1] - cam[1], position[2] - cam[2]}), entity);
    const std::array<bool, 7> all = {true, true, true, true, true, true, true};
    std::vector<Vertex> vertices;
    vertices.reserve(part.polygons.size() * 6);
    collect(part, Xf{}, entity, all, vertices);
    if (vertices.empty()) return;

    gl::Enable(gl::DEPTH_TEST);
    gl::Disable(gl::CULL_FACE);
    gl::Disable(gl::BLEND);
    // A mod's own model box goes into the pack's gbuffer like a mob's (it is an entity all the same).
    if (drawThroughPack(pack_, vertices, texture, tint[0], tint[1], tint[2], 1.0f, 15, 0, "", hurt > 0.0f)) return;
    shader_.use();
    gl::UniformMatrix4fv(uProj_, 1, 0, viewProj.m.data());
    gl::Uniform3f(uLight_, light[0], light[1], light[2]);
    gl::Uniform1i(uSkin_, 0);
    if (uFogColor_ >= 0) gl::Uniform3f(uFogColor_, fogColor[0], fogColor[1], fogColor[2]);
    if (uFogRange_ >= 0) gl::Uniform2f(uFogRange_, fogRange[0], fogRange[1]);
    if (uEnvFog_ >= 0) gl::Uniform2f(uEnvFog_, envFog[0], envFog[1]);
    gl::Uniform3f(uTint_, tint[0], tint[1], tint[2]);
    gl::Uniform1f(uHurt_, hurt > 0.0f ? 1.0f : 0.0f);
    texture.bind(0);
    gl::BindVertexArray(vao_);
    gl::BindBuffer(gl::ARRAY_BUFFER, vbo_);
    gl::BufferData(gl::ARRAY_BUFFER, static_cast<gl::GLsizeiptr>(vertices.size() * sizeof(Vertex)), vertices.data(), gl::STREAM_DRAW);
    gl::DrawArrays(gl::TRIANGLES, 0, static_cast<gl::GLsizei>(vertices.size()));
    gl::BindVertexArray(0);
}

void MobRenderer::renderChest(const Matrix4f& viewProj, const std::array<double, 3>& cam, const std::array<int, 3>& block, int turn, const std::string& model,
                              const std::string& picture, float openness, const std::array<float, 3>& light, const std::array<float, 3>& fogColor,
                              const std::array<float, 2>& fogRange, const std::array<float, 2>& envFog) {
    auto it = chestModels_.find(model);
    if (it == chestModels_.end()) {
        std::string error;
        it = chestModels_.emplace(model, loadEntityModel(dataDir_, "minecraft:" + model + "#main", error)).first;
    }
    const Texture2D* texture = entityPicture("chest/" + picture, false);
    if (!it->second || texture == nullptr) return;
    EntityPart chest = *it->second;
    // ChestRenderer: f = 1 - (1 - openness)^3, and the lid (with its latch) swings back by f quarter turns.
    const float shut = 1.0f - openness;
    const float angle = -(1.0f - shut * shut * shut) * 1.5707964f;
    for (const char* name : {"lid", "lock"}) {
        if (EntityPart* part = chest.find(name)) part->rotation[0] = angle;
    }
    // renderModPart draws a mob's y-down model dropped 1.501 blocks; a chest is in the block's own space, so it is turned over and put back first.
    EntityPart centred;
    centred.offset = {-8.0f, 0.0f, -8.0f};
    centred.children.push_back(std::move(chest));
    EntityPart root;
    root.offset = {0.0f, 1.501f * 16.0f, 0.0f};
    root.scale = {-1.0f, -1.0f, 1.0f};
    root.children.push_back(std::move(centred));
    renderModPart(viewProj, cam, root, *texture, {block[0] + 0.5, static_cast<double>(block[1]), block[2] + 0.5}, 180.0f + static_cast<float>(turn), 1.0f, {1.0f, 1.0f, 1.0f},
                  light, 0.0f, fogColor, fogRange, envFog);
}

// LeashKnotRenderer: the knot is drawn like a chest is, in its own block space with the game's (-1, -1, 1) scale, and with no yaw (the game's
// renderer turns nothing). Read the first time one is drawn; nothing is drawn while the game's model or picture is missing.
void MobRenderer::renderLeashKnot(const Matrix4f& viewProj, const std::array<double, 3>& cam, const std::array<double, 3>& position, const std::array<float, 3>& light,
                                  const std::array<float, 3>& fogColor, const std::array<float, 2>& fogRange, const std::array<float, 2>& envFog) {
    if (!leashKnotTried_) {
        leashKnotTried_ = true;
        std::string error;
        leashKnotModel_ = loadEntityModel(dataDir_, "minecraft:leash_knot#main", error);
        if (resources_ != nullptr) {
            const auto bytes = resources_->readBytes(ResourceLocation("minecraft", "textures/entity/lead_knot/lead_knot.png"));
            const auto image = bytes ? decodePng(*bytes) : std::nullopt;
            if (image && !image->empty()) leashKnotTexture_ = std::make_unique<Texture2D>(*image, FilterMode::Nearest);
        }
    }
    if (!leashKnotModel_ || !leashKnotTexture_) return;
    // The chest's own arrangement: the game's block-space model is turned over and put back (renderModPart drops a mob's model 1.501 blocks).
    EntityPart root;
    root.offset = {0.0f, 1.501f * 16.0f, 0.0f};
    root.scale = {-1.0f, -1.0f, 1.0f};
    root.children.push_back(*leashKnotModel_);
    renderModPart(viewProj, cam, root, *leashKnotTexture_, position, 180.0f, 1.0f, {1.0f, 1.0f, 1.0f}, light, 0.0f, fogColor, fogRange, envFog);
}

// The model of an item frame (block/template_item_frame: a few boxes) with its two pictures, read the first time one is drawn.
void MobRenderer::loadFrame(FrameModel& frame, bool glow) {
    frame.tried = true;
    const auto text = [&](const std::string& path) { return resources_->readText(ResourceLocation("minecraft", path)); };
    const auto own = text(std::string("models/block/") + (glow ? "glow_item_frame" : "item_frame") + ".json");
    const auto shape = text("models/block/template_item_frame.json");
    if (!own || !shape) return;
    const nlohmann::json ownJson = nlohmann::json::parse(*own, nullptr, false), shapeJson = nlohmann::json::parse(*shape, nullptr, false);
    if (!ownJson.is_object() || !shapeJson.is_object() || !ownJson.contains("textures") || !shapeJson.contains("elements")) return;
    const auto picture = [&](const char* name) -> std::unique_ptr<Texture2D> {
        if (!ownJson["textures"].contains(name) || !ownJson["textures"][name].is_string()) return nullptr;
        std::string path = ownJson["textures"][name].get<std::string>();
        if (path.compare(0, 10, "minecraft:") == 0) path.erase(0, 10);
        const auto bytes = resources_->readBytes(ResourceLocation("minecraft", "textures/" + path + ".png"));
        const auto image = bytes ? decodePng(*bytes) : std::nullopt;
        return image ? std::make_unique<Texture2D>(*image, FilterMode::Nearest) : nullptr;
    };
    frame.wood = picture("wood");
    frame.back = picture("back");
    if (!frame.wood || !frame.back) return;
    for (const nlohmann::json& element : shapeJson["elements"]) {
        const float x0 = element["from"][0].get<float>(), y0 = element["from"][1].get<float>(), z0 = element["from"][2].get<float>();
        const float x1 = element["to"][0].get<float>(), y1 = element["to"][1].get<float>(), z1 = element["to"][2].get<float>();
        for (const auto& [name, face] : element["faces"].items()) {
            FrameFace f;
            f.back = face.value("texture", std::string()) == "#back";
            const float u0 = face["uv"][0].get<float>() / 16.0f, v0 = face["uv"][1].get<float>() / 16.0f, u1 = face["uv"][2].get<float>() / 16.0f, v1 = face["uv"][3].get<float>() / 16.0f;
            // the corners as someone outside the face sees them: top left, top right, bottom right, bottom left
            std::array<std::array<float, 3>, 4> c{};
            if (name == "north") c = {{{x1, y1, z0}, {x0, y1, z0}, {x0, y0, z0}, {x1, y0, z0}}};
            else if (name == "south") c = {{{x0, y1, z1}, {x1, y1, z1}, {x1, y0, z1}, {x0, y0, z1}}};
            else if (name == "west") c = {{{x0, y1, z0}, {x0, y1, z1}, {x0, y0, z1}, {x0, y0, z0}}};
            else if (name == "east") c = {{{x1, y1, z1}, {x1, y1, z0}, {x1, y0, z0}, {x1, y0, z1}}};
            else if (name == "up") c = {{{x0, y1, z0}, {x1, y1, z0}, {x1, y1, z1}, {x0, y1, z1}}};
            else if (name == "down") c = {{{x0, y0, z1}, {x1, y0, z1}, {x1, y0, z0}, {x0, y0, z0}}};
            else continue;
            const float us[4] = {u0, u1, u1, u0}, vs[4] = {v0, v0, v1, v1};
            for (std::size_t i = 0; i < 4; ++i) f.v[i] = {c[i][0], c[i][1], c[i][2], us[i], vs[i]};
            frame.faces.push_back(f);
        }
    }
    frame.ok = !frame.faces.empty();
}

void MobRenderer::renderItemFrame(const Matrix4f& viewProj, const std::array<double, 3>& cam, bool glow, const std::array<double, 3>& position, float yaw, const Texture2D* icon, int rotation,
                                  const std::array<float, 3>& light, const std::array<float, 3>* itemLight) {
    FrameModel& frame = glow ? glowFrame_ : plainFrame_;
    if (!frame.tried) loadFrame(frame, glow);
    if (!frame.ok) return;
    // ItemFrameRenderer: the model's block is centred 0.46875 in front of the entity (the entity is the middle of the frame's plane, against the wall) and turned by 180 - yaw
    const double radians = static_cast<double>(yaw) * static_cast<double>(kDegrees);
    const Xf place = mul(translation({position[0] - cam[0] - std::sin(radians) * 0.46875, position[1] - cam[1], position[2] - cam[2] + std::cos(radians) * 0.46875}),
                         rotY((180.0 - static_cast<double>(yaw)) * static_cast<double>(kDegrees)));
    std::vector<Vertex> wood, back;
    for (const FrameFace& face : frame.faces) {
        std::vector<Vertex>& list = face.back ? back : wood;
        Vertex v[4];
        for (std::size_t i = 0; i < 4; ++i) {
            const V3 p = apply(place, {(face.v[i][0] - 8.0) / 16.0, (face.v[i][1] - 8.0) / 16.0, (face.v[i][2] - 8.0) / 16.0});
            v[i] = {static_cast<float>(p.x), static_cast<float>(p.y), static_cast<float>(p.z), face.v[i][3], face.v[i][4], 1.0f};
        }
        list.insert(list.end(), {v[0], v[1], v[2], v[0], v[2], v[3]});
    }
    std::vector<Vertex> item;
    if (icon != nullptr) {  // the picture of the item, half a block square, a hair in front of the back panel and turned by the frame's rotation
        const Xf turn = mul(place, rotZ(static_cast<double>(rotation & 7) * 45.0 * static_cast<double>(kDegrees)));
        const double z = 0.4475;
        const double corner[4][2] = {{0.25, 0.25}, {-0.25, 0.25}, {-0.25, -0.25}, {0.25, -0.25}};
        const float us[4] = {0.0f, 1.0f, 1.0f, 0.0f}, vs[4] = {0.0f, 0.0f, 1.0f, 1.0f};
        Vertex v[4];
        for (std::size_t i = 0; i < 4; ++i) {
            const V3 p = apply(turn, {corner[i][0], corner[i][1], z});
            v[i] = {static_cast<float>(p.x), static_cast<float>(p.y), static_cast<float>(p.z), us[i], vs[i], 1.0f};
        }
        item.insert(item.end(), {v[0], v[1], v[2], v[0], v[2], v[3]});
    }
    gl::Enable(gl::DEPTH_TEST);
    gl::Disable(gl::CULL_FACE);
    gl::Disable(gl::BLEND);
    shader_.use();
    gl::UniformMatrix4fv(uProj_, 1, 0, viewProj.m.data());
    gl::Uniform3f(uLight_, light[0], light[1], light[2]);
    gl::Uniform1i(uSkin_, 0);
    gl::Uniform3f(uTint_, 1.0f, 1.0f, 1.0f);
    gl::Uniform1f(uHurt_, 0.0f);
    if (uFogColor_ >= 0) gl::Uniform3f(uFogColor_, 0.0f, 0.0f, 0.0f);
    if (uFogRange_ >= 0) gl::Uniform2f(uFogRange_, 1.0e9f, 1.0e9f);
    if (uEnvFog_ >= 0) gl::Uniform2f(uEnvFog_, 1.0e9f, 1.0e9f);
    gl::BindVertexArray(vao_);
    gl::BindBuffer(gl::ARRAY_BUFFER, vbo_);
    const auto draw = [&](const std::vector<Vertex>& list, const Texture2D& texture) {
        if (list.empty()) return;
        texture.bind(0);
        gl::BufferData(gl::ARRAY_BUFFER, static_cast<gl::GLsizeiptr>(list.size() * sizeof(Vertex)), list.data(), gl::STREAM_DRAW);
        gl::DrawArrays(gl::TRIANGLES, 0, static_cast<gl::GLsizei>(list.size()));
    };
    draw(wood, *frame.wood);
    draw(back, *frame.back);
    if (icon != nullptr) {
        if (itemLight != nullptr) gl::Uniform3f(uLight_, (*itemLight)[0], (*itemLight)[1], (*itemLight)[2]);  // (a glow frame's item: full brightness)
        draw(item, *icon);
    }
    gl::BindVertexArray(0);
}

// A painting: the picture on a flat square of the painting's size, with the back picture on the other side. `position` is the middle of it (where the entity is), `yaw` the way it
// faces (0 faces south, a quarter turn at a time as the game turns paintings). Nothing is drawn for a picture the game's files do not have.
void MobRenderer::renderCampfireItem(const Matrix4f& viewProj, const std::array<double, 3>& cam, const std::array<int, 3>& cell, int facing, int slot, const Texture2D& icon,
                                     const std::array<float, 3>& light) {
    // CampfireRenderer: at 0.44921875 up the block, turned to Direction.from2DDataValue(slot + facing), laid down, then 5/16 towards one corner.
    const double yaw = static_cast<double>((slot + facing) % 4) * 90.0 * static_cast<double>(kDegrees);
    const double c = std::cos(yaw), s = std::sin(yaw);
    const double corner[4][2] = {{0.1875, 0.1875}, {-0.1875, 0.1875}, {-0.1875, -0.1875}, {0.1875, -0.1875}};
    const float us[4] = {1.0f, 0.0f, 0.0f, 1.0f}, vs[4] = {0.0f, 0.0f, 1.0f, 1.0f};
    Vertex v[4];
    for (std::size_t i = 0; i < 4; ++i) {
        const double lx = corner[i][0] - 0.3125, lz = corner[i][1] - 0.3125;
        v[i] = {static_cast<float>(cell[0] + 0.5 + lx * c - lz * s - cam[0]), static_cast<float>(cell[1] + 0.44921875 - cam[1]),
                static_cast<float>(cell[2] + 0.5 + lx * s + lz * c - cam[2]), us[i], vs[i], 1.0f};
    }
    const std::vector<Vertex> list = {v[0], v[1], v[2], v[0], v[2], v[3]};
    gl::Enable(gl::DEPTH_TEST);
    gl::Disable(gl::CULL_FACE);
    gl::Disable(gl::BLEND);
    shader_.use();
    gl::UniformMatrix4fv(uProj_, 1, 0, viewProj.m.data());
    gl::Uniform3f(uLight_, light[0], light[1], light[2]);
    gl::Uniform1i(uSkin_, 0);
    gl::Uniform3f(uTint_, 1.0f, 1.0f, 1.0f);
    gl::Uniform1f(uHurt_, 0.0f);
    if (uFogColor_ >= 0) gl::Uniform3f(uFogColor_, 0.0f, 0.0f, 0.0f);
    if (uFogRange_ >= 0) gl::Uniform2f(uFogRange_, 1.0e9f, 1.0e9f);
    if (uEnvFog_ >= 0) gl::Uniform2f(uEnvFog_, 1.0e9f, 1.0e9f);
    gl::BindVertexArray(vao_);
    gl::BindBuffer(gl::ARRAY_BUFFER, vbo_);
    icon.bind(0);
    gl::BufferData(gl::ARRAY_BUFFER, static_cast<gl::GLsizeiptr>(list.size() * sizeof(Vertex)), list.data(), gl::STREAM_DRAW);
    gl::DrawArrays(gl::TRIANGLES, 0, static_cast<gl::GLsizei>(list.size()));
    gl::BindVertexArray(0);
}

void MobRenderer::renderBorderWall(const Matrix4f& viewProj, const std::vector<std::array<float, 5>>& corners, const std::array<float, 3>& colour) {
    if (!forcefieldTried_) {
        forcefieldTried_ = true;
        const auto bytes = resources_->readBytes(ResourceLocation("minecraft", "textures/misc/forcefield.png"));
        if (const auto image = bytes ? decodePng(*bytes) : std::nullopt) forcefieldTexture_ = std::make_unique<Texture2D>(*image, FilterMode::Nearest);
    }
    if (!forcefieldTexture_ || corners.size() < 4) return;
    std::vector<Vertex> list;
    list.reserve(corners.size() / 4 * 6);
    for (std::size_t i = 0; i + 3 < corners.size(); i += 4) {
        Vertex v[4];
        for (std::size_t k = 0; k < 4; ++k) v[k] = {corners[i + k][0], corners[i + k][1], corners[i + k][2], corners[i + k][3], corners[i + k][4], 1.0f};
        list.insert(list.end(), {v[0], v[1], v[2], v[0], v[2], v[3]});
    }
    gl::Enable(gl::DEPTH_TEST);
    gl::Disable(gl::CULL_FACE);
    gl::Enable(gl::BLEND);
    gl::BlendFuncSeparate(gl::ONE, gl::ONE, gl::ZERO, gl::ONE);
    gl::DepthMask(gl::FALSE_);
    shader_.use();
    gl::UniformMatrix4fv(uProj_, 1, 0, viewProj.m.data());
    gl::Uniform3f(uLight_, 1.0f, 1.0f, 1.0f);
    gl::Uniform1i(uSkin_, 0);
    gl::Uniform3f(uTint_, colour[0], colour[1], colour[2]);
    gl::Uniform1f(uHurt_, 0.0f);
    if (uFogColor_ >= 0) gl::Uniform3f(uFogColor_, 0.0f, 0.0f, 0.0f);
    if (uFogRange_ >= 0) gl::Uniform2f(uFogRange_, 1.0e9f, 1.0e9f);
    if (uEnvFog_ >= 0) gl::Uniform2f(uEnvFog_, 1.0e9f, 1.0e9f);
    gl::BindVertexArray(vao_);
    gl::BindBuffer(gl::ARRAY_BUFFER, vbo_);
    forcefieldTexture_->bind(0);
    gl::BufferData(gl::ARRAY_BUFFER, static_cast<gl::GLsizeiptr>(list.size() * sizeof(Vertex)), list.data(), gl::STREAM_DRAW);
    gl::DrawArrays(gl::TRIANGLES, 0, static_cast<gl::GLsizei>(list.size()));
    gl::BindVertexArray(0);
    gl::DepthMask(1);
    gl::BlendFuncSeparate(gl::SRC_ALPHA, gl::ONE_MINUS_SRC_ALPHA, gl::SRC_ALPHA, gl::ONE_MINUS_SRC_ALPHA);
    gl::Disable(gl::BLEND);
}

void MobRenderer::renderLead(const Matrix4f& viewProj, const std::array<double, 3>& cam, const std::array<double, 3>& from, const std::array<double, 3>& to,
                             const std::array<float, 3>& light) {
    if (hookTexture_ == nullptr) {
        Image white;
        white.width = white.height = 1;
        white.rgba = {255, 255, 255, 255};
        hookTexture_ = std::make_unique<Texture2D>(white, FilterMode::Nearest);
    }
    constexpr int kSteps = 24;
    const double sag = std::min(0.5, 0.06 * std::hypot(to[0] - from[0], to[2] - from[2]));
    const auto at = [&](int i) {
        const double u = static_cast<double>(i) / kSteps;
        return std::array<double, 3>{from[0] + (to[0] - from[0]) * u - cam[0], from[1] + (to[1] - from[1]) * u - sag * std::sin(u * 3.14159265358979) - cam[1],
                                     from[2] + (to[2] - from[2]) * u - cam[2]};
    };
    std::vector<Vertex> list;
    for (int i = 0; i < kSteps; ++i) {
        const std::array<double, 3> a = at(i), b = at(i + 1);
        const double d[3] = {b[0] - a[0], b[1] - a[1], b[2] - a[2]};
        const double mid[3] = {(a[0] + b[0]) * 0.5, (a[1] + b[1]) * 0.5, (a[2] + b[2]) * 0.5};
        double n[3] = {d[1] * mid[2] - d[2] * mid[1], d[2] * mid[0] - d[0] * mid[2], d[0] * mid[1] - d[1] * mid[0]};  // across the rope and the eye
        const double length = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
        if (length < 1.0e-9) continue;
        for (double& c : n) c *= 0.025 / length;
        const float shade = i % 2 == 0 ? 1.0f : 0.7f;
        const auto corner = [&](const std::array<double, 3>& p, double side) {
            list.push_back({static_cast<float>(p[0] + n[0] * side), static_cast<float>(p[1] + n[1] * side), static_cast<float>(p[2] + n[2] * side), 0.5f, 0.5f, shade});
        };
        corner(a, -1.0);
        corner(a, 1.0);
        corner(b, 1.0);
        corner(a, -1.0);
        corner(b, 1.0);
        corner(b, -1.0);
    }
    if (list.empty()) return;
    gl::Enable(gl::DEPTH_TEST);
    gl::Disable(gl::CULL_FACE);
    gl::Disable(gl::BLEND);
    shader_.use();
    gl::UniformMatrix4fv(uProj_, 1, 0, viewProj.m.data());
    gl::Uniform3f(uLight_, light[0], light[1], light[2]);
    gl::Uniform1i(uSkin_, 0);
    gl::Uniform3f(uTint_, 0.5f, 0.4f, 0.3f);
    gl::Uniform1f(uHurt_, 0.0f);
    if (uFogColor_ >= 0) gl::Uniform3f(uFogColor_, 0.0f, 0.0f, 0.0f);
    if (uFogRange_ >= 0) gl::Uniform2f(uFogRange_, 1.0e9f, 1.0e9f);
    if (uEnvFog_ >= 0) gl::Uniform2f(uEnvFog_, 1.0e9f, 1.0e9f);
    gl::BindVertexArray(vao_);
    gl::BindBuffer(gl::ARRAY_BUFFER, vbo_);
    hookTexture_->bind(0);
    gl::BufferData(gl::ARRAY_BUFFER, static_cast<gl::GLsizeiptr>(list.size() * sizeof(Vertex)), list.data(), gl::STREAM_DRAW);
    gl::DrawArrays(gl::TRIANGLES, 0, static_cast<gl::GLsizei>(list.size()));
    gl::BindVertexArray(0);
}

void MobRenderer::renderPainting(const Matrix4f& viewProj, const std::array<double, 3>& cam, const std::string& name, int widthBlocks, int heightBlocks, const std::array<double, 3>& position,
                                 float yaw, const std::array<float, 3>& light) {
    const auto textureOf = [&](const std::string& file) -> Texture2D* {
        auto it = paintingTextures_.find(file);
        if (it == paintingTextures_.end()) {
            std::unique_ptr<Texture2D> texture;
            const auto bytes = resources_->readBytes(ResourceLocation("minecraft", "textures/painting/" + file + ".png"));
            if (const auto image = bytes ? decodePng(*bytes) : std::nullopt) texture = std::make_unique<Texture2D>(*image, FilterMode::Nearest);
            it = paintingTextures_.emplace(file, std::move(texture)).first;
        }
        return it->second.get();
    };
    Texture2D* front = textureOf(name);
    if (front == nullptr || widthBlocks <= 0 || heightBlocks <= 0) return;
    Texture2D* back = textureOf("back");
    const double radians = static_cast<double>(yaw) * static_cast<double>(kDegrees);
    const double fx = -std::sin(radians), fz = std::cos(radians);   // the way it faces
    const double rx = std::cos(radians), rz = std::sin(radians);    // to the right of someone who looks at it
    const double hw = widthBlocks / 2.0, hh = heightBlocks / 2.0;
    const double cx = position[0] - cam[0], cy = position[1] - cam[1], cz = position[2] - cam[2];
    const auto quad = [&](double depth, bool flip) {
        std::vector<Vertex> v;
        const double ox = cx + fx * depth, oz = cz + fz * depth;
        const auto corner = [&](double sx, double sy, float u, float vv) {
            const double s = flip ? -sx : sx;
            return Vertex{static_cast<float>(ox + rx * s * hw), static_cast<float>(cy + sy * hh), static_cast<float>(oz + rz * s * hw), flip ? 1.0f - u : u, vv, 1.0f};
        };
        const Vertex a = corner(-1, 1, 0.0f, 0.0f), b = corner(1, 1, 1.0f, 0.0f), c = corner(1, -1, 1.0f, 1.0f), d = corner(-1, -1, 0.0f, 1.0f);
        v.insert(v.end(), {a, b, c, a, c, d});
        return v;
    };
    gl::Enable(gl::DEPTH_TEST);
    gl::Disable(gl::CULL_FACE);
    gl::Disable(gl::BLEND);
    shader_.use();
    gl::UniformMatrix4fv(uProj_, 1, 0, viewProj.m.data());
    gl::Uniform3f(uLight_, light[0], light[1], light[2]);
    gl::Uniform1i(uSkin_, 0);
    gl::Uniform3f(uTint_, 1.0f, 1.0f, 1.0f);
    gl::Uniform1f(uHurt_, 0.0f);
    if (uFogColor_ >= 0) gl::Uniform3f(uFogColor_, 0.0f, 0.0f, 0.0f);
    if (uFogRange_ >= 0) gl::Uniform2f(uFogRange_, 1.0e9f, 1.0e9f);
    if (uEnvFog_ >= 0) gl::Uniform2f(uEnvFog_, 1.0e9f, 1.0e9f);
    gl::BindVertexArray(vao_);
    gl::BindBuffer(gl::ARRAY_BUFFER, vbo_);
    const auto draw = [&](const std::vector<Vertex>& list, const Texture2D& texture) {
        texture.bind(0);
        gl::BufferData(gl::ARRAY_BUFFER, static_cast<gl::GLsizeiptr>(list.size() * sizeof(Vertex)), list.data(), gl::STREAM_DRAW);
        gl::DrawArrays(gl::TRIANGLES, 0, static_cast<gl::GLsizei>(list.size()));
    };
    draw(quad(0.03125, false), *front);                       // the picture, on the front face (1/32 of a block out)
    if (back != nullptr) draw(quad(-0.03125, true), *back);   // the back
    gl::BindVertexArray(0);
}

// The flames a burning mob wears: the game draws them for every entity whose displayFireAnimation is set (EntityRenderDispatcher.submit, FlameFeatureRenderer). The entity is
// scaled by its own width times 1.4 and the fire is laid on it in layers, each one quad in front of the mob and facing the camera, 1.4 tall in that scaled space; every layer
// after the first is 0.45 higher, a tenth narrower, 0.03 nearer in, and takes the other of the game's two fire pictures (the pair whose alternation is what makes fire flicker).
// The layers stop when the entity's own height runs out: a chicken wears two, a zombie five. The quads face the camera because the game turns the fan by the camera's own
// orientation; here it is turned towards the camera's position, which is the same thing seen from a player's eyes.
void MobRenderer::renderFlame(const Matrix4f& viewProj, const std::array<double, 3>& cam, const std::array<double, 3>& position, float width, float height, long long worldTick,
                              const std::array<float, 3>& fogColor, const std::array<float, 2>& fogRange, const std::array<float, 2>& envFog) {
    if (width <= 0.0f || height <= 0.0f) return;
    if (!fireTried_) {  // (each is a strip of 32 pictures, one above the other, as the game's own animation of it says)
        fireTried_ = true;
        for (int i = 0; i < 2; ++i) {
            const auto bytes = resources_->readBytes(ResourceLocation("minecraft", "textures/block/fire_" + std::to_string(i) + ".png"));
            const auto image = bytes ? decodePng(*bytes) : std::nullopt;
            if (image && !image->empty()) fireTextures_[static_cast<std::size_t>(i)] = std::make_unique<Texture2D>(*image, FilterMode::Nearest);
        }
    }
    const Texture2D* const pictures[2] = {fireTextures_[0].get(), fireTextures_[1].get()};
    if (pictures[0] == nullptr || pictures[1] == nullptr) return;
    const double scale = static_cast<double>(width) * 1.4;
    // The game puts the fan where the entity stands, scaled and then turned about Y by the camera: its own +z ends up pointing at the viewer.
    const Xf place = mul(translation({position[0] - cam[0], position[1] - cam[1], position[2] - cam[2]}), rotY(std::atan2(cam[0] - position[0], cam[2] - position[2])));
    std::vector<Vertex> vertices[2];
    double left = static_cast<double>(height) / scale, half = 0.5, lift = 0.0, near = 1.4;
    for (int layer = 0; left > 0.0; ++layer) {
        const std::size_t which = static_cast<std::size_t>((layer / 2) % 2);
        const Texture2D& picture = *pictures[which];
        const int frames = std::max(1, picture.height() / picture.width());
        // The file's own animation plays the sixteenth picture first; one picture a tick, the same for every burning mob (the game animates the texture once for all of them).
        const int frame = static_cast<int>(((worldTick + 16) % frames + frames) % frames);
        float u0 = 0.0f, u1 = 1.0f;
        if (which == 0) std::swap(u0, u1);  // (that copy of the picture is mirrored)
        const float v0 = static_cast<float>(frame) / static_cast<float>(frames), v1 = static_cast<float>(frame + 1) / static_cast<float>(frames);
        const double corner[4][3] = {{-half, -lift, near}, {half, -lift, near}, {half, 1.4 - lift, near}, {-half, 1.4 - lift, near}};
        const float us[4] = {u1, u0, u0, u1}, vs[4] = {v1, v1, v0, v0};
        Vertex v[4];
        for (int i = 0; i < 4; ++i) {
            const V3 p = apply(place, {corner[i][0] * scale, corner[i][1] * scale, corner[i][2] * scale});
            v[i] = {static_cast<float>(p.x), static_cast<float>(p.y), static_cast<float>(p.z), us[i], vs[i], 1.0f};
        }
        vertices[which].insert(vertices[which].end(), {v[0], v[1], v[2], v[0], v[2], v[3]});
        left -= 0.45;
        lift -= 0.45;
        half *= 0.9;
        near -= 0.03;
    }
    if (vertices[0].empty() && vertices[1].empty()) return;
    gl::Enable(gl::DEPTH_TEST);
    gl::Disable(gl::CULL_FACE);
    gl::Disable(gl::BLEND);
    shader_.use();
    gl::UniformMatrix4fv(uProj_, 1, 0, viewProj.m.data());
    gl::Uniform3f(uLight_, 1.0f, 1.0f, 1.0f);  // (the game draws the flames at full brightness, whatever light the mob stands in)
    gl::Uniform1i(uSkin_, 0);
    gl::Uniform3f(uTint_, 1.0f, 1.0f, 1.0f);
    gl::Uniform1f(uHurt_, 0.0f);
    if (uFogColor_ >= 0) gl::Uniform3f(uFogColor_, fogColor[0], fogColor[1], fogColor[2]);
    if (uFogRange_ >= 0) gl::Uniform2f(uFogRange_, fogRange[0], fogRange[1]);
    if (uEnvFog_ >= 0) gl::Uniform2f(uEnvFog_, envFog[0], envFog[1]);
    gl::BindVertexArray(vao_);
    gl::BindBuffer(gl::ARRAY_BUFFER, vbo_);
    for (std::size_t i = 0; i < 2; ++i) {
        if (vertices[i].empty()) continue;
        pictures[i]->bind(0);
        gl::BufferData(gl::ARRAY_BUFFER, static_cast<gl::GLsizeiptr>(vertices[i].size() * sizeof(Vertex)), vertices[i].data(), gl::STREAM_DRAW);
        gl::DrawArrays(gl::TRIANGLES, 0, static_cast<gl::GLsizei>(vertices[i].size()));
    }
    gl::BindVertexArray(0);
}

// A fishing hook (FishingHookRenderer): the bobber, a ball a quarter of a block across with the half above its middle white and the
// half below it red (drawn as two boxes: a box is what this renderer makes, and at that size the difference is a pixel or two), and
// the line from the rod's tip to it, a thin white strand that sags between them. The shader colours the faces, so the only picture
// either needs is one white pixel.
void MobRenderer::renderFishingHook(const Matrix4f& viewProj, const std::array<double, 3>& cam, const std::array<double, 3>& position,
                                    const std::array<double, 3>& lineFrom, const std::array<float, 3>& light) {
    if (hookTexture_ == nullptr) {
        Image white;
        white.width = white.height = 1;
        white.rgba = {255, 255, 255, 255};
        hookTexture_ = std::make_unique<Texture2D>(white, FilterMode::Nearest);
    }
    const float cx = static_cast<float>(position[0] - cam[0]), cy = static_cast<float>(position[1] - cam[1]), cz = static_cast<float>(position[2] - cam[2]);
    constexpr float h = 0.125f;  // (a quarter of a block: the game's bobber)
    std::vector<Vertex> upper, lower, strand;
    // A box from y0 to y1 (in the bobber's own space), the faces shaded as the game shades a model's (up 1, down 0.5, ±z 0.8, ±x 0.6).
    const auto box = [&](std::vector<Vertex>& out, float y0, float y1) {
        const auto quad = [&](const float a[3], const float b[3], const float c[3], const float d[3], float shade) {
            for (const float* p : {a, b, c, a, c, d}) out.push_back({cx + p[0], cy + p[1], cz + p[2], 0.5f, 0.5f, shade});
        };
        const float x0 = -h, x1 = h, z0 = -h, z1 = h;
        const float top[4][3] = {{x0, y1, z0}, {x0, y1, z1}, {x1, y1, z1}, {x1, y1, z0}};
        const float bottom[4][3] = {{x0, y0, z1}, {x0, y0, z0}, {x1, y0, z0}, {x1, y0, z1}};
        const float north[4][3] = {{x1, y0, z0}, {x0, y0, z0}, {x0, y1, z0}, {x1, y1, z0}};
        const float south[4][3] = {{x0, y0, z1}, {x1, y0, z1}, {x1, y1, z1}, {x0, y1, z1}};
        const float east[4][3] = {{x1, y0, z1}, {x1, y0, z0}, {x1, y1, z0}, {x1, y1, z1}};
        const float west[4][3] = {{x0, y0, z0}, {x0, y0, z1}, {x0, y1, z1}, {x0, y1, z0}};
        quad(top[0], top[1], top[2], top[3], 1.0f);
        quad(bottom[0], bottom[1], bottom[2], bottom[3], 0.5f);
        quad(north[0], north[1], north[2], north[3], 0.8f);
        quad(south[0], south[1], south[2], south[3], 0.8f);
        quad(east[0], east[1], east[2], east[3], 0.6f);
        quad(west[0], west[1], west[2], west[3], 0.6f);
    };
    box(upper, 0.0f, h);
    box(lower, -h, 0.0f);
    // The line, sixteen steps from the rod's tip to the bobber, each a quad across the way it is seen (the game draws it as a strip):
    // a hundredth of a block wide at the far end and a hair wider at the near one, so it stays a pixel or two wide on the screen.
    {
        const double span = std::sqrt((position[0] - lineFrom[0]) * (position[0] - lineFrom[0]) + (position[2] - lineFrom[2]) * (position[2] - lineFrom[2]));
        const double sag = std::min(0.12, 0.02 * span);  // (the strand hangs a little below the straight run, more the further the cast)
        const auto at = [&](double u) {
            return std::array<double, 3>{lineFrom[0] + (position[0] - lineFrom[0]) * u,
                                         lineFrom[1] + (position[1] - lineFrom[1]) * u - sag * std::sin(u * 3.14159265358979),
                                         lineFrom[2] + (position[2] - lineFrom[2]) * u};
        };
        constexpr int kSteps = 16;
        for (int i = 0; i < kSteps; ++i) {
            const std::array<double, 3> a = at(static_cast<double>(i) / kSteps), b = at(static_cast<double>(i + 1) / kSteps);
            const double pa[3] = {a[0] - cam[0], a[1] - cam[1], a[2] - cam[2]};
            const double pb[3] = {b[0] - cam[0], b[1] - cam[1], b[2] - cam[2]};
            const double d[3] = {pb[0] - pa[0], pb[1] - pa[1], pb[2] - pa[2]};
            const double m[3] = {(pa[0] + pb[0]) * 0.5, (pa[1] + pb[1]) * 0.5, (pa[2] + pb[2]) * 0.5};
            double n[3] = {d[1] * m[2] - d[2] * m[1], d[2] * m[0] - d[0] * m[2], d[0] * m[1] - d[1] * m[0]};  // across the line and the eye
            const double length = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
            if (length < 1.0e-9) continue;
            const double halfA = 0.0125, halfB = 0.008;  // the near end a little wider
            for (double& c : n) c /= length;
            const auto corner = [&](const double* p, double side, double half_) {
                strand.push_back({static_cast<float>(p[0] + n[0] * side * half_), static_cast<float>(p[1] + n[1] * side * half_),
                                  static_cast<float>(p[2] + n[2] * side * half_), 0.5f, 0.5f, 1.0f});
            };
            corner(pa, -1.0, halfA);
            corner(pa, 1.0, halfA);
            corner(pb, 1.0, halfB);
            corner(pa, -1.0, halfA);
            corner(pb, 1.0, halfB);
            corner(pb, -1.0, halfB);
        }
    }
    gl::Enable(gl::DEPTH_TEST);
    gl::Disable(gl::CULL_FACE);
    gl::Disable(gl::BLEND);
    shader_.use();
    gl::UniformMatrix4fv(uProj_, 1, 0, viewProj.m.data());
    gl::Uniform3f(uLight_, light[0], light[1], light[2]);
    gl::Uniform1i(uSkin_, 0);
    gl::Uniform1f(uHurt_, 0.0f);
    if (uFogColor_ >= 0) gl::Uniform3f(uFogColor_, 0.0f, 0.0f, 0.0f);
    if (uFogRange_ >= 0) gl::Uniform2f(uFogRange_, 1.0e9f, 1.0e9f);
    if (uEnvFog_ >= 0) gl::Uniform2f(uEnvFog_, 1.0e9f, 1.0e9f);
    gl::BindVertexArray(vao_);
    gl::BindBuffer(gl::ARRAY_BUFFER, vbo_);
    hookTexture_->bind(0);
    const auto draw = [&](const std::vector<Vertex>& list, float r, float g, float b) {
        if (list.empty()) return;
        gl::Uniform3f(uTint_, r, g, b);
        gl::BufferData(gl::ARRAY_BUFFER, static_cast<gl::GLsizeiptr>(list.size() * sizeof(Vertex)), list.data(), gl::STREAM_DRAW);
        gl::DrawArrays(gl::TRIANGLES, 0, static_cast<gl::GLsizei>(list.size()));
    };
    draw(strand, 1.0f, 1.0f, 1.0f);
    draw(upper, 1.0f, 1.0f, 1.0f);
    draw(lower, 1.0f, 0.0f, 0.0f);
    gl::BindVertexArray(0);
}

// ExperienceOrbRenderer: one picture of the sheets out of sixteen, a third of a block across, a tenth of a block above where the orb is and
// turned to face the camera about the vertical, at full brightness (an orb is its own light) and brightening and dimming a little as it ages.
// The texture's own colours are the yellow-green of the orb; the pulse is the shade of its corners, so every orb is one draw call.
void MobRenderer::renderExperienceOrbs(const Matrix4f& viewProj, const std::array<double, 3>& cam, const std::vector<XpOrb>& orbs, double partialTick,
                                       const std::array<float, 3>& fogColor, const std::array<float, 2>& fogRange, const std::array<float, 2>& envFog) {
    if (orbs.empty()) return;
    if (!orbTried_) {  // (it is under entity/experience/: the sheet of an orb, as the game keeps it)
        orbTried_ = true;
        const auto bytes = resources_->readBytes(ResourceLocation("minecraft", "textures/entity/experience/experience_orb.png"));
        const auto image = bytes ? decodePng(*bytes) : std::nullopt;
        if (image && !image->empty()) orbTexture_ = std::make_unique<Texture2D>(*image, FilterMode::Nearest);
        falcon::log::line("xp: orb renderer: %s (%dx%d)\n", orbTexture_ ? "picture loaded" : "NO PICTURE", image ? image->width : 0, image ? image->height : 0);
    }
    if (orbTexture_ == nullptr) return;
    std::vector<Vertex> vertices;
    for (const XpOrb& orb : orbs) {
        if (orb.count <= 0) continue;
        const double x = orb.xo + (orb.x - orb.xo) * partialTick;
        const double y = orb.yo + (orb.y - orb.yo) * partialTick;
        const double z = orb.zo + (orb.z - orb.zo) * partialTick;
        const double dx = x - cam[0], dy = y - cam[1], dz = z - cam[2];
        if (dx * dx + dy * dy + dz * dz > 48.0 * 48.0) continue;  // (the game draws entities out to the render distance; an orb is a speck)
        const Xf place = mul(translation({dx, dy + 0.1, dz}), mul(rotY(std::atan2(cam[0] - x, cam[2] - z)), scaling({0.3, 0.3, 0.3})));
        const int icon = orb.icon();
        const float u0 = static_cast<float>(icon % 4) / 4.0f, u1 = static_cast<float>(icon % 4 + 1) / 4.0f;
        const float v0 = static_cast<float>(icon / 4) / 4.0f, v1 = static_cast<float>(icon / 4 + 1) / 4.0f;
        // The game's own corners: a block across, from a quarter below its middle to three quarters above it.
        const double corner[4][3] = {{-0.5, -0.25, 0.0}, {0.5, -0.25, 0.0}, {0.5, 0.75, 0.0}, {-0.5, 0.75, 0.0}};
        const float us[4] = {u0, u1, u1, u0}, vs[4] = {v1, v1, v0, v0};
        const float pulse = static_cast<float>(0.85 + 0.15 * std::sin((static_cast<double>(orb.age) + partialTick) * 0.6));
        Vertex v[4];
        for (int i = 0; i < 4; ++i) {
            const V3 p = apply(place, {corner[i][0], corner[i][1], corner[i][2]});
            v[i] = {static_cast<float>(p.x), static_cast<float>(p.y), static_cast<float>(p.z), us[i], vs[i], pulse};
        }
        vertices.insert(vertices.end(), {v[0], v[1], v[2], v[0], v[2], v[3]});
    }
    if (vertices.empty()) return;
    gl::Enable(gl::DEPTH_TEST);
    gl::Disable(gl::CULL_FACE);  // (a sprite: it is seen from one side only, and that side is always towards the camera)
    gl::Disable(gl::BLEND);
    shader_.use();
    gl::UniformMatrix4fv(uProj_, 1, 0, viewProj.m.data());
    gl::Uniform3f(uLight_, 1.0f, 1.0f, 1.0f);  // full bright, as the game draws an orb (LightTexture.FULL_BRIGHT)
    gl::Uniform1i(uSkin_, 0);
    // The game's sheet is greyscale, and the yellow-green of an orb is the tint of its own renderer (about a third of the blue of the white);
    // the pulse of its age is the shade of the corners.
    gl::Uniform3f(uTint_, 1.0f, 1.0f, 0.45f);
    gl::Uniform1f(uHurt_, 0.0f);
    if (uFogColor_ >= 0) gl::Uniform3f(uFogColor_, fogColor[0], fogColor[1], fogColor[2]);
    if (uFogRange_ >= 0) gl::Uniform2f(uFogRange_, fogRange[0], fogRange[1]);
    if (uEnvFog_ >= 0) gl::Uniform2f(uEnvFog_, envFog[0], envFog[1]);
    gl::BindVertexArray(vao_);
    gl::BindBuffer(gl::ARRAY_BUFFER, vbo_);
    orbTexture_->bind(0);
    gl::BufferData(gl::ARRAY_BUFFER, static_cast<gl::GLsizeiptr>(vertices.size() * sizeof(Vertex)), vertices.data(), gl::STREAM_DRAW);
    gl::DrawArrays(gl::TRIANGLES, 0, static_cast<gl::GLsizei>(vertices.size()));
    gl::BindVertexArray(0);
}

}  // namespace falcon
