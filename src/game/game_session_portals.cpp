// GameSession: the Nether portal (PortalShape, NetherPortalBlock, PortalForcer in a simpler form), the way into the End, and the arrival in a new dimension.
#include "falcon/game/game_session.hpp"

#include "falcon/render/hand_renderer.hpp"
#include "falcon/ui/gui_graphics.hpp"
#include "falcon/world/mob.hpp"
#include "falcon/world/player.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace falcon {
namespace {

int fl(double v) { return static_cast<int>(std::floor(v)); }

// Entity.getDimensionChangingDelay's default for what is not a player: 300 ticks after a thing has been through a portal.
constexpr int kEntityPortalDelay = 300;

}  // namespace

// ---------------------------------------------------------------------------------------------------------------
// The shape of a portal

bool GameSession::isBlockNamed(Block b, const char* name) const {
    if (b == Block::Air) return std::string(name) == "air";
    const StateInfo& info = registry_->state(b);
    return registry_->type(static_cast<int>(info.block)).name == name;
}

// Air, fire or portal.
bool GameSession::portalEmpty(Block b) const { return b == Block::Air || registry_->isAir(b) || isBlockNamed(b, "fire") || isBlockNamed(b, "nether_portal"); }

// A frame for a portal in the plane of `axis` (0: x, 1: z) round the empty cell (x, y, z): its lowest left cell, its width and height in cells of the opening; false if there is none.
bool GameSession::findPortalFrame(int x, int y, int z, int axis, PortalFrame& out) const {
    const Level& level = renderer_.level();
    const int dx = axis == 0 ? 1 : 0, dz = axis == 0 ? 0 : 1;
    const auto empty = [&](int px, int py, int pz) { return portalEmpty(level.block(px, py, pz)); };
    const auto frameBlock = [&](int px, int py, int pz) { return isBlockNamed(level.block(px, py, pz), "obsidian"); };
    if (!empty(x, y, z)) return false;
    int y0 = y;
    for (int i = 0; i < 21 && empty(x, y0 - 1, z); ++i) --y0;
    if (!frameBlock(x, y0 - 1, z)) return false;
    // The left end: cells that are empty with frame under them, then a frame block.
    int left = 0;
    while (left < 21 && empty(x - (left + 1) * dx, y0, z - (left + 1) * dz) && frameBlock(x - (left + 1) * dx, y0 - 1, z - (left + 1) * dz)) ++left;
    if (!frameBlock(x - (left + 1) * dx, y0, z - (left + 1) * dz)) return false;
    const int lx = x - left * dx, lz = z - left * dz;
    int width = 1;
    while (width < 22 && empty(lx + width * dx, y0, lz + width * dz) && frameBlock(lx + width * dx, y0 - 1, lz + width * dz)) ++width;
    if (width < 2 || width > 21 || !frameBlock(lx + width * dx, y0, lz + width * dz)) return false;
    // The height: each row is empty between two frame blocks, up to the top frame row.
    // (PortalShape.getDistanceUntilTop: a row stops the interior where a side is not frame or a cell is not empty. The top frame row's
    // corners need not be obsidian: a 4 by 5 frame is ten blocks, so a side that is not frame there is simply the top.)
    int height = 0;
    for (; height < 21; ++height) {
        const int ry = y0 + height;
        if (!frameBlock(lx - dx, ry, lz - dz) || !frameBlock(lx + width * dx, ry, lz + width * dz)) break;
        bool allEmpty = true;
        for (int i = 0; i < width && allEmpty; ++i) allEmpty = empty(lx + i * dx, ry, lz + i * dz);
        if (!allEmpty) break;
    }
    // (PortalShape.hasTopFrame: the row that stopped it is frame across)
    if (height < 3 || height > 21) return false;
    for (int i = 0; i < width; ++i) {
        if (!frameBlock(lx + i * dx, y0 + height, lz + i * dz)) return false;
    }
    out = {lx, y0, lz, axis, width, height};
    return true;
}

// FireBlock.onPlace -> PortalShape.findEmptyPortalShape(...).createPortalBlocks: fire inside an empty frame fills it with portal.
bool GameSession::tryLightPortal(int x, int y, int z) {
    // (BaseFireBlock.onPlace lights a frame whatever the game rules say; the rule only keeps players from going into the Nether)
    if (remote_ || dimension_ == 2) return false;
    const auto portal = registry_->find("nether_portal");
    if (!portal) return false;
    for (int axis = 0; axis < 2; ++axis) {
        PortalFrame f;
        if (!findPortalFrame(x, y, z, axis, f)) continue;
        // (a frame that already holds portal is lit)
        bool anyPortal = false;
        const int dx = axis == 0 ? 1 : 0, dz = axis == 0 ? 0 : 1;
        for (int i = 0; i < f.width && !anyPortal; ++i) {
            for (int j = 0; j < f.height && !anyPortal; ++j) anyPortal = isBlockNamed(renderer_.level().block(f.x + i * dx, f.y + j, f.z + i * dz), "nether_portal");
        }
        if (anyPortal) continue;
        const Block lit = registry_->with(*portal, "axis", axis == 0 ? "x" : "z");
        portalEdit_ = true;
        for (int i = 0; i < f.width; ++i) {
            for (int j = 0; j < f.height; ++j) setBlock(f.x + i * dx, f.y + j, f.z + i * dz, lit);
        }
        portalEdit_ = false;
        const std::array<double, 3> at = {f.x + 0.5 * f.width * dx + 0.5, f.y + 0.5, f.z + 0.5 * f.width * dz + 0.5};
        playWorldSound("block.portal.ambient", SoundSource::Blocks, 1.0f, 1.0f, &at);
        return true;
    }
    return false;
}

// NetherPortalBlock.updateShape: a portal block whose frame was broken (a neighbour in its plane that is neither frame nor portal) turns to air, and its neighbours look again.
void GameSession::checkPortalsAround(int x, int y, int z) {
    if (remote_ || portalEdit_) return;
    std::vector<std::array<int, 3>> pending{{x, y, z}};
    portalEdit_ = true;
    for (int guard = 0; !pending.empty() && guard < 1024; ++guard) {
        const std::array<int, 3> c = pending.back();
        pending.pop_back();
        static constexpr int kDir[6][3] = {{0, -1, 0}, {0, 1, 0}, {0, 0, -1}, {0, 0, 1}, {-1, 0, 0}, {1, 0, 0}};
        for (const auto& d : kDir) {
            const int nx = c[0] + d[0], ny = c[1] + d[1], nz = c[2] + d[2];
            const Block here = renderer_.level().block(nx, ny, nz);
            if (!isBlockNamed(here, "nether_portal")) continue;
            const bool alongX = registry_->get(here, "axis") == "x";
            bool ok = true;
            const int steps[4][3] = {{0, -1, 0}, {0, 1, 0}, {alongX ? -1 : 0, 0, alongX ? 0 : -1}, {alongX ? 1 : 0, 0, alongX ? 0 : 1}};
            for (const auto& s : steps) {
                const Block other = renderer_.level().block(nx + s[0], ny + s[1], nz + s[2]);
                ok = ok && (isBlockNamed(other, "obsidian") || (isBlockNamed(other, "nether_portal") && registry_->get(other, "axis") == registry_->get(here, "axis")));
            }
            if (!ok) {
                setBlock(nx, ny, nz, Block::Air);
                pending.push_back({nx, ny, nz});
            }
        }
    }
    portalEdit_ = false;
}

// ---------------------------------------------------------------------------------------------------------------
// Standing in a portal

bool GameSession::playerInsideBlock(const char* name) const {
    const Aabb box = player_.boundingBox();
    for (int bx = fl(box.minX); bx <= fl(box.maxX); ++bx) {
        for (int by = fl(box.minY); by <= fl(box.maxY); ++by) {
            for (int bz = fl(box.minZ); bz <= fl(box.maxZ); ++bz) {
                if (isBlockNamed(renderer_.level().block(bx, by, bz), name)) return true;
            }
        }
    }
    return false;
}

// Four seconds in a portal (at once in creative) and the player is taken through; the purple fades in meanwhile and out again once they step out.
void GameSession::tickPortal() {
    if (remote_ || !ready_ || dead_) return;
    // ServerLevel.isAllowedToEnterPortal: with allow_entering_nether_using_portals off a nether portal does nothing to someone going to the Nether.
    bool inNether = playerInsideBlock("nether_portal") && (dimension_ == 1 || gameRuleOn("allow_entering_nether_using_portals"));
    bool inEnd = playerInsideBlock("end_portal");
    // Entity.setAsInsidePortal: while the cooldown runs, a portal only sets it back to 10 and the player is not taken through; otherwise the
    // cooldown counts down (Entity.processPortalCooldown), and it is set again after every trip (Entity.handlePortal).
    if (portalCooldown_ > 0 && (inNether || inEnd)) {
        portalCooldown_ = 10;
        inNether = inEnd = false;
    } else if (portalCooldown_ > 0) {
        --portalCooldown_;
    }
    if (dimension_ == 2) {  // an End gateway carries the player at once (EndGatewayBlock: getPortalTransitionTime 0)
        const Aabb box = player_.boundingBox();
        for (int bx = fl(box.minX); bx <= fl(box.maxX); ++bx) {
            for (int by = fl(box.minY); by <= fl(box.maxY); ++by) {
                for (int bz = fl(box.minZ); bz <= fl(box.maxZ); ++bz) {
                    if (!isBlockNamed(renderer_.level().block(bx, by, bz), "end_gateway")) continue;
                    BlockStorage& gateway = storages_.ensure({bx, by, bz}, StorageKind::EndGateway);
                    if (gateway.gatewayCooldown > 0) continue;  // (TheEndGatewayBlockEntity.isCoolingDown: a gateway that has just carried someone is dark)
                    std::array<double, 3> destination{};
                    if (endGatewayDestination(bx, by, bz, destination)) {
                        gateway.gatewayCooldown = 40;
                        teleportInEnd(destination[0], destination[1], destination[2]);
                        advancementEvent("enter_block", {}, {}, "end_gateway");
                        return;
                    }
                }
            }
        }
    }
    // NetherPortalBlock.getPortalTransitionTime: the creative delay goes to whoever has abilities.invulnerable, which a spectator has too
    // (GameType.SPECTATOR.updatePlayerAbilities), not only a creative player.
    const int delay = (creative() || info_.gameType == 3) ? std::atoi(gameRules_.count("players_nether_portal_creative_delay") ? gameRules_.at("players_nether_portal_creative_delay").c_str() : "0")
                                 : std::atoi(gameRules_.count("players_nether_portal_default_delay") ? gameRules_.at("players_nether_portal_default_delay").c_str() : "80");
    if (inNether || inEnd) {
        if (portalLocked_) {  // (just arrived through a portal: it does not work again until the player has stepped out)
            portalTicks_ = 0;
        } else {
            if (portalTicks_ == 0) playWorldSound("block.portal.trigger", SoundSource::Players, 0.25f, randomFloat() * 0.4f + 0.8f);
            ++portalTicks_;
            if (inEnd || portalTicks_ >= std::max(1, delay)) {
                if (inEnd) {
                    if (dimension_ == 2) {  // the way home: the fight is won, the exit portal
                        if (!dragonDead_) return;
                        portalCooldown_ = 10;
                        returnFromEnd();
                    } else {
                        portalCooldown_ = 10;
                        travelTo(2, 100.5, 49.0, 0.5, false);
                    }
                } else {
                    const int target = dimension_ == 1 ? 0 : 1;
                    const double scale = target == 1 ? 1.0 / 8.0 : 8.0;
                    const double nx = std::clamp(player_.x * scale, -2.9999984e7, 2.9999984e7), nz = std::clamp(player_.z * scale, -2.9999984e7, 2.9999984e7);
                    portalCooldown_ = 10;  // (Entity.handlePortal: setPortalCooldown() before the teleport; ServerPlayer's delay is 10)
                    // NetherPortalBlock.getPortalDestination: with no portal near the far end, a spectator gets no new one built and does not travel.
                    PortalFrame far;
                    if (info_.gameType != 3 || findClosestPortal(nx, nz, target == 1 ? 16 : 128, far)) {
                        travelTo(target, nx, std::clamp(player_.y, target == 1 ? 33.0 : static_cast<double>(kMinY) + 5.0, target == 1 ? 118.0 : 300.0), nz, true);
                        playWorldSound("block.portal.travel", SoundSource::Players, 0.25f, randomFloat() * 0.4f + 0.8f);
                    }
                }
            }
        }
    } else {
        portalLocked_ = false;
        portalTicks_ = std::max(0, portalTicks_ - 4);
    }
    portalOverlayO_ = portalOverlay_;
    // LocalPlayer.handlePortalTransitionEffect: inside a portal this tick the purple grows by 0.0125 a tick (so 80 ticks to full, whatever
    // the delay is; a creative player's overlay still takes that long), and outside it drains by 0.05 a tick, both clamped to 0..1.
    const bool insideNow = inNether && !portalLocked_;
    const float step = insideNow ? 0.0125f : (portalOverlay_ > 0.0f ? -0.05f : 0.0f);
    portalOverlay_ = std::clamp(portalOverlay_ + step, 0.0f, 1.0f);
}

// ---------------------------------------------------------------------------------------------------------------
// Arriving

// The first free place at (or near, within five blocks) where the player was put: out of the rock they might stand in.
// Entity.handleInsidePortals for the things that are not the player: an item that stands in a nether or end portal goes to the other dimension
// at once (PortalProcessor: no transition time for them), with x and z scaled as for the player, and it comes out with a cooldown of 300 ticks
// (Entity.getDimensionChangingDelay). While it stands in a portal on cooldown that cooldown is kept at 300 (Entity.setAsInsidePortal); outside
// one it counts down (Entity.processPortalCooldown). Falcon keeps one dimension loaded, so the item is put in the other dimension's saved
// list, and is added when that dimension is entered, as the items that were dropped there already are.
// Not made here: a mob, a boat or a minecart that goes through (they are not stored per dimension in a form that can be moved yet), and the
// exit's own place (the item comes out where it went in, with its height kept, rather than at a built portal).
void GameSession::tickEntityPortals() {
    if (remote_ || !ready_ || dead_) return;
    std::vector<ItemEntity>& items = itemEntities_.items();
    for (std::size_t i = 0; i < items.size();) {
        ItemEntity& e = items[i];
        int target = -1;
        if (e.stack.isEmpty() || !stepEntityPortal(e.box(), e.portalCooldown, target)) {
            ++i;
            continue;
        }
        ItemEntity moved = e;
        moved.vx = moved.vy = moved.vz = 0.0;
        moved.portalArrival = portalDestinationOf(target, moved.x, moved.y, moved.z);
        dims_[static_cast<std::size_t>(target)].items.push_back(moved);
        items.erase(items.begin() + static_cast<std::ptrdiff_t>(i));
    }
}

// Boats and minecarts that stand in a portal go through as the items do: into the other dimension's saved list, with the cooldown and the
// arrival flag. A boat or a cart with someone in it (the player or a creature) stays: the rider would have to go with it, which is not made.
void GameSession::tickVehiclePortals() {
    if (remote_ || !ready_ || dead_) return;
    for (std::size_t i = 0; i < localBoats_.size();) {
        LocalBoat& boat = localBoats_[i];
        int target = -1;
        if (boat.id == ridingBoatId_ || !boat.mobs.empty() || !stepEntityPortal(boat.body.boundingBox(), boat.portalCooldown, target)) {
            ++i;
            continue;
        }
        SavedBoat saved;
        saved.type = boat.type;
        saved.x = boat.body.x;
        saved.y = boat.body.y;
        saved.z = boat.body.z;
        saved.yaw = boat.body.yaw;
        saved.vx = saved.vy = saved.vz = 0.0;
        saved.deltaRotation = boat.body.deltaRotation;
        if (boat.chest) {
            for (int slot = 0; slot < boat.chest->size(); ++slot) {
                if (!boat.chest->item(slot).isEmpty()) saved.items.emplace_back(slot, boat.chest->item(slot));
            }
        }
        saved.portalCooldown = boat.portalCooldown;
        saved.portalArrival = portalDestinationOf(target, saved.x, saved.y, saved.z);
        dims_[static_cast<std::size_t>(target)].boats.push_back(std::move(saved));
        localBoats_.erase(localBoats_.begin() + static_cast<std::ptrdiff_t>(i));
    }
    for (std::size_t i = 0; i < localMinecarts_.size();) {
        LocalMinecart& cart = localMinecarts_[i];
        int target = -1;
        if (cart.id == ridingMinecartId_ || !stepEntityPortal(cart.body.boundingBox(), cart.portalCooldown, target)) {
            ++i;
            continue;
        }
        SavedMinecart saved;
        saved.type = cart.type;
        saved.x = cart.body.x;
        saved.y = cart.body.y;
        saved.z = cart.body.z;
        saved.yaw = cart.body.yaw;
        saved.vx = saved.vy = saved.vz = 0.0;
        for (int slot = 0; slot < cart.items.size(); ++slot) saved.items.push_back(static_cast<const Container&>(cart.items).item(slot));
        saved.fuel = cart.fuel;
        saved.fuse = cart.fuse;
        saved.command = cart.command;
        saved.hopperEnabled = cart.hopperEnabled;
        saved.pushX = cart.body.pushX;
        saved.pushZ = cart.body.pushZ;
        saved.portalCooldown = cart.portalCooldown;
        saved.portalArrival = portalDestinationOf(target, saved.x, saved.y, saved.z);
        dims_[static_cast<std::size_t>(target)].minecarts.push_back(std::move(saved));
        localMinecarts_.erase(localMinecarts_.begin() + static_cast<std::ptrdiff_t>(i));
    }
}

// The portal a thing whose box is `raw` stands in, the Nether's or the End's: its box shrunk by 0.001 as Entity.handleInsidePortals does, so a
// thing lying on the portal's edge is not taken. Null for none.
const char* GameSession::entityPortalUnder(const Aabb& raw) const {
    const Aabb box{raw.minX + 0.001, raw.minY + 0.001, raw.minZ + 0.001, raw.maxX - 0.001, raw.maxY - 0.001, raw.maxZ - 0.001};
    for (int bx = fl(box.minX); bx <= fl(box.maxX); ++bx) {
        for (int by = fl(box.minY); by <= fl(box.maxY); ++by) {
            for (int bz = fl(box.minZ); bz <= fl(box.maxZ); ++bz) {
                const Block b = renderer_.level().block(bx, by, bz);
                if (isBlockNamed(b, "nether_portal")) return "nether_portal";
                if (isBlockNamed(b, "end_portal")) return "end_portal";
            }
        }
    }
    return nullptr;
}

// The dimension that a portal takes a thing that is not a player to, or -1 for none. NetherPortalBlock.getPortalDestination /
// EndPortalBlock.getPortalDestination: the Nether is entered only when the gamerule lets the ones who are not players use portals too
// (ServerLevel.isAllowedToEnterPortal), the End from the Overworld and back to it.
int GameSession::entityPortalDestination(const char* portal) const {
    if (std::string_view(portal) == "nether_portal" && dimension_ == 0 && gameRuleOn("allow_entering_nether_using_portals")) return 1;
    if (std::string_view(portal) == "nether_portal" && dimension_ == 1) return 0;
    if (std::string_view(portal) == "end_portal") return dimension_ == 2 ? 0 : 2;
    return -1;
}

// Entity.handleInsidePortals and Entity.setAsInsidePortal / processPortalCooldown for a thing that is not a player. It stands in a portal with
// the cooldown at zero: it goes through (`target` is then the dimension, and the cooldown is 300 again). With the cooldown still running it is
// kept at 300 while it stands in a portal, and counts down outside one. False when it does not go through now.
bool GameSession::stepEntityPortal(const Aabb& box, int& cooldown, int& target) {
    const char* portal = entityPortalUnder(box);
    if (portal == nullptr) {
        if (cooldown > 0) --cooldown;
        return false;
    }
    if (cooldown > 0) {
        cooldown = kEntityPortalDelay;
        return false;
    }
    target = entityPortalDestination(portal);
    if (target < 0 || target == dimension_) return false;
    if (target != 0 && !prepareDimension(target)) return false;  // (the saved list of that dimension is read before a thing is put in it)
    cooldown = kEntityPortalDelay;
    return true;
}

// Where a thing that went through a portal is put in the dimension `target`, from where it stood in this one. The End's platform and the
// Overworld's spawn are the places EndPortalBlock and the dimension give. The Nether's (and the Overworld's portal back) is the matching portal,
// found when that dimension is entered (placePortalTravellers): the thing keeps the scaled x and z, and true is returned for that.
bool GameSession::portalDestinationOf(int target, double& x, double& y, double& z) const {
    if (target == 2) {
        x = 100.5;  // (the End's platform: where EndPortalBlock puts an entity that is not a player)
        y = 49.0;
        z = 0.5;
        return false;
    }
    if (dimension_ == 2) {  // back to the Overworld at the spawn
        x = spawn_[0];
        y = spawn_[1];
        z = spawn_[2];
        return false;
    }
    // the Nether: x and z scaled by eight, as the player's are (DimensionType.getTeleportationScale)
    const double scale = target == 1 ? 1.0 / 8.0 : 8.0;
    x = std::clamp(x * scale, -2.9999984e7, 2.9999984e7);
    z = std::clamp(z * scale, -2.9999984e7, 2.9999984e7);
    return true;
}

// The place a thing that came through a portal stands at in this dimension: the portal the player would be put at, found the same way (the
// radius of PortalForcer.findClosestPortal, and a new portal made where none is near: PortalForcer.createPortal), at the bottom middle of its
// opening. Changes x, y and z.
void GameSession::portalArrivalSpot(double& x, double& y, double& z) {
    PortalFrame frame;
    const int radius = dimension_ == 1 ? 16 : 128;
    if (!findClosestPortal(x, z, radius, frame)) createPortalAt(x, y, z, dimension_, frame);
    const int dx = frame.axis == 0 ? 1 : 0, dz = frame.axis == 0 ? 0 : 1;
    x = frame.x + 0.5 + (frame.width - 1) * 0.5 * dx;
    y = frame.y;
    z = frame.z + 0.5 + (frame.width - 1) * 0.5 * dz;
}

// Mobs that stand in a portal go through as the items do: into the other dimension's saved list, as their save writes them, with the cooldown
// and the arrival flag. A mob that rides or is ridden, or is on a lead, stays (what it is tied to would have to go too, and that is not made),
// and so does the Ender Dragon, whose fight belongs to the End. Every mob's cooldown counts down, whether it moves or not.
void GameSession::tickMobPortals() {
    if (remote_ || !ready_ || dead_ || !mobSim_) return;
    std::vector<int> through, targets;
    for (Mob& m : mobSim_->mobs()) {
        if (m.dead() || m.heartBound || m.species == nullptr) continue;
        const bool tied = m.vehicle != 0 || m.leashed || m.tied || std::string_view(m.species->id) == "ender_dragon";
        const bool ridden = std::any_of(mobSim_->mobs().begin(), mobSim_->mobs().end(), [&m](const Mob& o) { return o.vehicle == m.id; });
        if (tied || ridden) continue;
        int target = -1;
        if (stepEntityPortal(m.box(), m.portalCooldown, target)) {
            through.push_back(m.id);
            targets.push_back(target);
        }
    }
    for (std::size_t k = 0; k < through.size(); ++k) {
        Mob* m = mobSim_->find(through[k]);
        if (m == nullptr) continue;
        const int target = targets[k];
        m->portalArrival = portalDestinationOf(target, m->x, m->y, m->z);
        m->vx = m->vy = m->vz = 0.0;
        NbtTag tag = mobSim_->mobTag(*m);  // (the mob as the save writes it, with its cooldown and its flag)
        const int id = m->id;
        mobSim_->remove([id](const Mob& o) { return o.id == id; });
        DimensionState& dim = dims_[static_cast<std::size_t>(target)];
        if (dim.mobs.type != NbtTag::Type::Compound) dim.mobs = NbtTag::compound();
        std::vector<NbtTag> list;
        if (const NbtTag* existing = dim.mobs.get("mobs"); existing != nullptr && existing->type == NbtTag::Type::List) list = existing->items;
        list.push_back(std::move(tag));
        dim.mobs.put("mobs", NbtTag::ofList(std::move(list)));
    }
}

// The things thrown (an ender pearl, a snowball, a bottle) and the mob shots (arrows, fireballs) that stand in a portal go through as the items
// do: a projectile is an entity the game sends through (Entity.handleInsidePortals). They wait in the other dimension's list and are put back in
// the air when it is entered, with their velocity. A fang an evoker raises is not one of the shots that go through.
void GameSession::tickProjectilePortals() {
    if (remote_ || !ready_ || dead_) return;
    for (std::size_t i = 0; i < potions_.size();) {
        LocalPotion& p = potions_[i];
        int target = -1;
        const Aabb box{p.x - 0.125, p.y - 0.125, p.z - 0.125, p.x + 0.125, p.y + 0.125, p.z + 0.125};
        if (p.dimension != dimension_ || !stepEntityPortal(box, p.portalCooldown, target)) {
            ++i;
            continue;
        }
        LocalPotion moved = p;
        moved.portalArrival = portalDestinationOf(target, moved.x, moved.y, moved.z);
        dims_[static_cast<std::size_t>(target)].thrown.push_back(std::move(moved));
        potions_.erase(potions_.begin() + static_cast<std::ptrdiff_t>(i));
    }
    if (!mobSim_) return;
    std::vector<Projectile>& shots = mobSim_->projectiles();
    for (std::size_t i = 0; i < shots.size();) {
        Projectile& s = shots[i];
        int target = -1;
        const Aabb box{s.x - 0.125, s.y - 0.125, s.z - 0.125, s.x + 0.125, s.y + 0.125, s.z + 0.125};
        if (s.kind == Projectile::Kind::Fangs || s.stuck > 0 || !stepEntityPortal(box, s.portalCooldown, target)) {
            ++i;
            continue;
        }
        Projectile moved = s;
        moved.portalArrival = portalDestinationOf(target, moved.x, moved.y, moved.z);
        dims_[static_cast<std::size_t>(target)].shots.push_back(std::move(moved));
        shots.erase(shots.begin() + static_cast<std::ptrdiff_t>(i));
    }
}

// Once a dimension is entered and its chunks are there: everything that came through a portal into it is put at the matching portal.
void GameSession::placePortalTravellers() {
    for (LocalPotion& p : potions_) {
        if (!p.portalArrival) continue;
        portalArrivalSpot(p.x, p.y, p.z);
        p.xo = p.x;
        p.yo = p.y;
        p.zo = p.z;
        p.portalArrival = false;
    }
    if (mobSim_) {
        for (Projectile& s : mobSim_->projectiles()) {
            if (!s.portalArrival) continue;
            portalArrivalSpot(s.x, s.y, s.z);
            s.xo = s.x;
            s.yo = s.y;
            s.zo = s.z;
            s.portalArrival = false;
        }
    }
    if (mobSim_) {
        for (Mob& m : mobSim_->mobs()) {
            if (!m.portalArrival) continue;
            portalArrivalSpot(m.x, m.y, m.z);
            m.xo = m.x;
            m.yo = m.y;
            m.zo = m.z;
            m.portalArrival = false;
        }
    }
    for (ItemEntity& e : itemEntities_.items()) {
        if (!e.portalArrival) continue;
        portalArrivalSpot(e.x, e.y, e.z);
        e.xo = e.x;
        e.yo = e.y;
        e.zo = e.z;
        e.portalArrival = false;
    }
    for (LocalBoat& boat : localBoats_) {
        if (!boat.portalArrival) continue;
        portalArrivalSpot(boat.body.x, boat.body.y, boat.body.z);
        boat.body.vx = boat.body.vy = boat.body.vz = 0.0;
        boat.xo = boat.body.x;
        boat.yo = boat.body.y;
        boat.zo = boat.body.z;
        boat.portalArrival = false;
    }
    for (LocalMinecart& cart : localMinecarts_) {
        if (!cart.portalArrival) continue;
        portalArrivalSpot(cart.body.x, cart.body.y, cart.body.z);
        cart.body.vx = cart.body.vy = cart.body.vz = 0.0;
        cart.xo = cart.body.x;
        cart.yo = cart.body.y;
        cart.zo = cart.body.z;
        cart.portalArrival = false;
    }
}

void GameSession::liftOutOfBlocks() {
    for (int i = 0; i < 120 && aabbCollides(renderer_.level(), player_.boundingBox()); ++i) player_.setPosition(player_.x, player_.y + 1.0, player_.z);
}

// PortalForcer.findClosestPortal: the portal block nearest to the point, within the radius (the Nether's destination: 16 blocks, the Overworld's 128).
bool GameSession::findClosestPortal(double x, double z, int radius, PortalFrame& out) const {
    const Level& level = renderer_.level();
    const int cx0 = chunkOf(fl(x) - radius), cx1 = chunkOf(fl(x) + radius), cz0 = chunkOf(fl(z) - radius), cz1 = chunkOf(fl(z) + radius);
    const auto portal = registry_->findBlock("nether_portal");
    if (!portal) return false;
    double best = 1.0e18;
    std::array<int, 3> found{0, 0, 0};
    bool any = false;
    for (int cz = cz0; cz <= cz1; ++cz) {
        for (int cx = cx0; cx <= cx1; ++cx) {
            const Chunk* chunk = level.chunk({cx, cz});
            if (chunk == nullptr) continue;
            for (int sy = 0; sy < kSectionCount; ++sy) {
                const SectionPtr& section = chunk->sections[static_cast<std::size_t>(sy)];
                if (!section || section->isUniform()) continue;
                bool maybe = section->packing == Packing::Wide;
                for (const Block b : section->palette) maybe = maybe || registry_->state(b).block == *portal;
                if (!maybe) continue;
                for (int ly = 0; ly < 16; ++ly) {
                    for (int lz = 0; lz < 16; ++lz) {
                        for (int lx = 0; lx < 16; ++lx) {
                            if (registry_->state(section->at(lx, ly, lz)).block != *portal) continue;
                            // PoiManager.getInSquare: the portal blocks within the radius along each axis (a square, not a circle), measured in
                            // whole blocks from the block the point is in; the nearest of them wins.
                            const int bx = cx * 16 + lx, bz = cz * 16 + lz;
                            if (std::abs(bx - fl(x)) > radius || std::abs(bz - fl(z)) > radius) continue;
                            const double dx = bx - fl(x), dz = bz - fl(z);
                            const double d = dx * dx + dz * dz;
                            const int y = kMinY + sy * 16 + ly;
                            if (d < best || (d == best && y < found[1])) {
                                best = d;
                                found = {cx * 16 + lx, y, cz * 16 + lz};
                                any = true;
                            }
                        }
                    }
                }
            }
        }
    }
    if (!any) return false;
    // The frame it belongs to: from the lowest portal block of its column, along its axis.
    const Block b = level.block(found[0], found[1], found[2]);
    const int axis = registry_->get(b, "axis") == "x" ? 0 : 1;
    int y = found[1];
    while (isBlockNamed(level.block(found[0], y - 1, found[2]), "nether_portal")) --y;
    return findPortalFrame(found[0], y, found[2], axis, out);
}

// EnderEyeItem: twelve end portal frames in a ring round a 3 by 3 square, every one with its eye in, and the square fills with the portal into the End.
void GameSession::tryActivateEndPortal(int x, int y, int z) {
    const auto portal = registry_->find("end_portal");
    if (!portal) return;
    const Level& level = renderer_.level();
    const auto filledFrame = [&](int px, int pz) {
        const Block b = level.block(px, y, pz);
        return isBlockNamed(b, "end_portal_frame") && registry_->get(b, "eye") == "true";
    };
    for (int cx = x - 3; cx <= x + 3; ++cx) {
        for (int cz = z - 3; cz <= z + 3; ++cz) {
            bool ring = true;
            for (int i = -1; i <= 1 && ring; ++i) {
                ring = filledFrame(cx + 2, cz + i) && filledFrame(cx - 2, cz + i) && filledFrame(cx + i, cz + 2) && filledFrame(cx + i, cz - 2);
            }
            if (!ring) continue;
            portalEdit_ = true;
            for (int dx = -1; dx <= 1; ++dx) {
                for (int dz = -1; dz <= 1; ++dz) setBlock(cx + dx, y, cz + dz, *portal);
            }
            portalEdit_ = false;
            // EnderEyeItem: the level event 1038 is global (ServerLevel.globalLevelEvent), so it is heard everywhere at full strength while
            // global_sound_events is on; with the rule off nothing plays (LevelEventHandler.levelEvent has no case for 1038).
            if (gameRuleOn("global_sound_events")) playWorldSound("block.end_portal.spawn", SoundSource::Blocks, 1.0f, 1.0f);
            return;
        }
    }
}

// PortalForcer.createPortal: a frame of obsidian four wide and five high with a platform of obsidian under and in front of it, at the best open place near the point.
void GameSession::createPortalAt(double x, double yHint, double z, int dimension, PortalFrame& out) {
    const Level& level = renderer_.level();
    const int bx = fl(x), bz = fl(z);
    const int top = dimension == 1 ? 118 : std::min(kMaxY - 6, 300), bottom = dimension == 1 ? 33 : kMinY + 6;
    int bestX = bx, bestY = std::clamp(fl(yHint), bottom, top), bestZ = bz;
    double best = 1.0e18;
    bool found = false;
    const auto openAt = [&](int px, int py, int pz) {  // room for the frame (4 wide along x, 5 high) with ground under it
        for (int a = -1; a <= 2; ++a) {
            for (int h = 0; h <= 3; ++h) {
                const Block b = level.block(px + a, py + h, pz);
                if (mobBlocks(b) || mobHazard(b)) return false;
            }
        }
        for (int a = -1; a <= 2; ++a) {
            if (!mobBlocks(level.block(px + a, py - 1, pz))) return false;
        }
        return true;
    };
    for (int dz = -16; dz <= 16; ++dz) {
        for (int dx = -16; dx <= 16; ++dx) {
            const int px = bx + dx, pz = bz + dz;
            if (!level.isLoaded(px, pz)) continue;
            for (int py = top; py >= bottom; --py) {
                if (!openAt(px, py, pz)) continue;
                const double score = static_cast<double>(dx * dx + dz * dz) * 4.0 + std::abs(py - yHint);
                if (score < best) {
                    best = score;
                    bestX = px;
                    bestY = py;
                    bestZ = pz;
                    found = true;
                }
                break;  // (the highest place in a column that has room: the lower ones are caves)
            }
        }
    }
    if (!found) bestY = std::clamp(fl(yHint), bottom + 1, top - 1);
    const auto obsidian = registry_->find("obsidian");
    const auto portal = registry_->find("nether_portal");
    if (!obsidian || !portal) return;
    portalEdit_ = true;
    const Block lit = registry_->with(*portal, "axis", "x");
    for (int a = -1; a <= 2; ++a) {
        for (int h = -1; h <= 3; ++h) {
            const bool frame = a == -1 || a == 2 || h == -1 || h == 3;
            setBlock(bestX + a, bestY + h, bestZ, frame ? *obsidian : lit);
        }
    }
    // The platform: obsidian in front of the portal and behind it, and the room above it cleared (so the player does not arrive in a wall).
    for (int a = -1; a <= 2; ++a) {
        for (const int side : {-1, 1}) {
            setBlock(bestX + a, bestY - 1, bestZ + side, *obsidian);
            for (int h = 0; h <= 3; ++h) setBlock(bestX + a, bestY + h, bestZ + side, Block::Air);
        }
    }
    portalEdit_ = false;
    out = {bestX, bestY, bestZ, 0, 2, 3};
    out.x = bestX;
}

void GameSession::arriveByPortal(double x, double y, double z) {
    PortalFrame frame;
    const int radius = dimension_ == 1 ? 16 : 128;
    if (!findClosestPortal(x, z, radius, frame)) createPortalAt(x, y, z, dimension_, frame);
    const int dx = frame.axis == 0 ? 1 : 0, dz = frame.axis == 0 ? 0 : 1;
    // In the middle of the opening, at its bottom, facing out of it.
    player_.setPosition(frame.x + 0.5 + (frame.width - 1) * 0.5 * dx, static_cast<double>(frame.y), frame.z + 0.5 + (frame.width - 1) * 0.5 * dz);
    if (frame.axis == 0) player_.yaw = player_.yawO = 0.0f;  // (along z)
    else player_.yaw = player_.yawO = 90.0f;
    player_.vx = player_.vy = player_.vz = 0.0;
    liftOutOfBlocks();
    portalLocked_ = true;
}

// An obsidian floor of five by five with room above it, at the End's spawn point, and the player on it facing west.
void GameSession::placeEndPlatform() {
    const auto obsidian = registry_->find("obsidian");
    if (!obsidian) return;
    for (int dz = -2; dz <= 2; ++dz) {
        for (int dx = -2; dx <= 2; ++dx) {
            for (int dy = -1; dy <= 2; ++dy) setBlock(100 + dx, 48 + dy, dz, dy < 0 ? *obsidian : Block::Air);
        }
    }
    player_.setPosition(100.5, 49.0, 0.5);
    player_.yaw = player_.yawO = 90.0f;
    player_.pitch = player_.pitchO = 0.0f;
    player_.vx = player_.vy = player_.vz = 0.0;
    portalLocked_ = true;
}

// Out of the End by its exit portal: the Overworld, at the spawn (or where the player's bed is).
// WinScreen: stepping into the exit portal of the End ends the game. The player is put back at the Overworld's
// spawn (ServerPlayer.respawn when the credits close; doing it here also leaves the saved world at the spawn)
// and the client opens the end credits over it.
void GameSession::returnFromEnd() {
    if (winRequested_) return;
    travelTo(spawnDimension_, spawn_[0], spawn_[1], spawn_[2], false);
    winRequested_ = true;
}

// The purple that fills the screen in a nether portal (Gui.renderPortalOverlay): the portal's own picture, stretched over the screen, stronger the longer the player stands there.
void GameSession::drawPortalOverlay(GuiGraphics& g, int guiWidth, int guiHeight) {
    const float strength = portalOverlay(static_cast<float>(partialTick_));
    if (strength <= 0.001f || guiHeight <= 0) return;
    const Texture2D& tex = g.textures().get("block/nether_portal.png");
    if (tex.width() <= 0) return;
    float alpha = std::min(1.0f, strength);
    if (alpha < 1.0f) alpha = alpha * alpha * alpha * alpha * 0.8f + 0.2f;
    const std::uint32_t color = (static_cast<std::uint32_t>(alpha * 255.0f) << 24) | 0x00FFFFFFu;
    g.blit(tex, 0, 0, 0.0f, 0.0f, guiWidth, guiHeight, tex.width(), tex.width(), tex.width(), tex.height(), color);
}


}  // namespace falcon
