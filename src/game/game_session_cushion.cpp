// The cushion item (CushionItem.useOn): it goes on the top of what is looked at, turned to the player's quarter.
#include <cmath>
#include <string>

#include "falcon/game/game_session.hpp"
#include "falcon/world/breeding.hpp"
#include "falcon/world/mob.hpp"

namespace falcon {

bool GameSession::placeCushion(ItemStack& stack, const std::array<double, 3>& eye, const std::array<double, 3>& look) {
    if (remote_ || stack.isEmpty() || !target_ || !mobSim_) return false;
    const std::string name = stack.type().name;
    if (!name.ends_with("_cushion") || target_->face != kUp) return false;
    const std::array<int, 3> cell = target_->placePosition();
    const double top = eye[1] + look[1] * target_->distance;  // (the height of the surface that was clicked: a slab's is half way)
    const double x = cell[0] + 0.5, z = cell[2] + 0.5;
    for (const Mob& m : mobSim_->mobs()) {
        if (!m.dead() && std::string_view(m.species->id) == "cushion" && std::abs(m.x - x) < 1.0 && std::abs(m.z - z) < 1.0 && std::abs(m.y - top) < 0.25) return false;
    }
    Mob* made = mobSim_->spawn("cushion", x, top, z, /*persistent=*/true);
    if (made == nullptr) return false;
    for (std::size_t i = 0; i < kAnimalDyes.size(); ++i) {
        if (name == std::string(kAnimalDyes[i].name) + "_cushion") made->variant = static_cast<int>(i);
    }
    made->yaw = made->yawo = std::floor((static_cast<float>(player_.yaw) + 45.0f) / 90.0f) * 90.0f;
    const std::array<double, 3> where = {x, top, z};
    playWorldSound("entity.cushion.place", SoundSource::Blocks, 0.75f, 0.8f, &where);
    if (!creative()) {
        stack.shrink(1);
        if (stack.isEmpty()) stack = ItemStack();
    }
    return true;
}

}  // namespace falcon
