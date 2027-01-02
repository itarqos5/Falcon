#pragma once

#include "falcon/assets/resource_manager.hpp"
#include "falcon/gfx/shader.hpp"
#include "falcon/gfx/texture.hpp"
#include "falcon/gfx/texture_array.hpp"
#include "falcon/render/block_models.hpp"
#include "falcon/render/camera.hpp"
#include "falcon/render/item_icons.hpp"
#include "falcon/world/block_physics.hpp"
#include "falcon/world/chunk.hpp"
#include "falcon/world/item_entity.hpp"
#include "falcon/world/item_stack.hpp"
#include "falcon/world/mesher.hpp"

#include <functional>
#include <array>
#include <string>
#include <unordered_map>
#include <vector>

namespace falcon {

class WorldRenderer;

// The game's light map colour for a sky and a block light level (0..15) and the Brightness option: what the world's shader multiplies a surface by.
[[nodiscard]] std::array<float, 3> entityLightColor(int sky, int block, float gamma);
// What the sky does to the light of everything drawn apart from the world meshes (its factor and colour, the ambient light): set each frame from the day cycle.
void setEntitySkyLight(float factor, const std::array<float, 3>& color, const std::array<float, 3>& ambient);
// ItemTransform.apply for a model a display shows (a display context's translation in sixteenths, rotation X then Y then Z, and scale), about the
// middle of the model. A display is not held in a hand, so no left-hand mirroring is applied.
[[nodiscard]] Matrix4f itemTransformMatrix(const DisplayTransform& transform);

// What the hand needs to know about the frame.
struct HandFrame {
    int width = 854;
    int height = 480;
    double partialTick = 0.0;
    float yaw = 0.0f;    // the view, degrees
    float pitch = 0.0f;
    bool rightHanded = true;  // which side the main hand is on (the Main Hand option)
    bool sleeve = true;       // the sleeve layer of that arm is shown (Skin Customization)
    int sky = 15;             // light at the player's eyes, 0..15
    int block = 0;
    float brightness = 0.5f;  // the Brightness option
    // The eyes are under water: a pack draws the hand with its gbuffers_hand_water program then.
    bool underwater = false;
    Matrix4f bob = Matrix4f::identity();  // view bobbing (identity when off)
    // The fog of the medium the eyes are in (water): colour, render-distance range, and environment range. Zero start/end means no fog.
    std::array<float, 3> fogColor = {0.0f, 0.0f, 0.0f};
    std::array<float, 2> fogRange = {1.0e9f, 1.0e9f};
    std::array<float, 2> envFog = {1.0e9f, 1.0e9f};
    // An item being eaten or drunk (ItemUseAnimation EAT / DRINK): the hand brings it to the mouth. useDuration is the whole use in ticks (0: not being used) and useRemaining
    // the ticks left, counted as the game does: ticks left - the part of this tick + 1.
    int useDuration = 0;
    float useRemaining = 0.0f;
    bool useOffhand = false;  // the item being used is in the off hand (the off hand shows the eating motion)
    // A bobber is out (FishingRodCast): the rod in the holding hand takes its cast model. fishingOffhand: that hand is the off hand.
    bool fishingOut = false;
    bool fishingOffhand = false;
    bool preserveDepth = false;
    // A compass points at the world spawn, or at the lodestone it is bound to: where the player stands and looks, and where the
    // spawn is. `dimension` is 0 the Overworld, 1 the Nether, 2 the End (a lodestone in another dimension has no target).
    std::array<double, 3> player{0.0, 0.0, 0.0};
    std::array<double, 3> spawn{0.0, 0.0, 0.0};
    int dimension = 0;
    LodestoneTracker lastDeath;  // what a recovery compass points at
    // The picture of a filled map in the main and in the off hand (GameSession::mapTexture, the pixels the world has filled in):
    // a map is drawn as itself in the hand rather than as the flat parchment its item model is (ItemInHandRenderer.renderMap).
    // Null for a stack that is not a map, or a map nothing has been drawn on yet.
    const Texture2D* mapMain = nullptr;
    const Texture2D* mapOff = nullptr;
};

// A block-entity texture: the picture itself at its native size (for shader packs, which sample it with 2D UVs) and a
// one-layer square texture array with the picture padded at the top-left (for the world shader's array sampler).
struct EntitySheet {
    TextureArray2D array;
    Texture2D image;
    int width = 0;
    int height = 0;
};

// The player's hand in first person: the bare arm (from the skin) or the held item at the bottom right (or left) of the
// screen, with the game's equip, swing and sway animations. The numbers are the game's own: the
// arm and item are placed by a chain of translations and rotations that depends on the swing and equip progress.
class HandRenderer {
public:
    HandRenderer(const ResourceManager& resources, BlockModels& models, ItemIcons& icons);
    ~HandRenderer();
    HandRenderer(const HandRenderer&) = delete;
    HandRenderer& operator=(const HandRenderer&) = delete;

    // The fog the camera is in (world_renderer.hpp fogColor() and fogRange()): the items lying in the world, the falling blocks and
    // the TNT fade into it as the world does, and so do the items in a third-person hand. The first-person hand carries its own fog
    // in the HandFrame. Call every frame; no fog by default.
    void setFog(const std::array<float, 3>& color, const std::array<float, 2>& range, const std::array<float, 2>& envFog) {
        fogColor_ = color;
        fogRange_ = range;
        envFog_ = envFog;
    }
    // Once per game tick, with both hands and the view angles.
    void tick(const ItemStack& held, const ItemStack& offhand, float yaw, float pitch);
    // An attack, a block broken or placed: starts the swing of that hand (a swing already past its middle restarts).
    // durationChange: the ticks the effects add to or take off the swing (LivingEntity.getModifiedSwingDuration: haste takes 1 + its level off, mining fatigue adds (1 + level) * 2).
    void swing(bool offhand = false, int durationChange = 0);
    // LivingEntity.swinging: a swing of either hand is under way (the game gives a loaded crossbow its held-up pose only when the
    // player is not swinging).
    [[nodiscard]] bool swinging() const { return swinging_; }
    [[nodiscard]] bool swingOffHand() const { return swingOffHand_; }
    // Attacking the air starts the attack cooldown over (the hand dips a little while it recovers).
    void resetAttackStrength() { attackTicker_ = 0; }

    // Draws both hands over the world, with their own swing, equip and use animations.
    void render(WorldRenderer& world, const HandFrame& frame);
    // Draws the items lying in the world (ItemEntityRenderer): each bobs and turns slowly, a bigger stack is drawn as a few copies. `viewProj` is the
    // frame's view and projection (the world is drawn relative to the camera, which is at `cam`).
    void renderGroundItems(WorldRenderer& world, const Matrix4f& viewProj, const std::array<double, 3>& cam, const std::vector<ItemEntity>& items, double partialTick,
                           const std::vector<ItemPickup>& pickups = {});

    // Draws an item in the hand of a player seen from outside (ItemInHandLayer): `arm` is the arm's place in the camera-relative world (PlayerBodyRenderer's BodyHands); the item is
    // turned a quarter and a half over, moved to the palm and then placed as its own model says for the third-person view. `properties` is the use state of that player's hand
    // (a bow drawn, a crossbow wound up, a shield raised): empty for a player whose state is not known here, which draws the item at rest.
    void renderItemInHand(WorldRenderer& world, const Matrix4f& viewProj, const ItemStack& stack, const std::array<double, 16>& arm, bool left, int sky, int block,
                          const ItemModelProperties& properties = {});

    // Draws the blocks that fall and the TNT that burns (FallingBlockRenderer, TntRenderer): a whole block, the TNT swelling and flashing white at the end.
    // A block a mob is holding (an enderman's), at the place MobRenderer gave.
    void renderCarriedBlock(WorldRenderer& world, const Matrix4f& viewProj, Block carried, const std::array<double, 16>& place, int sky, int block);
    // An item a mob holds somewhere other than a hand (a fox's, in its mouth): drawn with its ground display at the place MobRenderer gave.
    void renderItemAt(WorldRenderer& world, const Matrix4f& viewProj, const ItemStack& stack, const std::array<double, 16>& place, int sky, int block);
    void renderBlockEntities(WorldRenderer& world, const Matrix4f& viewProj, const std::vector<FallingBlock>& falling, const std::vector<PrimedTnt>& tnt, const std::array<double, 3>& cam,
                             double partialTick);
    // Draws the blocks whose state has a block entity but no geometry in the block model files -- shulker boxes, banners,
    // heads, decorated pots, conduits and copper golem statues -- from the game's entity models and textures (BlockEntityRenderer).
    // What each chunk holds is cached and scanned again only when the chunk is reloaded or edited; `openStorage` is the position
    // of the container the player has open, whose lid is raised.
    // ScreenEffectRenderer.renderItemActivationAnimation: the totem that saved the player flies up across the screen, turning and swelling.
    // `age` is in ticks (0 to 40), `offX`/`offY` the -1..1 drawn when it went off, and the sizes are the GUI's.
    void renderItemActivation(WorldRenderer& world, const ItemStack& stack, float age, float offX, float offY, float guiWidth, float guiHeight);
    // The glint of an enchanted item over its just-drawn faces (nothing for a stack without one).
    void drawItemGlint(WorldRenderer& world, const ItemStack& stack, const Matrix4f& mvp, const Matrix4f& model, const std::vector<MeshVertex>& vertices);
    TextureArray2D glintArray_;
    bool glintTried_ = false;
    // A block a piston is sliding: its state, the cell it is bound for (which its tint and light are read at) and where its corner is now.
    struct SlidingBlock {
        Block state = Block::Air;
        std::array<int, 3> cell{};
        double x = 0.0, y = 0.0, z = 0.0;
    };
    void renderSlidingBlocks(WorldRenderer& world, const Matrix4f& viewProj, const std::vector<SlidingBlock>& blocks, const std::array<double, 3>& cam);
    // A bell that is swinging: where it hangs, the Face it was struck on (Face enum of world/block_render.hpp), and how long it has swung.
    struct BellSwing {
        int x = 0, y = 0, z = 0;
        int face = 0;
        int ticks = 0;
    };
    // The picture a placed banner is drawn with when it has patterns (banner_art::pathFor); "" for a plain one.
    std::function<std::string(int x, int y, int z, const std::string& block)> bannerArt;
    void renderWorldBlockEntities(WorldRenderer& world, const Matrix4f& viewProj, const std::array<double, 3>& cam, double partialTick,
                                  const std::array<int, 3>* openStorage = nullptr, float viewYaw = 0.0f, float viewPitch = 0.0f,
                                  const std::vector<BellSwing>* bells = nullptr);

    // ---- display entities (world/display.hpp): the same models, placed by the display rather than by a hand ----
    // What an ItemDisplayRenderer or a BlockDisplayRenderer draws, in the model's own 0..1 space.
    struct DisplayModel {
        std::vector<MeshVertex> vertices;
        DisplayTransform transform;  // how the display context holds an item (not used for a block)
        const TextureArray2D* texture = nullptr;  // the array bound by the world shader (block atlas or padded entity sheet)
        const EntitySheet* sheet = nullptr;       // non-null when this model uses an entity sheet's native picture
        float minY = 0.0f, depth = 0.0f;  // bounds after the ground transform
        bool empty = true;
    };
    // The item's model resolved for a display context ("ground", "fixed", "head", "gui", "thirdperson_righthand", ...; the value a display's
    // ItemDisplayContext names): the same vertices a held item of it uses, and the display transform that context gives them (ItemTransform).
    DisplayModel displayModel(const ItemStack& stack, const std::string& context);
    // A block state as a BlockDisplayRenderer draws it: the state's own model (so stairs, slabs and turned logs are right, not the item's), with
    // the tint of the biome at (x, y, z), in the state's own 0..1 space. Empty for air and for what only exists as a fluid here.
    DisplayModel blockDisplayModel(Block state, int x, int y, int z);

    // For tests: the progress values the animation has now (the main hand unless `offhand` is asked).
    [[nodiscard]] float swingProgress(double partialTick, bool offhand = false) const;
    [[nodiscard]] float equipProgress(double partialTick, bool offhand = false) const;

private:
    const DisplayModel& modelFor(const ItemStack& stack, const std::string& context, const ItemModelProperties& properties);
    DisplayModel buildHeldModel(const ItemStack& stack, const ItemModelProperties& properties, const std::string& context);
    const std::vector<ModelQuad>& blockQuads(Block state);
    const EntityPart* entityModel(const std::string& key);
    const EntitySheet* entitySheet(const std::string& path);
    struct SpecialBlockEntry {
        int x = 0, y = 0, z = 0;
        Block state{};
        std::uint8_t kind = 0;
    };
    struct SpecialChunkScan {
        std::uint64_t identity = 0;
        std::uint32_t editStamp = 0;
        std::vector<SpecialBlockEntry> entries;
    };
    // A value that steps towards an open or closed target (a shulker box): the value at the end of
    // the last tick, at the end of this one, and the tick they belong to.
    struct EasedOpen {
        float previous = 0.0f;
        float current = 0.0f;
        long long tick = -1;
    };
    // A skull's animation tick count: climbs while the block is powered, then stays where it stopped.
    struct SkullAnim {
        int tickCount = 0;
        long long tick = -1;
        bool animating = false;
    };
    // A conduit's client animation: the tick counter and the turn of the shell while it is active.
    struct ConduitAnim {
        long long lastTick = -1;
        int tickCount = 0;
        int activeRotation = 0;
    };
    void rescanSpecialChunk(ChunkPos pos, const Chunk& chunk, SpecialChunkScan& scan);
    void drawHand(WorldRenderer& world, const HandFrame& frame, bool other);
    void drawArm(WorldRenderer& world, const HandFrame& frame, float side, float swing, float equip, float swayX, float swayY, bool sleeve);
    // The parchment a map in the hand is drawn on (textures/map/map_background_checkerboard.png, the map's border with its
    // checkerboard showing through what has not been drawn): null when the game has none.
    const Texture2D* mapBackground();

    BlockModels& models_;
    ItemIcons& icons_;
    bool slim_ = false;
    Texture2D skin_;
public:
    // The arm in a skin of the player's own (wide arms: the hand is drawn with the wide arm).
    // After the resource packs changed: the models and pictures read so far are forgotten (the skin stays: it may be the player's own).
    void reload() {
        displayModels_.clear();
        blockQuads_.clear();
        entityModels_.clear();
        entitySheets_.clear();
        specialScans_.clear();
        mapBackground_.reset();
        mapBackgroundTried_ = false;
    }
    void setSkin(const Image& skin) { skin_ = Texture2D(skin, FilterMode::Nearest); }
private:
    ShaderProgram armShader_;
    gl::GLint uProj_ = -1, uLight_ = -1, uSkin_ = -1;
    gl::GLint uFogColor_ = -1, uFogRange_ = -1, uEnvFog_ = -1;
    gl::GLuint armVao_ = 0, armVbo_ = 0;
    std::unique_ptr<Texture2D> mapBackground_;  // the parchment a held map is drawn on, loaded the first time one is seen
    bool mapBackgroundTried_ = false;
    std::unordered_map<std::string, DisplayModel> displayModels_;  // the same models, resolved for a display context
    // The quads of a block state's model, as a display draws it (a plain cube's six faces made into quads too), tint index and layer kept so that
    // each display of it can be tinted for where it stands.
    std::unordered_map<std::uint16_t, std::vector<ModelQuad>> blockQuads_;
    std::unordered_map<std::string, EntityPart> entityModels_;
    std::unordered_map<std::string, EntitySheet> entitySheets_;
    std::unordered_map<ChunkPos, SpecialChunkScan, ChunkPosHash> specialScans_;
    std::unordered_map<std::uint64_t, EasedOpen> shulkerProgress_;  // how far each shulker box has opened, 0..1
    std::unordered_map<std::uint64_t, SkullAnim> skullAnim_;      // powered skulls and heads
    std::unordered_map<std::uint64_t, ConduitAnim> conduitAnim_;  // the animation of each conduit
    std::array<float, 3> fogColor_ = {0.0f, 0.0f, 0.0f};
    std::array<float, 2> fogRange_ = {1.0e9f, 1.0e9f};
    std::array<float, 2> envFog_ = {1.0e9f, 1.0e9f};

    // The animation state, as the game's.
    ItemStack shown_;                 // the stack being drawn (the old one until it has been lowered)
    ItemStack shownOffhand_;          // the same for the off hand
    float mainHandHeight_ = 0.0f, oMainHandHeight_ = 0.0f;
    float offHandHeight_ = 0.0f, oOffHandHeight_ = 0.0f;
    bool swinging_ = false;
    bool swingOffHand_ = false;       // the arm that is swinging (the game has one swing at a time)
    int swingTime_ = 0;
    int swingTicks_ = 6;       // how long this swing lasts: the held item's ATTACK_ANIMATION (a spear's stab is longer), six for the rest
    bool swingStab_ = false;   // that swing is a STAB (SpearAnimations.firstPersonAttack), not the usual WHACK
    float attackAnim_ = 0.0f, oAttackAnim_ = 0.0f;
    float xBob_ = 0.0f, yBob_ = 0.0f, xBobO_ = 0.0f, yBobO_ = 0.0f;
    int attackTicker_ = 100;
    bool started_ = false;
    ItemStack held_;
    ItemStack heldOffhand_;
};

}  // namespace falcon
