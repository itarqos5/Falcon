// The world border: /worldborder (WorldBorderCommand), what the border does to the player (WorldBorder, LivingEntity.baseTick), and its wall.

#include "command_runner.hpp"

#include "falcon/world/day_cycle.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace falcon {

namespace {

constexpr double kMaxBorderSize = 59999968.0;  // WorldBorder.MAX_SIZE
constexpr double kMaxCentre = 29999984.0;      // WorldBorder.MAX_CENTER_COORDINATE

// String.format's "%.<places>f", as the command's answers write their numbers.
std::string fixed(double v, int places) {
    char buf[64];
    std::snprintf(buf, sizeof buf, "%.*f", places, v);
    return buf;
}

}  // namespace

// Its width now: a resize in progress goes linearly from one size to the other (WorldBorder's moving extent).
double GameSession::WorldBorder::sizeAt(long long tick) const {
    if (tick >= endTick || endTick <= startTick) return to;
    return from + (to - from) * static_cast<double>(tick - startTick) / static_cast<double>(endTick - startTick);
}

void GameSession::tickBorder() {
    const double half = border_.sizeAt(gameTime_) * 0.5;
    const double minX = border_.x - half, maxX = border_.x + half, minZ = border_.z - half, maxZ = border_.z + half;
    // How far inside the nearest edge the player stands (below zero: outside).
    const double distance = std::min({player_.x - minX, maxX - player_.x, player_.z - minZ, maxZ - player_.z});
    const double halfWidth = 0.3;
    // It holds back whoever walks into it from inside, as its collision shape does; one already well outside is left there and hurt.
    if (borderDistance_ >= 0.0 && distance < halfWidth && !player_.spectator) {
        if (player_.x < minX + halfWidth || player_.x > maxX - halfWidth) {
            player_.x = std::clamp(player_.x, minX + halfWidth, std::max(minX + halfWidth, maxX - halfWidth));
            player_.vx = 0.0;
        }
        if (player_.z < minZ + halfWidth || player_.z > maxZ - halfWidth) {
            player_.z = std::clamp(player_.z, minZ + halfWidth, std::max(minZ + halfWidth, maxZ - halfWidth));
            player_.vz = 0.0;
        }
        borderDistance_ = std::max(0.0, distance);
        return;
    }
    borderDistance_ = distance;
    const double beyond = distance + border_.safeZone;
    if (beyond < 0.0 && border_.damagePerBlock > 0.0 && survivalBars() && !dead_) {
        const double amount = std::max(1.0, std::floor(-beyond * border_.damagePerBlock));
        hurt(static_cast<float>(amount), false, true, DamageKind::Generic, "outsideBorder");
    }
}

// WorldBorderRenderer: a wall of the forcefield picture where the edge is within the render distance, stronger the nearer it is (blue while it
// stands, red while it closes in, green while it grows), in tiles two blocks square that drift down it.
void GameSession::renderWorldBorder(const std::array<double, 3>& camPos) {
    if (!mobs_) return;
    const double half = border_.sizeAt(gameTime_) * 0.5;
    const double minX = border_.x - half, maxX = border_.x + half, minZ = border_.z - half, maxZ = border_.z + half;
    const double reach = static_cast<double>(renderDistance()) * 16.0;
    const double nearest = std::max(0.0, std::min({std::abs(camPos[0] - minX), std::abs(maxX - camPos[0]), std::abs(camPos[2] - minZ), std::abs(maxZ - camPos[2])}));
    if (nearest >= reach) return;
    const bool moving = gameTime_ < border_.endTick && border_.from != border_.to;
    const int rgb = !moving ? 0x20A0FF : border_.to > border_.from ? 0x40FF80 : 0xFF3030;
    const float strength = static_cast<float>(std::pow(1.0 - nearest / reach, 4.0));
    const std::array<float, 3> colour = {strength * static_cast<float>((rgb >> 16) & 255) / 255.0f, strength * static_cast<float>((rgb >> 8) & 255) / 255.0f,
                                         strength * static_cast<float>(rgb & 255) / 255.0f};
    constexpr double kTile = 2.0, kSpan = 48.0;  // (a tile's side, and how far to each side of the camera the wall is built)
    const double drift = std::fmod((static_cast<double>(gameTime_) + partialTick_) / 60.0, 1.0) * kTile;
    const double bottom = std::floor((camPos[1] - kSpan) / kTile) * kTile - drift;
    std::vector<std::array<float, 5>> corners;
    // One wall: the plane `axis` (0: x, 2: z) = `at`, running along the other from `from` to `to`.
    const auto wall = [&](int axis, double at, double from, double to) {
        const int other = 2 - axis;
        if (std::abs(camPos[static_cast<std::size_t>(axis)] - at) >= reach) return;
        const double start = std::max(from, std::floor((camPos[static_cast<std::size_t>(other)] - kSpan) / kTile) * kTile);
        const double end = std::min(to, camPos[static_cast<std::size_t>(other)] + kSpan);
        for (double a = start; a < end; a += kTile) {
            const double b = std::min(a + kTile, end);
            const float u = static_cast<float>((b - a) / kTile);
            for (double y = bottom; y < camPos[1] + kSpan; y += kTile) {
                const auto corner = [&](double along, double up, float cu, float cv) {
                    std::array<double, 3> p = {0.0, up, 0.0};
                    p[static_cast<std::size_t>(axis)] = at;
                    p[static_cast<std::size_t>(other)] = along;
                    corners.push_back({static_cast<float>(p[0] - camPos[0]), static_cast<float>(p[1] - camPos[1]), static_cast<float>(p[2] - camPos[2]), cu, cv});
                };
                corner(a, y + kTile, 0.0f, 0.0f);
                corner(b, y + kTile, u, 0.0f);
                corner(b, y, u, 1.0f);
                corner(a, y, 0.0f, 1.0f);
            }
        }
    };
    wall(0, minX, minZ, maxZ);
    wall(0, maxX, minZ, maxZ);
    wall(2, minZ, minX, maxX);
    wall(2, maxZ, minX, maxX);
    mobs_->renderBorderWall(renderer_.viewProjection(), corners, colour);
}

void CommandRunner::worldBorderCommand() {
    GameSession::WorldBorder& border = s.border_;
    const double size = border.sizeAt(s.gameTime_);
    const auto number = [](double v) { return fixed(v, 1); };
    if (has("get")) {
        result = static_cast<int>(std::floor(size + 0.5));
        return say(tr("commands.worldborder.get", {std::to_string(result)}));
    }
    if (has("center")) {
        const std::string pos = arg("pos");
        const std::size_t space = pos.find(' ');
        if (space == std::string::npos) return fail(tr("argument.pos2d.incomplete"));
        const auto read = [](const std::string& word, double base) {
            if (!word.empty() && word[0] == '~') return base + std::atof(word.c_str() + 1);
            const double v = std::atof(word.c_str());
            return word.find('.') == std::string::npos ? v + 0.5 : v;  // (a whole number means the middle of that block)
        };
        const double x = read(pos.substr(0, space), origin.x), z = read(pos.substr(space + 1), origin.z);
        if (x == border.x && z == border.z) return fail(tr("commands.worldborder.center.failed"));
        if (std::abs(x) > kMaxCentre || std::abs(z) > kMaxCentre) return fail(tr("commands.worldborder.set.failed.far", {number(kMaxCentre)}));
        border.x = x;
        border.z = z;
        s.borderDistance_ = -1.0;  // (moved under the player: whoever is now outside is outside)
        return say(tr("commands.worldborder.center.success", {fixed(x, 2), fixed(z, 2)}));
    }
    if (has("damage")) {
        if (has("amount")) {
            const double amount = std::atof(arg("damagePerBlock").c_str());
            if (amount == border.damagePerBlock) return fail(tr("commands.worldborder.damage.amount.failed"));
            border.damagePerBlock = amount;
            return say(tr("commands.worldborder.damage.amount.success", {fixed(amount, 2)}));
        }
        const double distance = std::atof(arg("distance").c_str());
        if (distance == border.safeZone) return fail(tr("commands.worldborder.damage.buffer.failed"));
        border.safeZone = distance;
        return say(tr("commands.worldborder.damage.buffer.success", {fixed(distance, 2)}));
    }
    if (has("warning")) {
        // (kept and reported; the warning tint itself is not drawn)
        const bool time = has("time");
        int value = std::atoi(arg("distance").c_str());
        if (time) {
            const auto ticks = daycycle::parseTime(arg("time"));
            if (!ticks) return fail("Invalid time '" + arg("time") + "'");
            value = static_cast<int>(*ticks);
        }
        int& kept = time ? border.warningTime : border.warningBlocks;
        const std::string key = std::string("commands.worldborder.warning.") + (time ? "time" : "distance");
        if (kept == value) return fail(tr(key + ".failed"));
        kept = value;
        result = value;
        return say(tr(key + ".success", {std::to_string(time ? value / 20 : value)}));
    }
    const double wanted = std::atof(arg("distance").c_str()) + (has("add") ? size : 0.0);
    long long ticks = 0;
    if (find("time") != nullptr) {
        const auto parsed = daycycle::parseTime(arg("time"));
        if (!parsed) return fail("Invalid time '" + arg("time") + "'");
        ticks = static_cast<long long>(*parsed);
    }
    if (wanted == size) return fail(tr("commands.worldborder.set.failed.nochange"));
    if (wanted < 1.0) return fail(tr("commands.worldborder.set.failed.small"));
    if (wanted > kMaxBorderSize) return fail(tr("commands.worldborder.set.failed.big", {number(kMaxBorderSize)}));
    border.from = ticks > 0 ? size : wanted;
    border.to = wanted;
    border.startTick = s.gameTime_;
    border.endTick = s.gameTime_ + ticks;
    result = static_cast<int>(wanted - size);
    if (ticks == 0) return say(tr("commands.worldborder.set.immediate", {number(wanted)}));
    say(tr(wanted > size ? "commands.worldborder.set.grow" : "commands.worldborder.set.shrink", {number(wanted), std::to_string(ticks / 20)}));
}

}  // namespace falcon
