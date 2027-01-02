// What a shot does to the block it comes to (Block.onProjectileHit). The target block is redstone's own (world/redstone.cpp).
#include "falcon/world/block_physics.hpp"

#include <string>

namespace falcon {

void BlockPhysics::projectileHit(int x, int y, int z, int face, double hitY, bool burning) {
    if (!level_.isLoaded(x, z) || !host_.setBlock) return;
    const Block b = block(x, y, z);
    const std::string& name = registry_.type(b).name;
    const auto play = [&](const char* event, float volume) {
        if (host_.sound) host_.sound(event, volume, 1.0f, x + 0.5, y + 0.5, z + 0.5);
    };
    if (name == "bell") {
        // BellBlock.isProperHit: a side, not above the bell's shoulder, and the side the way the bell is hung lets it swing.
        if (face == 2 || face == 3 || hitY - y > 0.8124) return;
        const std::string_view facing = registry_.get(b, "facing"), attachment = registry_.get(b, "attachment");
        const bool sameAxis = (facing == "east" || facing == "west") == (face == 0 || face == 1);
        const bool rings = attachment == "floor" ? sameAxis : attachment == "ceiling" || !sameAxis;
        // BellBlock.onHit (the shot's own hit, with the side it struck): the bell rings and swings away from that side.
        if (rings) {
            play("block.bell.use", 2.0f);
            if (host_.ringBell) host_.ringBell(x, y, z, face);
        }
        return;
    }
    if (name == "chorus_flower") {  // ChorusFlowerBlock.onProjectileHit: the shot breaks it off
        play("block.chorus_flower.death", 1.0f);
        host_.setBlock(x, y, z, Block::Air);
        return;
    }
    if (name == "amethyst_block") {  // AmethystSoundUtils.onProjectileHit: any shot rings the block, at volume 1 and a pitch of 0.5 plus 1.2 of a random
        if (host_.sound) host_.sound("block.amethyst_block.chime", 1.0f, 0.5f + nextFloat() * 1.2f, x + 0.5, y + 0.5, z + 0.5);
        return;
    }
    if (name == "big_dripleaf") {  // BigDripleafBlock.onProjectileHit: setTiltAndScheduleTick(FULL, BIG_DRIPLEAF_TILT_DOWN), whatever the tilt was
        host_.setBlock(x, y, z, registry_.with(b, "tilt", "full"));
        if (host_.sound) host_.sound("block.big_dripleaf.tilt_down", 1.0f, 0.8f + nextFloat() * 0.4f, x + 0.5, y + 0.5, z + 0.5);
        schedule(x, y, z, 100);  // BigDripleafBlock.DELAY_UNTIL_NEXT_TILT_STATE: a full tilt waits 100 ticks before it comes up
        return;
    }
    if (!burning) return;
    if (name == "tnt") {  // TntBlock.onProjectileHit
        if (host_.setBlock(x, y, z, Block::Air)) primeTnt(x, y, z);
        return;
    }
    // CampfireBlock and AbstractCandleBlock.onProjectileHit: a burning shot lights an unlit, dry one.
    const bool candle = name == "candle" || name.ends_with("_candle");
    if ((candle || name.ends_with("campfire")) && registry_.get(b, "lit") == "false" && registry_.get(b, "waterlogged") != "true") {
        host_.setBlock(x, y, z, registry_.with(b, "lit", "true"));
    }
}

}  // namespace falcon
