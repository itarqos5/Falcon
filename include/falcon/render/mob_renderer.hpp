#pragma once

#include "falcon/assets/image.hpp"
#include "falcon/world/dragon.hpp"
#include "falcon/world/model_anim.hpp"
#include "falcon/gfx/iris_pipeline.hpp"
#include "falcon/gfx/shader.hpp"
#include "falcon/gfx/texture.hpp"
#include "falcon/render/camera.hpp"
#include "falcon/render/entity_model.hpp"
#include "falcon/world/xp_orb.hpp"

#include <array>
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace falcon {

class ResourceManager;

// How a mob stands and moves this frame.
struct MobPose {
    std::array<double, 3> position{};  // the feet, in world coordinates
    float bodyYaw = 0.0f;              // degrees
    float headYaw = 0.0f;              // the head's turn against the body, degrees
    float headPitch = 0.0f;            // degrees, positive looks down
    float walkPosition = 0.0f;         // the walk cycle and how hard the legs swing (0..1)
    float walkSpeed = 0.0f;
    double ageTicks = 0.0;
    // An armor stand: its flags (1 small, 4 has arms, 8 no base plate) and the pose of head, body, left arm, right arm, left leg and right leg in degrees (x, y, z); the defaults are what the
    // game gives a stand that was not posed.
    int standFlags = 0;
    std::array<std::array<float, 3>, 6> standPose{{{0, 0, 0}, {0, 0, 0}, {-10, 0, -10}, {-10, 0, 10}, {-1, 0, -1}, {1, 0, 1}}};
    std::array<float, 3> light{1.0f, 1.0f, 1.0f};  // the light colour where the mob stands
    int skyLight = 15;                            // the sky and block light there (0..15): what a pack's
    int blockLight = 0;                           // gbuffers_entities program reads as the light map
    float hurt = 0.0f;   // 0..1: how red the mob is from a blow (it fades in half a second)
    float death = 0.0f;  // ticks since it died (0: alive): it falls over on its side
    float flapTime = 0.0f;  // the Ender Dragon's wing beat (EnderDragon.flapTime, eased from oFlapTime)
    float tendril = 0.0f, heart = 0.0f;  // a warden's tendril and heart animations, 0..1 (Warden.getTendrilAnimation, getHeartAnimation)
    float wetShade = 1.0f, shakeAnim = 0.0f;  // a wolf's wet shade of its body, 0.75..1 (Wolf.getWetShade), and how far its shake has come (getShakeAnim, 0..2)
    float headRoll = 0.0f;  // a wolf's head tilt as it begs (Wolf.getHeadRollAngle), in radians
    bool dancing = false;   // an allay dancing to a jukebox (Allay.isDancing): its head tilts and its root rocks to the beat
    bool glowing = false;   // the glowing outline (Entity.isCurrentlyGlowing): it has the glowing effect, from a potion or a spectral arrow's hit (white, no team)
    // An invisible mob (Entity.isInvisible): its body is not drawn, but its worn armour and what it holds still are (LivingEntityRenderer.submit: the layers
    // are submitted whatever the body does). `invisibleToViewer` is Entity.isInvisibleTo the local player; when it is false the body is drawn translucent.
    bool invisible = false;
    bool invisibleToViewer = false;
    // The body shivers (LivingEntityRenderer.isShaking: a zombie villager being cured, ZombieVillager.isConverting): it is turned by a small swing each tick.
    bool shaking = false;
    ModelAnimStarts animStart = noModelAnims();  // the tick each keyed animation of the model started on (Mob.animStart); stopped when not set
    bool swimming = false;  // in water (Entity.isInWater): a frog's walk is its swimming one (FrogRenderState.isSwimming)
    // The dragon's pose is read out of where it has been (EnderDragonRenderState): the record and the part of a tick to read it at, whether it is
    // perched, or landing or taking off (and then how far off the podium is, squared), and how long it has been dying.
    const DragonFlightHistory* flight = nullptr;
    float flightPartial = 0.0f;
    bool dragonSitting = false, dragonLanding = false;
    double eggDistanceSq = 0.0;
    bool crystalHidesBase = false;  // an end crystal a player set down shows no bedrock base
    float dragonDeathTime = 0.0f;
    float chickenFlap = 0.0f, chickenFlapSpeed = 0.0f;  // a chicken's wing beat: its phase and how far the wings are out (ChickenRenderState.flap, flapSpeed)
    int eatTick = 0;          // a sheep's Sheep.eatAnimationTick: 40 when a graze starts, run down to 0 (its head dips while above 0)
    bool sitting = false;     // a tamed wolf (or cat) told to sit (TamableAnimal.sitting): WolfModel.setSittingPose takes over its body and legs
    bool eating = false;      // a panda eating what it holds (Panda.isEating: its eat counter runs), so the item in its mouth moves
    float lieDown = 0.0f, lieDownTail = 0.0f, relaxOne = 0.0f;  // a cat on a bed (Cat.getLieDownAmount, getLieDownAmountTail, getRelaxStateOneAmount)
    float eatPartial = 0.0f;  // the partial tick the head's dip is taken at
    int entityId = 0;         // the mob's id: a witch's nose sways at a pace of its own (id % 10)
    bool onGround = true;     // the mob stands on something (a flier's wings and legs change when it is in the air)
    float swell = 0.0f;  // a creeper about to go off: how far its fuse has come, 0..1
    bool charged = false;  // a creeper lightning struck: the blue charge runs over it
    bool shooting = false;  // a ghast charging its fireball (Ghast.isCharging): it wears its shooting picture
    bool eyesGlowing = false;  // a creaking that is active (Creaking.isActive): its eyes layer is drawn lit
    // A villager lying in its bed (Pose.SLEEPING with a bed to lie on): LivingEntityRenderer.setupRotations lays it on its back, turned by sleepYaw,
    // and submit moves it back along the bed by bedStepX/Z times the eye height less 0.1.
    bool sleeping = false;
    float sleepYaw = 0.0f;
    int bedStepX = 0, bedStepZ = 0;
    // An animal that has not grown up: its own model and picture (<model>_baby) and half the size (AgeableMob's 0.5).
    bool baby = false;
    int variant = 0;  // which of the type's pictures (an axolotl's colour, a frog's climate)
    bool toast = false;  // a rabbit named Toast wears the rabbit_toast picture whatever its kind (RabbitRenderer.extractRenderState: checkMagicName)
    float action = 0.0f;  // how far into the species' own pose it is (Mob::action)
    float scale = 1.0f;
    // A transform for the whole model, applied after the mob's own pose and before its place in the world: the rows of a 3x4 affine matrix,
    // row-major (the 3x3 part, then the translation). A spawner's display is set this way (SpawnerRenderer); the identity changes nothing.
    std::array<double, 12> outside = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
    float healthFraction = 1.0f;        // an iron golem cracks as it loses health
    const Texture2D* skin = nullptr;    // a mannequin's own skin (null: the default one)
    int stance = 0;                     // a mannequin's pose (Mob::stance)
    bool carrying = false;              // an enderman with a block holds its arms forward
    bool creepy = false;                // an enderman with a target (Enderman.isCreepy): its head drops and its hat stays up
    bool angry = false;                 // a wolf that was provoked wears the angry picture, red eyes and all
    bool tamed = false;                 // a tamed wolf wears the game's tame picture
    bool saddled = false;               // a horse, a donkey, a mule, a pig or a strider with a saddle on
    bool ghastRopes = false;            // a happy ghast in a harness with a lead on it (HappyGhastRenderer's RopesLayer)
    bool ridden = false;                // with a rider: a saddled horse's reins show
    std::string coat, markings;         // a horse's or a llama's own picture, and what is painted over it (under textures/entity/, no ".png"); "" for the usual
    std::string bodyArmor;              // a horse armour's material (entity/equipment/horse_body/<material>), "" for none
    int armorCracks = 0;                // a wolf's armour: its crackiness (wolfArmorCracks: 1 low, 2 medium, 3 high), drawn over it; 0 for none
    bool sheared = false;               // a shorn sheep has no fleece to draw
    bool upsideDown = false;            // a mob named Dinnerbone or Grumm is drawn upside down (LivingEntityRenderer.isEntityUpsideDown)
    std::uint32_t woolColor = 0xE6E6E6;  // the tint of a sheep's fleece (sheepWoolTint: an undyed one is 0xE6E6E6, the game's white)
    bool woolUndercoat = false;          // the fur under the fleece is drawn: a dyed sheep, or a jeb_ one (SheepWoolUndercoatLayer)
    std::uint32_t collarColor = 0xB02E26;  // a tamed wolf's or cat's collar (red until it is dyed)
    // A boat: how far each paddle has rowed (radians, AbstractBoat.getRowingTime), left then right; 0 for a paddle at rest.
    std::array<float, 2> paddleRowing{};
    // A boat that has just been hit rocks about its length by this many degrees (AbstractBoatRenderer's hurtTime shake).
    float boatShake = 0.0f;
    bool boatUnderwater = false;  // no water mask then: the water is meant to be seen
    // What it wears, head, chest, legs, feet: the item's name ("iron_helmet"), "" for an empty slot. Drawn as the mob's own armour layers (the
    // game's "minecraft:<model>#helmet" ... in entity-models.json) in the body's pose, with the game's armour pictures
    // (textures/entity/equipment/humanoid/iron). What it holds is mainHand, below.
    std::array<std::string, 4> armor;
    // The trim of each worn piece as "<material>/<pattern>" (ItemIcons::armorTrimKey), "" for a plain piece: the trim is drawn over the piece.
    std::array<std::string, 4> armorTrim;
    // Which worn pieces have an enchantment glint (ItemStack.hasFoil: enchanted, or a glint override), and the options that move it.
    std::array<bool, 4> armorGlint{};
    // The colour of each worn piece that is dyed leather (ItemStack.tintColor, 0xRRGGBB), -1 for an undyed one: the leather layer takes it
    // (HumanoidArmorLayer: DyedItemColor), and the undyed leather is 0xA06540.
    std::array<int, 4> armorTint{-1, -1, -1, -1};
    float glintStrength = 0.75f;  // the glintStrength option (GlobalSettings GlintAlpha)
    double glintSpeed = 0.5;      // the glintSpeed option (TextureTransform.setupGlintTexturing)
    // What it holds in its main hand (the item's name, "" for nothing): a skeleton's bow, a zombie's sword, an armored stand's item. The renderer
    // reports where the main arm is (MobHands) and the caller draws the item there with HandRenderer::renderItemInHand.
    std::string mainHand;
    // A villager's or zombie villager's clothes (VillagerProfessionLayer): the biome type ("plains"), the profession ("" for none) and its level (1..5).
    std::string villagerType, profession;
    int professionLevel = 0;
    bool aggressive = false;  // an illager that is attacking: its arms come apart and what it holds shows
    bool casting = false;     // an evoker or illusioner in the middle of a spell
    bool flowerOffered = false;  // an iron golem holding a poppy out (IronGolemRenderState.flowerBlock)
};

// Where a mob's arms are this frame (the same 4x4 column-major form BodyHands carries), so a held item can be put in the hand.
struct MobHands {
    std::array<double, 16> right{};
    std::array<double, 16> left{};
    bool valid = false;
    std::array<double, 16> carried{};  // where an enderman's block goes (CarriedBlockLayer), from the block's own 0..1 space
    std::array<double, 16> flower{};   // where an iron golem's poppy goes (IronGolemFlowerLayer), valid when flowerValid
    bool flowerValid = false;
    std::array<double, 16> mouth{};    // where a fox's item is held (FoxHeldItemLayer), valid when mouthValid
    bool mouthValid = false;
};

// The tint of a sheep's fleece (SheepRenderState.getWoolColor): ColorLerper.Type.SHEEP's colour for its dye (the diffuse colour at three quarters,
// white as 0xE6E6E6). A jeb_ sheep runs through the sixteen dyes, 25 ticks each, blending into the next, at its age in ticks (ColorLerper.getLerpedColor).
std::uint32_t sheepWoolTint(int dye, bool jeb, double ageTicks);

// The mobs of a server, drawn from the game's own models (entity-models.json) and pictures (textures/entity): the mob types in the table of mob_renderer.cpp (about fifty of
// them, the ones people meet), each with the model and picture the game gives it, and the way its parts move: a biped swings arms and legs (a zombie holds its arms out), a
// quadruped its four legs, the rest only turn their head. A type that is not in the table is not drawn. A model and its picture are loaded the first time a mob of that type is
// seen.
class MobRenderer {
public:
    // Null (and `error`) when the shader cannot be made.
    [[nodiscard]] static std::unique_ptr<MobRenderer> create(const ResourceManager& resources, const std::filesystem::path& gameDataDir, std::string& error);
    ~MobRenderer();
    MobRenderer(const MobRenderer&) = delete;
    MobRenderer& operator=(const MobRenderer&) = delete;

    // Whether mobs of this type ("zombie", without the namespace) can be drawn.
    [[nodiscard]] static bool supports(const std::string& type);
    [[nodiscard]] static std::vector<std::string> supportedTypes();
    // The box of a type in blocks (width and depth, height); false for a type that is not in the table.
    [[nodiscard]] static bool sizeOf(const std::string& type, float& width, float& height);
    // Whether a mob of this type can be hit (everything but arrows in the air).
    [[nodiscard]] static bool attackable(const std::string& type);

    // Draws a mob into the frame that was just drawn; `viewProj` is that frame's view and projection, `cam` where its camera is. Nothing happens for a type that is not supported
    // or whose files are missing.
    void render(const Matrix4f& viewProj, const std::array<double, 3>& cam, const std::string& type, const MobPose& pose,
                const std::array<float, 3>& fogColor, const std::array<float, 2>& fogRange, const std::array<float, 2>& envFog, MobHands* hands = nullptr);
    // One box of a model a mod supplied (world/mod_entity.hpp's ModModelPart, turned into an EntityPart by modEntityPart): drawn the way a mob's own
    // parts are, at `position` (the feet), turned by `yaw` (degrees, 0 faces south) and sized by `scale`, with its picture and its tint. `light` is
    // the colour where it stands, and `hurt` (0..1) the red of a blow just taken. A model of several boxes is several calls, one per picture and tint;
    // a picture that is not there is the caller's business, not this one's.
    void renderModPart(const Matrix4f& viewProj, const std::array<double, 3>& cam, const EntityPart& part, const Texture2D& texture, const std::array<double, 3>& position, float yaw,
                       float scale, const std::array<float, 3>& tint, const std::array<float, 3>& light, float hurt, const std::array<float, 3>& fogColor,
                       const std::array<float, 2>& fogRange, const std::array<float, 2>& envFog);
    // A chest whose lid is moving (ChestRenderer): the game's chest model ("chest", "double_chest_left" or "double_chest_right") with entity/chest/<picture>,
    // on the block at `block`, turned `turn` degrees clockwise from facing south, the lid `openness` (0..1) of the way up.
    void renderChest(const Matrix4f& viewProj, const std::array<double, 3>& cam, const std::array<int, 3>& block, int turn, const std::string& model, const std::string& picture,
                     float openness, const std::array<float, 3>& light, const std::array<float, 3>& fogColor, const std::array<float, 2>& fogRange, const std::array<float, 2>& envFog);
    // A lead's knot on a fence (LeashKnotRenderer): the game's leash_knot model and textures/entity/lead_knot/lead_knot.png, at `position`, the fence's middle
    // (0.375 of a block up: LeashFenceKnotEntity.OFFSET_Y), turned by the game's (-1, -1, 1) scale and no yaw of its own.
    void renderLeashKnot(const Matrix4f& viewProj, const std::array<double, 3>& cam, const std::array<double, 3>& position, const std::array<float, 3>& light,
                         const std::array<float, 3>& fogColor, const std::array<float, 2>& fogRange, const std::array<float, 2>& envFog);
    // An item frame: its wooden frame (the glow one has a different back) with the picture of what is in it, turned by `rotation` eighths of a turn; `position` is where the entity is
    // (the middle of the frame's plane), `yaw` the way it faces (0 is south). `icon` may be null for an empty frame. `itemLight` (null: the frame's own light) is the light the item
    // is drawn with: a glow item frame draws what it holds at full brightness (ItemFrameRenderer's 0xF000F0).
    void renderItemFrame(const Matrix4f& viewProj, const std::array<double, 3>& cam, bool glow, const std::array<double, 3>& position, float yaw, const Texture2D* icon, int rotation,
                         const std::array<float, 3>& light, const std::array<float, 3>* itemLight = nullptr);
    // Food cooking on a campfire (CampfireRenderer): the item's picture lying flat, 0.375 square, in one of the four corners of the block at
    // `cell`. `facing` is the campfire's own (0 south, 1 west, 2 north, 3 east) and `slot` which of its four places it is.
    void renderCampfireItem(const Matrix4f& viewProj, const std::array<double, 3>& cam, const std::array<int, 3>& cell, int facing, int slot, const Texture2D& icon,
                            const std::array<float, 3>& light);
    // The wall of the world border (WorldBorderRenderer): the game's forcefield picture, added onto what is behind it. `corners` are
    // x, y, z (relative to the camera), u, v, four to a tile; `colour` is already faded by the distance.
    void renderBorderWall(const Matrix4f& viewProj, const std::vector<std::array<float, 5>>& corners, const std::array<float, 3>& colour);
    // A lead's rope (LeashFeatureRenderer): a sagging brown strip from `from` to `to` in the world, every other length of it darker.
    void renderLead(const Matrix4f& viewProj, const std::array<double, 3>& cam, const std::array<double, 3>& from, const std::array<double, 3>& to, const std::array<float, 3>& light);
    // A painting: the picture ("kebab": textures/painting/kebab.png) on a square of widthBlocks x heightBlocks, its middle at `position`, facing `yaw` (0 is south).
    void renderPainting(const Matrix4f& viewProj, const std::array<double, 3>& cam, const std::string& name, int widthBlocks, int heightBlocks, const std::array<double, 3>& position, float yaw,
                        const std::array<float, 3>& light);
    // The flames a burning mob wears (FlameFeatureRenderer): a fan of the game's own fire pictures in front of it and facing the camera, one layer above the last, each a little
    // narrower and a little nearer. `position` is the mob's feet and `width`/`height` its box; `worldTick` plays the fire animation, which is the same for every burning mob.
    // Nothing is drawn when the game's fire pictures are missing.
    void renderFlame(const Matrix4f& viewProj, const std::array<double, 3>& cam, const std::array<double, 3>& position, float width, float height, long long worldTick,
                     const std::array<float, 3>& fogColor, const std::array<float, 2>& fogRange, const std::array<float, 2>& envFog);
    // A fishing hook (FishingHookRenderer): the game's ball a quarter of a block across, white over its middle and red below it, and
    // the line from the rod's tip (`lineFrom`) to it. `position` is the bobber's middle in the world and `light` the colour where it floats.
    void renderFishingHook(const Matrix4f& viewProj, const std::array<double, 3>& cam, const std::array<double, 3>& position, const std::array<double, 3>& lineFrom,
                           const std::array<float, 3>& light);
    // The experience orbs (ExperienceOrbRenderer): a camera-facing sprite of the game's sixteen-picture sheet, a third of a block across,
    // drawn at full brightness with the pulse of its age. Positions are drawn between ticks with `partialTick`.
    void renderExperienceOrbs(const Matrix4f& viewProj, const std::array<double, 3>& cam, const std::vector<XpOrb>& orbs, double partialTick,
                              const std::array<float, 3>& fogColor, const std::array<float, 2>& fogRange, const std::array<float, 2>& envFog);

    // The pack whose gbuffers_entities program draws a mob's model instead of this renderer's own
    // shader (nullptr: the game's shader). Set when a pack is loaded, cleared when it is turned off.
    void setPack(IrisPipeline* pipeline) { pack_ = pipeline; }

private:
    MobRenderer() = default;
    struct Loaded {
        bool ok = false;
        EntityPart model;
        std::optional<EntityPart> wool;  // a sheep's fleece, a second model on top
        std::optional<EntityPart> undercoat;  // a sheep's fur under the fleece, drawn once it is dyed (SheepWoolUndercoatLayer)
        std::optional<EntityPart> outer;  // a slime's see-through shell
        std::unique_ptr<Texture2D> outerTexture;  // its own picture, when it is not the body's (a breeze's wind)
        std::optional<EntityPart> clothes;  // a drowned's, stray's or bogged's outer layer, or a villager's model without its hat
        std::unique_ptr<Texture2D> clothesTexture, eyesTexture;  // eyesTexture: an enderman's, spider's or phantom's eyes, drawn fully lit
        std::array<std::unique_ptr<Texture2D>, 3> wardenGlow;  // a warden's bioluminescent picture and its two pulsating spots (WardenRenderer)
        std::unique_ptr<Texture2D> wardenHeart;  // a warden's heart picture, lit by its heart animation (warden_heart.png)
        // The dying dragon falls to pieces: its picture with the pixels gone that dragon_exploding.png marks for that far into its death
        // (the entityCutoutDissolve render type), made again as it goes on.
        Image dissolveBase, dissolveMask;
        std::unique_ptr<Texture2D> dissolve;
        int dissolveStep = -1;
        std::optional<EntityPart> small;  // an armor stand's small model
        std::optional<EntityPart> charge;  // a charged creeper's second skin (CreeperPowerLayer)
        std::unique_ptr<Texture2D> chargeTexture;
        std::optional<EntityPart> waterPatch;  // a boat's lid for the water (BoatRenderer's waterPatchModel)
        std::unique_ptr<Texture2D> patchTexture;
        std::optional<EntityPart> saddle;  // the saddle's own model, over the body
        std::unique_ptr<Texture2D> saddleTexture;
        std::optional<EntityPart> harness, ropes;  // a happy ghast's harness (SimpleEquipmentLayer) and its ropes (RopesLayer), for an adult
        std::unique_ptr<Texture2D> ropesTexture;
        std::map<std::string, std::unique_ptr<Texture2D>> harnessTextures;  // by the harness item's name ("red_harness"); null for one that cannot be read
        std::optional<EntityPart> bodyArmor;  // a horse's armour layer
        bool bodyArmorTried = false;
        std::array<std::unique_ptr<Texture2D>, 3> armorCrackTextures;  // WolfArmorLayer's low, medium and high crackiness pictures (null when unreadable)
        bool armorCracksTried = false;
        std::optional<EntityPart> decor;  // LlamaDecorLayer's model: a llama's carpet, and a trader llama's own decor
        bool decorTried = false;
        std::array<std::optional<EntityPart>, 4> armorLayers;  // head, chest, legs, feet: the model's own armour layers, read when first worn
        std::array<bool, 4> armorTried{};
        std::unique_ptr<Texture2D> texture, woolTexture, collarTexture, undercoatTexture;
        std::unique_ptr<Texture2D> angryTexture;  // an angry wolf's
        std::unique_ptr<Texture2D> tameTexture;  // a tamed wolf's own picture (its variant's tame asset)
        std::unique_ptr<Texture2D> shootingTexture;  // a ghast charging its fireball (GhastRenderer.GHAST_SHOOTING_LOCATION)
        std::optional<EntityPart> pattern;  // a tropical fish's pattern layer (TropicalFishPatternLayer), drawn over its body in the pattern colour
        std::unique_ptr<Texture2D> patternTexture;
        char kind = 's';
        float scale = 1.0f;
    };
    // The model and picture of a type, or of a baby of it ("<model>_baby", drawn at half the size).
    Loaded& load(const std::string& type, bool baby, int variant, bool toast = false);
    // One of the armour layers of a model (the game's "minecraft:<model>#helmet" ...), read the first time a mob of that type wears that piece.
    // Null when the game's model file has no such layer.
    const EntityPart* armorLayer(Loaded& loaded, const std::string& type, std::size_t piece, const std::string& armorItem);
    // The picture of an armour layer ("humanoid"/"humanoid_leggings") for a material ("iron"); null when the game has none.
    const Texture2D* armorTexture(const std::string& layer, const std::string& material);
    // A picture under textures/entity/ by its path, read once; a foal's if it has one. Null when there is none.
    const Texture2D* entityPicture(const std::string& path, bool baby);
    const Texture2D* blockPicture(const std::string& name);  // a picture under textures/block/
    // How a villager layer's .mcmeta says it covers the hat: 0 not at all, 1 partly, 2 fully.
    int villagerHat(const std::string& path);
    std::map<std::string, int> villagerHats_;

    const ResourceManager* resources_ = nullptr;
    std::filesystem::path dataDir_;
    IrisPipeline* pack_ = nullptr;
    std::map<std::string, Loaded> loaded_;
    std::map<std::string, std::optional<EntityPart>> chestModels_;
    std::map<std::string, std::optional<EntityPart>> skullModels_;  // the skull a mob wears on its head, by the game's model name (read the first time)
    std::optional<EntityPart> leashKnotModel_;  // LeashKnotRenderer's model, read the first time a knot is drawn
    std::optional<EntityPart> elytraModel_;  // the elytra's wings (minecraft:elytra#main), read the first time an armour stand wears one
    std::optional<EntityPart> elytraBabyModel_;  // (minecraft:elytra_baby#main: WingsLayer's wings for a baby)
    bool elytraTried_ = false;
    bool elytraBabyTried_ = false;
    std::unique_ptr<Texture2D> leashKnotTexture_;
    bool leashKnotTried_ = false;
    struct FrameFace {
        std::array<std::array<float, 5>, 4> v;  // x, y, z (in sixteenths, 0..16 across the block the frame is in) and u, v (0..1)
        bool back = false;                      // the picture of the back panel rather than the wood
    };
    struct FrameModel {
        bool tried = false, ok = false;
        std::vector<FrameFace> faces;
        std::unique_ptr<Texture2D> wood, back;
    };
    void loadFrame(FrameModel& frame, bool glow);
    FrameModel plainFrame_, glowFrame_;
    std::map<std::string, std::unique_ptr<Texture2D>> paintingTextures_;  // by file name; null for one the game does not have
    std::array<std::unique_ptr<Texture2D>, 2> fireTextures_;              // the game's two fire pictures (block/fire_0 and block/fire_1): the flames of a burning mob
    bool fireTried_ = false;
    std::unique_ptr<Texture2D> forcefieldTexture_;  // misc/forcefield, the world border's wall
    bool forcefieldTried_ = false;
    std::unique_ptr<Texture2D> hookTexture_;  // a white pixel, for the bobber's and the line's faces (they are coloured by uTint, not by a picture)
    std::unique_ptr<Texture2D> orbTexture_;   // the game's textures/entity/experience/experience_orb.png: sixteen pictures of one orb
    bool orbTried_ = false;
    std::unique_ptr<Texture2D> glintTexture_;  // enchanted_glint_armor.png, repeated: the glint on an enchanted piece (null until it is read)
    bool glintTried_ = false;
    std::map<std::string, std::unique_ptr<Texture2D>> armorTextures_;  // "humanoid/iron" ...: the pictures of the armour pieces, by file
    ShaderProgram shader_;
    gl::GLint uProj_ = -1, uLight_ = -1, uSkin_ = -1, uTint_ = -1, uHurt_ = -1;
    gl::GLint uFogColor_ = -1, uFogRange_ = -1, uEnvFog_ = -1;
    gl::GLuint vao_ = 0, vbo_ = 0;
};

}  // namespace falcon
