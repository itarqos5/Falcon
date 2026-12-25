// The things in the air that were thrown (snowballs, eggs, pearls, potions, eyes of ender), drawn as ThrownItemRenderer draws them: the
// item's own picture, flat, facing the camera. Also what they leave behind.

#include "falcon/game/game_session.hpp"


#include <cmath>

namespace falcon {

namespace {
struct Thrown {
    std::string item;
    double x, y, z;
    std::uint32_t potionColour = 0;  // of a splash or lingering potion, else 0
};
}  // namespace

void GameSession::renderThrown(const std::array<double, 3>& camPos) {
    std::vector<Thrown> shown;
    const double t = partialTick_;
    if (!remote_) {
        for (const LocalPotion& p : potions_) {
            if (p.dimension != dimension_) continue;
            Thrown s;
            s.item = p.throwable.empty() ? (p.contents.isEmpty() ? std::string("splash_potion") : itemRegistry().item(p.item).name) : p.throwable;
            s.x = p.xo + (p.x - p.xo) * t;
            s.y = p.yo + (p.y - p.yo) * t;
            s.z = p.zo + (p.z - p.zo) * t;
            if (p.throwable.empty()) s.potionColour = p.contents.isEmpty() ? 0x385DC6u : p.contents.color;
            shown.push_back(std::move(s));
        }
    } else {
        for (const auto& [id, thing] : remote_->players()) {
            const auto item = thrownItems_.find(thing.type);
            if (item == thrownItems_.end()) continue;
            Thrown s;
            s.item = itemRegistry().item(item->second).name;
            s.x = thing.xo + (thing.x - thing.xo) * t;
            s.y = thing.yo + (thing.y - thing.yo) * t;
            s.z = thing.zo + (thing.z - thing.zo) * t;
            if (s.item.ends_with("_potion")) s.potionColour = 0x385DC6u;
            shown.push_back(std::move(s));
        }
    }
    if (shown.empty()) return;
    const Matrix4f& viewProj = renderer_.viewProjection();
    const auto unit = [](float a, float b, float c) {
        const float length = std::max(1.0e-6f, std::sqrt(a * a + b * b + c * c));
        return std::array<float, 3>{a / length, b / length, c / length};
    };
    const std::array<float, 3> right = unit(viewProj.m[0], viewProj.m[4], viewProj.m[8]);
    const std::array<float, 3> up = unit(viewProj.m[1], viewProj.m[5], viewProj.m[9]);
    thrownSprites_.begin(viewProj, renderer_.fogColor(), renderer_.fogRange(static_cast<float>(renderDistance()) * 16.0f), particles_.atlas(), &models_.pictures(),
                         renderer_.lightmapTexture(), true);
    for (const Thrown& s : shown) {
        int sky = 15, block = 0;
        renderer_.lightAtWithCarried(static_cast<int>(std::floor(s.x)), static_cast<int>(std::floor(s.y)), static_cast<int>(std::floor(s.z)), sky, block);
        if (s.item == "ender_eye") block = 15;  // (EyeOfEnder's renderer draws it at full brightness)
        const std::array<float, 3> light = entityLightColor(sky, block, effectiveGamma());
        // ItemDisplayContext.GROUND for a flat item: half a block across, its middle two sixteenths above the entity.
        const std::array<float, 3> mid = {static_cast<float>(s.x - camPos[0]), static_cast<float>(s.y + 0.125 - camPos[1]), static_cast<float>(s.z - camPos[2])};
        const auto corner = [&](float cx, float cy) {
            return std::array<float, 3>{mid[0] + (right[0] * cx + up[0] * cy) * 0.25f, mid[1] + (right[1] * cx + up[1] * cy) * 0.25f, mid[2] + (right[2] * cx + up[2] * cy) * 0.25f};
        };
        const auto draw = [&](const std::string& texture, std::uint32_t tint) {
            const float layer = static_cast<float>(models_.layerFor("item/" + texture));
            const std::array<float, 3> colour = {light[0] * static_cast<float>((tint >> 16) & 0xFFu) / 255.0f, light[1] * static_cast<float>((tint >> 8) & 0xFFu) / 255.0f,
                                                 light[2] * static_cast<float>(tint & 0xFFu) / 255.0f};
            thrownSprites_.quad(corner(-1.0f, -1.0f), corner(1.0f, -1.0f), corner(1.0f, 1.0f), corner(-1.0f, 1.0f), 0.0f, 1.0f, 1.0f, 0.0f, colour, 1.0f, layer, true);
        };
        if (s.potionColour != 0) draw("potion_overlay", s.potionColour);  // (the potion's colour, inside the bottle)
        draw(s.item, 0xFFFFFF);
    }
    thrownSprites_.end(true);
}

// The trail of an eye of ender the server threw: its client makes it, a mote of portal behind the eye each tick.
void GameSession::tickRemoteThrownTrails() {
    if (!remote_) return;
    std::map<int, std::pair<int, std::array<double, 3>>> flying;
    for (const auto& [id, thing] : remote_->players()) {
        const auto item = thrownItems_.find(thing.type);
        if (item == thrownItems_.end()) continue;
        flying[id] = {thing.type, {thing.x, thing.y, thing.z}};
        if (itemRegistry().item(item->second).name == "ender_eye") eyeTrail(thing.x, thing.y, thing.z, thing.x - thing.xo, thing.y - thing.yo, thing.z - thing.zo);
    }
    // One that the server has taken away has hit something (ThrownEnderpearl.onHit, Snowball and ThrownEgg's entity event 3).
    for (const auto& [id, was] : remoteThrown_) {
        if (flying.contains(id)) continue;
        const auto item = thrownItems_.find(was.first);
        if (item == thrownItems_.end()) continue;
        const std::string& name = itemRegistry().item(item->second).name;
        const auto& [x, y, z] = was.second;
        if (name == "ender_pearl") {
            for (int i = 0; i < 32; ++i) particles_.spawnNamed("portal", x, y + randomFloat() * 2.0, z, gaussian(), 0.0, gaussian());
        } else if (name == "snowball" || name == "egg") {
            const int layer = static_cast<int>(models_.layerFor("item/" + name));
            for (int i = 0; i < 8; ++i) particles_.spawnItemBit(x, y, z, 0.0, 0.0, 0.0, layer);
        }
    }
    remoteThrown_ = std::move(flying);
}

// EyeOfEnder.spawnParticles.
void GameSession::eyeTrail(double x, double y, double z, double vx, double vy, double vz) {
    const double px = x - vx * 0.25, py = y - vy * 0.25, pz = z - vz * 0.25;
    if (FluidSimulator::waterAt(renderer_.level().block(static_cast<int>(std::floor(x)), static_cast<int>(std::floor(y)), static_cast<int>(std::floor(z)))).water) {
        for (int i = 0; i < 4; ++i) particles_.spawnNamed("bubble", px, py, pz, vx, vy, vz);
        return;
    }
    particles_.spawnNamed("portal", px + randomFloat() * 0.6 - 0.3, py - 0.5, pz + randomFloat() * 0.6 - 0.3, vx, vy, vz);
}

}  // namespace falcon
