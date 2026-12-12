#include "falcon/world/structures.hpp"

#include <algorithm>
#include <cmath>

// The stronghold: a stone-brick fortress cut into the stone under the world's surface, on one of the game's rings (structures.cpp).
//
// This is NOT a port of the game's layout. A village or an end city is assembled from files in the game's jar (template pools, or the
// `structure/end_city/*.nbt` templates); the stronghold has no file at all: 26.3 builds it in code (StrongholdPieces: the spiral
// staircase, the corridors, the crossings, the prison hall, the library, the portal room), with the room sizes, the connection rules
// and the order of the dice in its bytecode, which was not at hand here (the game's jar is not installed on the machine this was
// written on, so `javap` could not be run). So: the rooms below are the game's own set of rooms, their materials are the game's
// (stone bricks with the moss and the cracks the game's block_age processor mixes in, iron bars, bookshelves, cobwebs), and the
// end portal room holds the game's twelve end portal frames in the ring the game's own activation rule wants, so a player can fill
// them with eyes of ender and the portal opens (GameSession::tryActivateEndPortal). What is this client's own: where each room sits,
// how the corridors join them, and the exact sizes. It is an approximation of the game's stronghold, labelled as one, and it should be
// replaced by a port of StrongholdPieces when the bytecode can be read.
//
// The dice are all drawn before anything is written, and a room's blocks are only written when it reaches into the chunk being
// drawn (Placer::touches): a stronghold is sixty blocks across and every one of the chunks it covers draws it again, so a chunk that
// holds only a corridor must lay out the same stronghold without paying for the rooms it does not hold.

namespace falcon {
namespace {

std::uint64_t mix64(std::uint64_t z) {
    z += 0x9E3779B97F4A7C15ULL;
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    return z ^ (z >> 31);
}

Block named(const BlockRegistry& registry, const char* name) { return registry.parse(name).value_or(Block::Air); }

}  // namespace

void Structures::stronghold(Placer& at) const {
    const Block bricks = named(registry_, "stone_bricks");
    if (registry_.isAir(bricks)) return;
    const Block cracked = named(registry_, "cracked_stone_bricks");
    const Block mossy = named(registry_, "mossy_stone_bricks");
    const Block stairs[4] = {registry_.parse("stone_brick_stairs[facing=north]").value_or(bricks),
                             registry_.parse("stone_brick_stairs[facing=east]").value_or(bricks),
                             registry_.parse("stone_brick_stairs[facing=south]").value_or(bricks),
                             registry_.parse("stone_brick_stairs[facing=west]").value_or(bricks)};
    const Block barsX = registry_.parse("iron_bars[east=true,west=true]").value_or(Block::Air);
    const Block barsZ = registry_.parse("iron_bars[north=true,south=true]").value_or(Block::Air);
    const Block torchN = registry_.parse("wall_torch[facing=north]").value_or(Block::Air);
    const Block torchS = registry_.parse("wall_torch[facing=south]").value_or(Block::Air);
    const Block torchE = registry_.parse("wall_torch[facing=east]").value_or(Block::Air);
    const Block torchW = registry_.parse("wall_torch[facing=west]").value_or(Block::Air);
    const Block bookshelf = named(registry_, "bookshelf");
    const Block planks = named(registry_, "oak_planks");
    const Block web = named(registry_, "cobweb");
    const Block spawner = named(registry_, "spawner");
    const Block chest = named(registry_, "chest");
    const Block lava = named(registry_, "lava");
    const Block water = named(registry_, "water");
    const Block frameNorth = registry_.parse("end_portal_frame[eye=false,facing=north]").value_or(Block::Air);
    const Block frameSouth = registry_.parse("end_portal_frame[eye=false,facing=south]").value_or(Block::Air);
    const Block frameEast = registry_.parse("end_portal_frame[eye=false,facing=east]").value_or(Block::Air);
    const Block frameWest = registry_.parse("end_portal_frame[eye=false,facing=west]").value_or(Block::Air);

    // The stone of the stronghold: the game's stone bricks with the moss and the cracks its block_age processor mixes in. Rolled from
    // the block's own place, not from the dice, so a block is the same block in every chunk that draws it.
    const auto stone = [&](int lx, int ly, int lz) {
        const std::uint64_t h = mix64(static_cast<std::uint64_t>(seed_) ^
                                      (static_cast<std::uint64_t>(static_cast<std::uint32_t>(at.ox + lx)) * 0x9E3779B97F4A7C15ULL) ^
                                      (static_cast<std::uint64_t>(static_cast<std::uint32_t>(at.oy + ly)) * 0xC2B2AE3D27D4EB4FULL) ^
                                      (static_cast<std::uint64_t>(static_cast<std::uint32_t>(at.oz + lz)) * 0x165667B19E3779F9ULL));
        const std::uint32_t r = static_cast<std::uint32_t>(h % 100);
        return r < 8 ? mossy : r < 24 ? cracked : bricks;
    };

    // ---- the dice of the plan, drawn before anything is written ------------------------------------------------------------
    std::uint64_t rng = at.rng;
    const auto roll = [&rng](int bound) {
        rng ^= rng << 13;
        rng ^= rng >> 7;
        rng ^= rng << 17;
        return bound > 0 ? static_cast<int>((rng >> 33) % static_cast<std::uint64_t>(bound)) : 0;
    };
    const int westRoom = roll(3);   // 0 a prison hall, 1 a fountain room, 2 a bare hall
    const int eastRoom = roll(3);   // 0 a bare hall, 1 a library, 2 a hall with chests
    const int northTurn = roll(2);  // (the corridor to the portal room turns left or right before the stair down)
    const bool flooded = roll(4) == 0;

    const int main = at.oy;       // the level of the whole stronghold; its floor is one block under that
    const int lower = at.oy - 4;  // the level of the portal room's corridor (four steps down)

    // ---- the shapes --------------------------------------------------------------------------------------------------------
    // A corridor three wide and three high: floor at y-1, open at y..y+2, ceiling at y+3, walls two blocks out.
    const auto corridorZ = [&](int xc, int y, int za, int zb) {
        const int z0 = std::min(za, zb), z1 = std::max(za, zb);
        if (!at.touches(xc - 2, z0 - 1, xc + 2, z1 + 1)) return;
        at.hollow(xc - 1, y, z0, xc + 1, y + 2, z1);
        for (int z = z0; z <= z1; ++z) {
            for (int x = xc - 2; x <= xc + 2; ++x) {
                at.put(x, y - 1, z, stone(x, y - 1, z));
                at.put(x, y + 3, z, stone(x, y + 3, z));
                if (x == xc - 2 || x == xc + 2) {
                    for (int yy = y; yy <= y + 2; ++yy) at.put(x, yy, z, stone(x, yy, z));
                }
            }
            if ((z - z0) % 7 == 3 && !registry_.isAir(torchW)) at.put(xc - 1, y + 1, z, torchW);
        }
    };
    const auto corridorX = [&](int zc, int y, int xa, int xb) {
        const int x0 = std::min(xa, xb), x1 = std::max(xa, xb);
        if (!at.touches(x0 - 1, zc - 2, x1 + 1, zc + 2)) return;
        at.hollow(x0, y, zc - 1, x1, y + 2, zc + 1);
        for (int x = x0; x <= x1; ++x) {
            for (int z = zc - 2; z <= zc + 2; ++z) {
                at.put(x, y - 1, z, stone(x, y - 1, z));
                at.put(x, y + 3, z, stone(x, y + 3, z));
                if (z == zc - 2 || z == zc + 2) {
                    for (int yy = y; yy <= y + 2; ++yy) at.put(x, yy, z, stone(x, yy, z));
                }
            }
            if ((x - x0) % 7 == 3 && !registry_.isAir(torchN)) at.put(x, y + 1, zc - 1, torchN);
        }
    };
    // A room: floor at y-1, walls from y to y+height-1, ceiling at y+height, the inside taken away.
    const auto room = [&](int xc, int zc, int halfX, int halfZ, int y, int height) {
        if (!at.touches(xc - halfX - 1, zc - halfZ - 1, xc + halfX + 1, zc + halfZ + 1)) return;
        at.hollow(xc - halfX, y, zc - halfZ, xc + halfX, y + height - 1, zc + halfZ);
        for (int z = zc - halfZ - 1; z <= zc + halfZ + 1; ++z) {
            for (int x = xc - halfX - 1; x <= xc + halfX + 1; ++x) {
                const bool wall = std::abs(x - xc) == halfX + 1 || std::abs(z - zc) == halfZ + 1;
                at.put(x, y - 1, z, stone(x, y - 1, z));
                at.put(x, y + height, z, stone(x, y + height, z));
                if (!wall) continue;
                for (int yy = y; yy <= y + height - 1; ++yy) at.put(x, yy, z, stone(x, yy, z));
            }
        }
    };
    // A doorway one block wide and two high through a wall that runs along x (so the way through is along z).
    const auto doorwayX = [&](int x, int zc, int y) {
        for (int dz = -1; dz <= 1; ++dz) {
            at.clear(x, y, zc + dz);
            at.clear(x, y + 1, zc + dz);
        }
    };

    // ---- 1. the spiral staircase, from the stronghold up to the surface -----------------------------------------------------
    // A 5 by 5 shaft of stone bricks with a 3 by 3 inside and one stone brick stair a block up round the inside, eight blocks to a
    // turn. It comes out through the ground, as the game's entrance does.
    const int surface = at.groundAt(0, 0) + 1;
    const int top = std::min(surface, kMaxY - 2);
    if (at.touches(-3, -3, 3, 3)) {
        for (int y = main; y <= top; ++y) {
            for (int z = -2; z <= 2; ++z) {
                for (int x = -2; x <= 2; ++x) {
                    const bool wall = std::abs(x) == 2 || std::abs(z) == 2;
                    if (!wall) {
                        at.clear(x, y, z);
                        continue;
                    }
                    at.put(x, y, z, std::abs(x) == 2 && std::abs(z) == 2 ? bricks : stone(x, y, z));
                }
            }
        }
        // The stair: the eight cells of the 3 by 3 inside clockwise from the north-west corner, with the way each one climbs.
        const std::array<std::array<int, 3>, 8> cell{{{-1, -1, 1}, {0, -1, 1}, {1, -1, 2}, {1, 0, 2}, {1, 1, 3}, {0, 1, 3}, {-1, 1, 0}, {-1, 0, 0}}};
        for (int y = main; y <= top - 1; ++y) {
            const auto& c = cell[static_cast<std::size_t>((y - main) % 8)];
            at.put(c[0], y, c[1], stairs[static_cast<std::size_t>(c[2])]);
        }
        // The mouth at the top: the ground opened, with a rim of stone bricks.
        for (int z = -3; z <= 3; ++z) {
            for (int x = -3; x <= 3; ++x) {
                if (std::abs(x) == 3 || std::abs(z) == 3) at.put(x, top, z, bricks);
                else at.clear(x, top, z);
            }
        }
    }

    // ---- 2. the corridors of the main level --------------------------------------------------------------------------------
    corridorZ(0, main, -4, -14);    // out of the stair, north into the crossing
    room(0, -18, 3, 4, main, 4);    // the crossing: a room the corridors run through
    corridorZ(0, main, -23, -37);   // the long corridor north
    corridorX(-18, main, 4, 21);    // east to the east room
    corridorX(-18, main, -21, -4);  // west to the west room

    // ---- 3. the east room ------------------------------------------------------------------------------------------------
    room(27, -18, 4, 4, main, 5);
    doorwayX(22, -18, main);
    if (at.touches(21, -23, 33, -13)) {
        for (int z = -22; z <= -14; ++z) {
            for (int x = 22; x <= 32; ++x) {
                at.put(x, main - 1, z, planks);
                const bool wall = std::abs(x - 27) == 4 || std::abs(z + 18) == 4;
                if (!wall) continue;
                if (eastRoom == 1) {  // the library: bookshelves four high round the walls
                    at.put(x, main, z, bookshelf);
                    at.put(x, main + 1, z, bookshelf);
                    at.put(x, main + 2, z, bookshelf);
                    at.put(x, main + 3, z, bookshelf);
                }
            }
        }
        if (eastRoom == 1) {
            for (const auto& [x, z] : {std::pair{23, -14}, std::pair{31, -14}, std::pair{23, -22}, std::pair{31, -22}}) {
                if (!registry_.isAir(web)) at.put(x, main + 3, z, web);
            }
            if (!registry_.isAir(chest)) at.put(29, main, -20, chest);  // (empty: the game's loot tables are not read)
        }
        if (eastRoom == 2 && !registry_.isAir(chest)) {
            for (const auto& [x, z] : {std::pair{24, -21}, std::pair{30, -21}, std::pair{24, -15}, std::pair{30, -15}}) at.put(x, main, z, chest);
        }
        if (!registry_.isAir(torchS)) at.put(27, main + 2, -14, torchS);
    }

    // ---- 4. the west room ------------------------------------------------------------------------------------------------
    room(-27, -18, 4, 4, main, 5);
    doorwayX(-22, -18, main);
    if (at.touches(-33, -23, -21, -13)) {
        for (int z = -22; z <= -14; ++z) {
            for (int x = -32; x <= -22; ++x) at.put(x, main - 1, z, stone(x, main - 1, z));
        }
        if (westRoom == 0) {
            // The prison hall: three cells along the far wall, their fronts of iron bars.
            for (int z = -21; z <= -15; z += 3) {
                at.hollow(-31, main, z - 1, -29, main + 2, z + 1);
                for (int dz = -1; dz <= 1; dz += 2) {
                    if (!registry_.isAir(barsZ)) {
                        at.put(-28, main, z + dz, barsZ);
                        at.put(-28, main + 1, z + dz, barsZ);
                    }
                }
                if (!registry_.isAir(barsX)) {
                    at.put(-28, main, z, barsX);
                    at.put(-28, main + 1, z, barsX);
                }
            }
        } else if (westRoom == 1) {
            // The fountain: a pool of water in the middle of the floor, a rim of stone bricks round it.
            for (int z = -21; z <= -15; ++z) {
                for (int x = -31; x <= -23; ++x) {
                    const int dx = std::abs(x + 27), dz = std::abs(z + 18);
                    if (dx <= 2 && dz <= 2) at.put(x, main - 1, z, water);
                    else if (dx == 3 && dz <= 3) at.put(x, main - 1, z, bricks);
                    else if (dz == 3 && dx <= 3) at.put(x, main - 1, z, bricks);
                }
            }
        }
        if (!registry_.isAir(torchE)) at.put(-22, main + 2, -22, torchE);
        if (!registry_.isAir(chest)) at.put(-31, main, -22, chest);
    }

    // ---- 5. the turn and the stair down to the portal room's level -------------------------------------------------------
    const int turnX = northTurn == 0 ? -4 : 4;
    const int portalX = turnX;         // (the portal room is straight on, past the turn)
    corridorX(-37, main, 0, turnX);    // out of the north corridor, left or right
    corridorZ(turnX, main, -38, -41);  // then north again
    // Four steps of stone brick stairs, from the main level down to the portal corridor's level: the tread blocks are the floors
    // the player stands on, one block down each, as the game's stairs are made (a stair block, with the next one a step lower).
    constexpr int kStairZ = -41;
    if (at.touches(turnX - 2, kStairZ - 6, turnX + 2, kStairZ + 1)) {
        at.hollow(turnX - 1, lower, kStairZ - 5, turnX + 1, main + 2, kStairZ);
        for (int i = 1; i <= 4; ++i) {
            const int y = main - 1 - i;  // (the last tread is the portal corridor's own floor)
            const int z = kStairZ - i;
            for (int x = turnX - 1; x <= turnX + 1; ++x) {
                at.put(x, y - 1, z, stone(x, y - 1, z));
                at.put(x, y, z, stairs[2]);  // (facing south: it climbs back up the way the player came)
            }
        }
    }
    corridorZ(turnX, lower, -49, -46);  // the corridor at the lower level, into the portal room's doorway

    // ---- 6. the end portal room ------------------------------------------------------------------------------------------
    // A 13 by 13 chamber at the far (north) end, its floor at `lower - 1`, with the portal set into the far wall: the game's twelve
    // end portal frames in the ring round the 3 by 3 square that becomes the portal, each one facing into it, none of them with an
    // eye in yet. GameSession::tryActivateEndPortal wants exactly this ring (frames at cx+-2, cz-1..cz+1 and cx-1..cx+1, cz+-2) with
    // the 3 by 3 between them open, so a player who fills all twelve with eyes of ender opens the way to the End.
    constexpr int kPortalZ = -57;  // (where the portal is, and the middle of the frame ring)
    room(portalX, kPortalZ + 3, 6, 6, lower, 7);
    doorwayX(portalX, kPortalZ + 10, lower);
    if (at.touches(portalX - 7, kPortalZ - 6, portalX + 7, kPortalZ + 10)) {
        for (int i = -1; i <= 1; ++i) {
            at.put(portalX + 2, lower, kPortalZ + i, frameWest);
            at.put(portalX - 2, lower, kPortalZ + i, frameEast);
            at.put(portalX + i, lower, kPortalZ + 2, frameNorth);
            at.put(portalX + i, lower, kPortalZ - 2, frameSouth);
        }
        for (int i = -1; i <= 1; ++i) {
            for (int j = -1; j <= 1; ++j) at.clear(portalX + i, lower, kPortalZ + j);
        }
        // The step up to the frames (they stand a block above the room's floor, as the game's do).
        for (int x = portalX - 2; x <= portalX + 2; ++x) {
            at.put(x, lower - 1, kPortalZ + 3, std::abs(x - portalX) <= 1 ? stairs[0] : bricks);
        }
        // The two pools of lava beside the way in.
        if (!registry_.isAir(lava)) {
            for (int side = -1; side <= 1; side += 2) {
                for (int z = kPortalZ + 7; z <= kPortalZ + 9; ++z) {
                    at.put(portalX + side * 4, lower - 1, z, lava);
                    at.put(portalX + side * 3, lower - 1, z, lava);
                }
            }
        }
        // The silverfish spawner in the niche over the way in, and torches.
        if (!registry_.isAir(spawner)) at.put(portalX, lower + 4, kPortalZ + 8, spawner);
        if (!registry_.isAir(torchS)) {
            at.put(portalX - 5, lower + 2, kPortalZ + 1, torchS);
            at.put(portalX + 5, lower + 2, kPortalZ + 1, torchS);
        }
    }

    // ---- 7. a stretch of water in the north corridor, sometimes ----------------------------------------------------------
    if (flooded && !registry_.isAir(water) && at.touches(-2, -32, 2, -24)) {
        for (int z = -31; z <= -25; ++z) {
            for (int x = -1; x <= 1; ++x) at.put(x, main - 1, z, water);
        }
    }
}

}  // namespace falcon
