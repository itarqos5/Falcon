#include "falcon/game/game_session.hpp"

#include "falcon/world/loot.hpp"
#include "falcon/render/hand_renderer.hpp"
#include "falcon/render/sprite_renderer.hpp"

#include <cmath>
#include <memory>
#include <string>
#include <string_view>

// BrushItem and BrushableBlockEntity: holding use with a brush on suspicious sand or gravel wears it away a stroke every ten ticks.
// The tenth stroke turns it into the plain block and drops what was buried there.

namespace falcon {

bool GameSession::brushable() const {
    if (!target_) return false;
    const std::string& name = registry_->type(registry_->state(renderer_.level().block(target_->x, target_->y, target_->z)).block).name;
    return name == "suspicious_sand" || name == "suspicious_gravel";
}

// The table a structure puts on its suspicious blocks (the processors of the ocean ruins and trail ruins, DesertPyramidPiece,
// DesertWellFeature). Falcon's chunks do not keep it, so it is told by where the block lies: under water it is an ocean ruin's; sand with
// a pyramid's blocks about it is the desert pyramid's and otherwise a well's; gravel on land is a trail ruin's, now and then a rare one.
std::string GameSession::archaeologyTable(const std::array<int, 3>& at, bool sand) {
    constexpr int kSides[6][3] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, 0, 1}, {0, 0, -1}, {0, -1, 0}};
    for (const auto& side : kSides) {
        const Block next = renderer_.level().block(at[0] + side[0], at[1] + side[1], at[2] + side[2]);
        if (registry_->state(next).has(kStateWater)) return sand ? "archaeology/ocean_ruin_warm" : "archaeology/ocean_ruin_cold";
    }
    if (!sand) return randomFloat() < 0.1f ? "archaeology/trail_ruins_rare" : "archaeology/trail_ruins_common";
    for (int dy = -2; dy <= 3; ++dy) {
        for (int dz = -4; dz <= 4; ++dz) {
            for (int dx = -4; dx <= 4; ++dx) {
                const std::string& name = registry_->type(renderer_.level().block(at[0] + dx, at[1] + dy, at[2] + dz)).name;
                if (name == "chiseled_sandstone" || name == "orange_terracotta" || name == "tnt") return "archaeology/desert_pyramid";
            }
        }
    }
    return "archaeology/desert_well";
}

void GameSession::tickBrush(ItemStack& brush) {
    // BrushItem.onUseTick: a block that is not suspicious gets no stroke and is not changed; it only gets the dust and the brush's own sound.
    const bool suspicious = brushable();
    if (!target_ || useTicksLeft_ <= 1) {
        stopUsingItem();
        return;
    }
    --useTicksLeft_;
    if ((useDuration_ - useTicksLeft_) % 10 != 5 || remote_) return;
    const std::array<int, 3> at = {target_->x, target_->y, target_->z};
    const Block block = renderer_.level().block(at[0], at[1], at[2]);
    const bool sand = registry_->type(registry_->state(block).block).name == "suspicious_sand";
    const std::array<double, 3> where = {at[0] + 0.5, at[1] + 0.5, at[2] + 0.5};
    // BrushItem.spawnDustParticles, on the backswing: 7 to 11 bits of the block's picture fly off the face the brush hit, along it (DustParticlesDelta
    // from the view direction and the face), three times the way the brush goes and the arm that brushes decides which way: the arm is the main one, or
    // the other when the brush is in the off hand.
    const auto dust = [&]() {
        const std::array<double, 3> eye = player_.eye(), look = player_.lookVector();
        const double reach = target_->distance;
        const double hx = eye[0] + look[0] * reach, hy = eye[1] + look[1] * reach, hz = eye[2] + look[2] * reach;
        const double flip = services_.options.mainHandRight != usedOffhand_ ? 1.0 : -1.0;  // (BrushItem: the brushing arm's flip)
        const int face = target_->face;
        double xd = 0.1, zd = 1.0;  // EAST
        if (face == kUp || face == kDown) {
            xd = look[2];
            zd = -look[0];
        } else if (face == kNorth) {
            xd = 1.0;
            zd = -0.1;
        } else if (face == kSouth) {
            xd = -1.0;
            zd = 0.1;
        } else if (face == kWest) {
            xd = -0.1;
            zd = -1.0;
        }
        const int layer = static_cast<int>(models_.render(block).particleLayer);
        const int count = 7 + randomInt(5);  // (level.getRandom().nextInt(7, 12))
        for (int i = 0; i < count; ++i) {
            // (the hit point is a hair off a west or north face, as the game nudges it)
            const double px = hx - (face == kWest ? 1.0e-6 : 0.0), pz = hz - (face == kNorth ? 1.0e-6 : 0.0);
            particles_.spawnTerrainBit(px, hy, pz, xd * flip * 3.0 * static_cast<double>(randomFloat()), 0.0, zd * flip * 3.0 * static_cast<double>(randomFloat()), layer, 0xFFFFFFu);
        }
    };
    if (!suspicious) {
        // BrushItem.onUseTick: the dust flies off a block that is not air (its shouldSpawnTerrainParticles), with the brush's own sound.
        if (!registry_->isAir(block)) dust();
        playWorldSound("item.brush.brushing.generic", SoundSource::Blocks, 1.0f, 1.0f, &where);
        return;
    }
    if (brushAt_ != at) brushStrokes_ = 0;  // (strokes on another block start the count again)
    // BrushableBlockEntity.brush -> unpackLootTable: the first stroke rolls the block's loot once, and keeps its one item on the block (a table with more
    // than one item gives the first, as the game does).
    BlockStorage& brushed = storages_.ensure(at, StorageKind::Brushable, 1);
    if (!brushed.brushRolled) {
        brushed.brushRolled = true;
        brushed.brushFace = target_->face;
        if (loot_) {
            // (what a structure put on it; one from before that was kept, or a well's, is told by its surroundings)
            const std::vector<ItemStack> rolled = loot_->roll(brushed.lootTable.empty() ? archaeologyTable(at, sand) : brushed.lootTable, rng_);
            if (!rolled.empty()) brushed.items.item(0) = rolled.front();
        }
    }
    brushAt_ = at;
    ++brushStrokes_;
    dust();
    playWorldSound(sand ? "item.brush.brushing.sand" : "item.brush.brushing.gravel", SoundSource::Blocks, 1.0f, 1.0f, &where);
    if (brushStrokes_ < 10) {
        const int dusted = brushStrokes_ < 3 ? 1 : brushStrokes_ < 6 ? 2 : 3;
        setBlock(at[0], at[1], at[2], registry_->with(block, "dusted", std::to_string(dusted)));
        return;
    }
    brushStrokes_ = 0;
    playWorldSound(sand ? "item.brush.brushing.sand.complete" : "item.brush.brushing.gravel.complete", SoundSource::Blocks, 1.0f, 1.0f, &where);
    levelEventParticles(3008, at[0], at[1], at[2], static_cast<int>(block));  // the suspicious block's own bits fly off as it turns into plain sand or gravel
    setBlock(at[0], at[1], at[2], registry_->parse(sand ? "sand" : "gravel").value_or(Block::Air));
    // BrushableBlockEntity.brushingCompleted -> dropContent: the item the strokes turned up drops, and nothing else is rolled now.
    if (std::unique_ptr<BlockStorage> brushed = storages_.take(at); brushed && !brushed->items.item(0).isEmpty()) {
        itemEntities_.spawn(brushed->items.item(0), where[0], at[1] + 1.0, where[2], 0.0, 0.1, 0.0, 10, randomFloat() * 6.2831855f);
    }
    if (!creative() && !wearSkipped(brush) && brush.isDamageable() && ++brush.damage >= brush.maxDamage()) {
        breakItem(brush.type());
        brush = ItemStack();
        stopUsingItem();
    }
}

// BrushableBlockRenderer: the item a brushed block holds comes out of the face the first stroke hit, moved along that face as the block is dusted and turned a
// little, at half size. It is a flat picture here (the game's item model in 3D); the light is that of the cell it comes out into.
void GameSession::renderBrushedItems(const std::array<double, 3>& camPos) {
    if (remote_ || storages_.size() == 0) return;
    const Matrix4f viewProj = renderer_.viewProjection();
    const std::array<float, 3> fogColor = renderer_.fogColor();
    const std::array<float, 2> fogRange = renderer_.fogRange(static_cast<float>(renderDistance()) * 16.0f);
    SpriteRenderer& sprites = renderer_.sprites();
    // BlockHit::face: +X, -X, +Y, -Y, +Z, -Z (the game's EAST, WEST, UP, DOWN, SOUTH, NORTH).
    constexpr int kNormals[6][3] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
    constexpr double kPiD = 3.14159265358979323846;
    for (const auto& [pos, storage] : storages_.all()) {
        if (storage->kind != StorageKind::Brushable || storage->brushFace < 0 || storage->items.item(0).isEmpty()) continue;
        if (!renderer_.isChunkVisible(chunkOf(pos[0]), chunkOf(pos[2]))) continue;
        const Block block = renderer_.level().block(pos[0], pos[1], pos[2]);
        const std::string_view dustedText = registry_->get(block, "dusted");
        const int dusted = dustedText.empty() ? 0 : dustedText[0] - '0';
        if (dusted <= 0) continue;  // (BrushableBlockRenderer.submit: nothing until the block has been brushed)
        const int face = storage->brushFace;
        // BrushableBlockRenderer.translations: base (0.5, 0, 0.5), moved along the hit face by the dusting, 0.75 of a block over ten dustings.
        const double t = static_cast<double>(dusted) / 10.0 * 0.75;
        double offset[3] = {0.5, 0.0, 0.5};
        switch (face) {
            case 0: offset[0] = 0.73 + t; break;   // EAST
            case 1: offset[0] = 0.25 - t; break;   // WEST
            case 2: offset[1] = 0.25 + t; break;   // UP
            case 3: offset[1] = -0.23 - t; break;  // DOWN
            case 4: offset[2] = 0.73 + t; break;   // SOUTH
            case 5: offset[2] = 0.25 - t; break;   // NORTH
            default: break;
        }
        // The pose: translate (0, 0.5, 0), then the offset, rotate 75 degrees about Y, then 11 degrees (90 more on an east or west face), then half size.
        const double turnInner = (face == 0 || face == 1 ? 90.0 : 0.0) + 11.0;
        const double a1 = turnInner * kPiD / 180.0, a2 = 75.0 * kPiD / 180.0;
        const auto place = [&](double px, double py) {
            double x = px * 0.5, z = 0.0, y = py * 0.5;
            double nx = x * std::cos(a1) + z * std::sin(a1), nz = -x * std::sin(a1) + z * std::cos(a1);
            x = nx;
            z = nz;
            nx = x * std::cos(a2) + z * std::sin(a2);
            nz = -x * std::sin(a2) + z * std::cos(a2);
            return std::array<float, 3>{static_cast<float>(pos[0] + nx + offset[0] - camPos[0]), static_cast<float>(pos[1] + y + 0.5 + offset[1] - camPos[1]),
                                        static_cast<float>(pos[2] + nz + offset[2] - camPos[2])};
        };
        const std::array<float, 3> p0 = place(-0.5, 0.5), p1 = place(0.5, 0.5), p2 = place(0.5, -0.5), p3 = place(-0.5, -0.5);
        // The light of the cell the item comes out into.
        int skyLight = 15, blockLight = 0;
        renderer_.lightAtWithCarried(pos[0] + kNormals[face][0], pos[1] + kNormals[face][1], pos[2] + kNormals[face][2], skyLight, blockLight);
        const std::array<float, 3> tint = entityLightColor(skyLight, blockLight, static_cast<float>(services_.options.gamma));
        const ItemStack& item = storage->items.item(0);
        const int key = static_cast<int>(item.item);
        auto found = frameIcons_.find(key);
        if (found == frameIcons_.end()) {
            const Image picture = itemIcons_.renderInWorld(item, 32);
            found = frameIcons_.emplace(key, picture.empty() ? nullptr : std::make_unique<Texture2D>(picture, FilterMode::Nearest)).first;
        }
        if (found->second == nullptr) continue;
        sprites.begin(viewProj, fogColor, fogRange, *found->second, nullptr, renderer_.lightmapTexture(), /*fullbright=*/true);
        sprites.quad(p0, p1, p2, p3, 0.0f, 0.0f, 1.0f, 1.0f, tint, 1.0f);
        sprites.end(false, SpriteBlend::Alpha);
    }
}

// ShelfRenderer, simplified: each place with an item shows it flat on the front of the shelf, one to each third of the face, centred on the row. The
// game's own item positions (its alignment to the bottom, its tilt) are not matched.
void GameSession::renderShelfItems(const std::array<double, 3>& camPos) {
    if (remote_ || storages_.size() == 0) return;
    const Matrix4f viewProj = renderer_.viewProjection();
    const std::array<float, 3> fogColor = renderer_.fogColor();
    const std::array<float, 2> fogRange = renderer_.fogRange(static_cast<float>(renderDistance()) * 16.0f);
    SpriteRenderer& sprites = renderer_.sprites();
    constexpr double kHalf = 0.15;
    for (const auto& [pos, storage] : storages_.all()) {
        if (storage->kind != StorageKind::Shelf) continue;
        if (!renderer_.isChunkVisible(chunkOf(pos[0]), chunkOf(pos[2]))) continue;
        const double dx = pos[0] + 0.5 - camPos[0], dy = pos[1] + 0.5 - camPos[1], dz = pos[2] + 0.5 - camPos[2];
        if (dx * dx + dy * dy + dz * dz > 64.0 * 64.0) continue;  // (BlockEntityRenderer.getViewDistance)
        const Block shelf = renderer_.level().block(pos[0], pos[1], pos[2]);
        if (!registry_->type(shelf).name.ends_with("_shelf")) continue;  // (the wooden shelves: oak_shelf and the rest)
        const std::string_view facing = registry_->get(shelf, "facing");
        // The front: the plane the items lie in (a fixed z for a north or south front, a fixed x for an east or west one), and the cell outside it.
        const bool northOrSouth = facing == "north" || facing == "south";
        const double zPlane = facing == "north" ? pos[2] - 0.01 : pos[2] + 1.01;
        const double xPlane = facing == "west" ? pos[0] - 0.01 : pos[0] + 1.01;
        int outX = 0, outZ = 0;
        if (facing == "north") outZ = -1;
        else if (facing == "south") outZ = 1;
        else if (facing == "west") outX = -1;
        else outX = 1;
        int sky = 15, blockLight = 0;
        renderer_.lightAtWithCarried(pos[0] + outX, pos[1], pos[2] + outZ, sky, blockLight);
        const std::array<float, 3> tint = entityLightColor(sky, blockLight, static_cast<float>(services_.options.gamma));
        for (int slot = 0; slot < 3; ++slot) {
            const ItemStack& item = storage->items.item(slot);
            if (item.isEmpty()) continue;
            // Across the front, from the left as it is looked at: the middle of the third this place is.
            const double across = (slot + 0.5) / 3.0;
            const double cy = pos[1] + 0.5;
            std::array<double, 3> centre{};
            if (northOrSouth) centre = {pos[0] + (facing == "north" ? 1.0 - across : across), cy, zPlane};
            else centre = {xPlane, cy, pos[2] + (facing == "west" ? across : 1.0 - across)};
            const auto corner = [&](double u, double v) {
                std::array<float, 3> p{};
                if (northOrSouth) p = {static_cast<float>(centre[0] + u - camPos[0]), static_cast<float>(centre[1] + v - camPos[1]), static_cast<float>(centre[2] - camPos[2])};
                else p = {static_cast<float>(centre[0] - camPos[0]), static_cast<float>(centre[1] + v - camPos[1]), static_cast<float>(centre[2] + u - camPos[2])};
                return p;
            };
            const std::array<float, 3> p0 = corner(-kHalf, kHalf), p1 = corner(kHalf, kHalf), p2 = corner(kHalf, -kHalf), p3 = corner(-kHalf, -kHalf);
            const int key = static_cast<int>(item.item);
            auto found = frameIcons_.find(key);
            if (found == frameIcons_.end()) {
                const Image picture = itemIcons_.renderInWorld(item, 32);
                found = frameIcons_.emplace(key, picture.empty() ? nullptr : std::make_unique<Texture2D>(picture, FilterMode::Nearest)).first;
            }
            if (found->second == nullptr) continue;
            sprites.begin(viewProj, fogColor, fogRange, *found->second, nullptr, renderer_.lightmapTexture(), /*fullbright=*/true);
            sprites.quad(p0, p1, p2, p3, 0.0f, 0.0f, 1.0f, 1.0f, tint, 1.0f);
            sprites.end(false, SpriteBlend::Alpha);
        }
    }
}

}  // namespace falcon
