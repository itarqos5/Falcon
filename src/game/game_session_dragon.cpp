// GameSession: the fight in the End. The first time the player arrives the Ender Dragon is there, with an end crystal on top of each of the ten pillars; the crystals heal it; when it is
// dead the exit portal opens at the middle of the island, with the dragon egg above it. (the fight in a simpler form: the phases of the dragon are in world/mob.cpp.)
#include "game_session_internal.hpp"

#include "falcon/util/log.hpp"

#include "falcon/render/hand_renderer.hpp"
#include "falcon/world/nether_decoration.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <utility>

namespace falcon {
namespace {

const Mob* findDragon(const Mobs& mobs) {
    for (const Mob& m : mobs.mobs()) {
        if (std::string(m.species->id) == "ender_dragon") return &m;
    }
    return nullptr;
}

}  // namespace

void GameSession::startDragonFight() {
    if (!mobSim_ || dragonStarted_ || dragonDead_ || dimension_ != 2) return;
    dragonStarted_ = true;
    if (findDragon(*mobSim_) != nullptr) return;  // (it was saved with the End: it is there already)
    if (Mob* dragon = mobSim_->spawn("ender_dragon", 0.5, 96.0, 0.5, true)) dragon->yaw = dragon->yawo = 180.0f;
    for (const EndSpike& spike : endSpikes(info_.seed)) mobSim_->spawn("end_crystal", spike.centerX + 0.5, static_cast<double>(spike.height) + 1.0, spike.centerZ + 0.5, true);
    falcon::log::line("the Ender Dragon and its ten crystals are in the End\n");
}

// The bedrock dish of the exit portal at the middle of the island, a column of bedrock with torches, and (once the dragon is dead) the portal in the dish.
void GameSession::makeExitPortal(bool active) {
    const auto bedrock = registry_->find("bedrock"), endStone = registry_->find("end_stone"), portal = registry_->find("end_portal"), torch = registry_->find("wall_torch");
    if (!bedrock || !endStone || !portal) return;
    int y0 = 80;
    while (y0 > 30 && renderer_.level().block(0, y0, 0) == Block::Air) --y0;  // the top of the island at its middle
    ++y0;
    portalEdit_ = true;
    for (int dx = -4; dx <= 4; ++dx) {
        for (int dz = -4; dz <= 4; ++dz) {
            const double distance = std::sqrt(static_cast<double>(dx * dx + dz * dz));
            if (distance > 3.5) continue;
            for (int dy = -1; dy <= 6; ++dy) {
                Block put = Block::Air;
                if (dy < 0) put = distance <= 2.5 ? *bedrock : *endStone;
                else if (dy > 0) put = Block::Air;
                else if (distance > 2.5) put = *bedrock;
                else put = active ? *portal : Block::Air;
                setBlock(dx, y0 + dy, dz, put);
            }
        }
    }
    for (int i = 0; i < 3; ++i) setBlock(0, y0 + i, 0, *bedrock);  // the column in the middle
    if (torch) {
        const char* facing[4] = {"north", "south", "west", "east"};
        const int offset[4][2] = {{0, -1}, {0, 1}, {-1, 0}, {1, 0}};
        for (int i = 0; i < 4; ++i) setBlock(offset[i][0], y0 + 2, offset[i][1], registry_->with(*torch, "facing", facing[i]));
    }
    if (active) {
        if (const auto egg = registry_->find("dragon_egg")) setBlock(0, y0 + 3, 0, *egg);
    }
    portalEdit_ = false;
}

void GameSession::tickDragonFight() {
    if (!mobSim_ || dimension_ != 2 || !dragonStarted_) return;
    if (dragonDead_) return;
    if (findDragon(*mobSim_) == nullptr) {  // it is gone: the fight is won
        dragonDead_ = true;
        makeExitPortal(true);
        playWorldSound("entity.ender_dragon.death", SoundSource::Hostile, 5.0f, 1.0f);
        falcon::log::line("the Ender Dragon is dead: the exit portal is open\n");
    }
}

// BossHealthOverlay.render: every boss bar, twelve units from the top and nineteen apart, its name centred over it and its fill drawn as far as the
// progress. The Ender Dragon's own bar is one of them - the game's server adds a boss event for the fight, so there is one drawing for the dragon and for
// whatever a mod puts up, not two - and it is the first, because the fight started before anything a mod added.
void GameSession::drawBossBars(GuiGraphics& g, int guiWidth, int guiHeight) {
    std::vector<BossBar> withDragon;  // (only built when the fight is on: otherwise the list is used as it is)
    const std::vector<BossBar>* bars = &overlays_.bossBars().bars();
    const Mob* dragon = mobSim_ != nullptr && dimension_ == 2 ? findDragon(*mobSim_) : nullptr;
    if (dragon != nullptr && !dragon->dead()) {
        BossBar bar;
        bar.id = "falcon:ender_dragon";
        bar.name = plainStyledText(services_.language.get("entity.minecraft.ender_dragon"));
        bar.progress = dragon->species->health > 0.0f ? dragon->health / dragon->species->health : 0.0f;
        bar.color = BossBarColor::Pink;
        withDragon.push_back(std::move(bar));
        withDragon.insert(withDragon.end(), bars->begin(), bars->end());
        bars = &withDragon;
    }
    if (bars->empty()) return;
    const std::vector<BossBarSlot> slots = bossBarSlots(guiWidth, guiHeight, bars->size());
    for (std::size_t i = 0; i < slots.size(); ++i) {
        const BossBar& bar = (*bars)[i];
        const BossBarSlot& slot = slots[i];
        if (!bar.name.empty()) {  // the name, centred over the bar (BossHealthOverlay draws it after the bar, nine above it)
            drawStyled(g, bar.name, static_cast<float>(guiWidth / 2 - styledWidth(g, bar.name) / 2), static_cast<float>(slot.nameY), 0xFFFFFF, true);
        }
        g.blitSprite(bossBarBackgroundSprite(bar.color, bar.style), slot.x, slot.y, slot.width, slot.height);
        const int filled = bossBarFill(bar.progress);
        if (filled > 0) {  // only the filled part of the progress picture, cut at the edge rather than squashed into it
            g.pushScissor(slot.x, slot.y, slot.x + filled, slot.y + slot.height);
            g.blitSprite(bossBarProgressSprite(bar.color), slot.x, slot.y, slot.width, slot.height);
            g.popScissor();
        }
    }
}

}  // namespace falcon
