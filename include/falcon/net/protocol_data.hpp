#pragma once

#include "falcon/assets/nbt.hpp"
#include "falcon/net/bytes.hpp"
#include "falcon/text/styled_text.hpp"
#include "falcon/world/chunk.hpp"
#include "falcon/world/light.hpp"
#include "falcon/world/item_stack.hpp"

#include <unordered_map>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace falcon::net {

// A tag as it travels in a packet since 1.20.2: the type byte and the payload, with no name for the root.
[[nodiscard]] NbtTag readNetworkNbt(Reader& r);

// What a translation key says (the language of the player); without one a key is shown as it is.
void setComponentTranslator(std::function<std::string(const std::string&)> translate);
// What a key says in that language. `fallback` is used when the language has no line for it (a lookup that finds nothing gives the key
// back); without one the key itself comes back.
[[nodiscard]] std::string translatedKey(const std::string& key, const std::string& fallback = {});

// The text of a component written as JSON ({"text":"..."}, {"translate":"..."}, a string, a list), as plain text; the text itself when it is not JSON.
[[nodiscard]] std::string componentJsonToPlain(const std::string& json);

// A text component (a plain string tag or a compound: text, translate, color, bold, italic, underlined, strikethrough, extra) as coloured runs of text.
[[nodiscard]] StyledText componentToStyled(const NbtTag& component);
[[nodiscard]] StyledText readComponent(Reader& r);  // (reads the tag first)

// The chunk of a level_chunk_with_light packet, from just after the chunk position: heightmaps, then the sections of blocks and biomes. `stateCount` is how many block
// states there are (a palette of more than eight bits is the state's number as it is). `biomes` turns a number of the server's biome registry into one of Falcon's (see
// BiomeRegistry::find): the grass, the leaves and the water of a chunk the server sends take the colours of its own biome, as they do in singleplayer. Null to leave them
// uncoloured. Null and `error` when the data does not read.
[[nodiscard]] std::shared_ptr<Chunk> decodeChunk(Reader& r, int stateCount, const std::vector<std::uint16_t>* biomes, std::string& error);

// The light that comes after a chunk's data (and on its own in a light update): four masks - the sections whose light is sent, and the ones that are all dark - and then
// a 2048-byte array for each set bit, the sky's first and the block light's after, from the section below the world (index 0) upwards. The two layers outside the world are
// skipped: a ChunkLight already has full sky above it and none below. False when the data does not read.
bool readLight(Reader& r, ChunkLightPatch& out);

// The numbers (in the game's data component type registry) of the components of an item that Falcon can read; -1 for one the game's data does not have.
// A component that is not one of these has no layout known here and cannot be stepped over.
// How the value of a data component is written on the network (what its StreamCodec does), for the kinds that are known; Unknown ends the reading of a stack.
enum class ComponentKind : std::uint8_t {
    Unknown,
    Unit,           // nothing
    UseEffects,     // two flags and a float
    Float,
    VarInt,         // also an enum or a registry entry by number
    Int4,           // a plain 4-byte int
    Identifier,     // a string
    Bool,
    Component,      // a text component
    HolderSet,      // a tag or a list of registry entries
    SoundHolder,    // a sound event: by number or written out
    Lore,
    AttributeModifiers,
    CustomModelData,
    Food,
    Consumable,
    ConsumeEffects,  // a list of them
    ItemTemplate,    // an item, a count and its components (ItemStackTemplate)
    ItemTemplateList,
    ChargedProjectiles,  // the same list, but a crossbow with any of it is loaded (ItemStack::charged)
    UseCooldown,
    Tool,
    Weapon,
    AttackRange,
    Equippable,
    PiercingWeapon,
    SwingAnimation,
    DyedColor,
    PotionContents,
    SuspiciousStew,
    WritableBook,
    WrittenBook,
    TypedEntity,     // a registry entry and its data
    Nbt,
    Profile,
    BannerPatterns,
    BlockState,
    PotDecorations,
    Enchantments,
    TooltipDisplay,
    CustomName,
    ItemName,
    LodestoneTracker,
    ItemRarity,     // an enum by number: common, uncommon, rare, epic
    Enchantable,    // a number: how much the enchanting table has to offer it
    Glider,         // a unit: worn on the chest, the stack glides like an elytra
    UseRemainder,   // an item template: the item left in the hand when this one is used up
};
[[nodiscard]] ComponentKind componentKindOf(const std::string& name);  // "minecraft:lore" or "lore"

// What a particle carries after the number of its type (the data of ParticleOptions): nothing for most.
enum class ParticleData : std::uint8_t { None, BlockState, Int, IntFloat, Float, TwoIntsFloat, VarInt, Trail, Item, Vibration };
[[nodiscard]] ParticleData particleDataOf(const std::string& name);  // "minecraft:dust" or "dust"

struct ComponentIds {
    int damage = -1, repairCost = -1, maxStackSize = -1, maxDamage = -1, unbreakable = -1, customName = -1, itemName = -1, enchantments = -1, glintOverride = -1,
        tooltipDisplay = -1, customData = -1, itemModel = -1;
    std::unordered_map<int, ComponentKind> kinds;  // by the component type's number: every type of the game's registry that can be read
};

// An item stack as the network writes it: the count, the item's number, then the components that differ from the item's own.
// `known` turns false when a component that cannot be read was met: the stack is then what was read of it, and the reader is not after it.
[[nodiscard]] ItemStack readItemStack(Reader& r, const ComponentIds& ids, bool& known);
// Steps over one particle (its type's number, then its data) and over a resolvable profile (a player head's, or the skin of a mannequin).
[[nodiscard]] bool skipParticle(Reader& r, const std::unordered_map<int, ParticleData>& kinds, const ComponentIds& ids);
// The options a particle carries on the wire, as its type's layout gives them: the colours (the packet's own numbers, RGB or ARGB), a dust's scale, where a
// trail goes or a vibration arrives and for how many ticks, and the block state of a block particle. A field the type does not carry keeps its default.
struct ParticleExtras {
    bool hasColour = false;
    std::uint32_t colour = 0xFFFFFFu;     // dust, dust_color_transition (from), entity effects, tinted leaves, flash, trail
    bool hasToColour = false;
    std::uint32_t toColour = 0xFFFFFFu;   // dust_color_transition: the colour it ends on
    float scale = 1.0f;                   // dust, dust_color_transition
    bool hasTarget = false;               // trail: where it goes; vibration: the block it arrives at, when its source is a block (an entity's is not followed)
    double tx = 0.0, ty = 0.0, tz = 0.0;  // (a vibration's is the centre of that block)
    int duration = 0;                     // trail: ticks it lives; vibration: ticks it takes to arrive
    int blockState = -1;                  // block, falling_dust, dust_pillar, block_marker: the block's state number (-1: none given)
};
// Reads the data of a particle of `kind` into `out` (the type's number has been read). False when the layout is not known or the packet is short.
[[nodiscard]] bool readParticleData(ParticleData kind, Reader& r, const ComponentIds& ids, ParticleExtras& out);
// The same for the data alone, after its type's number has been read (a level_particles packet says the type before the rest of the burst, so the
// caller has to know which particle it is before it can step over what the type carries).
[[nodiscard]] bool skipParticleData(ParticleData kind, Reader& r, const ComponentIds& ids);
[[nodiscard]] bool skipResolvableProfile(Reader& r);
// An LpVec3, the low-precision vector the game sends for velocities and for the point of a click on an entity: read, and written the way the game writes it.
void readLpVec3(Reader& r, double& x, double& y, double& z);
void writeLpVec3(Writer& w, double x, double y, double z);

// One offer of a villager (MerchantOffer): what it costs (one or two things), what it gives, whether it is used up, and what makes the price move.
struct TradeOffer {
    ItemStack costA, costB, result;  // costB is empty for a trade of one thing
    bool outOfStock = false;
    int uses = 0, maxUses = 0, xp = 0, specialPriceDiff = 0, demand = 0;
    float priceMultiplier = 0.0f;
};
// What ClientboundMerchantOffersPacket says about a villager's window.
struct TradeOffers {
    int containerId = 0;
    std::vector<TradeOffer> offers;
    int level = 0, xp = 0;  // how far the villager is in its trade levels
    bool showProgress = false, canRestock = false;
};
// A trade offer as the network writes it. False when a component that cannot be read is in it (nothing more of the packet can then be read).
[[nodiscard]] bool readTradeOffer(Reader& r, const ComponentIds& ids, TradeOffer& out);

// The same the other way, without components (what a creative slot says to the server).
void writeItemStack(Writer& w, const ItemStack& stack);

}  // namespace falcon::net
