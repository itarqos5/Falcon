// A mannequin's look: the skin its "profile" tag names (the properties a /fetchprofile answer carries, or an account's id), fetched the same
// way the player's own is.
#include <cstdio>
#include <memory>
#include <string>

#include "falcon/assets/nbt.hpp"
#include "falcon/game/game_session.hpp"
#include "falcon/net/skin_fetcher.hpp"
#include "falcon/world/mob.hpp"

namespace falcon {

void GameSession::mannequinSkin(const Mob& mob, MobPose& pose) {
    pose.stance = mob.stance;
    const NbtTag* profile = mob.profile.get();
    if (profile == nullptr || profile->type != NbtTag::Type::Compound) return;
    std::string hash;
    if (const NbtTag* properties = profile->get("properties")) {
        for (const NbtTag& property : properties->items) {
            if (property.getString("name") != "textures") continue;
            if (const auto info = net::parseTexturesProperty(property.getString("value"))) {
                if (!localSkins_) localSkins_ = std::make_unique<net::SkinFetcher>();
                localSkins_->request(*info);
                hash = info->hash;
            }
        }
    }
    if (hash.empty()) {
        if (const NbtTag* id = profile->get("id"); id != nullptr && id->numbers.size() == 4) {
            char hex[33];
            for (std::size_t i = 0; i < 4; ++i) std::snprintf(hex + i * 8, 9, "%08x", static_cast<unsigned>(id->numbers[i]));
            if (!localSkins_) localSkins_ = std::make_unique<net::SkinFetcher>();
            if (const auto info = localSkins_->profileSkin(hex)) hash = info->hash;
            else localSkins_->requestProfile(hex);  // (asked once, however often this is called)
        }
    }
    if (const auto texture = skinTextures_.find(hash); texture != skinTextures_.end()) {
        pose.skin = texture->second.get();
        pose.variant = skinSlim_[hash] ? 1 : 0;  // (the arms of three pixels)
    }
}

}  // namespace falcon
