#pragma once

// A mob a structure's template holds (a village's villagers, golem and animals, a bastion's piglins), waiting for its chunk to be played
// for the first time, when Mobs::populateChunks makes it. What the game re-rolls in finalizeSpawn (coats, colours, a villager's type) is not kept.

#include "falcon/assets/nbt.hpp"

#include <array>
#include <memory>
#include <string>

namespace falcon {

struct PendingMob {
    double x = 0.0, y = 0.0, z = 0.0;
    std::string id;          // without "minecraft:"
    std::string profession;  // a villager's, empty for none
    std::string mainHand;    // the item in its hand, without "minecraft:", empty for none
    std::string color;       // a cushion's dye
    // An armour stand's: what it wears (head, chest, legs, feet) and the turn of its head and body.
    std::array<std::string, 4> armor;
    std::array<float, 6> pose{};
    float yaw = 0.0f;
    int age = 0;             // below 0: a baby
    bool persistent = false;
    // The whole entity as a world saved by Minecraft keeps it (entities/r.X.Z.mca), null for a structure's.
    std::shared_ptr<const NbtTag> saved;
};

}  // namespace falcon
