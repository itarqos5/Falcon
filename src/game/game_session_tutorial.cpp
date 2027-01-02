#include "falcon/game/game_session.hpp"

#include "falcon/game/key_mappings.hpp"
#include "falcon/world/block_registry.hpp"
#include "falcon/world/block_tags.hpp"
#include "falcon/world/item_registry.hpp"
#include "falcon/world/recipes.hpp"

#include <algorithm>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace falcon {

// What the tutorial's steps ask of the world, answered from this session (Tutorial.Host). The mode is survival only (the game's
// GameType.SURVIVAL, not adventure), the tags are the game's item and block tags, and the statistics are the ones addStat keeps.
Tutorial::Host GameSession::tutorialHost() {
    Tutorial::Host host;
    host.isSurvival = [this] { return gameType() == 0; };
    const auto itemTagged = [this](const ItemStack& stack, std::string_view tag) {
        if (!itemTags_ || stack.isEmpty()) return false;
        const std::vector<std::uint16_t>& members = itemTags_->items(tag);
        return std::find(members.begin(), members.end(), itemId(stack.item)) != members.end();
    };
    host.itemIsTagged = itemTagged;
    // Inventory.contains: any slot of the inventory holds an item of the tag.
    host.inventoryHas = [this, itemTagged](std::string_view tag) {
        for (int slot = 0; slot < inventory_.size(); ++slot) {
            if (itemTagged(inventory_.item(slot), tag)) return true;
        }
        return false;
    };
    // FindTreeTutorialStepInstance.hasPunchedTreesPreviously: a block of the tag has been mined (its "mined/" statistic is above 0).
    host.minedAnyBlockIn = [this](std::string_view tag) {
        if (!blockTags_) return false;
        const std::vector<BlockType>& blocks = registry_->blocks();
        for (std::size_t index = 0; index < blocks.size(); ++index) {
            if (blockTags_->contains(tag, index) && stat("mined/" + blocks[index].name) > 0) return true;
        }
        return false;
    };
    // CraftPlanksTutorialStep.hasCraftedPlanksPreviously: an item of the tag has been crafted ("crafted/" above 0).
    host.craftedAnyItemIn = [this](std::string_view tag) {
        if (!itemTags_) return false;
        for (const std::uint16_t id : itemTags_->items(tag)) {
            if (stat("crafted/" + itemRegistry().item(static_cast<Item>(id)).name) > 0) return true;
        }
        return false;
    };
    host.blockIsTagged = [this](std::size_t blockIndex, std::string_view tag) { return blockTags_ && blockTags_->contains(tag, blockIndex); };
    host.text = [this](std::string_view key) { return services_.language.get(std::string(key)); };
    host.keyName = [this](std::string_view action) {
        return keyDisplayName(services_.options.keyBindings.key(keyMappingIndex(action)), services_.language);
    };
    // Tutorial.setStep saves the options; here the step goes into the options in memory, and the file is written when the client saves its settings
    // (when a screen is left or the game closes), as the other options are.
    host.saveStep = [this](TutorialStep step) { services_.options.tutorialStep = step; };
    return host;
}

// Minecraft.tick: Tutorial.onLookAt (the block under the crosshair), then the player's input (LocalPlayer.aiStep: Tutorial.onInput), then Tutorial.tick.
// The tutorial is made on the first tick, when the world has its blocks and tags.
void GameSession::tickTutorial(const PlayerInput& input) {
    if (!tutorial_) tutorial_ = std::make_unique<Tutorial>(advancementToasts_, tutorialHost());
    if (target_) {
        tutorial_->onLookAtBlock(static_cast<std::size_t>(registry_->state(renderer_.level().block(target_->x, target_->y, target_->z)).block));
    }
    tutorial_->onInput(input.forward, input.backward, input.left, input.right, input.jump);
    tutorial_->tick(true, services_.options.tutorialStep);
}

// Minecraft.handleKeybinds: the inventory key opens the player's inventory (Tutorial.onOpenInventory).
void GameSession::onInventoryOpened() {
    if (tutorial_) tutorial_->onOpenInventory();
}

}  // namespace falcon
