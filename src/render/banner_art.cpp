#include "falcon/render/banner_art.hpp"

#include "falcon/assets/resource_manager.hpp"
#include "falcon/world/components.hpp"
#include "falcon/world/dye.hpp"

#include <algorithm>
#include <cstdint>

namespace falcon::banner_art {

namespace {

constexpr std::size_t kMaxLayers = 16;  // BannerRenderer.MAX_PATTERNS

std::string_view unquoted(std::string_view text) {
    if (text.size() >= 2 && text.front() == '"') text = text.substr(1, text.size() - 2);
    if (text.starts_with("minecraft:")) text.remove_prefix(10);
    return text;
}

int dyeOf(std::string_view name) {
    for (int i = 0; i < 16; ++i) {
        if (name == dye::kNames[i]) return i;
    }
    return -1;
}

// `over`, in the dye's colour, on top of `base`.
void layer(Image& base, const std::optional<Image>& over, int colour) {
    if (!over || over->width != base.width || over->height != base.height) return;
    const std::uint32_t rgb = dye::kTextureColor[colour];
    const int tint[3] = {static_cast<int>((rgb >> 16) & 0xFF), static_cast<int>((rgb >> 8) & 0xFF), static_cast<int>(rgb & 0xFF)};
    for (std::size_t i = 0; i + 3 < base.rgba.size(); i += 4) {
        const int a = over->rgba[i + 3];
        if (a == 0) continue;
        for (int c = 0; c < 3; ++c) {
            const int top = over->rgba[i + c] * tint[c] / 255;
            base.rgba[i + c] = static_cast<unsigned char>((top * a + base.rgba[i + c] * (255 - a)) / 255);
        }
        base.rgba[i + 3] = static_cast<unsigned char>(std::max<int>(base.rgba[i + 3], a));
    }
}

}  // namespace

std::string pathFor(std::string_view item, std::string_view components) {
    if (item.starts_with("minecraft:")) item.remove_prefix(10);
    const bool shield = item == "shield";
    if (components.empty() || (!shield && !item.ends_with("_banner"))) return {};
    std::string layers;
    std::size_t count = 0;
    for (const std::string_view entry : compoundsOf(componentValue(components, "banner_patterns"))) {
        const std::string_view pattern = unquoted(compoundField(entry, "pattern"));
        const std::string_view colour = unquoted(compoundField(entry, "color"));
        if (count >= kMaxLayers || pattern.empty() || dyeOf(colour) < 0) continue;
        layers += (layers.empty() ? "" : "+") + std::string(colour) + "." + std::string(pattern);
        ++count;
    }
    // (a shield's ground is its base_color component; a banner's is the item's own dye)
    const std::string_view base = shield ? unquoted(componentValue(components, "base_color")) : item.substr(0, item.size() - 7);
    if (layers.empty() && (!shield || dyeOf(base) < 0)) return {};
    return std::string(shield ? "entity/shield~" : "entity/banner~") + std::string(base) + "~" + layers;
}

bool isArtPath(std::string_view path) { return path.starts_with("entity/banner~") || path.starts_with("entity/shield~"); }

std::optional<Image> compose(const ResourceManager& resources, std::string_view path) {
    if (!isArtPath(path)) return std::nullopt;
    const bool shield = path.starts_with("entity/shield~");
    const std::string_view rest = path.substr(path.find('~') + 1);
    const std::size_t split = rest.find('~');
    if (split == std::string_view::npos) return std::nullopt;
    const std::string folder = shield ? "textures/entity/shield/" : "textures/entity/banner/";
    const auto read = [&](std::string_view name) -> std::optional<Image> {
        const auto bytes = resources.readBytes(ResourceLocation("minecraft", folder + std::string(name) + ".png"));
        return bytes ? decodePng(*bytes) : std::nullopt;
    };
    std::optional<Image> picture = read(shield ? "shield_base" : "banner_base");
    if (!picture) return std::nullopt;
    if (const int base = dyeOf(rest.substr(0, split)); base >= 0) layer(*picture, read("base"), base);
    for (std::string_view layers = rest.substr(split + 1); !layers.empty();) {
        const std::size_t plus = layers.find('+');
        const std::string_view entry = layers.substr(0, plus);
        layers = plus == std::string_view::npos ? std::string_view{} : layers.substr(plus + 1);
        const std::size_t dot = entry.find('.');
        if (dot == std::string_view::npos) continue;
        if (const int colour = dyeOf(entry.substr(0, dot)); colour >= 0) layer(*picture, read(entry.substr(dot + 1)), colour);
    }
    return picture;
}

}  // namespace falcon::banner_art
