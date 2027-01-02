#pragma once

#include "falcon/assets/image.hpp"

#include <optional>
#include <string>
#include <string_view>

namespace falcon {

class ResourceManager;

// The pictures of patterned banners and shields, which the game draws in layers over one model (BannerRenderer.submitPatterns,
// ShieldSpecialRenderer): here the layers are put together into one picture, named by what is on it.
namespace banner_art {

// The picture for an item's components: "entity/banner~<base>~<color.pattern+...>" for a banner with layers, "entity/shield~..."
// for a shield with a banner on it, "" when the plain picture will do. `item` is the item's name without its namespace.
[[nodiscard]] std::string pathFor(std::string_view item, std::string_view components);
[[nodiscard]] bool isArtPath(std::string_view path);
[[nodiscard]] std::optional<Image> compose(const ResourceManager& resources, std::string_view path);

}  // namespace banner_art
}  // namespace falcon
