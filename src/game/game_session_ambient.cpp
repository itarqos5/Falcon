// The particles the world, the player and the things that break put out on their own: ClientLevel.animateTick with the blocks' animateTick
// methods, Entity's sprint and splash particles, and the level events that are only particles. 26.3 client.

#include "falcon/game/game_session.hpp"
#include "falcon/world/block_outlines.hpp"
#include "falcon/world/melee.hpp"
#include "falcon/world/potions.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <string>

namespace falcon {

namespace {

constexpr double kHalfTurn = 3.14159265358979323846;


enum Ambient : std::uint8_t {
    kUnknown, kNone, kTorch, kSoulTorch, kCopperTorch, kWallTorch, kSoulWallTorch, kCopperWallTorch, kRedstoneTorch, kRedstoneWallTorch, kFurnace, kBlastFurnace, kSmoker,
    kCampfire, kSoulCampfire, kCandle, kCandleCake, kPortal, kEndPortal, kPotentSulfur, kFire, kEndRod, kCryingObsidian, kMycelium, kLeaves, kCherryLeaves, kPaleLeaves, kAzaleaLeaves,
    kBrewingStand, kEnchantingTable, kLava, kRedstoneWire, kWater, kSporeBlossom, kFireflyBush, kRedstoneOre, kRepeater, kBeehive, kWetSponge, kEnderChest, kBubbleUp, kRespawnAnchor, kLightningRod,
    kWitherRose, kLever, kSand, kDeadBush, kDryGrass, kCreakingHeart, kEyeblossom, kHangingMoss, kDriedGhast, kEndGateway, kSculkSensor, kPointedDripstone,
};

Ambient ambientOf(const std::string& n) {
    if (n == "torch") return kTorch;
    if (n == "soul_torch") return kSoulTorch;
    if (n == "copper_torch") return kCopperTorch;
    if (n == "wall_torch") return kWallTorch;
    if (n == "soul_wall_torch") return kSoulWallTorch;
    if (n == "copper_wall_torch") return kCopperWallTorch;
    if (n == "redstone_torch") return kRedstoneTorch;
    if (n == "redstone_wall_torch") return kRedstoneWallTorch;
    if (n == "furnace") return kFurnace;
    if (n == "blast_furnace") return kBlastFurnace;
    if (n == "smoker") return kSmoker;
    if (n == "campfire") return kCampfire;
    if (n == "soul_campfire") return kSoulCampfire;
    if (n.ends_with("candle_cake")) return kCandleCake;
    if (n.ends_with("candle")) return kCandle;
    if (n == "nether_portal") return kPortal;
    if (n == "end_portal") return kEndPortal;
    if (n == "end_gateway") return kEndGateway;
    if (n == "sculk_sensor" || n == "calibrated_sculk_sensor") return kSculkSensor;
    if (n == "potent_sulfur") return kPotentSulfur;
    if (n == "fire" || n == "soul_fire") return kFire;
    if (n == "end_rod") return kEndRod;
    if (n == "crying_obsidian") return kCryingObsidian;
    if (n == "pointed_dripstone") return kPointedDripstone;
    if (n == "mycelium") return kMycelium;
    if (n == "cherry_leaves") return kCherryLeaves;
    if (n == "pale_oak_leaves") return kPaleLeaves;
    if (n.ends_with("azalea_leaves")) return kAzaleaLeaves;
    if (n.ends_with("_leaves")) return kLeaves;
    if (n == "brewing_stand") return kBrewingStand;
    if (n == "enchanting_table") return kEnchantingTable;
    if (n == "lava") return kLava;
    if (n == "redstone_wire") return kRedstoneWire;
    if (n == "water") return kWater;
    if (n == "spore_blossom") return kSporeBlossom;
    if (n == "firefly_bush") return kFireflyBush;
    if (n == "redstone_ore" || n == "deepslate_redstone_ore") return kRedstoneOre;
    if (n == "repeater") return kRepeater;
    if (n == "beehive" || n == "bee_nest") return kBeehive;
    if (n == "wet_sponge") return kWetSponge;
    if (n == "bubble_column") return kBubbleUp;
    if (n == "ender_chest") return kEnderChest;
    if (n == "respawn_anchor") return kRespawnAnchor;
    if (n.ends_with("lightning_rod")) return kLightningRod;
    if (n == "wither_rose") return kWitherRose;
    if (n == "lever") return kLever;
    if (n == "sand" || n == "red_sand") return kSand;
    if (n == "dead_bush") return kDeadBush;
    if (n == "short_dry_grass" || n == "tall_dry_grass") return kDryGrass;
    if (n == "creaking_heart") return kCreakingHeart;
    if (n == "open_eyeblossom") return kEyeblossom;
    if (n == "pale_hanging_moss") return kHangingMoss;
    if (n == "dried_ghast") return kDriedGhast;
    return kNone;
}

}  // namespace

void GameSession::tickAmbientParticles() {
    tickAmbientMood();  // the cave mood (BiomeAmbientSoundsHandler.tick): a sound, but it runs with the ambience, once a tick
    tickBiomeLoops();   // the biome's loop, which fades in and out as the player moves between biomes
    tickBubbleColumnSound();
    tickElytraWind();
    tickMinecartSounds();
    tickBeeSounds();
    tickGuardianAndSnifferSounds();
    tickUnderwaterSounds();
    const int px = static_cast<int>(std::floor(player_.x)), py = static_cast<int>(std::floor(player_.y)), pz = static_cast<int>(std::floor(player_.z));
    // ClientLevel.getMarkerParticleTarget: a creative player with a barrier or a light in the main hand sees every one of that block round them as a marker.
    const ItemStack& carried = inventory_.selectedItem();
    const std::string markerName = carried.isEmpty() || gameType() != 1 ? std::string() : carried.type().name;
    const bool marking = markerName == "barrier" || markerName == "light";
    // ClientLevel.animateTick: 667 random blocks within 16 of the player and 667 within 32, each given a chance to put something out.
    for (int i = 0; i < 667; ++i) {
        for (const int radius : {16, 32}) {
            const int x = px + randomInt(radius) - randomInt(radius), y = py + randomInt(radius) - randomInt(radius), z = pz + randomInt(radius) - randomInt(radius);
            const Block block = renderer_.level().block(x, y, z);
            if (registry_->isAir(block)) {
                biomeParticle(x, y, z);
                continue;
            }
            if (marking && registry_->type(block).name == markerName) {  // (ClientLevel.doAnimateTick: addParticle(BLOCK_MARKER) at the block's centre)
                particles_.spawnBlockMarker(x + 0.5, y + 0.5, z + 0.5, static_cast<int>(models_.render(block).particleLayer));
            }
            const std::size_t index = registry_->state(block).block;
            if (index >= ambientKinds_.size()) ambientKinds_.resize(index + 1, kUnknown);
            std::uint8_t& kind = ambientKinds_[index];
            if (kind == kUnknown) kind = ambientOf(registry_->type(block).name);
            if (kind != kNone) animateBlock(kind, block, x, y, z);
            if (randomInt(16) == 0) fallingDust(block, x, y, z);
            dripThrough(block, x, y, z);
            biomeParticle(x, y, z);
        }
    }
    tickCampfireSmoke(px, py, pz);
    if (!remote_ && mobSim_ != nullptr) {  // AbstractArrow.tick: a fully drawn arrow trails stars
        for (const Projectile& shot : mobSim_->projectiles()) {
            if (!shot.crit || std::abs(shot.vx) + std::abs(shot.vz) < 0.05) continue;  // (one stuck in something trails nothing)
            for (int i = 0; i < 4; ++i) {
                particles_.spawnNamed("crit", shot.x + shot.vx * i / 4.0, shot.y + shot.vy * i / 4.0, shot.z + shot.vz * i / 4.0, -shot.vx, -shot.vy + 0.2, -shot.vz);
            }
        }
    }
    // DragonFireball.getTrailParticle: a dragon's fireball trails breath particles as it flies.
    if (!remote_ && mobSim_ != nullptr) {
        for (const Projectile& shot : mobSim_->projectiles()) {
            if (shot.kind == Projectile::Kind::DragonFireball && shot.age < 10000) particles_.spawnNamed("dragon_breath", shot.x, shot.y, shot.z, 0.0, 0.0, 0.0);
        }
    }
    tickBlasts();
    if (!remote_ && mobSim_ != nullptr) {
        for (const Mob& m : mobSim_->mobs()) {
            if (m.effects.empty() || m.dead()) continue;
            const Mob::Effect& e = m.effects[static_cast<std::size_t>(randomInt(static_cast<int>(m.effects.size())))];
            effectSwirl(m.x, m.y, m.z, m.width, m.height, static_cast<std::uint32_t>(mobEffectColor(e.id)), false, false, e.id);
        }
        // Blaze.aiStep on the client: two puffs of large smoke a tick inside its box (Entity.getRandomX(0.5), getRandomY(), getRandomZ(0.5): the
        // x and z spread half a width either side of the middle, y anywhere up the height).
        for (const Mob& m : mobSim_->mobs()) {
            if (m.dead() || std::string_view(m.species->id) != "blaze") continue;
            for (int i = 0; i < 2; ++i) {
                const double px = m.x + (2.0 * randomFloat() - 1.0) * 0.5 * m.width;
                const double py = m.y + static_cast<double>(randomFloat()) * m.height;
                const double pz = m.z + (2.0 * randomFloat() - 1.0) * 0.5 * m.width;
                particles_.spawnNamed("large_smoke", px, py, pz, 0.0, 0.0, 0.0);
            }
        }
    }
    if (remote_) {
        for (const auto& [id, who] : remote_->players()) {
            if (who.effectColours.empty()) continue;
            const std::uint32_t colour = who.effectColours[static_cast<std::size_t>(randomInt(static_cast<int>(who.effectColours.size())))];
            effectSwirl(who.x, who.y, who.z, 0.6, 1.8, colour, (who.entityFlags & 32) != 0, who.effectsAmbient);
        }
    }
}

void GameSession::animateBlock(std::uint8_t kind, Block block, int x, int y, int z) {
    const auto r = [this] { return static_cast<double>(randomFloat()); };
    const auto lit = [&] { return registry_->get(block, "lit") == "true"; };
    const std::array<double, 3> centre = {x + 0.5, y + 0.5, z + 0.5};
    const auto say = [&](const char* event, float volume, float pitch) { playWorldSound(event, SoundSource::Blocks, volume, pitch, &centre); };
    const auto put = [this](const char* name, double px, double py, double pz, double vx = 0.0, double vy = 0.0, double vz = 0.0) {
        particles_.spawnNamed(name, px, py, pz, vx, vy, vz);
    };
    // The step of a horizontal "facing" property.
    const auto facing = [&](int& sx, int& sz) {
        const std::string_view f = registry_->get(block, "facing");
        sx = f == "east" ? 1 : f == "west" ? -1 : 0;
        sz = f == "south" ? 1 : f == "north" ? -1 : 0;
    };
    const std::array<float, 3> redstoneDust = {1.0f, 0.0f, 0.0f};
    switch (kind) {
        case kTorch:
        case kSoulTorch:
        case kCopperTorch: {
            const char* flame = kind == kTorch ? "flame" : kind == kSoulTorch ? "soul_fire_flame" : "copper_fire_flame";
            put("smoke", x + 0.5, y + 0.7, z + 0.5);
            put(flame, x + 0.5, y + 0.7, z + 0.5);
            break;
        }
        case kWallTorch:
        case kSoulWallTorch:
        case kCopperWallTorch: {
            const char* flame = kind == kWallTorch ? "flame" : kind == kSoulWallTorch ? "soul_fire_flame" : "copper_fire_flame";
            int sx = 0, sz = 0;
            facing(sx, sz);
            put("smoke", x + 0.5 - 0.27 * sx, y + 0.92, z + 0.5 - 0.27 * sz);
            put(flame, x + 0.5 - 0.27 * sx, y + 0.92, z + 0.5 - 0.27 * sz);
            break;
        }
        case kRedstoneTorch:
        case kRedstoneWallTorch: {
            if (!lit()) break;
            int sx = 0, sz = 0;
            if (kind == kRedstoneWallTorch) facing(sx, sz);
            particles_.spawnTinted("dust", x + 0.5 + (r() - 0.5) * 0.2 - 0.27 * sx, y + 0.7 + (r() - 0.5) * 0.2 + (kind == kRedstoneWallTorch ? 0.22 : 0.0),
                                   z + 0.5 + (r() - 0.5) * 0.2 - 0.27 * sz, 0.0, 0.0, 0.0, redstoneDust);
            break;
        }
        case kRedstoneWire: {  // RedStoneWireBlock.animateTick: lit dust sheds specks along each side it joins (RedStoneWireBlock.COLORS by power)
            const int power = std::atoi(std::string(registry_->get(block, "power")).c_str());
            if (power == 0) break;
            const float level = static_cast<float>(power) / 15.0f;
            const std::array<float, 3> colour = {level * 0.6f + 0.4f, std::clamp(level * level * 0.7f - 0.5f, 0.0f, 1.0f), std::clamp(level * level * 0.6f - 0.7f, 0.0f, 1.0f)};
            // spawnParticlesAlongLine: a speck on the line from `from` to `to` along `along`, out from the face `side` (a fifth of the span of the time, no more).
            const auto alongLine = [&](int sx, int sy, int sz, int ax, int ay, int az, float from, float to) {
                const float span = to - from;
                if (randomFloat() >= 0.2f * span) return;
                const float position = from + span * randomFloat();
                particles_.spawnTinted("dust", x + 0.5 + 0.4375 * sx + position * ax, y + 0.5 + 0.4375 * sy + position * ay, z + 0.5 + 0.4375 * sz + position * az, 0.0, 0.0, 0.0, colour);
            };
            struct Side {
                const char* name;
                int dx, dz;
            };
            static constexpr Side kSides[4] = {{"north", 0, -1}, {"east", 1, 0}, {"south", 0, 1}, {"west", -1, 0}};
            for (const Side& side : kSides) {
                const std::string_view connection = registry_->get(block, side.name);
                // (an up connection draws its wall line, then the same floor line as a side one; a plain dust draws a shorter one)
                if (connection == "up") alongLine(side.dx, 0, side.dz, 0, 1, 0, -0.5f, 0.5f);
                alongLine(0, -1, 0, side.dx, 0, side.dz, 0.0f, connection == "up" || connection == "side" ? 0.5f : 0.3f);
            }
            break;
        }
        case kFurnace:
        case kBlastFurnace: {
            if (!lit()) break;
            if (r() < 0.1) say(kind == kFurnace ? "block.furnace.fire_crackle" : "block.blastfurnace.fire_crackle", 1.0f, 1.0f);
            int sx = 0, sz = 0;
            facing(sx, sz);
            const double along = r() * 0.6 - 0.3;
            const double px = x + 0.5 + (sx != 0 ? sx * 0.52 : along), pz = z + 0.5 + (sz != 0 ? sz * 0.52 : along);
            const double py = y + r() * (kind == kFurnace ? 6.0 : 9.0) / 16.0;
            put("smoke", px, py, pz);
            if (kind == kFurnace) put("flame", px, py, pz);
            break;
        }
        case kSmoker:
            if (!lit()) break;
            if (r() < 0.1) say("block.smoker.smoke", 1.0f, 1.0f);
            put("smoke", x + 0.5, y + 1.1, z + 0.5);
            break;
        case kCampfire:
        case kSoulCampfire:
            if (!lit()) break;
            if (randomInt(10) == 0) say("block.campfire.crackle", 0.5f + randomFloat(), randomFloat() * 0.7f + 0.6f);
            if (kind == kCampfire && randomInt(5) == 0) {
                for (int i = 0; i < randomInt(1) + 1; ++i) put("lava", x + 0.5, y + 0.5, z + 0.5, r() / 2.0, 5.0e-5, r() / 2.0);
            }
            break;
        case kCandle:
        case kCandleCake: {
            if (!lit()) break;
            // CandleBlock.getParticleOffsets (sixteenths) by how many candles stand there; a cake's one stands higher.
            static constexpr double kWicks[4][4][3] = {{{8, 8, 8}},
                                                       {{6, 7, 8}, {10, 8, 7}},
                                                       {{8, 5, 10}, {6, 7, 8}, {9, 8, 7}},
                                                       {{7, 5, 9}, {10, 7, 9}, {6, 7, 6}, {9, 8, 6}}};
            const int count = kind == kCandleCake ? 1 : std::clamp(std::atoi(std::string(registry_->get(block, "candles")).c_str()), 1, 4);
            for (int i = 0; i < count; ++i) {
                const double wx = x + (kind == kCandleCake ? 8.0 : kWicks[count - 1][i][0]) / 16.0;
                const double wy = y + (kind == kCandleCake ? 16.0 : kWicks[count - 1][i][1]) / 16.0;
                const double wz = z + (kind == kCandleCake ? 8.0 : kWicks[count - 1][i][2]) / 16.0;
                const float roll = randomFloat();
                if (roll < 0.3f) {
                    put("smoke", wx, wy, wz);
                    if (roll < 0.17f) say("block.candle.ambient", 1.0f + randomFloat(), randomFloat() * 0.7f + 0.3f);
                }
                put("small_flame", wx, wy, wz);
            }
            break;
        }
        case kPortal: {
            if (randomInt(100) == 0) say("block.portal.ambient", 0.5f, randomFloat() * 0.4f + 0.8f);
            const bool alongX = registry_->get(block, "axis") == "x";
            for (int i = 0; i < 4; ++i) {
                double px = x + r(), pz = z + r();
                const double py = y + r();
                double vx = (r() - 0.5) * 0.5;
                const double vy = (r() - 0.5) * 0.5;
                double vz = (r() - 0.5) * 0.5;
                const int side = randomInt(2) * 2 - 1;
                if (alongX) {
                    pz = z + 0.5 + 0.25 * side;
                    vz = r() * 2.0 * side;
                } else {
                    px = x + 0.5 + 0.25 * side;
                    vx = r() * 2.0 * side;
                }
                put("portal", px, py, pz, vx, vy, vz);
            }
            break;
        }
        case kSculkSensor: {  // SculkSensorBlock.animateTick: while it is active, a mote comes out of one of its four sides, from sculk blue to redstone red
            if (registry_->get(block, "sculk_sensor_phase") != "active") break;
            if (randomInt(6) < 2) break;  // (Direction.getRandom drew up or down, and nothing is put out)
            const int side = randomInt(4);
            const int sx = side == 2 ? -1 : side == 3 ? 1 : 0;
            const int sz = side == 0 ? -1 : side == 1 ? 1 : 0;
            const double px = x + 0.5 + (sx == 0 ? 0.5 - r() : sx * 0.6);
            const double pz = z + 0.5 + (sz == 0 ? 0.5 - r() : sz * 0.6);
            const double ya = r() * 0.04;
            // DustColorTransitionOptions.SCULK_TO_REDSTONE: 0x39D6E0 fading to 0xFF0000, at scale 1.
            ParticleOptions sculk;
            sculk.colour = {57.0f / 255.0f, 214.0f / 255.0f, 224.0f / 255.0f};
            sculk.toColour = {1.0f, 0.0f, 0.0f};
            particles_.spawnWithOptions("dust_color_transition", px, y + 0.25, pz, 0.0, ya, 0.0, sculk);
            break;
        }
        case kEndGateway: {  // EndGatewayBlock.animateTick: as many portal motes as it has open faces, each shot out of a side
            static constexpr int kSides[6][3] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
            for (const auto& side : kSides) {
                if (registry_->state(renderer_.level().block(x + side[0], y + side[1], z + side[2])).has(kStateFullCollision)) continue;
                double px = x + r(), py = y + r(), pz = z + r(), vx = (r() - 0.5) * 0.5, vy = (r() - 0.5) * 0.5, vz = (r() - 0.5) * 0.5;
                const int flip = randomInt(2) * 2 - 1;
                if (randomInt(2) == 0) {
                    pz = z + 0.5 + 0.25 * flip;
                    vz = r() * 2.0 * flip;
                } else {
                    px = x + 0.5 + 0.25 * flip;
                    vx = r() * 2.0 * flip;
                }
                put("portal", px, py, pz, vx, vy, vz);
            }
            break;
        }
        case kEndPortal:  // EndPortalBlock.animateTick: a smoke wisp rises from every point of its surface, no chance involved
            put("smoke", x + r(), y + 0.8, z + r());
            break;
        case kPotentSulfur: {  // PotentSulfurBlock.animateTick: a dry one is quiet; one standing under a water source bubbles (always visible), and now and then hisses
            if (registry_->get(block, "state") == "dry") break;
            const bool sourceAbove = registry_->type(renderer_.level().block(x, y + 1, z)).name == "water" && registry_->get(renderer_.level().block(x, y + 1, z), "level") == "0";
            if (!sourceAbove) break;
            for (int i = 0; i < 2; ++i) particles_.spawnNamed("sulfur_bubbles", x + r(), y + 1 + r(), z + r(), 0.0, 0.0, 0.0, true);  // spawnBubbleParticlesAt, twice at the same point
            if (randomInt(10) == 0) {
                const std::array<double, 3> at = {static_cast<double>(x), static_cast<double>(y), static_cast<double>(z)};
                playWorldSound("block.potent_sulfur.noxious_gas", SoundSource::Ambient, 1.0f, 1.0f, &at);
            }
            break;
        }
        case kFire:
            if (randomInt(24) == 0) say("block.fire.ambient", 1.0f + randomFloat(), randomFloat() * 0.7f + 0.3f);
            {  // BaseFireBlock.animateTick: with nothing under it that it could stand on, fire smokes from each flammable face; otherwise from its flames
                const Block below = renderer_.level().block(x, y - 1, z);
                const auto burns = [&](int bx, int by, int bz) {  // BaseFireBlock.canBurn: a block with ignite odds, not waterlogged
                    const Block b = renderer_.level().block(bx, by, bz);
                    return behaviours_ && registry_->get(b, "waterlogged") != "true" && behaviours_->igniteOdds(registry_->state(b).block) > 0;
                };
                const bool belowBurns = burns(x, y - 1, z);
                if (!belowBurns && !registry_->state(below).has(kStateOpaqueCube)) {
                    // (the faces: west, east, north, south, then above; two puffs for each flammable one)
                    const auto smokeFrom = [&](int dx, int dy, int dz) {
                        if (!burns(x + dx, y + dy, z + dz)) return;
                        for (int i = 0; i < 2; ++i) {
                            // (one draw per axis, in x, y, z order: the axis of the face is pushed to it, the others are random)
                            const double px = dx == 0 ? x + r() : dx < 0 ? x + r() * 0.1 : x + 1 - r() * 0.1;
                            const double py = dy == 0 ? y + r() : y + 1 - r() * 0.1;
                            const double pz = dz == 0 ? z + r() : dz < 0 ? z + r() * 0.1 : z + 1 - r() * 0.1;
                            put("large_smoke", px, py, pz);
                        }
                    };
                    smokeFrom(-1, 0, 0);
                    smokeFrom(1, 0, 0);
                    smokeFrom(0, 0, -1);
                    smokeFrom(0, 0, 1);
                    smokeFrom(0, 1, 0);
                } else {
                    for (int i = 0; i < 3; ++i) put("large_smoke", x + r(), y + r() * 0.5 + 0.5, z + r());  // (fire standing on a block)
                }
            }
            break;
        case kEndRod:
            if (randomInt(5) == 0) {
                const std::string_view f = registry_->get(block, "facing");
                const double sx = f == "east" ? 1.0 : f == "west" ? -1.0 : 0.0, sy = f == "up" ? 1.0 : f == "down" ? -1.0 : 0.0, sz = f == "south" ? 1.0 : f == "north" ? -1.0 : 0.0;
                const double off = 0.4 - (r() + r()) * 0.4;
                put("end_rod", x + 0.55 - r() * 0.1 + sx * off, y + 0.55 - r() * 0.1 + sy * off, z + 0.55 - r() * 0.1 + sz * off, gaussian() * 0.005, gaussian() * 0.005, gaussian() * 0.005);
            }
            break;
        case kCryingObsidian: {  // CryingObsidianBlock.animateTick: one time in five, a tear drips out of a random face that is not sealed (never the top)
            if (randomInt(5) != 0) break;
            const int face = randomInt(6);
            if (face == 1) break;
            const int sx = face == 4 ? -1 : face == 5 ? 1 : 0, sy = face == 0 ? -1 : 0, sz = face == 2 ? -1 : face == 3 ? 1 : 0;
            if (registry_->state(renderer_.level().block(x + sx, y + sy, z + sz)).has(kStateOpaqueCube)) break;  // (a full cube seals its face)
            put("dripping_obsidian_tear", x + (sx != 0 ? 0.5 + 0.6 * sx : r()), y + (sy != 0 ? 0.5 + 0.6 * sy : r()), z + (sz != 0 ? 0.5 + 0.6 * sz : r()));
            break;
        }
        case kPointedDripstone: {  // PointedDripstoneBlock.animateTick: a free-hanging stalactite that is not waterlogged drips. Its roll is taken first: above
                                   // 0.12 nothing falls, and under 0.02 there is a drip even with no fluid above; a water or lava source above needs only 0.12.
            if (registry_->get(block, "tip_direction") != "down" || registry_->get(block, "thickness") != "tip" || registry_->get(block, "waterlogged") == "true") break;
            const float roll = randomFloat();
            if (roll > 0.12f) break;
            // getFluidAboveStalactite: up the column of dripstone to its root (eleven blocks at most), then the block above that root. Mud drips
            // water only where water does not evaporate (the overworld); in the Nether mud has no fluid at all.
            const Level& level = renderer_.level();
            int root = y;
            while (root - y < 11 && registry_->type(level.block(x, root + 1, z)).name == "pointed_dripstone" && registry_->get(level.block(x, root + 1, z), "tip_direction") == "down") ++root;
            const std::string& fluid = registry_->type(level.block(x, root + 1, z)).name;
            const bool lava = fluid == "lava";
            const bool water = fluid == "water" || (fluid == "mud" && dimension_ != 1);
            if (roll >= 0.02f && !lava && !water) break;  // (the filter: canFillCauldron holds for water and lava)
            // getDripParticle: with no fluid above, the dimension's own drip (its DEFAULT_DRIPSTONE_PARTICLE: lava in the Nether, water in the overworld).
            const bool lavaDrip = lava || (!water && dimension_ == 1);
            // spawnDripParticle: the drip starts under the tip (its shape's bottom pixel, 5 of 16, less a sixteenth), with no speed.
            particles_.spawnNamed(lavaDrip ? "dripping_dripstone_lava" : "dripping_dripstone_water", x + 0.5, y + 0.25, z + 0.5, 0.0, 0.0, 0.0);
            break;
        }
        case kMycelium:
            if (randomInt(10) == 0) put("mycelium", x + r(), y + 1.1, z + r());
            break;
        case kLeaves:
        case kCherryLeaves:
        case kPaleLeaves:
        case kAzaleaLeaves: {
            // LeavesBlock.animateTick: rain collected on the leaves drips through, one time in 15, unless the block under it has a full top.
            const bool underIsFull = registry_->state(renderer_.level().block(x, y - 1, z)).has(kStateOpaqueCube);
            if (weather_.rainLevel > 0.2f && randomInt(15) == 1 && precipitationAt(x, y + 1, z) == weather::Precipitation::Rain && !underIsFull) {
                put("dripping_water", x + r(), y - 0.05, z + r());
            }
            // AmbientLeavesBlockSoundPlayer.playAmbientLeavesSounds (LeavesBlock.animateTick, after the drips): a poplar's leaves rustle one time in 300
            // when a natural overworld log (#required_for_poplar_leaf_ambience) is beside them and three of its own leaves are too, checked as each side
            // is looked at in the order north, east, south, west. The other leaves have no ambient sound and draw no number here.
            if (registry_->type(block).name.ends_with("poplar_leaves") && randomInt(300) == 0) {
                constexpr int kSides[4][2] = {{0, -1}, {1, 0}, {0, 1}, {-1, 0}};
                const std::array<double, 3> corner = {static_cast<double>(x), static_cast<double>(y), static_cast<double>(z)};  // (playLocalSound at the block's corner)
                int logs = 0, leaves = 0;
                for (const auto& side : kSides) {
                    const Block beside = renderer_.level().block(x + side[0], y, z + side[1]);
                    const auto index = static_cast<std::size_t>(registry_->state(beside).block);
                    if (blockTags_->contains("#minecraft:required_for_poplar_leaf_ambience", index)) ++logs;
                    if (index == static_cast<std::size_t>(registry_->state(block).block)) ++leaves;
                    if (logs == 1 && leaves == 3) {
                        playWorldSound("block.poplar_leaves.ambient", SoundSource::Ambient, 1.0f, 1.0f, &corner);
                        break;
                    }
                }
            }
            // FallingParticlesLeavesBlock.makeFallingLeavesParticles: a leaf lets go with its block's chance (a plain spruce leaf never does).
            const std::string type = registry_->type(block).name;
            if (kind == kLeaves && type == "spruce_leaves") break;
            const float chance = kind == kCherryLeaves ? 0.1f : kind == kPaleLeaves ? 0.02f : 0.01f;
            if (randomFloat() >= chance || underIsFull) break;
            const double px = x + r(), pz = z + r();
            if (kind == kCherryLeaves || kind == kPaleLeaves || type.ends_with("poplar_leaves")) {  // (the poplars' own particle is their name)
                const std::string particle = kind == kCherryLeaves ? "cherry_leaves" : kind == kPaleLeaves ? "pale_oak_leaves" : type;
                particles_.spawnNamed(particle, px, y - 0.05, pz, 0.0, 0.0, 0.0);
            } else {
                std::uint32_t tint = 0x70922D;  // (an azalea's leaves have their own colour, UntintedParticleLeavesBlock's ColorParticleOption)
                if (kind == kLeaves) {  // TintedParticleLeavesBlock: the leaves' own tint, from the biome
                    int biome = -1;
                    if (const Chunk* chunk = renderer_.level().chunk({chunkOf(x), chunkOf(z)}); chunk != nullptr && chunk->biomes) biome = chunk->biomes->at(x & 15, y, z & 15);
                    tint = models_.tintColorForBiome(models_.render(block), biome, x, z);
                }
                particles_.spawnTinted("tinted_leaves", px, y - 0.05, pz, 0.0, 0.0, 0.0,
                                       {static_cast<float>((tint >> 16) & 0xFFu) / 255.0f, static_cast<float>((tint >> 8) & 0xFFu) / 255.0f, static_cast<float>(tint & 0xFFu) / 255.0f});
            }
            break;
        }
        case kBrewingStand: put("smoke", x + 0.4 + r() * 0.2, y + 0.7 + r() * 0.3, z + 0.4 + r() * 0.2); break;
        case kEnchantingTable:
            // EnchantingTableBlock.animateTick: glyphs fly in from the bookshelves two blocks out, past an open space.
            for (int dz = -2; dz <= 2; ++dz) {
                for (int dx = -2; dx <= 2; ++dx) {
                    if (std::max(std::abs(dx), std::abs(dz)) != 2) continue;
                    for (int dy = 0; dy <= 1; ++dy) {
                        if (randomInt(16) != 0) continue;
                        const Block shelf = renderer_.level().block(x + dx, y + dy, z + dz);
                        if (registry_->type(shelf).name != "bookshelf" || !registry_->isAir(renderer_.level().block(x + dx / 2, y + dy, z + dz / 2))) continue;
                        put("enchant", x + 0.5, y + 2.0, z + 0.5, dx + r() - 0.5, dy - r() - 1.0, dz + r() - 0.5);
                    }
                }
            }
            break;
        case kLava: {  // LavaFluid.animateTick, at the open top
            if (!registry_->isAir(renderer_.level().block(x, y + 1, z))) break;
            if (randomInt(100) == 0) {
                put("lava", x + r(), y + 1.0, z + r());
                say("block.lava.pop", 0.2f + randomFloat() * 0.2f, 0.9f + randomFloat() * 0.15f);
            }
            if (randomInt(200) == 0) say("block.lava.ambient", 0.2f + randomFloat() * 0.2f, 0.9f + randomFloat() * 0.15f);
            break;
        }
        case kWater: {  // WaterFluid.animateTick: flowing water murmurs, still water has motes hanging in it
            const std::string_view level = registry_->get(block, "level");
            if (level.empty() || level == "0" || level == "8") {
                if (randomInt(10) == 0) put("underwater", x + r(), y + r(), z + r());
            } else if (randomInt(64) == 0) {
                say("block.water.ambient", randomFloat() * 0.25f + 0.75f, randomFloat() + 0.5f);
            }
            break;
        }
        case kSporeBlossom:  // SporeBlossomBlock.animateTick: drops under the flower, spores through the air below it
            put("falling_spore_blossom", x + r(), y + 0.7, z + r());
            for (int i = 0; i < 14; ++i) {
                const int ax = x + randomInt(21) - 10, ay = y - randomInt(10), az = z + randomInt(21) - 10;
                if (!registry_->state(renderer_.level().block(ax, ay, az)).has(kStateOpaqueCube)) put("spore_blossom_air", ax + r(), ay + r(), az + r());
            }
            break;
        case kFireflyBush:  // FireflyBushBlock.animateTick: a hum, and fireflies about it in the dark
            if (randomInt(30) == 0 && rawBrightnessAt(x, y, z) <= 13) say("block.firefly_bush.idle", 1.0f, 1.0f);
            if (rawBrightnessAt(x, y, z) <= 13 && r() <= 0.7) put("firefly", x + r() * 10.0 - 5.0, y + r() * 5.0, z + r() * 10.0 - 5.0);
            break;
        case kRedstoneOre:  // RedStoneOreBlock.spawnParticles: a lit ore sparkles on every open face
            if (!lit()) break;
            for (int face = 0; face < 6; ++face) {
                const int sx = face == 4 ? -1 : face == 5 ? 1 : 0, sy = face == 0 ? -1 : face == 1 ? 1 : 0, sz = face == 2 ? -1 : face == 3 ? 1 : 0;
                if (registry_->state(renderer_.level().block(x + sx, y + sy, z + sz)).has(kStateOpaqueCube)) continue;
                particles_.spawnTinted("dust", x + (sx != 0 ? 0.5 + 0.5625 * sx : r()), y + (sy != 0 ? 0.5 + 0.5625 * sy : r()), z + (sz != 0 ? 0.5 + 0.5625 * sz : r()), 0.0, 0.0,
                                       0.0, redstoneDust);
            }
            break;
        case kRepeater: {  // RepeaterBlock.animateTick
            if (registry_->get(block, "powered") != "true") break;
            int sx = 0, sz = 0;
            facing(sx, sz);
            const double delay = std::atoi(std::string(registry_->get(block, "delay")).c_str());
            const double along = randomInt(2) == 0 ? -5.0 / 16.0 : (delay * 2.0 - 1.0) / 16.0;
            particles_.spawnTinted("dust", x + 0.5 + (r() - 0.5) * 0.2 + along * sx, y + 0.4 + (r() - 0.5) * 0.2, z + 0.5 + (r() - 0.5) * 0.2 + along * sz, 0.0, 0.0, 0.0,
                                   redstoneDust);
            break;
        }
        case kBeehive:  // BeehiveBlock.animateTick: a full hive drips honey from underneath
            if (registry_->get(block, "honey_level") != "5" || r() < 0.3) break;
            if (!registry_->state(renderer_.level().block(x, y - 1, z)).has(kStateOpaqueCube)) put("dripping_honey", x + r(), y - 0.05, z + r());
            break;
        case kWetSponge: {  // WetSpongeBlock.animateTick: water comes out of any side but the top
            const int face = randomInt(6);
            if (face == 1) break;
            const int sx = face == 4 ? -1 : face == 5 ? 1 : 0, sy = face == 0 ? -1 : 0, sz = face == 2 ? -1 : face == 3 ? 1 : 0;
            if (registry_->state(renderer_.level().block(x + sx, y + sy, z + sz)).has(kStateOpaqueCube)) break;
            // (WetSpongeBlock: east and south put the drip on the block's far edge, west and north just inside it)
            const double px = sx != 0 ? x + (sx > 0 ? 1.0 : 0.05) : x + r();
            const double pz = sz != 0 ? z + (sz > 0 ? 1.0 : 0.05) : z + r();
            put("dripping_water", px, sy != 0 ? y - 0.05 : y + r() * 0.8, pz);
            break;
        }
        case kBubbleUp:  // BubbleColumnBlock.animateTick: soul sand sends bubbles up, magma drags them down
            if (registry_->get(block, "drag") == "true") {
                put("current_down", x + 0.5, y + 0.8, z + 0.5);
                if (randomInt(200) == 0) say("block.bubble_column.whirlpool_ambient", 0.2f + randomFloat() * 0.2f, 0.9f + randomFloat() * 0.15f);
            } else {
                put("bubble_column_up", x + 0.5, y + 0.5, z + 0.5, 0.0, 0.04, 0.0);
                put("bubble_column_up", x + r(), y + r(), z + r(), 0.0, 0.04, 0.0);
                if (randomInt(200) == 0) say("block.bubble_column.upwards_ambient", 0.2f + randomFloat() * 0.2f, 0.9f + randomFloat() * 0.15f);
            }
            break;
        case kEnderChest:  // EnderChestBlock.animateTick
            for (int i = 0; i < 3; ++i) {
                const int sx = randomInt(2) * 2 - 1, sz = randomInt(2) * 2 - 1;
                put("portal", x + 0.5 + 0.25 * sx, y + r(), z + 0.5 + 0.25 * sz, r() * sx, (r() - 0.5) * 0.125, r() * sz);
            }
            break;
        case kLightningRod:  // LightningRodBlock.animateTick: a rod on top of its column crackles now and then in a thunderstorm
            if (!weather_.thundering || static_cast<int>(gameTime_ % 200) > randomInt(200) || weatherTopAt(x, z) != y) break;
            rodSparks(x, y, z, 1 + randomInt(2));
            break;
        case kRespawnAnchor:  // RespawnAnchorBlock.animateTick: a charged anchor gives off tears of light
            if (registry_->get(block, "charges") == "0") break;
            if (randomInt(100) == 0) say("block.respawn_anchor.ambient", 1.0f, 1.0f);
            put("reverse_portal", x + 0.5 + (0.5 - r()) * 0.8, y + 1.0, z + 0.5 + (0.5 - r()) * 0.8, 0.0, r() * 0.04, 0.0);
            break;
        case kSand: {  // AmbientDesertBlockSoundsPlayer.playAmbientSandSounds: the desert hisses where sand lies all around
            if (randomInt(2100) != 0 || !registry_->isAir(renderer_.level().block(x, y + 1, z))) break;
            // shouldPlayAmbientSandSound: three of the four columns eight blocks off have open sand near this height.
            int sandy = 0;
            for (const auto& [dx, dz] : {std::pair{8, 0}, std::pair{-8, 0}, std::pair{0, 8}, std::pair{0, -8}}) {
                for (int dy = 5; dy >= -5; --dy) {
                    const std::string_view name = registry_->type(renderer_.level().block(x + dx, y + dy, z + dz)).name;
                    if ((name == "sand" || name == "red_sand") && registry_->isAir(renderer_.level().block(x + dx, y + dy + 1, z + dz))) {
                        ++sandy;
                        break;
                    }
                }
            }
            if (sandy >= 3) playWorldSound("block.sand.idle", SoundSource::Ambient, 1.0f, 1.0f, &centre);
            break;
        }
        case kDeadBush:     // playAmbientDeadBushSounds
        case kDryGrass: {   // playAmbientDryGrassSounds
            if (randomInt(kind == kDeadBush ? 130 : 200) != 0) break;
            // #triggers_ambient_desert_dry_vegetation_block_sounds: sand, red sand and terracotta, two deep under the plant.
            const auto desert = [&](int dy) {
                const std::string_view name = registry_->type(renderer_.level().block(x, y + dy, z)).name;
                return name == "sand" || name == "red_sand" || (name.ends_with("terracotta") && !name.ends_with("glazed_terracotta"));
            };
            if (!desert(-1) || !desert(-2)) break;
            if (kind == kDryGrass) {
                playWorldSound("block.dry_grass.ambient", SoundSource::Ambient, 1.0f, 1.0f);  // (heard at the player, as playPlayerSound does)
                break;
            }
            // In the badlands a bush sounds a third as often.
            if (registry_->type(renderer_.level().block(x, y - 1, z)).name != "sand" && randomInt(3) != 0) break;
            playWorldSound("block.deadbush.idle", SoundSource::Ambient, 1.0f, 1.0f, &centre);
            break;
        }
        case kCreakingHeart: {  // CreakingHeartBlock.animateTick: at night a heart shut in logs creaks
            const long long time = dayTime_ % daycycle::kTicksPerDay;
            if (time < 12600 || time >= 23401 || randomInt(16) != 0 || registry_->get(block, "creaking_heart_state") == "uprooted") break;
            bool shut = true;
            for (const auto& [dx, dy, dz] : {std::array{1, 0, 0}, std::array{-1, 0, 0}, std::array{0, 1, 0}, std::array{0, -1, 0}, std::array{0, 0, 1}, std::array{0, 0, -1}}) {
                const std::string_view name = registry_->type(renderer_.level().block(x + dx, y + dy, z + dz)).name;
                shut = shut && (name.ends_with("_log") || name.ends_with("_wood"));
            }
            if (shut) say("block.creaking_heart.idle", 1.0f, 1.0f);
            break;
        }
        case kEyeblossom:  // EyeblossomBlock.animateTick: an open one on pale moss
            if (randomInt(700) == 0 && registry_->type(renderer_.level().block(x, y - 1, z)).name == "pale_moss_block") {
                playWorldSound("block.eyeblossom.idle", SoundSource::Ambient, 1.0f, 1.0f, &centre);
            }
            break;
        case kHangingMoss: {  // HangingMossBlock.animateTick: the strand right under a pale oak's wood or leaves
            if (randomInt(500) != 0) break;
            const std::string_view above = registry_->type(renderer_.level().block(x, y + 1, z)).name;
            if (above.ends_with("pale_oak_log") || above.ends_with("pale_oak_wood") || above == "pale_oak_leaves") {
                playWorldSound("block.pale_hanging_moss.idle", SoundSource::Ambient, 1.0f, 1.0f, &centre);
            }
            break;
        }
        case kDriedGhast:  // DriedGhastBlock.animateTick: it moans on soul sand, and stirs when it is soaking
            if (registry_->get(block, "waterlogged") == "true") {
                if (randomInt(40) == 0) say("block.dried_ghast.ambient_water", 1.0f, 1.0f);
                if (randomInt(6) == 0) {
                    put("happy_villager", x + 0.5 + (r() * 2.0 - 1.0) / 3.0, y + 0.9, z + 0.5 + (r() * 2.0 - 1.0) / 3.0, 0.0, r(), 0.0);
                }
            } else {
                const std::string_view below = registry_->type(renderer_.level().block(x, y - 1, z)).name;
                if (randomInt(40) == 0 && (below == "soul_sand" || below == "soul_soil")) say("block.dried_ghast.ambient", 1.0f, 1.0f);
                if (randomInt(6) == 0) put("white_smoke", x + 0.5, y + 0.5, z + 0.5, 0.0, 0.02, 0.0);
            }
            break;
        case kWitherRose:  // WitherRoseBlock.animateTick: wisps of smoke about the flower
            for (int i = 0; i < 3; ++i) {
                if (randomInt(2) == 0) put("smoke", x + 0.5 + r() / 5.0, y + 0.5 - r(), z + 0.5 + r() / 5.0);
            }
            break;
        case kLever: {  // LeverBlock.animateTick: a pulled lever sheds red dust by its handle
            if (registry_->get(block, "powered") != "true" || randomFloat() >= 0.25f) break;
            int sx = 0, sz = 0;
            facing(sx, sz);
            const std::string_view face = registry_->get(block, "face");
            // (makeParticle: a tenth against the facing and two tenths against the way it sticks out of what holds it)
            const int cx = face == "wall" ? sx : 0, cz = face == "wall" ? sz : 0, cy = face == "floor" ? 1 : face == "ceiling" ? -1 : 0;
            particles_.spawnTinted("dust", x + 0.5 - 0.1 * sx - 0.2 * cx, y + 0.5 - 0.2 * cy, z + 0.5 - 0.1 * sz - 0.2 * cz, 0.0, 0.0, 0.0, redstoneDust);
            break;
        }
        default: break;
    }
}

// FallingBlock.animateTick: sand and the like with nothing under them shed dust of their own colour (getDustColor).
void GameSession::fallingDust(Block block, int x, int y, int z) {
    const Block below = renderer_.level().block(x, y - 1, z);
    if (!registry_->isAir(below) && !registry_->state(below).has(kStateLiquid)) return;
    const std::string_view name = registry_->type(block).name;
    std::uint32_t colour = 0;
    if (name == "sand" || name == "suspicious_sand") colour = 0xDBD3A0;
    else if (name == "red_sand") colour = 0xA95821;
    else if (name == "gravel" || name == "suspicious_gravel") colour = 0x807C7B;
    else if (name.ends_with("concrete_powder")) colour = 0xB0B0B0;
    else if (name.ends_with("anvil")) colour = 0x404040;
    else return;
    particles_.spawnTinted("falling_dust", x + static_cast<double>(randomFloat()), y - 0.05, z + static_cast<double>(randomFloat()), 0.0, 0.0, 0.0,
                           {static_cast<float>((colour >> 16) & 0xFFu) / 255.0f, static_cast<float>((colour >> 8) & 0xFFu) / 255.0f, static_cast<float>(colour & 0xFFu) / 255.0f});
}

// CampfireBlockEntity.particleTick: every lit campfire sends its smoke up each tick it happens to, not only when the random ticks find it.
// The campfires near the player are looked for once a second.
void GameSession::tickCampfireSmoke(int px, int py, int pz) {
    if (campfireScan_-- <= 0) {
        campfireScan_ = 20;
        campfires_.clear();
        for (int y = py - 16; y <= py + 16 && campfires_.size() < 64; ++y) {
            for (int z = pz - 32; z <= pz + 32; ++z) {
                for (int x = px - 32; x <= px + 32; ++x) {
                    const Block b = renderer_.level().block(x, y, z);
                    if (registry_->isAir(b)) continue;
                    const std::size_t index = registry_->state(b).block;
                    if (index >= ambientKinds_.size()) ambientKinds_.resize(index + 1, kUnknown);
                    std::uint8_t& kind = ambientKinds_[index];
                    if (kind == kUnknown) kind = ambientOf(registry_->type(b).name);
                    if (kind == kCampfire || kind == kSoulCampfire) campfires_.push_back({x, y, z});
                }
            }
        }
    }
    for (const auto& [x, y, z] : campfires_) {
        const Block b = renderer_.level().block(x, y, z);
        if (registry_->isAir(b) || registry_->get(b, "lit") != "true" || randomFloat() >= 0.11f) continue;
        const bool signal = registry_->get(b, "signal_fire") == "true";
        for (int i = 0; i < randomInt(2) + 2; ++i) {
            const double side = randomInt(2) == 0 ? 1.0 : -1.0;
            particles_.spawnNamed(signal ? "campfire_signal_smoke" : "campfire_cosy_smoke", x + 0.5 + randomFloat() / 3.0 * side, y + randomFloat() + randomFloat(),
                                  z + 0.5 + randomFloat() / 3.0 * side, 0.0, 0.07, 0.0, true);
        }
    }
}

// Entity.spawnSprintParticle, and the dust of a hard landing (LivingEntity.checkFallDamage).
void GameSession::tickGroundParticles(double fallBefore, bool wasOnGround) {
    if (player_.spectator || player_.flying) return;
    const bool landed = player_.onGround && !wasOnGround && fallBefore > 3.0 && !player_.inWater;
    const bool sprinting = player_.sprinting && !player_.inWater && !player_.sneaking && player_.onGround;
    if (!landed && !sprinting) return;
    const int bx = static_cast<int>(std::floor(player_.x)), by = static_cast<int>(std::floor(player_.y - 0.2)), bz = static_cast<int>(std::floor(player_.z));
    const Block under = renderer_.level().block(bx, by, bz);
    if (registry_->isAir(under)) return;
    const StateRender& state = models_.render(under);
    std::uint32_t tint = 0xFFFFFF;
    if (registry_->type(under).name != "grass_block") {
        int biome = -1;
        if (const Chunk* chunk = renderer_.level().chunk({chunkOf(bx), chunkOf(bz)}); chunk != nullptr && chunk->biomes) biome = chunk->biomes->at(bx & 15, by, bz & 15);
        tint = models_.tintColorForBiome(state, biome, bx, bz);
    }
    const int layer = static_cast<int>(state.particleLayer);
    constexpr double kWidth = 0.6;
    if (sprinting) {
        particles_.spawnTerrainBit(player_.x + (randomFloat() - 0.5) * kWidth, player_.y + 0.1, player_.z + (randomFloat() - 0.5) * kWidth, player_.vx * -4.0, 1.5,
                                   player_.vz * -4.0, layer, tint);
    }
    if (landed) {
        const double strength = std::min(2.5, 0.2 + std::floor(fallBefore - 3.0) / 15.0);
        for (int i = 0; i < static_cast<int>(150.0 * strength); ++i) {
            particles_.spawnTerrainBit(player_.x, player_.y, player_.z, gaussian() * 0.15, gaussian() * 0.15, gaussian() * 0.15, layer, tint);
        }
    }
}

// Entity.doWaterSplashEffect: bubbles and drops in a square as wide as the body, at the water's surface.
void GameSession::spawnSplashParticles(double vx, double vy, double vz) {
    constexpr double kWidth = 0.6;
    const double surface = std::floor(player_.y) + 1.0;
    for (int i = 0; i < static_cast<int>(1.0 + kWidth * 20.0); ++i) {
        const double x = player_.x + (randomFloat() * 2.0 - 1.0) * kWidth, z = player_.z + (randomFloat() * 2.0 - 1.0) * kWidth;
        particles_.spawnNamed("bubble", x, surface, z, vx, vy - randomFloat() * 0.2, vz);
    }
    for (int i = 0; i < static_cast<int>(1.0 + kWidth * 20.0); ++i) {
        const double x = player_.x + (randomFloat() * 2.0 - 1.0) * kWidth, z = player_.z + (randomFloat() * 2.0 - 1.0) * kWidth;
        particles_.spawnNamed("splash", x, surface, z, vx, vy, vz);
    }
}

// LivingEntity.makeDrownParticles, each time the water hurts.
void GameSession::spawnDrowningParticles() {
    for (int i = 0; i < 8; ++i) {
        particles_.spawnNamed("bubble", player_.x + randomFloat() - randomFloat(), player_.y + randomFloat() - randomFloat(), player_.z + randomFloat() - randomFloat(),
                              player_.vx, player_.vy, player_.vz);
    }
}

// LivingEntity.spawnItemParticles: crumbs of what is being eaten, out of the mouth.
void GameSession::spawnEatingCrumbs(const ItemType& type, int count) {
    const int layer = static_cast<int>(models_.layerFor("item/" + type.name));
    const double pitch = -static_cast<double>(player_.pitch) * kHalfTurn / 180.0, yaw = -static_cast<double>(player_.yaw) * kHalfTurn / 180.0;
    const auto turn = [&](double x, double y, double z) {  // Vec3.xRot, then yRot
        const double y1 = y * std::cos(pitch) + z * std::sin(pitch), z1 = z * std::cos(pitch) - y * std::sin(pitch);
        return std::array<double, 3>{x * std::cos(yaw) + z1 * std::sin(yaw), y1, z1 * std::cos(yaw) - x * std::sin(yaw)};
    };
    const double eye = player_.y + (player_.sneaking ? 1.27 : 1.62);
    for (int i = 0; i < count; ++i) {
        const auto v = turn((randomFloat() - 0.5) * 0.1, randomFloat() * 0.1 + 0.1, 0.0);
        const double down = -randomFloat() * 0.6 - 0.3;
        const auto at = turn((randomFloat() - 0.5) * 0.3, down, 0.6);
        particles_.spawnItemBit(player_.x + at[0], eye + at[1], player_.z + at[2], v[0], v[1] + 0.05, v[2], layer);
    }
}

// LevelEventHandler 2002 and 2007 (a splash potion breaking: shards of the bottle and a cloud of its colour) and 2003 (an eye of ender
// shattering: its shards, and two rings of purple drawn in from five blocks out).
void GameSession::potionBurst(double x, double y, double z, std::uint32_t colour, bool instant) {
    const int bottle = static_cast<int>(models_.layerFor("item/splash_potion"));
    for (int i = 0; i < 8; ++i) particles_.spawnItemBit(x, y, z, gaussian() * 0.15, randomFloat() * 0.2, gaussian() * 0.15, bottle);
    const std::array<float, 3> rgb = {static_cast<float>((colour >> 16) & 0xFFu) / 255.0f, static_cast<float>((colour >> 8) & 0xFFu) / 255.0f,
                                      static_cast<float>(colour & 0xFFu) / 255.0f};
    for (int i = 0; i < 100; ++i) {
        const double power = randomFloat() * 4.0, angle = randomFloat() * kHalfTurn * 2.0;
        const double xs = std::cos(angle) * power, ys = 0.01 + randomFloat() * 0.5, zs = std::sin(angle) * power;
        const float shade = 0.75f + randomFloat() * 0.25f;
        particles_.spawnTinted(instant ? "instant_effect" : "effect", x + xs * 0.1, y + 0.3, z + zs * 0.1, xs, ys, zs, {rgb[0] * shade, rgb[1] * shade, rgb[2] * shade});
    }
}

void GameSession::eyeShatter(int bx, int by, int bz) {
    const double x = bx + 0.5, y = by, z = bz + 0.5;
    const int eye = static_cast<int>(models_.layerFor("item/ender_eye"));
    for (int i = 0; i < 8; ++i) particles_.spawnItemBit(x, y, z, gaussian() * 0.15, randomFloat() * 0.2, gaussian() * 0.15, eye);
    for (double a = 0.0; a < kHalfTurn * 2.0; a += kHalfTurn / 20.0) {
        for (const double speed : {-5.0, -7.0}) {
            particles_.spawnNamed("portal", x + std::cos(a) * 5.0, y - 0.4, z + std::sin(a) * 5.0, std::cos(a) * speed, 0.0, std::sin(a) * speed);
        }
    }
}

// ClientLevel.trySpawnDripParticles: water or lava lying on a solid block drips out of its underside, now and then.
void GameSession::dripThrough(Block block, int x, int y, int z) {
    if (randomInt(10) != 0 || !registry_->state(block).has(kStateOpaqueCube)) return;
    if (!registry_->isAir(renderer_.level().block(x, y - 1, z))) return;
    const Block above = renderer_.level().block(x, y + 1, z);
    if (registry_->isAir(above)) return;
    const std::string& name = registry_->type(above).name;
    if ((name != "water" && name != "lava") || randomInt(10) != 0) return;
    particles_.spawnNamed(name == "water" ? "dripping_water" : "dripping_lava", x + randomFloat(), y - 0.05, z + randomFloat(), 0.0, 0.0, 0.0);
}

void GameSession::effectSwirl(double x, double y, double z, double width, double height, std::uint32_t colour, bool invisible, bool ambient, const std::string& effectId) {
    if (randomInt((invisible ? 15 : 4) * (ambient ? 5 : 1)) != 0) return;
    const double px = x + (randomFloat() - 0.5) * width, py = y + randomFloat() * height, pz = z + (randomFloat() - 0.5) * width;
    // The effects with their own particle (MobEffect's particleFactory): OozingMobEffect ITEM_SLIME, WeavingMobEffect ITEM_COBWEB (BreakingItemParticle
    // of the item's picture), InfestedMobEffect INFESTED, WindChargedMobEffect SMALL_GUST. The rest are ENTITY_EFFECT in their colour.
    if (effectId == "oozing" || effectId == "weaving") {
        particles_.spawnItemBit(px, py, pz, 0.0, 0.0, 0.0, static_cast<int>(models_.layerFor(effectId == "oozing" ? "item/slime_ball" : "block/cobweb")), true);
        return;
    }
    if (effectId == "infested" || effectId == "wind_charged") {
        particles_.spawnNamed(effectId == "infested" ? "infested" : "small_gust", px, py, pz, 1.0, 1.0, 1.0);
        return;
    }
    particles_.spawnTinted("entity_effect", px, py, pz, 1.0, 1.0, 1.0,
                           {static_cast<float>((colour >> 16) & 0xFFu) / 255.0f, static_cast<float>((colour >> 8) & 0xFFu) / 255.0f, static_cast<float>(colour & 0xFFu) / 255.0f});
}

// ClientLevel.animateTick's AmbientParticle: the Nether's forests, valley and deltas fill their air with spores and ash. The chances are each
// biome's "visual/ambient_particles".
void GameSession::biomeParticle(int x, int y, int z) {
    if (dimension_ != 1) return;
    const worldgen::OverworldGenerator* generator = activeGenerator();
    const worldgen::BiomeRegistry* biomes = generator != nullptr ? &generator->biomes() : remoteBiomes_.get();
    if (biomes == nullptr) return;
    worldgen::BiomeId id = worldgen::kNoBiome;
    if (const Chunk* chunk = renderer_.level().chunk({chunkOf(x), chunkOf(z)}); chunk != nullptr && chunk->biomes) id = static_cast<worldgen::BiomeId>(chunk->biomes->at(x & 15, y, z & 15));
    if (id == worldgen::kNoBiome || id >= biomes->size()) return;
    const std::string name(biomes->name(id));
    const char* particle = nullptr;
    float chance = 0.0f;
    if (name.ends_with("crimson_forest")) particle = "crimson_spore", chance = 0.025f;
    if (name.ends_with("warped_forest")) particle = "warped_spore", chance = 0.01428f;
    if (name.ends_with("soul_sand_valley")) particle = "ash", chance = 0.00625f;
    if (name.ends_with("basalt_deltas")) particle = "white_ash", chance = 0.118093334f;
    if (particle == nullptr || randomFloat() > chance || registry_->state(renderer_.level().block(x, y, z)).has(kStateOpaqueCube)) return;
    particles_.spawnNamed(particle, x + randomFloat(), y + randomFloat(), z + randomFloat(), 0.0, 0.0, 0.0);
}

// ServerLevel.explode: a small bang is one puff, a big one a seed that throws six a tick about itself for eight ticks.
void GameSession::explosionParticles(double x, double y, double z, float power) {
    if (power < 2.0f) {
        particles_.spawnNamed("explosion", x, y, z, 1.0, 0.0, 0.0);
    } else {
        blasts_.push_back({x, y, z, 0});
    }
}

// The catalysts whose bloom is over go back to no pulse (the scheduled tick of SculkCatalystBlock).
void GameSession::tickCatalystPulses() {
    for (auto it = bloomingCatalysts_.begin(); it != bloomingCatalysts_.end();) {
        if (gameTime_ < it->second) {
            ++it;
            continue;
        }
        const auto [x, y, z] = it->first;
        const Block b = renderer_.level().block(x, y, z);
        if (registry_->type(b).name == "sculk_catalyst") setBlock(x, y, z, registry_->with(b, "bloom", "false"));
        it = bloomingCatalysts_.erase(it);
    }
}

void GameSession::tickBlasts() {
    for (Blast& blast : blasts_) {
        for (int i = 0; i < 6; ++i) {
            particles_.spawnNamed("explosion", blast.x + (randomFloat() - randomFloat()) * 4.0, blast.y + (randomFloat() - randomFloat()) * 4.0,
                                  blast.z + (randomFloat() - randomFloat()) * 4.0, blast.age / 8.0, 0.0, 0.0);
        }
        ++blast.age;
    }
    std::erase_if(blasts_, [](const Blast& b) { return b.age >= 8; });
}

void GameSession::breakItem(const ItemType& item) {
    if (!remote_) addStat("broken/" + item.name);  // ServerPlayer.onEquippedItemBroken: Stats.ITEM_BROKEN, once for each thing worn out
    spawnEatingCrumbs(item, 5);
    playWorldSound(item.breakSound, SoundSource::Players, 0.8f, 0.8f + 0.4f * randomFloat());  // (the item's break_sound: a shield's and a wolf's armour's are their own)
}

// ParticleUtils.spawnParticlesAlongAxis: within half a block along the rod and an eighth across it, moving along the rod.
void GameSession::rodSparks(int x, int y, int z, int count) {
    const std::string_view facing = registry_->get(renderer_.level().block(x, y, z), "facing");
    const int axis = facing == "east" || facing == "west" ? 0 : facing == "north" || facing == "south" ? 2 : 1;
    const std::array<int, 3> pos{x, y, z};
    for (int i = 0; i < count; ++i) {
        std::array<double, 3> at{}, speed{};
        for (int a = 0; a < 3; ++a) {
            const double spread = a == axis ? 1.0 : 0.25;
            at[static_cast<std::size_t>(a)] = pos[static_cast<std::size_t>(a)] + 0.5 + (randomFloat() - 0.5) * spread;
            speed[static_cast<std::size_t>(a)] = a == axis ? randomFloat() * 2.0 - 1.0 : 0.0;
        }
        particles_.spawnNamed("electric_spark", at[0], at[1], at[2], speed[0], speed[1], speed[2]);
    }
}

void GameSession::levelEventParticles(int type, int x, int y, int z, int data) {
    const auto puffs = [&](const char* name, int count, double ox, double oy, double oz, double wide, double tall) {
        for (int i = 0; i < count; ++i) {
            particles_.spawnNamed(name, x + ox + randomFloat() * wide, y + oy + randomFloat() * tall, z + oz + randomFloat() * wide, 0.0, 0.0, 0.0);
        }
    };
    switch (type) {
        case 1501: puffs("large_smoke", 8, 0.0, 1.2, 0.0, 1.0, 0.0); break;       // lava turned to stone
        case 1502: puffs("smoke", 5, 0.2, 0.2, 0.2, 0.6, 0.6); break;             // a redstone torch burning out
        case 1503: puffs("smoke", 16, 0.3125, 0.8125, 0.3125, 0.375, 0.0); break;  // an eye set in a portal frame
        case 1505: growthParticles(x, y, z, data > 0 ? data : 15); break;
        case 2000:  // a dispenser's smoke, out of the face it points from
        case 2010: {  // a crafter's: white smoke, the same puff (LevelEventHandler.shootParticles)
            // LevelEventHandler.shootParticles: ten puffs from 0.6 of a block out of the face `data` names (Direction.from3DDataValue: down, up,
            // north, south, west, east), a speed of 0.01 to 0.21 along that face, and a scatter of about a quarter of a block across it.
            static constexpr int kStep[6][3] = {{0, -1, 0}, {0, 1, 0}, {0, 0, -1}, {0, 0, 1}, {-1, 0, 0}, {1, 0, 0}};
            const int* step = kStep[((data % 6) + 6) % 6];
            const double nx = step[0], ny = step[1], nz = step[2];
            for (int i = 0; i < 10; ++i) {
                const double speed = static_cast<double>(randomFloat()) * 0.2 + 0.01;
                const double px = x + nx * 0.6 + 0.5 + nx * 0.01 + (static_cast<double>(randomFloat()) - 0.5) * nz * 0.5;
                const double py = y + ny * 0.6 + 0.5 + ny * 0.01 + (static_cast<double>(randomFloat()) - 0.5) * ny * 0.5;
                const double pz = z + nz * 0.6 + 0.5 + nz * 0.01 + (static_cast<double>(randomFloat()) - 0.5) * nx * 0.5;
                const double vx = nx * speed + gaussian() * 0.01, vy = ny * speed + gaussian() * 0.01, vz = nz * speed + gaussian() * 0.01;
                particles_.spawnNamed(type == 2010 ? "white_smoke" : "smoke", px, py, pz, vx, vy, vz);
            }
            break;
        }
        case 2015:  // a dragon egg's teleport
        case 2016:  // a shulker's teleport
        case 2017:  // a chorus fruit's (TeleportRandomlyConsumeEffect)
        case 2018: {  // an enderman's teleport
            // BlockUtil.unpackDifferenceInPosition: `data` packs where it went as a difference from this block, each axis offset by its range (the
            // egg's is 16, 8, 16; a shulker's 8, 8, 8; a chorus fruit's and an enderman's 127). The new place is the far end of the sweep.
            const int range = type == 2016 ? 8 : type == 2015 ? 16 : 127, height = type == 2015 || type == 2016 ? 8 : 127;
            const double tx = x + (((data >> 16) & 255) - range), ty = y + (((data >> 8) & 255) - height), tz = z + ((data & 255) - range);
            for (int particle = 0; particle < 128; ++particle) {
                const double along = static_cast<double>(randomFloat());
                const float vx = (randomFloat() - 0.5f) * 0.2f, vy = (randomFloat() - 0.5f) * 0.2f, vz = (randomFloat() - 0.5f) * 0.2f;
                if (type == 2018) {  // LevelEventHandler 2018: the enderman's box (0.6 wide, 2.9 tall) along the sweep
                    const double px = tx + (x - tx) * along + (static_cast<double>(randomFloat()) - 0.5) * 0.6 * 2.0;
                    const double py = ty + (y - ty) * along + static_cast<double>(randomFloat()) * 2.9;
                    const double pz = tz + (z - tz) * along + (static_cast<double>(randomFloat()) - 0.5) * 0.6 * 2.0;
                    particles_.spawnNamed("portal", px, py, pz, vx, vy, vz);
                } else {  // LevelEventHandler.singleBlockTeleportationParticles: a block's jitter across the line
                    const double px = tx + (x - tx) * along + (static_cast<double>(randomFloat()) - 0.5) + 0.5;
                    const double py = ty + (y - ty) * along + static_cast<double>(randomFloat()) - 0.5;
                    const double pz = tz + (z - tz) * along + (static_cast<double>(randomFloat()) - 0.5) + 0.5;
                    particles_.spawnNamed("portal", px, py, pz, vx, vy, vz);
                }
            }
            break;
        }
        case 2006: {  // LevelEventHandler 2006 (PARTICLES_DRAGON_FIREBALL_SPLASH), from the block the fireball went off in: 200 breath particles, each at a
                      // random angle and a random distance out to 4, thrown up 0.01 to 0.51. The distance is the PowerParticleOption's power (the
                      // DragonBreathParticle.Provider calls Particle.setPower with it): it scales the speed the particle starts with.
            for (int i = 0; i < 200; ++i) {
                const float dist = randomFloat() * 4.0f, angle = randomFloat() * 6.2831855f;
                const double vx = std::cos(angle) * dist, vy = 0.01 + static_cast<double>(randomFloat()) * 0.5, vz = std::sin(angle) * dist;
                ParticleOptions options;
                options.power = dist;
                particles_.spawnWithOptions("dragon_breath", x + vx * 0.1, y + 0.3, z + vz * 0.1, vx, vy, vz, options);
            }
            break;
        }
        case 2004:  // a spawner making its mobs
            for (int i = 0; i < 20; ++i) {
                const double sx = x + 0.5 + (randomFloat() - 0.5) * 2.0, sy = y + 0.5 + (randomFloat() - 0.5) * 2.0, sz = z + 0.5 + (randomFloat() - 0.5) * 2.0;
                particles_.spawnNamed("smoke", sx, sy, sz, 0.0, 0.0, 0.0);
                particles_.spawnNamed("flame", sx, sy, sz, 0.0, 0.0, 0.0);
            }
            break;
        case 3002:  // a struck lightning rod (sparks along it), or copper a bolt cleaned (over its faces)
            if (registry_->type(renderer_.level().block(x, y, z)).name.ends_with("lightning_rod")) rodSparks(x, y, z, 10 + randomInt(10));
            else sparkleFaces("electric_spark", x, y, z);
            break;
        case 3003: sparkleFaces("wax_on", x, y, z); break;
        case 3009: sparkleFaces("egg_crack", x, y, z, 3, 4); break;  // ParticleUtils.spawnParticlesOnBlockFaces(EGG_CRACK, UniformInt.of(3, 6))
        case 3004: sparkleFaces("wax_off", x, y, z); break;
        case 3005: sparkleFaces("scrape", x, y, z); break;
        case 3006: sculkChargeParticles(x, y, z, data); break;  // LevelEventHandler 3006: the sculk charge
        case 3007: {  // LevelEventHandler 3007 (PARTICLES_SCULK_SHRIEK): ten ShriekParticles at the block's centre (the shape's top is half a block up), the
                      // k-th given a delay of 5k ticks (ShriekParticleOption). A particle with a delay neither moves nor shows until the delay has run out,
                      // so the later ones are made at their own tick, from the same place: the same ring, staggered.
            particles_.spawnNamed("shriek", x + 0.5, y + 0.5, z + 0.5, 0.0, 0.0, 0.0);
            particles_.addTimed([this, x, y, z](int age) {
                if (age > 0 && age % 5 == 0) particles_.spawnNamed("shriek", x + 0.5, y + 0.5, z + 0.5, 0.0, 0.0, 0.0);
                return age < 45;
            });
            break;
        }
        case 3008:  // a brushed block is done: the block's own bits (BrushableBlockEntity.brushingCompleted's addDestroyBlockEffect, the state is the suspicious one)
            spawnBlockBreakParticles(static_cast<Block>(data), x, y, z);
            break;
        case 2011:    // a bee's growth of a crop
        case 2012: {  // a turtle egg clutch's change (TurtleEggBlock.onPlace, when it comes from a server)
            // LevelEventHandler 2011/2012: ParticleUtils.spawnParticleInBlock(level, pos, data, HAPPY_VILLAGER). `data` is the count: that many
            // bits of happy villager inside the block, across its middle and up to the top of its shape (1 for air), each with gaussian speeds of 0.02.
            const Block in = renderer_.level().block(x, y, z);
            double top = 1.0;
            if (!registry_->isAir(in)) {
                top = 0.0;
                for (const Aabb& box : blockOutlines().shape(in).boxes) top = std::max(top, box.maxY);
            }
            for (int i = 0; i < data; ++i) {
                const double gx = gaussian() * 0.02, gy = gaussian() * 0.02, gz = gaussian() * 0.02;
                const double px = x + static_cast<double>(randomFloat()), py = y + static_cast<double>(randomFloat()) * top, pz = z + static_cast<double>(randomFloat());
                particles_.spawnNamed("happy_villager", px, py, pz, gx, gy, gz);
            }
            break;
        }
        case 2013: {  // ParticleUtils.spawnSmashAttackParticles: the mace smash attack's dust pillar and ring
            // TerrainParticle.DustPillarProvider uses TerrainParticle.createTerrainParticle, which refuses air, moving_piston and blocks
            // whose state has shouldSpawnTerrainParticles false (barrier, structure_void: block_behaviours has no flag for it yet).
            const Block state = renderer_.level().block(x, y, z);
            if (registry_ == nullptr || registry_->isAir(state)) break;
            const std::string& name = registry_->type(state).name;
            if (name == "moving_piston" || name == "barrier" || name == "structure_void") break;
            const StateRender& render = models_.render(state);
            const int layer = static_cast<int>(render.particleLayer);
            if (layer < 0) break;
            std::uint32_t tint = 0xFFFFFF;
            if (name != "grass_block") {  // (a grass block's tint source returns -1: its bits are dirt, untinted)
                int biome = -1;
                if (const Chunk* chunk = renderer_.level().chunk({chunkOf(x), chunkOf(z)}); chunk != nullptr && chunk->biomes) {
                    biome = chunk->biomes->at(x & 15, y, z & 15);
                }
                tint = models_.tintColorForBiome(render, biome, x, z);
            }
            const SmashAttackBurst burst = smashAttackBurst(x, y, z, data);
            // Each addParticle goes through ClientLevel.addParticle to the DUST_PILLAR provider: the game's own random draws are the
            // position's x/z Gaussians, the three speed Gaussians, the provider's three speed Gaussians (x/30, y + vertical/2, z/30),
            // then nextInt(20) for the lifetime inside spawnDustPillar.
            auto pillar = [&](const MeleeParticleSpawn& at) {
                const double gx = gaussian(), gy = gaussian(), gz = gaussian();
                particles_.spawnDustPillar(at.x, at.y, at.z, at.vy, gx, gy, gz, layer, tint);
            };
            for (int i = 0; i < burst.pillarCount; ++i) {
                const double gx = gaussian(), gz = gaussian();
                const double vx = gaussian(), vy = gaussian(), vz = gaussian();
                pillar(smashAttackPillar(burst, gx, gz, vx, vy, vz));
            }
            for (int i = 0; i < burst.ringCount; ++i) {
                const double gx = gaussian(), gz = gaussian();
                const double vx = gaussian(), vy = gaussian(), vz = gaussian();
                pillar(smashAttackRing(burst, i, gx, gz, vx, vy, vz));
            }
            break;
        }
        default: break;
    }
}

}  // namespace falcon
