// The arrows that stuck in the player (LivingEntity.arrowCount): a mob's arrow that hits the player stays in the body for a while, one leaving at a
// time (LivingEntity.tick), and the body draws each one (ArrowLayer).
#include "falcon/game/game_session.hpp"
#include "game_session_internal.hpp"

namespace falcon {

void GameSession::advanceStuckArrows() {
    // With no arrow in the player there is nothing to count down: the clock just catches up.
    if (playerArrows_ <= 0) {
        arrowsTick_ = gameTime_;
        return;
    }
    // LivingEntity.tick, once per tick since the last time: the timer starts at 20 * (30 - count) when it is not running, and one arrow leaves when it
    // runs out. A stuck arrow goes, and the next one waits for its own timer.
    while (arrowsTick_ < gameTime_ && playerArrows_ > 0) {
        ++arrowsTick_;
        if (playerArrowTime_ <= 0) playerArrowTime_ = 20 * (30 - playerArrows_);
        --playerArrowTime_;
        if (playerArrowTime_ <= 0) --playerArrows_;
    }
    if (playerArrows_ <= 0) arrowsTick_ = gameTime_;
}

}  // namespace falcon
