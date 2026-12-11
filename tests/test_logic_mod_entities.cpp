// The mod entities (world/mod_entity.hpp): the boxes of a mod's own model cut out of its picture, the physics of an entity the world moves (the fall,
// the drag, the blocks in the way, the water it stands in), its lifetime, what the mod hears of it (its step, the blows it takes, its death), and the
// shape a save keeps it in — through the list's own saved()/loadSaved() and through a save file on disk.
#include "test_logic.hpp"

#include "falcon/world/block_registry.hpp"
#include "falcon/world/chunk.hpp"
#include "falcon/world/mod_entity.hpp"
#include "falcon/world/world_save.hpp"

#include <array>
#include <cmath>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace {

using namespace falcon;

// Chunks -2..2 of stone below y = 0: the ground is the blocks at y = -1, and an entity at y = 0 stands on it (the same world test_logic_mob.cpp
// walks its mobs over).
Level flatWorld(Block stone) {
    Level level;
    for (int cz = -2; cz <= 2; ++cz) {
        for (int cx = -2; cx <= 2; ++cx) {
            auto chunk = std::make_shared<Chunk>();
            for (int s = 0; s < 4; ++s) chunk->sections[static_cast<std::size_t>(s)] = uniformSection(stone);  // y -64 to -1
            level.putChunk({cx, cz}, chunk);
        }
    }
    return level;
}

bool near(double a, double b, double tolerance = 1.0e-3) { return std::abs(a - b) <= tolerance; }

// Chunks -2..2 that are there but empty: a real floor that is not there — the cells are air, and a chunk that is not loaded is *not* air to the
// collider sweep (it is a solid cube, so that nobody falls through the world while it is arriving; player_internal.hpp's forEachCollider).
Level airWorld() {
    Level level;
    for (int cz = -2; cz <= 2; ++cz) {
        for (int cx = -2; cx <= 2; ++cx) level.putChunk({cx, cz}, std::make_shared<Chunk>());  // (a missing section reads as air)
    }
    return level;
}

// A plain entity standing in the middle of a block, with a model of nothing (nothing here draws).
ModEntity plainEntity(double x, double y, double z) {
    ModEntity entity;
    entity.modId = "examplemod";
    entity.type = "blob";
    entity.x = x;
    entity.y = y;
    entity.z = z;
    return entity;
}

}  // namespace

void testModEntities() {
    installBlockRegistry(BlockRegistry::makeMinimal());
    const auto stone = blockRegistry().find("stone");
    LCHECK(stone.has_value());
    if (!stone) return;

    // ---- a mod's own model: a box cut into six faces out of the part's net on the picture ----
    // The cube unwrap of the game's models: the two squares of the top and the bottom, then the four strips round them. A 16-pixel cube on a 64-pixel
    // picture: the top starts a quarter of the way across ('depth' pixels in) and a quarter down is its far corner.
    ModModelPart part;
    part.name = "box";
    part.pivot = {0.0f, 24.0f, 0.0f};
    part.origin = {-8.0f, 0.0f, -8.0f};
    part.size = {16.0f, 16.0f, 16.0f};
    part.uv = {0.0f, 0.0f};
    part.textureSize = {64.0f, 64.0f};
    const EntityPart box = modEntityPart(part);
    LCHECK(box.polygons.size() == 6);
    LCHECK(box.offset[1] == 24.0f);  // (the pivot: the part hangs from where the mod put it)
    // The top face (the model's own -y: y grows downwards in the game's model space) is the first, and it is the strip the unwrap puts there.
    LCHECK(box.polygons[0].normal[1] == -1.0f);
    LCHECK(near(box.polygons[0].vertex[0][3], 0.25) && near(box.polygons[0].vertex[0][4], 0.0));  // (16 px in at 64 px across)
    LCHECK(near(box.polygons[0].vertex[2][3], 0.5) && near(box.polygons[0].vertex[2][4], 0.25));  // (16 px wide, 16 px deep)
    // A side face is the strip to the right of those squares: as wide as the box is deep and as tall as it is high, and it is the box's own x = +8.
    LCHECK(box.polygons[2].normal[0] == 1.0f);
    LCHECK(near(box.polygons[2].vertex[0][0], 8.0) && near(box.polygons[2].vertex[0][4], 0.25));
    LCHECK(near(box.polygons[2].vertex[2][3], 0.25) && near(box.polygons[2].vertex[2][4], 0.5));
    // Every face is inside the picture, and the box is the box the mod gave (1/16 of a block to the unit, about the pivot).
    for (const EntityPolygon& face : box.polygons) {
        for (const auto& corner : face.vertex) LCHECK(corner[3] >= 0.0f && corner[3] <= 1.0f && corner[4] >= 0.0f && corner[4] <= 1.0f);
    }
    // The key that says what a model is made of: the same model reads the same, and a different box does not.
    ModEntityModel model;
    model.texture = "examplemod:textures/entity/blob.png";
    model.parts.push_back(part);
    LCHECK(modEntityModelKey(model) == modEntityModelKey(model));
    ModEntityModel changed = model;
    changed.parts[0].size[0] = 15.0f;
    LCHECK(modEntityModelKey(changed) != modEntityModelKey(model));
    ModEntityModel retinted = model;
    retinted.parts[0].tint = {1.0f, 0.5f, 0.5f};
    LCHECK(modEntityModelKey(retinted) != modEntityModelKey(model));

    // ---- the physics: it falls, it lands, and it stays where it landed ----
    {
        Level level = flatWorld(*stone);
        ModEntities entities;
        const int id = entities.spawn(plainEntity(0.5, 4.0, 0.5)).id;
        LCHECK(id == 1 && entities.find(id) != nullptr && entities.find(id)->xo == 0.5);
        for (int tick = 0; tick < 200; ++tick) entities.tick(level);
        const ModEntity* landed = entities.find(id);
        LCHECK(landed != nullptr);
        LCHECK(landed != nullptr && landed->onGround && near(landed->y, 0.0, 1.0e-3));
        LCHECK(landed != nullptr && landed->age == 200 && !landed->dead());
        // Its box is its feet to its feet plus its height, half its width either side.
        LCHECK(landed != nullptr && near(landed->box().minY, 0.0) && near(landed->box().maxY, 1.8));
        // It fell from four blocks up: three of them are free, so it took one point of damage on landing.
        LCHECK(landed != nullptr && landed->health < 20.0f);
    }

    // ---- a solid block stops it: pushed at a wall it goes no further than the wall's face (no gravity here, so nothing but the wall slows it) ----
    {
        Level level = flatWorld(*stone);
        for (int z = -4; z <= 4; ++z) {
            for (int y = 0; y <= 2; ++y) level.setBlock(3, y, z, *stone);
        }
        ModEntities entities;
        ModEntity entity = plainEntity(0.5, 1.0, 0.5);
        entity.noGravity = true;
        entity.vx = 0.5;
        const int id = entities.spawn(entity).id;
        for (int tick = 0; tick < 40; ++tick) entities.tick(level);
        const ModEntity* hit = entities.find(id);
        LCHECK(hit != nullptr);
        LCHECK(hit != nullptr && hit->x + static_cast<double>(hit->width) / 2.0 <= 3.0 + 1.0e-6);  // (the wall's face is at x = 3)
        LCHECK(hit != nullptr && hit->x > 2.0);  // (it did reach it)
        LCHECK(hit != nullptr && hit->vx == 0.0);  // (a wall stops it dead: the speed is gone)
        LCHECK(hit != nullptr && near(hit->y, 1.0));  // (no gravity: it did not sink either)
    }

    // ---- a floor that is not there: it falls on down ----
    {
        Level level = airWorld();  // (chunks that are there and empty: nothing below it at all)
        ModEntities entities;
        const int id = entities.spawn(plainEntity(0.5, 10.0, 0.5)).id;
        for (int tick = 0; tick < 10; ++tick) entities.tick(level);
        const ModEntity* falling = entities.find(id);
        LCHECK(falling != nullptr);
        // Gravity 0.08 with the 0.98 of the fall a tick: about 3.6 blocks in ten ticks.
        LCHECK(falling != nullptr && falling->y < 8.0 && falling->y > 5.0 && !falling->onGround);
        LCHECK(falling != nullptr && near(falling->fallDistance, 10.0 - falling->y, 1.0e-6));  // (the fall is counted as it goes)
    }

    // ---- a chunk that is not loaded holds it up: the same rule the player and the mobs live by (forEachCollider's solid cube), so nothing drops
    // through a world that has not arrived yet ----
    {
        Level level;  // (no chunks: everything the collider sweep reaches is solid)
        ModEntities entities;
        const int id = entities.spawn(plainEntity(0.5, 10.0, 0.5)).id;
        for (int tick = 0; tick < 10; ++tick) entities.tick(level);
        const ModEntity* held = entities.find(id);
        LCHECK(held != nullptr && held->onGround && held->y > 9.5);  // (it does not fall through what is not loaded)
    }

    // ---- no gravity and no collision: it goes exactly where the mod sends it, through the wall ----
    {
        Level level = flatWorld(*stone);
        for (int z = -4; z <= 4; ++z) {
            for (int y = 0; y <= 2; ++y) level.setBlock(3, y, z, *stone);
        }
        ModEntities entities;
        ModEntity entity = plainEntity(0.5, 1.0, 0.5);
        entity.noGravity = true;
        entity.noCollision = true;
        entity.vx = 0.5;
        const int id = entities.spawn(entity).id;
        for (int tick = 0; tick < 20; ++tick) entities.tick(level);
        const ModEntity* through = entities.find(id);
        LCHECK(through != nullptr && through->x > 3.0 && near(through->y, 1.0));  // (through the wall, and not a bit lower)
    }

    // ---- a lifetime: it dies when its ticks are up, lies there a second, and is gone ----
    {
        Level level = flatWorld(*stone);
        ModEntities entities;
        ModEntity entity = plainEntity(0.5, 0.0, 0.5);
        entity.lifetime = 5;
        const int id = entities.spawn(entity).id;
        for (int tick = 0; tick < 5; ++tick) entities.tick(level);
        LCHECK(entities.find(id) != nullptr && entities.find(id)->dead());
        for (int tick = 0; tick < 22; ++tick) entities.tick(level);
        LCHECK(entities.find(id) == nullptr);  // (twenty of its death, then it is off the list)
        // An entity with no lifetime is there for ever.
        const int endless = entities.spawn(plainEntity(0.5, 0.0, 0.5)).id;
        for (int tick = 0; tick < 300; ++tick) entities.tick(level);
        LCHECK(entities.find(endless) != nullptr && !entities.find(endless)->dead());
    }

    // ---- what the mod hears: its step, the blows it takes, the player's attack, its death ----
    {
        Level level = flatWorld(*stone);
        int ticks = 0, hurts = 0, attacks = 0, deaths = 0;
        ModDamage lastHurt = ModDamage::Generic, lastKiller = ModDamage::Generic;
        ModEntityHost host;
        host.tick = [&](ModEntity& entity) {
            ++ticks;
            entity.yaw += 5.0f;  // (a mod that turns its own entity every tick)
        };
        host.hurt = [&](ModEntity&, float& amount, ModDamage source) {
            ++hurts;
            lastHurt = source;
            if (source == ModDamage::Fall) amount = 0.0f;  // (a mod that makes its own entity immune to falling)
        };
        host.attacked = [&](ModEntity&, float& amount) { ++attacks; amount = std::min(amount, 8.0f); };  // (a mod that caps what one blow does)
        host.death = [&](ModEntity&, ModDamage killer) {
            ++deaths;
            lastKiller = killer;
        };
        ModEntities entities(host);
        ModEntity entity = plainEntity(0.5, 0.0, 0.5);
        entity.maxHealth = 30.0f;
        entity.health = 20.0f;
        const int id = entities.spawn(entity).id;
        entities.tick(level);
        LCHECK(ticks == 1 && entities.find(id)->yaw == 5.0f);
        // The player's blow: the mod's attack event, then the hurt event, then what it did.
        LCHECK(entities.attack(id, 6.0f, 0.0, 0.5));
        LCHECK(attacks == 1 && hurts == 1 && lastHurt == ModDamage::Player);
        LCHECK(entities.find(id)->health == 14.0f);
        LCHECK(entities.find(id)->hurtTime == 10 && entities.find(id)->invulnerable == 20);
        LCHECK(entities.find(id)->vx > 0.0);  // (pushed away from the player, who stands at x = 0 while it stands at 0.5)
        // In the half second after a hit only a stronger one counts, and only for the difference.
        LCHECK(!entities.attack(id, 2.0f, 0.0, 0.5));
        LCHECK(entities.find(id)->health == 14.0f && hurts == 1);  // (a mod is not told of a blow that does not land)
        LCHECK(entities.attack(id, 30.0f, 0.0, 0.5));  // (capped to 8, which is more than the 6 that protected it)
        LCHECK(entities.find(id)->health == 12.0f);
        // A mod may take a blow to nothing.
        lastHurt = ModDamage::Generic;
        const float before = entities.find(id)->health;
        entities.find(id)->invulnerable = 0;
        ModEntityHost immune;
        immune.hurt = [](ModEntity&, float& amount, ModDamage) { amount = 0.0f; };
        entities.setHost(immune);
        LCHECK(!entities.hurt(id, 8.0f, ModDamage::Generic, 0.0, 0.0));
        LCHECK(entities.find(id)->health == before && !entities.find(id)->dead());
        entities.setHost(host);
        // The death: the killer is the source of the last blow.
        entities.find(id)->invulnerable = 0;
        LCHECK(entities.hurt(id, 40.0f, ModDamage::Lava, 0.5, 0.5));
        LCHECK(deaths == 1 && lastKiller == ModDamage::Lava && entities.find(id)->dead());
        LCHECK(entities.find(id)->health <= 0.0f);
        // A dead one is gone a second later, and its step is not run again.
        const int steps = ticks;
        for (int tick = 0; tick < 22; ++tick) entities.tick(level);
        LCHECK(entities.find(id) == nullptr && ticks == steps);
        LCHECK(!entities.anyAlive());
    }

    // ---- the click: the nearest of them the line from the eye meets ----
    {
        ModEntities entities;
        ModEntity near1 = plainEntity(2.5, 0.0, 0.5);
        ModEntity far1 = plainEntity(4.5, 0.0, 0.5);
        const int nearId = entities.spawn(near1).id;
        (void)entities.spawn(far1);
        double distance = 0.0;
        const int picked = entities.pick({0.5, 0.9, 0.5}, {1.0, 0.0, 0.0}, 10.0, &distance);
        LCHECK(picked == nearId && near(distance, 1.7, 1.0e-6));  // (the near one's box starts at x = 2.5 - 0.3)
        LCHECK(entities.pick({0.5, 0.9, 0.5}, {-1.0, 0.0, 0.0}, 10.0) == -1);  // (the other way: nothing)
        LCHECK(entities.pick({0.5, 0.9, 0.5}, {1.0, 0.0, 0.0}, 1.0) == -1);   // (out of reach)
    }

    // ---- the save: only the entities that asked for it, and every number they had ----
    {
        ModEntities entities;
        ModEntity kept = plainEntity(12.5, 64.0, -3.25);
        kept.type = "blob";
        kept.tag = 7;
        kept.persistent = true;
        kept.health = 12.5f;
        kept.maxHealth = 30.0f;
        kept.yaw = 45.0f;
        kept.pitch = -12.5f;
        kept.width = 0.9f;
        kept.height = 1.7f;
        kept.scale = 0.75f;
        kept.gravity = 0.06f;
        kept.drag = 0.8f;
        kept.lifetime = 400;
        kept.glowing = true;
        kept.noGravity = true;
        kept.noCollision = true;
        kept.modelKind = ModEntityModelKind::Custom;
        kept.model = model;
        kept.state = NbtTag::compound().put("mood", NbtTag::ofString("happy")).put("count", NbtTag::ofInteger(NbtTag::Type::Int, 3));
        ModEntity dropped = plainEntity(1.0, 2.0, 3.0);  // (not persistent: not written)
        entities.spawn(dropped);
        entities.spawn(kept);
        const std::vector<SavedModEntity> saved = entities.saved();
        LCHECK(saved.size() == 1);
        if (saved.size() == 1) {
            LCHECK(saved[0].modId == "examplemod" && saved[0].type == "blob" && saved[0].tag == 7);
            LCHECK(saved[0].x == 12.5 && saved[0].y == 64.0 && saved[0].z == -3.25 && saved[0].yaw == 45.0f);
            LCHECK(saved[0].modelKind == ModEntityModelKind::Custom && saved[0].model.parts.size() == 1 && saved[0].model.texture == model.texture);
        }
        // And back: the same entity, with what the mod kept in it.
        ModEntities back;
        back.loadSaved(saved);
        const ModEntity* again = back.find(1);
        LCHECK(again != nullptr);
        if (again != nullptr) {
            LCHECK(again->modId == "examplemod" && again->type == "blob" && again->tag == 7 && again->persistent);
            LCHECK(again->x == 12.5 && again->xo == 12.5 && again->z == -3.25 && again->yaw == 45.0f);
            LCHECK(again->health == 12.5f && again->maxHealth == 30.0f && again->lifetime == 400);
            LCHECK(again->glowing && again->noGravity && again->noCollision && again->scale == 0.75f);
            LCHECK(again->modelKind == ModEntityModelKind::Custom && again->model.parts.size() == 1 && again->model.parts[0].size[0] == 16.0f);
            LCHECK(again->state.getString("mood") == "happy" && again->state.getInt("count") == 3);
        }

        // Through a file: the same save the world writes, read back.
        WorldSave save;
        save.hasPlayer = true;
        save.modEntities = saved;
        WorldEdits edits;
        const std::filesystem::path dir = std::filesystem::temp_directory_path() / "falcon-mod-entity-test";
        std::filesystem::remove_all(dir);
        std::string error;
        const std::string written = writeWorldSave(dir / "falcon_save.dat", save, edits, blockRegistry());
        LCHECK(written.empty());
        WorldSave loaded;
        WorldEdits loadedEdits;
        LCHECK(readWorldSave(dir / "falcon_save.dat", loaded, loadedEdits, blockRegistry(), error) && error.empty());
        LCHECK(loaded.modEntities.size() == 1);
        if (loaded.modEntities.size() == 1) {
            const SavedModEntity& one = loaded.modEntities[0];
            LCHECK(one.modId == "examplemod" && one.type == "blob" && one.tag == 7);
            LCHECK(one.x == 12.5 && one.y == 64.0 && one.z == -3.25 && near(one.yaw, 45.0, 1.0e-4));
            LCHECK(near(one.health, 12.5, 1.0e-4) && near(one.maxHealth, 30.0) && near(one.gravity, 0.06) && one.lifetime == 400);
            LCHECK(one.glowing && one.noGravity && one.noCollision);
            LCHECK(one.modelKind == ModEntityModelKind::Custom && one.model.texture == model.texture && one.model.parts.size() == 1);
            if (!one.model.parts.empty()) {
                LCHECK(one.model.parts[0].pivot[1] == 24.0f && one.model.parts[0].size[2] == 16.0f && near(one.model.parts[0].uv[0], 0.0, 1.0e-6));
            }
            LCHECK(one.state.getString("mood") == "happy");
        }
        std::filesystem::remove_all(dir);
    }
}
