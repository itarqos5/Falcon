// What a mod may change and ask of the world, wired to the systems that own it. The vetted façade lives in world/mod_world.hpp; here is the little
// that only the playing session can do: its block change (with the neighbours, the water, the redstone and the mesh), its break (with the sound, the
// particles and the loot), its explosions, its mobs, its items, its sounds, its light, its biomes and its player.
//
// A world played on a server changes nothing from here: its blocks, its mobs and its items are the server's, so every write answers Unavailable.

#include "falcon/game/game_session.hpp"

#include "falcon/worldgen/overworld_generator.hpp"

#include <array>
#include <memory>
#include <string>
#include <vector>

namespace falcon {

ModWorld& GameSession::modWorld() {
    if (!modWorld_) {
        const BlockRegistry& blocks = registry_ ? *registry_ : blockRegistry();
        ModWorldHost host;
        // The player's own block change: it redraws the chunk at once, wakes the water round it, tells the neighbours that they must still be able to
        // stand, starts the sand falling and the fire burning, and runs the power through what is near. A tall plant or a door put down by its lower
        // half brings its upper half, as /setblock does.
        host.setBlock = [this](int x, int y, int z, Block state) {
            if (remote_ || !setBlock(x, y, z, state)) return false;
            if (support_ && support_->isLowerHalf(state)) renderer_.setBlock(x, y + 1, z, support_->upperHalf(state));
            return true;
        };
        // A block broken the way the player breaks one: it goes, it sounds, it throws its particles, and it leaves what a bare hand would get of it.
        // (The player's own tool is not what broke it, so it neither wears nor sets the loot's fortune and tool rules.)
        host.breakBlock = [this](int x, int y, int z) {
            if (remote_ || !registry_) return false;
            const Block broken = renderer_.level().block(x, y, z);
            if (registry_->isAir(broken)) return false;
            breakBlockAt(x, y, z, false);  // (false: no tool wear, no food exhaustion, no loot - that is added here, with an empty hand)
            if (gameRuleOn("block_drops")) collectDrop(broken, x, y, z, ItemStack(), !mining_ || mining_->correctForDrops(ItemStack(), broken));
            return true;
        };
        host.explode = [this](double x, double y, double z, float power, bool fire) -> int {
            if (remote_ || !physics_) return -1;
            return physics_->explode(x, y, z, power, fire);
        };
        // MobEntity's own summon: a mob that never despawns, facing anywhere (the /summon command's own line).
        host.summonMob = [this](const std::string& type, double x, double y, double z) -> int {
            if (remote_ || !mobSim_) return 0;
            Mob* mob = mobSim_->spawn(type, x, y, z, true);
            if (mob == nullptr) return 0;
            mob->yaw = mob->yawo = randomFloat() * 360.0f - 180.0f;
            return mob->id;
        };
        host.spawnItem = [this](const ItemStack& stack, double x, double y, double z) -> int {
            if (remote_) return 0;
            return itemEntities_.spawn(stack, x, y, z, 0.0, 0.0, 0.0, 10, randomFloat() * 6.2831855f).id;
        };
        host.sound = [this](const std::string& event, float volume, float pitch, double x, double y, double z) {
            const std::array<double, 3> at = {x, y, z};
            playWorldSound(event, SoundSource::Blocks, volume, pitch, &at);  // (it fades with the distance from the player's head, over 16 blocks)
        };
        host.light = [this](int x, int y, int z, int& sky, int& block) { renderer_.lightAt(x, y, z, sky, block); };
        // Level.getBiome, as the weather asks it: the generator's own biome table, or the one read for a server's chunks.
        host.biome = [this](int x, int y, int z, std::string& name) {
            const worldgen::OverworldGenerator* generator = activeGenerator();
            const worldgen::BiomeRegistry* biomes = generator != nullptr ? &generator->biomes() : remoteBiomes_.get();
            if (biomes == nullptr) return false;
            worldgen::BiomeId id = worldgen::kNoBiome;
            if (generator != nullptr) {
                id = generator->biomeAt(x, y, z);
            } else if (const Chunk* chunk = renderer_.level().chunk({chunkOf(x), chunkOf(z)}); chunk != nullptr && chunk->biomes) {
                id = static_cast<worldgen::BiomeId>(chunk->biomes->at(x & 15, y, z & 15));
            }
            if (id == worldgen::kNoBiome || id >= biomes->size()) return false;
            name = biomes->name(id);
            return true;
        };
        host.player = [this] {
            ModPlayerLook look;
            look.x = player_.x;
            look.y = player_.y;
            look.z = player_.z;
            look.eye = {player_.x, player_.eyeY(), player_.z};
            look.look = player_.lookVector();
            look.yaw = player_.yaw;
            look.pitch = player_.pitch;
            return look;
        };
        host.dimension = [this] { return dimension_; };
        // A dimension is in memory while it is the one being played: the other two are kept as their saved state, and their chunks are made again when
        // the player travels there (travelTo's loading screen).
        host.dimensionLoaded = [this](int which) { return which == dimension_; };
        host.beginBatch = [this] { renderer_.beginBatch(); };
        host.endBatch = [this] { renderer_.endBatch(); };
        modWorld_ = std::make_unique<ModWorld>(renderer_.level(), blocks, std::move(host));
    }
    return *modWorld_;
}

}  // namespace falcon
