#pragma once

#include <array>

namespace falcon {

// What a sulfur cube is like with a block inside it (data/minecraft/sulfur_cube_archetype): the attributes its modifiers leave it with, how a blow
// sends it flying, and what else the block does. A cube's Mob::variant is one more than its archetype's place here (0: no block).
struct SulfurArchetype {
    const char* name;
    const char* tag;  // the item tag of the blocks that make it
    float bounciness, friction, airDrag, knockbackResistance, horizontalPower, verticalPower;
    bool buoyant;
    float contactDamage;
    int fuse;  // 0: it does not explode
    float power;
};

inline constexpr std::array<SulfurArchetype, 12> kSulfurArchetypes{{
    {"bouncy", "sulfur_cube_archetype/bouncy", 0.9f, 0.3f, 0.01f, -2.0f, 0.4125f, 0.105f, true, 0.0f, 0, 0.0f},
    {"explosive", "sulfur_cube_archetype/explosive", 0.5f, 0.3f, 0.3f, -1.0f, 0.4125f, 0.09f, true, 0.0f, 120, 3.0f},
    {"fast_flat", "sulfur_cube_archetype/fast_flat", 0.5f, 0.2f, 0.01f, -1.0f, 0.9125f, 0.09f, false, 0.0f, 0, 0.0f},
    {"fast_sliding", "sulfur_cube_archetype/fast_sliding", 0.1f, 0.05f, 0.01f, 0.5f, 0.6625f, 0.09f, false, 0.0f, 0, 0.0f},
    {"high_resistance", "sulfur_cube_archetype/high_resistance", 0.2f, 1.0f, 0.01f, 0.7f, 0.4125f, 0.09f, false, 0.0f, 0, 0.0f},
    {"hot", "sulfur_cube_archetype/hot", 0.5f, 0.3f, 0.1f, -1.0f, 0.4125f, 0.09f, true, 1.0f, 0, 0.0f},
    {"light", "sulfur_cube_archetype/light", 1.0f, 0.3f, 1.8f, -1.0f, 0.4125f, 0.18f, true, 0.0f, 0, 0.0f},
    {"regular", "sulfur_cube_archetype/regular", 0.5f, 0.3f, 0.1f, -1.0f, 0.4125f, 0.09f, true, 0.0f, 0, 0.0f},
    {"slow_bouncy", "sulfur_cube_archetype/slow_bouncy", 0.6f, 0.3f, 0.05f, 0.4f, 0.4125f, 0.24f, false, 0.0f, 0, 0.0f},
    {"slow_flat", "sulfur_cube_archetype/slow_flat", 0.4f, 0.4f, 0.1f, 0.5f, 0.4125f, 0.105f, false, 0.0f, 0, 0.0f},
    {"slow_sliding", "sulfur_cube_archetype/slow_sliding", 0.1f, 0.05f, 0.01f, 0.8f, 0.4125f, 0.09f, false, 0.0f, 0, 0.0f},
    {"sticky", "sulfur_cube_archetype/sticky", 0.0f, 2.0f, 0.01f, -2.0f, 0.4125f, 0.09f, false, 0.0f, 0, 0.0f},
}};

}  // namespace falcon
