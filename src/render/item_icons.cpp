#include "falcon/render/item_icons.hpp"
#include "falcon/render/banner_art.hpp"
#include "falcon/util/log.hpp"
#include "falcon/world/components.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <random>
#include <map>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

namespace falcon {
using nlohmann::json;

namespace {

std::string stripNamespace(std::string name) {
    if (name.rfind("minecraft:", 0) == 0) name.erase(0, 10);
    return name;
}

constexpr double kPi = 3.14159265358979323846;

// ---------------------------------------------------------------------------------------------------------------
// Resolving an item definition

std::uint32_t rgbOf(const json& v, std::uint32_t fallback = 0xFFFFFF) {
    if (v.is_number_integer()) return static_cast<std::uint32_t>(v.get<std::int64_t>()) & 0xFFFFFFu;  // the game writes ARGB as a signed int
    return fallback;
}

std::vector<std::uint32_t> readTints(const json& node, const BlockModels* colors, std::vector<std::uint8_t>& fromStack) {
    std::vector<std::uint32_t> out;
    const auto tints = node.find("tints");
    if (tints == node.end() || !tints->is_array()) return out;
    for (const json& t : *tints) {
        const std::string type = stripNamespace(t.value("type", std::string()));
        std::uint32_t rgb = 0xFFFFFF;
        fromStack.push_back(type == "dye" || type == "potion" ? 1 : 0);
        if (type == "constant") {
            rgb = rgbOf(t.value("value", json()));
        } else if (type == "grass") {
            const double temperature = t.value("temperature", 0.5);
            const double downfall = t.value("downfall", 1.0);
            rgb = colors != nullptr ? colors->grassColor(temperature, downfall) : 0x91BD59;
        } else if (type == "foliage") {
            rgb = colors != nullptr ? colors->foliageColor(0.8, 0.4) : 0x77AB2F;
        } else {  // dye, potion, firework, map_color, team, custom_model_data: what the item looks like without the component
            rgb = rgbOf(t.value("default", json()));
        }
        out.push_back(rgb);
    }
    return out;
}

// LocalTime.get with the pattern "MM-dd": today's month and day on this PC ("12-25"), which a holiday's case names (chests turn Christmas
// on the 24th to the 26th).
std::string localMonthDay() {
    const std::time_t now = std::time(nullptr);
    const std::tm* local = std::localtime(&now);  // (the same call the client uses for its screenshot and log names)
    if (local == nullptr) return "";
    char buffer[16];
    std::snprintf(buffer, sizeof buffer, "%02d-%02d", local->tm_mon + 1, local->tm_mday);
    return buffer;
}

bool contextMatches(const json& when, const std::string& context) {
    if (when.is_string()) return stripNamespace(when.get<std::string>()) == context;
    if (when.is_array()) {
        for (const json& w : when) {
            if (w.is_string() && stripNamespace(w.get<std::string>()) == context) return true;
        }
    }
    return false;
}

void resolveNode(const json& node, const BlockModels* colors, ResolvedItemModel& out, int depth, const std::string& context,
                 const ItemModelProperties& properties) {
    if (!node.is_object() || depth > 12) return;
    const std::string type = stripNamespace(node.value("type", std::string()));
    if (type == "model") {
        IconPart part;
        part.model = stripNamespace(node.value("model", std::string()));
        part.tints = readTints(node, colors, part.fromStack);
        if (const auto xf = node.find("transformation"); xf != node.end() && xf->is_object()) {
            if (const auto t = xf->find("translation"); t != xf->end() && t->is_array() && t->size() >= 3) {
                part.translation = {t->at(0).get<float>(), t->at(1).get<float>(), t->at(2).get<float>()};
            }
        }
        if (!part.model.empty()) out.parts.push_back(std::move(part));
    } else if (type == "condition") {
        // A condition takes on_true or on_false by what one property says of the stack and the player holding it
        // (ConditionalItemModel: minecraft:using_item, has_component, broken, damaged ...). Everything Falcon cannot answer
        // takes the off branch: a bundle never holds a selected item, a stack carries no
        // custom_model_data, and there are no captions here to key an item's model off.
        const std::string property = stripNamespace(node.value("property", std::string()));
        const std::string component = stripNamespace(node.value("component", std::string()));
        bool on = false;
        if (property == "has_component") {
            on = component == "lodestone_tracker" && properties.lodestone;
        } else if (property == "fishing_rod/cast") {
            // FishingRodCast.get: the rod whose bobber is out (the cast model).
            on = properties.fishingCast;
        } else if (property == "using_item") {
            on = properties.usingItem;
        } else if (property == "broken") {
            on = properties.broken;
        } else if (property == "damaged") {
            on = properties.damaged;
        }
        if (const auto branch = node.find(on ? "on_true" : "on_false"); branch != node.end()) resolveNode(*branch, colors, out, depth + 1, context, properties);
    } else if (type == "select") {
        const std::string property = stripNamespace(node.value("property", std::string()));
        const json* chosen = nullptr;
        const auto cases = node.find("cases");
        // A select on the display context (e.g. a spear: a flat icon in the menu, a 3D model in the hand) picks the case that
        // lists the context we are rendering for; the fallback covers the rest (held items are the fallback for spears).
        if (property == "display_context" && cases != node.end() && cases->is_array()) {
            for (const json& c : *cases) {
                if (c.contains("when") && contextMatches(c["when"], context) && c.contains("model")) {
                    chosen = &c["model"];
                    break;
                }
            }
        } else if (property == "context_dimension" && cases != node.end() && cases->is_array()) {
            // ContextDimension.get: the case whose "when" is the dimension the player is in.
            static const char* const kDimensions[3] = {"overworld", "the_nether", "the_end"};
            const std::string dimension = kDimensions[std::clamp(properties.dimension, 0, 2)];
            for (const json& c : *cases) {
                if (c.contains("when") && c["when"].is_string() && stripNamespace(c["when"].get<std::string>()) == dimension && c.contains("model")) {
                    chosen = &c["model"];
                    break;
                }
            }
        } else if (property == "local_time" && node.value("pattern", std::string()) == "MM-dd" && cases != node.end() && cases->is_array()) {
            // LocalTime.get: today's date on this PC, which a case's "when" list names (a holiday's chest).
            const std::string today = localMonthDay();
            for (const json& c : *cases) {
                if (c.contains("when") && c.contains("model") && contextMatches(c["when"], today)) {
                    chosen = &c["model"];
                    break;
                }
            }
        } else if (property == "trim_material" && !properties.trimMaterial.empty() && cases != node.end() && cases->is_array()) {
            // ArmorTrim.getTrim (ItemProperties TRIM_MATERIAL): the case for the trim's material; a stack with no trim takes the fallback, the plain armour.
            for (const json& c : *cases) {
                if (c.contains("when") && c.contains("model") && contextMatches(c["when"], properties.trimMaterial)) {
                    chosen = &c["model"];
                    break;
                }
            }
        } else if (property == "custom_model_data" && cases != node.end() && cases->is_array()) {
            // CustomModelDataProperty.get: the string at the select's index, matched against each case's "when"; a stack with no
            // string there takes the fallback.
            const auto index = static_cast<std::size_t>(std::max(0, node.value("index", 0)));
            if (index < properties.customModel.strings.size()) {
                const std::string& text = properties.customModel.strings[index];
                for (const json& c : *cases) {
                    if (c.contains("when") && c.contains("model") && contextMatches(c["when"], text)) {
                        chosen = &c["model"];
                        break;
                    }
                }
            }
        } else if (property == "charge_type" && properties.charged && cases != node.end() && cases->is_array()) {
            // CrossbowItem.ChargeType (Charge.get): what a loaded crossbow holds picks the case. Falcon's crossbow loads arrows
            // (CrossbowItem.tryLoadProjectile into `charged`), so that is the case it takes; the empty crossbow falls through to
            // the fallback, which is the condition on being wound up.
            for (const json& c : *cases) {
                if (c.contains("when") && c.contains("model") && contextMatches(c["when"], "arrow")) {
                    chosen = &c["model"];
                    break;
                }
            }
        }
        if (chosen == nullptr) {
            if (const auto f = node.find("fallback"); f != node.end()) {
                chosen = &*f;
            } else if (cases != node.end() && cases->is_array() && !cases->empty() && (*cases)[0].contains("model")) {
                chosen = &(*cases)[0]["model"];
            }
        }
        if (chosen != nullptr) resolveNode(*chosen, colors, out, depth + 1, context, properties);
    } else if (type == "range_dispatch") {
        const json* chosen = nullptr;
        const std::string property = stripNamespace(node.value("property", std::string()));
        const auto entries = node.find("entries");
        const bool haveEntries = entries != node.end() && entries->is_array();
        // RangeSelectItemModel.update: the property's value times the model's "scale", then the entry with the highest
        // threshold not past it, and the fallback when none is.
        const double scale = node.value("scale", 1.0);
        double value = 0.0;
        bool known = false;
        if (property == "compass" && properties.hasCompass) {
            // ItemProperties.COMPASS: how far round the needle points.
            value = static_cast<double>(properties.compassAngle) * scale;
            known = true;
        } else if (property == "time" && properties.hasClock) {
            // Time.calculate (the needle, from ItemIcons::stackProperties), times the model's "scale" (64 frames for a clock).
            value = static_cast<double>(properties.clockAngle) * scale;
            known = true;
        } else if (property == "use_duration") {
            // UseDuration.get: the ticks the use has run (a bow's draw: 0.05 a tick, so 13 ticks is 0.65 of the draw),
            // or the ticks it has left for a model that asks for "remaining".
            value = static_cast<double>(node.value("remaining", false) ? properties.useRemaining : properties.useDuration) * scale;
            known = true;
        } else if (property == "use_cycle") {
            // UseCycle.get: the ticks the use has left, over the model's period (a brush's ten-tick stroke); 0 for a stack not being used.
            // The ticks are read whole, the floor of the remaining ticks the hand carries (which is the game's count, bar a part of a tick).
            const double period = node.value("period", 1.0);
            value = properties.usingItem && period > 0.0 ? std::fmod(std::floor(static_cast<double>(properties.useRemaining)), period) * scale : 0.0;
            known = true;
        } else if (property == "crossbow/pull") {
            // CrossbowPull.get: the wind-up over the charge it takes, 0..1.
            value = static_cast<double>(properties.crossbowPull) * scale;
            known = true;
        } else if (property == "custom_model_data") {
            // CustomModelDataProperty.get: the float at the index. A stack with none there reads 0 (an approximation: the game may
            // take the fallback instead).
            const auto index = static_cast<std::size_t>(std::max(0, node.value("index", 0)));
            value = (index < properties.customModel.floats.size() ? static_cast<double>(properties.customModel.floats[index]) : 0.0) * scale;
            known = true;
        }
        if (known && haveEntries) {
            double best = -1.0e300;
            for (const json& e : *entries) {
                const double threshold = e.value("threshold", 0.0);
                if (e.contains("model") && threshold <= value && threshold > best) {
                    best = threshold;
                    chosen = &e["model"];
                }
            }
        }
        if (chosen == nullptr && known && node.contains("fallback")) {
            chosen = &node["fallback"];
        }
        if (chosen == nullptr && !known) {
            // A property Falcon cannot work out keeps the picture this client has always drawn for it: the fallback where the
            // model has one (a brush at rest), and otherwise the lowest threshold, which is a clock at midnight. Neither is the
            // game's own answer (the world's time), and both are listed as approximations.
            if (const auto f = node.find("fallback"); f != node.end()) {
                chosen = &*f;
            } else if (haveEntries) {
                double best = 1e300;
                for (const json& e : *entries) {
                    const double threshold = e.value("threshold", 0.0);
                    if (e.contains("model") && threshold < best) {
                        best = threshold;
                        chosen = &e["model"];
                    }
                }
            }
        }
        if (chosen != nullptr) resolveNode(*chosen, colors, out, depth + 1, context, properties);
    } else if (type == "composite") {
        if (const auto models = node.find("models"); models != node.end() && models->is_array()) {
            for (const json& m : *models) resolveNode(m, colors, out, depth + 1, context, properties);
        }
    } else if (type == "special") {
        IconPart part;
        part.model = stripNamespace(node.value("base", std::string()));
        if (const auto m = node.find("model"); m != node.end() && m->is_object()) {
            part.special = stripNamespace(m->value("type", std::string()));
            part.specialDetail = stripNamespace(m->value("color", m->value("kind", std::string())));
            part.specialTexture = stripNamespace(m->value("texture", std::string()));  // a chest's: "normal", "trapped", "ender", "copper" ...
        }
        if (!part.model.empty()) out.parts.push_back(std::move(part));
    } else if (type == "empty") {
        out.empty = true;
    }
    // bundle/selected_item and anything unknown draws nothing
}

// ---------------------------------------------------------------------------------------------------------------
// Pictures

Image blankImage(int size) {
    Image image;
    image.width = size;
    image.height = size;
    image.rgba.assign(static_cast<std::size_t>(size) * static_cast<std::size_t>(size) * 4, 0);
    return image;
}

Image resizeNearest(const Image& image, int size) {
    if (image.width == size && image.height == size) return image;
    Image out = blankImage(size);
    for (int y = 0; y < size; ++y) {
        for (int x = 0; x < size; ++x) {
            const int sx = std::min(image.width - 1, x * image.width / size);
            const int sy = std::min(image.height - 1, y * image.height / size);
            std::copy_n(&image.rgba[(static_cast<std::size_t>(sy) * static_cast<std::size_t>(image.width) + static_cast<std::size_t>(sx)) * 4], 4,
                        &out.rgba[(static_cast<std::size_t>(y) * static_cast<std::size_t>(size) + static_cast<std::size_t>(x)) * 4]);
        }
    }
    return out;
}

// The top square of a picture that may be a strip of animation frames.
Image firstFrame(const Image& image) {
    if (image.width == image.height || image.width <= 0 || image.height < image.width) return image;
    Image frame;
    frame.width = image.width;
    frame.height = image.width;
    frame.rgba.assign(image.rgba.begin(), image.rgba.begin() + static_cast<std::ptrdiff_t>(static_cast<std::size_t>(image.width) * static_cast<std::size_t>(image.width) * 4));
    return frame;
}

// `top` drawn over `bottom` (straight alpha).
void drawOver(Image& bottom, const Image& top) {
    for (std::size_t i = 0; i + 3 < bottom.rgba.size() && i + 3 < top.rgba.size(); i += 4) {
        const double sa = top.rgba[i + 3] / 255.0;
        if (sa <= 0.0) continue;
        const double da = bottom.rgba[i + 3] / 255.0;
        const double oa = sa + da * (1.0 - sa);
        for (int c = 0; c < 3; ++c) {
            const double v = (top.rgba[i + static_cast<std::size_t>(c)] * sa + bottom.rgba[i + static_cast<std::size_t>(c)] * da * (1.0 - sa)) / oa;
            bottom.rgba[i + static_cast<std::size_t>(c)] = static_cast<unsigned char>(std::clamp(v + 0.5, 0.0, 255.0));
        }
        bottom.rgba[i + 3] = static_cast<unsigned char>(std::clamp(oa * 255.0 + 0.5, 0.0, 255.0));
    }
}

void tintImage(Image& image, std::uint32_t rgb) {
    if (rgb == 0xFFFFFF) return;
    const double r = ((rgb >> 16) & 0xFF) / 255.0, g = ((rgb >> 8) & 0xFF) / 255.0, b = (rgb & 0xFF) / 255.0;
    for (std::size_t i = 0; i + 3 < image.rgba.size(); i += 4) {
        image.rgba[i] = static_cast<unsigned char>(image.rgba[i] * r);
        image.rgba[i + 1] = static_cast<unsigned char>(image.rgba[i + 1] * g);
        image.rgba[i + 2] = static_cast<unsigned char>(image.rgba[i + 2] * b);
    }
}

void fillRect(Image& image, int x0, int y0, int x1, int y1, std::uint32_t rgb) {
    for (int y = std::max(0, y0); y < std::min(image.height, y1); ++y) {
        for (int x = std::max(0, x0); x < std::min(image.width, x1); ++x) {
            unsigned char* p = &image.rgba[(static_cast<std::size_t>(y) * static_cast<std::size_t>(image.width) + static_cast<std::size_t>(x)) * 4];
            p[0] = static_cast<unsigned char>(rgb >> 16);
            p[1] = static_cast<unsigned char>(rgb >> 8);
            p[2] = static_cast<unsigned char>(rgb);
            p[3] = 255;
        }
    }
}

// DyeColor.getTextureDiffuseColor.
std::uint32_t dyeColor(const std::string& name) {
    static const struct {
        const char* name;
        std::uint32_t rgb;
    } kDyes[] = {{"white", 0xF9FFFE},  {"orange", 0xF9801D},     {"magenta", 0xC74EBD}, {"light_blue", 0x3AB3DA}, {"yellow", 0xFED83D}, {"lime", 0x80C71F},
                 {"pink", 0xF38BAA},   {"gray", 0x474F52},       {"light_gray", 0x9D9D97}, {"cyan", 0x169C9C},    {"purple", 0x8932B8}, {"blue", 0x3C44AA},
                 {"brown", 0x835432},  {"green", 0x5E7C16},      {"red", 0xB02E26},     {"black", 0x1D1D21}};
    for (const auto& d : kDyes) {
        if (name == d.name) return d.rgb;
    }
    return 0xF9FFFE;
}

// A banner: a cloth hanging from a crossbar, in its dye colour (the game draws the real one with code).
Image bannerStandIn(int size, const std::string& color) {
    Image image = blankImage(size);
    const auto u = [&](double f) { return static_cast<int>(std::lround(f * size)); };
    const std::uint32_t cloth = dyeColor(color);
    fillRect(image, u(0.28), u(0.12), u(0.72), u(0.84), cloth);
    for (int y = u(0.66); y < u(0.84); ++y) {  // the notch at the bottom
        const int cut = (y - u(0.66)) * 2;
        fillRect(image, u(0.5) - cut / 2, y, u(0.5) + cut / 2, y + 1, 0);
        for (int x = u(0.5) - cut / 2; x < u(0.5) + cut / 2; ++x) {
            if (x >= 0 && x < size) image.rgba[(static_cast<std::size_t>(y) * static_cast<std::size_t>(size) + static_cast<std::size_t>(x)) * 4 + 3] = 0;
        }
    }
    fillRect(image, u(0.22), u(0.06), u(0.78), u(0.13), 0x7A5C34);  // the crossbar
    return image;
}

// The rectangle [x0,x0+w) x [y0,y0+h) of a picture, as a new w x h picture (out-of-bounds pixels are transparent).
Image cropImage(const Image& src, int x0, int y0, int w, int h) {
    Image out;
    out.width = w;
    out.height = h;
    out.rgba.assign(static_cast<std::size_t>(std::max(0, w)) * static_cast<std::size_t>(std::max(0, h)) * 4, 0);
    for (int y = 0; y < h; ++y) {
        const int sy = y0 + y;
        if (sy < 0 || sy >= src.height) continue;
        for (int x = 0; x < w; ++x) {
            const int sx = x0 + x;
            if (sx < 0 || sx >= src.width) continue;
            std::copy_n(&src.rgba[(static_cast<std::size_t>(sy) * static_cast<std::size_t>(src.width) + static_cast<std::size_t>(sx)) * 4], 4,
                        &out.rgba[(static_cast<std::size_t>(y) * static_cast<std::size_t>(w) + static_cast<std::size_t>(x)) * 4]);
        }
    }
    return out;
}

// A shield (drawn by code in the game): its real front face — the wooden board with its metal rim and boss — standing upright,
// its true 12:22 proportions kept, filling most of the icon. `front` is that face already cut from the shield texture; if it is
// empty (the texture could not be read) a plain wood-and-metal board is drawn instead.
Image shieldStandIn(int size, const Image& front) {
    Image image = blankImage(size);
    if (!front.empty() && front.width > 0 && front.height > 0) {
        const int h = std::max(1, static_cast<int>(std::lround(size * 0.94)));
        const int w = std::max(1, static_cast<int>(std::lround(static_cast<double>(h) * front.width / front.height)));
        const int ox = (size - w) / 2, oy = (size - h) / 2;
        for (int y = 0; y < h; ++y) {
            const int sy = std::min(front.height - 1, y * front.height / h);
            for (int x = 0; x < w; ++x) {
                const int sx = std::min(front.width - 1, x * front.width / w);
                const std::size_t si = (static_cast<std::size_t>(sy) * static_cast<std::size_t>(front.width) + static_cast<std::size_t>(sx)) * 4;
                if (front.rgba[si + 3] == 0) continue;
                const int dx = ox + x, dy = oy + y;
                if (dx < 0 || dy < 0 || dx >= size || dy >= size) continue;
                std::copy_n(&front.rgba[si], 4, &image.rgba[(static_cast<std::size_t>(dy) * static_cast<std::size_t>(size) + static_cast<std::size_t>(dx)) * 4]);
            }
        }
        return image;
    }
    const auto u = [&](double f) { return static_cast<int>(std::lround(f * size)); };
    for (int y = u(0.10); y < u(0.92); ++y) {
        const double t = static_cast<double>(y - u(0.10)) / static_cast<double>(u(0.82));
        const double half = t < 0.55 ? 0.30 : 0.30 * (1.0 - (t - 0.55) / 0.45) + 0.02;
        const int x0 = u(0.5 - half), x1 = u(0.5 + half);
        fillRect(image, x0, y, x1, y + 1, 0xA0A0A8);
        fillRect(image, x0 + 2, y, x1 - 2, y + 1, 0x8F6A3D);
    }
    fillRect(image, u(0.20), u(0.10), u(0.80), u(0.14), 0xA0A0A8);
    return image;
}

struct Vtx {
    double sx, sy, depth;  // screen position (pixels) and depth (bigger: nearer)
    double u, v;           // picture coordinates, 0..1
};

using Vec3 = std::array<double, 3>;

// Quaternionf.rotationXYZ(x, y, z): the matrix Rx * Ry * Rz, so z is turned first.
Vec3 rotateXYZ(Vec3 p, const std::array<float, 3>& degrees) {
    const double ax = degrees[0] * kPi / 180.0, ay = degrees[1] * kPi / 180.0, az = degrees[2] * kPi / 180.0;
    const double cx = std::cos(ax), sx = std::sin(ax), cy = std::cos(ay), sy = std::sin(ay), cz = std::cos(az), sz = std::sin(az);
    double x = p[0] * cz - p[1] * sz;
    double y = p[0] * sz + p[1] * cz;
    double z = p[2];
    const double x2 = x * cy + z * sy;
    const double z2 = -x * sy + z * cy;
    x = x2;
    z = z2;
    const double y3 = y * cx - z * sx;
    const double z3 = y * sx + z * cx;
    return {x, y3, z3};
}

// Draws baked quads like the GUI draws an item with a display transform, into a `size` x `size` picture. The image is made at
// twice the size and averaged down so the edges are smooth.
Image rasterize(const BlockModels& models, const std::vector<ModelQuad>& quads, const DisplayTransform& display, bool litLikeBlock,
                const std::vector<std::uint32_t>& tints, int size, const Image* textureOverride = nullptr) {
    constexpr int kSuper = 2;
    const int w = size * kSuper;
    Image out = blankImage(size);
    if (quads.empty()) return out;

    const auto project = [&](const std::array<float, 3>& p, double u, double v) {
        Vec3 c{(p[0] - 0.5) * display.scale[0], (p[1] - 0.5) * display.scale[1], (p[2] - 0.5) * display.scale[2]};
        c = rotateXYZ(c, display.rotation);
        c[0] += display.translation[0] / 16.0;
        c[1] += display.translation[1] / 16.0;
        c[2] += display.translation[2] / 16.0;
        return Vtx{w / 2.0 + c[0] * w, w / 2.0 - c[1] * w, c[2], u, v};
    };

    std::vector<float> depth(static_cast<std::size_t>(w) * static_cast<std::size_t>(w), -1e9f);
    std::vector<unsigned char> color(static_cast<std::size_t>(w) * static_cast<std::size_t>(w) * 4, 0);

    for (const ModelQuad& quad : quads) {
        Image layerCopy;
        const Image* tilePtr = textureOverride;  // an entity model brings its own picture (a 64 x 64 chest texture), not a block texture layer
        if (tilePtr == nullptr) {
            layerCopy = models.layerImage(quad.layer);
            tilePtr = &layerCopy;
        }
        const Image& tile = *tilePtr;
        if (tile.empty()) continue;
        Vtx v[4];
        for (int i = 0; i < 4; ++i) {
            v[i] = project(quad.pos[static_cast<std::size_t>(i)], quad.uv[static_cast<std::size_t>(i)][0], quad.uv[static_cast<std::size_t>(i)][1]);
        }
        // The face's normal in view space (y up, z towards the viewer) from its corners: counter-clockwise seen from outside.
        const double e1x = v[1].sx - v[0].sx, e1y = -(v[1].sy - v[0].sy), e1z = v[1].depth - v[0].depth;
        const double e2x = v[2].sx - v[0].sx, e2y = -(v[2].sy - v[0].sy), e2z = v[2].depth - v[0].depth;
        double nx = e1y * e2z - e1z * e2y, ny = e1z * e2x - e1x * e2z, nz = e1x * e2y - e1y * e2x;
        const double length = std::sqrt(nx * nx + ny * ny + nz * nz);
        if (length < 1e-9) continue;
        nx /= length;
        ny /= length;
        nz /= length;
        const bool front = nz > 0;
        const bool twoSided = quad.type != RenderType::Opaque;
        if (!front && !twoSided) continue;
        // The game's own GUI lighting for block models (Lighting's ITEMS_3D with light.glsl): two lamps fixed to the screen, not to the
        // block. They are normalize(0.2, 1, -0.7) and normalize(-0.2, 1, 0.7) turned by rotationYXZ(1.082104, 3.237586, 0) after
        // rotationYXZ(-pi/8, 3pi/4, 0), and the face's normal is turned as the display turns the block:
        //   shade = min(1, (max(0, dot(L0, n)) + max(0, dot(L1, n))) * 0.6 + 0.4).
        // A cube comes out at 1.0 on top, 0.65 on the left face and 0.4 on the right one.
        double shade = 1.0;
        if (litLikeBlock && quad.shade) {
            const auto& q0 = quad.pos[0];
            const auto& q1 = quad.pos[1];
            const auto& q2 = quad.pos[2];
            const double a[3] = {q1[0] - q0[0], q1[1] - q0[1], q1[2] - q0[2]};
            const double b[3] = {q2[0] - q0[0], q2[1] - q0[1], q2[2] - q0[2]};
            Vec3 m{a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
            const double mlen = std::sqrt(m[0] * m[0] + m[1] * m[1] + m[2] * m[2]);
            if (mlen > 1e-9) {
                for (double& c : m) c /= mlen;
                const Vec3 n = rotateXYZ(m, display.rotation);
                constexpr double kL0[3] = {-0.933436, 0.262691, -0.244299};
                constexpr double kL1[3] = {-0.103571, 0.976612, 0.188394};
                const double d0 = std::max(0.0, kL0[0] * n[0] + kL0[1] * n[1] + kL0[2] * n[2]);
                const double d1 = std::max(0.0, kL1[0] * n[0] + kL1[1] * n[1] + kL1[2] * n[2]);
                shade = std::min(1.0, (d0 + d1) * 0.6 + 0.4);
            }
        }
        double tr = 1.0, tg = 1.0, tb = 1.0;
        if (quad.tint >= 0 && static_cast<std::size_t>(quad.tint) < tints.size()) {
            const std::uint32_t t = tints[static_cast<std::size_t>(quad.tint)];
            tr = ((t >> 16) & 0xFF) / 255.0;
            tg = ((t >> 8) & 0xFF) / 255.0;
            tb = (t & 0xFF) / 255.0;
        }

        const auto triangle = [&](const Vtx& a, const Vtx& b, const Vtx& c) {
            const double minX = std::min({a.sx, b.sx, c.sx}), maxX = std::max({a.sx, b.sx, c.sx});
            const double minY = std::min({a.sy, b.sy, c.sy}), maxY = std::max({a.sy, b.sy, c.sy});
            const double det = (b.sx - a.sx) * (c.sy - a.sy) - (b.sy - a.sy) * (c.sx - a.sx);
            if (std::abs(det) < 1e-9) return;
            for (int py = std::max(0, static_cast<int>(std::floor(minY))); py <= std::min(w - 1, static_cast<int>(std::ceil(maxY))); ++py) {
                for (int px = std::max(0, static_cast<int>(std::floor(minX))); px <= std::min(w - 1, static_cast<int>(std::ceil(maxX))); ++px) {
                    const double x = px + 0.5, y = py + 0.5;
                    const double l1 = ((x - a.sx) * (c.sy - a.sy) - (y - a.sy) * (c.sx - a.sx)) / det;
                    const double l2 = ((b.sx - a.sx) * (y - a.sy) - (b.sy - a.sy) * (x - a.sx)) / det;
                    const double l0 = 1.0 - l1 - l2;
                    if (l0 < -1e-6 || l1 < -1e-6 || l2 < -1e-6) continue;
                    const double z = l0 * a.depth + l1 * b.depth + l2 * c.depth;
                    const std::size_t at = static_cast<std::size_t>(py) * static_cast<std::size_t>(w) + static_cast<std::size_t>(px);
                    if (z <= static_cast<double>(depth[at]) - 1e-6) continue;
                    const double u = l0 * a.u + l1 * b.u + l2 * c.u;
                    const double t = l0 * a.v + l1 * b.v + l2 * c.v;
                    const int tx = std::clamp(static_cast<int>(std::floor(u * tile.width)), 0, tile.width - 1);
                    const int ty = std::clamp(static_cast<int>(std::floor(t * tile.height)), 0, tile.height - 1);
                    const unsigned char* s = &tile.rgba[(static_cast<std::size_t>(ty) * static_cast<std::size_t>(tile.width) + static_cast<std::size_t>(tx)) * 4];
                    if (s[3] < 26) continue;
                    depth[at] = static_cast<float>(z);
                    unsigned char* d = &color[at * 4];
                    d[0] = static_cast<unsigned char>(std::min(255.0, s[0] * shade * tr));
                    d[1] = static_cast<unsigned char>(std::min(255.0, s[1] * shade * tg));
                    d[2] = static_cast<unsigned char>(std::min(255.0, s[2] * shade * tb));
                    d[3] = s[3];
                }
            }
        };
        triangle(v[0], v[1], v[2]);
        triangle(v[0], v[2], v[3]);
    }

    for (int y = 0; y < size; ++y) {
        for (int x = 0; x < size; ++x) {
            double r = 0, g = 0, b = 0, a = 0;
            for (int sy2 = 0; sy2 < kSuper; ++sy2) {
                for (int sx2 = 0; sx2 < kSuper; ++sx2) {
                    const unsigned char* p = &color[(static_cast<std::size_t>(y * kSuper + sy2) * static_cast<std::size_t>(w) + static_cast<std::size_t>(x * kSuper + sx2)) * 4];
                    r += p[0] * p[3];
                    g += p[1] * p[3];
                    b += p[2] * p[3];
                    a += p[3];
                }
            }
            unsigned char* d = &out.rgba[(static_cast<std::size_t>(y) * static_cast<std::size_t>(size) + static_cast<std::size_t>(x)) * 4];
            if (a > 0) {
                d[0] = static_cast<unsigned char>(r / a);
                d[1] = static_cast<unsigned char>(g / a);
                d[2] = static_cast<unsigned char>(b / a);
                d[3] = static_cast<unsigned char>(a / (kSuper * kSuper));
            }
        }
    }
    return out;
}

// A unit cube whose six faces show one picture: the stand-in for models the game draws with code.
std::vector<ModelQuad> cubeQuads(std::uint16_t layer) {
    struct FaceCorners {
        int sel[4][3];
    };
    static constexpr FaceCorners kCorners[kFaceCount] = {
        /* east  */ {{{1, 1, 1}, {1, 0, 1}, {1, 0, 0}, {1, 1, 0}}},
        /* west  */ {{{0, 1, 0}, {0, 0, 0}, {0, 0, 1}, {0, 1, 1}}},
        /* up    */ {{{0, 1, 0}, {0, 1, 1}, {1, 1, 1}, {1, 1, 0}}},
        /* down  */ {{{0, 0, 1}, {0, 0, 0}, {1, 0, 0}, {1, 0, 1}}},
        /* south */ {{{0, 1, 1}, {0, 0, 1}, {1, 0, 1}, {1, 1, 1}}},
        /* north */ {{{1, 1, 0}, {1, 0, 0}, {0, 0, 0}, {0, 1, 0}}},
    };
    static constexpr float kUv[4][2] = {{0, 0}, {0, 1}, {1, 1}, {1, 0}};
    std::vector<ModelQuad> out;
    for (int face = 0; face < kFaceCount; ++face) {
        ModelQuad q;
        q.layer = layer;
        q.face = static_cast<std::uint8_t>(face);
        q.cullFace = -1;
        for (int i = 0; i < 4; ++i) {
            q.pos[static_cast<std::size_t>(i)] = {static_cast<float>(kCorners[face].sel[i][0]), static_cast<float>(kCorners[face].sel[i][1]),
                                                  static_cast<float>(kCorners[face].sel[i][2])};
            q.uv[static_cast<std::size_t>(i)] = {kUv[i][0], kUv[i][1]};
        }
        out.push_back(q);
    }
    return out;
}

// The gui transform of block models that do not say: the block default (30, 225, 0, scale 0.625).
DisplayTransform defaultGui() {
    DisplayTransform t;
    t.rotation = {30.0f, 225.0f, 0.0f};
    t.scale = {0.625f, 0.625f, 0.625f};
    t.present = true;
    return t;
}

}  // namespace

ResolvedItemModel resolveItemModel(const json& definition, const BlockModels* colors, const std::string& context,
                                   const ItemModelProperties& properties) {
    ResolvedItemModel out;
    if (!definition.is_object() || !definition.contains("model")) {
        out.missing = true;
        return out;
    }
    resolveNode(definition["model"], colors, out, 0, context, properties);
    if (out.parts.empty()) out.empty = true;
    return out;
}

// CompassAngleState.getRotationTowardsCompassTarget: atan2(dz, dx) / 2pi, less the way the player faces, plus a quarter turn
// (the needle's picture points up when the target is straight ahead).
float compassAngleFor(double px, double pz, double tx, double tz, float yawDegrees) {
    constexpr double kTwoPi = 6.28318530717958647692;
    double yawFraction = static_cast<double>(yawDegrees) / 360.0;
    yawFraction -= std::floor(yawFraction);
    double angle = std::atan2(tz - pz, tx - px) / kTwoPi + 0.75 - yawFraction;
    angle -= std::floor(angle);
    return static_cast<float>(angle);
}

// ---------------------------------------------------------------------------------------------------------------

ItemIcons::ItemIcons(BlockModels& models) : models_(models) {}

ItemIcons::~ItemIcons() {
    {
        std::lock_guard<std::mutex> lock(queueMutex_);
        stopping_ = true;
        queue_.clear();
    }
    wake_.notify_all();
    if (worker_.joinable()) worker_.join();
}

void ItemIcons::workerLoop() {
#ifdef _WIN32
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);  // pictures can wait; a game running beside this one cannot
#else
    setpriority(PRIO_PROCESS, static_cast<id_t>(syscall(SYS_gettid)), 5);  // (on Linux a "nice" value belongs to a thread: this one only)
#endif
    for (;;) {
        Queued job;
        {
            std::unique_lock<std::mutex> lock(queueMutex_);
            idle_.notify_all();
            wake_.wait(lock, [this] { return stopping_ || !queue_.empty(); });
            if (stopping_) return;
            job = std::move(queue_.front());
            queue_.pop_front();
            busy_ = true;
        }
        std::string key;
        {
            std::lock_guard<std::mutex> lock(renderMutex_);
            key = pictureKey(job.stack, job.properties);
        }
        Image image = renderWith(job.stack, iconPixels_.load(std::memory_order_relaxed), job.properties);
        {
            std::lock_guard<std::mutex> lock(queueMutex_);
            ready_[key] = std::move(image);
            queued_.erase(key);
            busy_ = false;
        }
    }
}

void ItemIcons::prefetch(const ItemStack& stack) {
    if (stack.isEmpty()) return;
    Queued job{stack, propertiesFor(stack)};  // (the state is read here, on the thread that draws: the worker never touches it)
    std::string key;
    {
        std::lock_guard<std::mutex> lock(renderMutex_);
        key = pictureKey(stack, job.properties);
    }
    if (cell_.count(key) != 0) return;
    std::lock_guard<std::mutex> lock(queueMutex_);
    if (ready_.count(key) != 0 || !queued_.insert(key).second) return;
    queue_.push_back(std::move(job));
    if (!worker_.joinable()) worker_ = std::thread([this] { workerLoop(); });
    wake_.notify_one();
}

void ItemIcons::waitForPrefetch() {
    std::unique_lock<std::mutex> lock(queueMutex_);
    idle_.wait(lock, [this] { return queue_.empty() && !busy_; });
}

std::size_t ItemIcons::readyCount() {
    std::lock_guard<std::mutex> lock(queueMutex_);
    return ready_.size();
}

// (Callers hold renderMutex_, or are the only ones: tests.)
const ResolvedItemModel& ItemIcons::resolved(const std::string& itemModel, const std::string& context, const ItemModelProperties& properties) {
    std::string cacheKey = context == "gui" ? itemModel : itemModel + "|" + context;
    // The state the model dispatches on: a compass's needle (32 frames and the bound-to-a-lodestone pair), a bow's draw, a
    // crossbow's wind-up and what it holds, a worn-out elytra.
    const std::string state = properties.keySuffix();
    if (!state.empty()) cacheKey += "|" + state;
    const auto found = resolved_.find(cacheKey);
    if (found != resolved_.end()) return found->second;
    ResolvedItemModel result;
    const std::size_t modelColon = itemModel.find(':');  // (a mod's item: "examplemod:ruby" is assets/examplemod/items/ruby.json)
    const auto text = models_.resources().readText(modelColon == std::string::npos ? ResourceLocation("minecraft", "items/" + itemModel + ".json") : ResourceLocation(itemModel.substr(0, modelColon), "items/" + itemModel.substr(modelColon + 1) + ".json"));
    if (!text) {
        result.missing = true;
    } else {
        const json doc = json::parse(*text, nullptr, false, true);
        if (doc.is_discarded()) {
            result.missing = true;
        } else {
            result = resolveItemModel(doc, &models_, context, properties);
        }
    }
    return resolved_.emplace(cacheKey, std::move(result)).first->second;
}

struct ItemIcons::Rendered {
    Image image;
    std::string kind;  // "flat", "block", "stand-in", "missing"
};

ItemIcons::Rendered ItemIcons::renderPart(const IconPart& part, int size, int stackColor, const std::string& context) {
    const std::vector<std::uint32_t> tints = part.tintsFor(stackColor);
    Rendered r;
    r.image = blankImage(size);
    const auto info = models_.itemModelInfo(part.model);

    const auto missingCube = [&] {
        r.kind = "missing";
        r.image = rasterize(models_, cubeQuads(models_.layerFor("missingno")), defaultGui(), true, {}, size);
    };
    if (!info) {
        missingCube();
        return r;
    }
    if (info->generated) {
        r.kind = "flat";
        for (std::size_t i = 0; i < info->layers.size(); ++i) {
            const std::string& name = info->layers[i];
            auto it = textures_.find(name);
            if (it == textures_.end()) {
                Image image;
                const std::size_t layerColon = name.find(':');  // ("examplemod:item/ruby")
                const ResourceLocation layerLocation = layerColon == std::string::npos ? ResourceLocation("minecraft", "textures/" + name + ".png") : ResourceLocation(name.substr(0, layerColon), "textures/" + name.substr(layerColon + 1) + ".png");
                if (const auto bytes = models_.resources().readBytes(layerLocation)) {
                    if (auto decoded = decodePng(*bytes); decoded && !decoded->empty()) image = firstFrame(*decoded);
                }
                if (image.empty()) image = models_.layerImage(models_.layerFor("missingno"));  // (the game's magenta and black squares)
                it = textures_.emplace(name, std::move(image)).first;
            }
            Image layer = resizeNearest(it->second, size);
            if (i < tints.size()) tintImage(layer, tints[i]);
            drawOver(r.image, layer);
        }
        if (context != "gui") {
            // ItemModelGenerator: the picture pushed out one pixel, with a front, a back and a thin face on every edge.
            constexpr float z0 = 7.5f / 16.0f, z1 = 8.5f / 16.0f;
            DisplayTransform shown;
            shown.rotation = {18.0f, 32.0f, 28.0f};  // face and a side edge, so the thickness reads in the hand
            shown.scale = {0.95f, 0.95f, 0.95f};
            shown.present = true;
            Image composed = blankImage(size);
            for (std::size_t li = 0; li < info->layers.size(); ++li) {
                const std::string& name = info->layers[li];
                auto it = textures_.find(name);
                if (it == textures_.end() || it->second.empty()) continue;
                Image tile = it->second;
                if (li < tints.size()) tintImage(tile, tints[li]);
                const int n = std::max(tile.width, 1);
                const float step = 1.0f / static_cast<float>(n);
                const auto opaque = [&](int x, int y) {
                    return x >= 0 && y >= 0 && x < tile.width && y < tile.height && tile.rgba[(static_cast<std::size_t>(y) * static_cast<std::size_t>(tile.width) + static_cast<std::size_t>(x)) * 4 + 3] > 25;
                };
                std::vector<ModelQuad> quads;
                ModelQuad front;
                front.pos = {{{0.0f, 1.0f, z1}, {0.0f, 0.0f, z1}, {1.0f, 0.0f, z1}, {1.0f, 1.0f, z1}}};
                front.uv = {{{0.0f, 0.0f}, {0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}}};
                front.type = RenderType::Cutout;
                front.shade = false;
                quads.push_back(front);
                ModelQuad back;
                back.pos = {{{1.0f, 1.0f, z0}, {1.0f, 0.0f, z0}, {0.0f, 0.0f, z0}, {0.0f, 1.0f, z0}}};
                back.uv = {{{1.0f, 0.0f}, {1.0f, 1.0f}, {0.0f, 1.0f}, {0.0f, 0.0f}}};
                back.type = RenderType::Cutout;
                back.shade = false;
                quads.push_back(back);
                for (int py = 0; py < tile.height; ++py) {
                    for (int px = 0; px < tile.width; ++px) {
                        if (!opaque(px, py)) continue;
                        const float x0 = static_cast<float>(px) * step, x1 = x0 + step;
                        const float yTop = 1.0f - static_cast<float>(py) * step, yBottom = yTop - step;
                        const float cu = (static_cast<float>(px) + 0.5f) * step, cv = (static_cast<float>(py) + 0.5f) * step;
                        const std::array<std::array<float, 2>, 4> centre = {{{cu, cv}, {cu, cv}, {cu, cv}, {cu, cv}}};
                        const auto edge = [&](std::array<std::array<float, 3>, 4> pos) {
                            ModelQuad q;
                            q.pos = pos;
                            q.uv = centre;
                            q.type = RenderType::Cutout;
                            q.shade = true;
                            quads.push_back(q);
                        };
                        if (!opaque(px - 1, py)) edge({{{x0, yTop, z0}, {x0, yBottom, z0}, {x0, yBottom, z1}, {x0, yTop, z1}}});
                        if (!opaque(px + 1, py)) edge({{{x1, yTop, z1}, {x1, yBottom, z1}, {x1, yBottom, z0}, {x1, yTop, z0}}});
                        if (!opaque(px, py - 1)) edge({{{x0, yTop, z0}, {x0, yTop, z1}, {x1, yTop, z1}, {x1, yTop, z0}}});
                        if (!opaque(px, py + 1)) edge({{{x0, yBottom, z1}, {x0, yBottom, z0}, {x1, yBottom, z0}, {x1, yBottom, z1}}});
                    }
                }
                drawOver(composed, rasterize(models_, quads, shown, true, {}, size, &tile));
            }
            r.image = std::move(composed);
        }
        return r;
    }
    if (!part.special.empty() || info->builtinEntity || !info->quads || info->quads->empty()) {
        // The chests: the game draws the chest model itself (ChestSpecialRenderer: the closed chest, as it stands in the world with its front on
        // the south side, which the item's display transform turns to face the viewer). The model comes from entity-models.json and its
        // picture from textures/entity/chest/<name>.png.
        if (part.special == "chest") {
            if (!chestModelTried_) {
                chestModelTried_ = true;
                std::string error;
                chestModel_ = loadEntityModel(models_.resources().dataRoot(), "minecraft:chest#main", error);
                if (!chestModel_) falcon::log::line("chest icon: %s\n", error.c_str());
            }
            const std::string textureName = "entity/chest/" + (part.specialTexture.empty() ? std::string("normal") : part.specialTexture);
            auto it = textures_.find(textureName);
            if (it == textures_.end()) {
                Image image;
                if (const auto bytes = models_.resources().readBytes(ResourceLocation("minecraft", "textures/" + textureName + ".png"))) {
                    if (auto decoded = decodePng(*bytes); decoded && !decoded->empty()) image = firstFrame(*decoded);
                }
                it = textures_.emplace(textureName, std::move(image)).first;
            }
            if (chestModel_ && !it->second.empty()) {
                std::vector<ModelQuad> quads;
                const auto addPart = [&](const auto& self, const EntityPart& p, float ox, float oy, float oz) -> void {
                    // (The lid is shut, so the parts only need their offsets; block entity models are y-up and in 1/16 blocks.)
                    const float px = ox + p.offset[0], py = oy + p.offset[1], pz = oz + p.offset[2];
                    for (const EntityPolygon& poly : p.polygons) {
                        ModelQuad q;
                        for (std::size_t i = 0; i < 4; ++i) {
                            q.pos[i] = {(poly.vertex[i][0] + px) / 16.0f, (poly.vertex[i][1] + py) / 16.0f, (poly.vertex[i][2] + pz) / 16.0f};
                            q.uv[i] = {poly.vertex[i][3], poly.vertex[i][4]};
                        }
                        quads.push_back(q);
                    }
                    for (const EntityPart& c : p.children) self(self, c, px, py, pz);
                };
                addPart(addPart, *chestModel_, 0.0f, 0.0f, 0.0f);
                r.kind = "entity";
                r.image = rasterize(models_, quads, info->display.count("gui") != 0 ? info->display.at("gui") : defaultGui(), true, {}, size, &it->second);
                return r;
            }
        }
        // The trident: TridentSpecialRenderer draws the entity model itself, so its picture is that model with its own texture, placed by
        // the item's "gui" display transform (the same way the chest's picture is made).
        if (part.special == "trident") {
            if (!tridentModelTried_) {
                tridentModelTried_ = true;
                std::string error;
                tridentModel_ = loadEntityModel(models_.resources().dataRoot(), "minecraft:trident#main", error);
                if (!tridentModel_) falcon::log::line("trident icon: %s\n", error.c_str());
            }
            const std::string textureName = "entity/trident/trident";
            auto it = textures_.find(textureName);
            if (it == textures_.end()) {
                Image image;
                if (const auto bytes = models_.resources().readBytes(ResourceLocation("minecraft", "textures/" + textureName + ".png"))) {
                    if (auto decoded = decodePng(*bytes); decoded && !decoded->empty()) image = firstFrame(*decoded);
                }
                it = textures_.emplace(textureName, std::move(image)).first;
            }
            if (tridentModel_ && !it->second.empty()) {
                std::vector<ModelQuad> quads;
                const auto addPart = [&](const auto& self, const EntityPart& p, float ox, float oy, float oz) -> void {
                    const float px = ox + p.offset[0], py = oy + p.offset[1], pz = oz + p.offset[2];
                    for (const EntityPolygon& poly : p.polygons) {
                        ModelQuad q;
                        for (std::size_t i = 0; i < 4; ++i) {
                            q.pos[i] = {(poly.vertex[i][0] + px) / 16.0f, -(poly.vertex[i][1] + py) / 16.0f, -(poly.vertex[i][2] + pz) / 16.0f};
                            q.uv[i] = {poly.vertex[i][3], poly.vertex[i][4]};
                        }
                        quads.push_back(q);
                    }
                    for (const EntityPart& c : p.children) self(self, c, px, py, pz);
                };
                addPart(addPart, *tridentModel_, 0.0f, 0.0f, 0.0f);
                r.kind = "entity";
                r.image = rasterize(models_, quads, info->display.count("gui") != 0 ? info->display.at("gui") : defaultGui(), true, {}, size, &it->second);
                return r;
            }
        }
        // Heads, the shield, the conduit and the decorated pot: the game's entity model and picture, placed as the item file's "transformation"
        // says (a head and a shield are modelled upside down) and shown by the item's "gui" transform.
        {
            struct Piece {
                std::string model;
                std::string picture;     // under textures/entity/
                const char* skip;        // a part of the model not to draw
                std::uint32_t tint = 0xFFFFFFu;  // multiplied into the picture (a banner's flag takes its dye)
                bool closedLid = false;  // a shulker box's lid, pinned shut
            };
            std::vector<Piece> pieces;
            std::array<float, 3> move{0.0f, 0.0f, 0.0f};
            float flip = -1.0f;  // y and z
            float scale = 1.0f;  // the model's size (a banner and a shulker box are not full size)
            const auto head = [&](const char* model, const char* picture) {
                pieces.push_back({model, picture, ""});
                move = {0.5f, 0.0f, 0.5f};
            };
            if (part.special == "player_head") {
                head("player_head", "player/wide/steve");
            } else if (part.special == "head") {
                const std::string& k = part.specialDetail;
                if (k == "skeleton") head("skeleton_skull", "skeleton/skeleton");
                if (k == "wither_skeleton") head("wither_skeleton_skull", "skeleton/wither_skeleton");
                if (k == "zombie") head("zombie_head", "zombie/zombie");
                if (k == "creeper") head("creeper_head", "creeper/creeper");
                if (k == "piglin") head("piglin_head", "piglin/piglin");
                if (k == "dragon") head("dragon_skull", "enderdragon/dragon");
            } else if (part.special == "shield") {
                pieces.push_back({"shield", banner_art::isArtPath(part.specialTexture) ? part.specialTexture.substr(7) : std::string("shield/shield_base_nopattern"), ""});
            } else if (part.special == "conduit") {
                pieces.push_back({"conduit#shell", "conduit/base", ""});
                move = {0.5f, 0.5f, 0.5f};
                flip = 1.0f;
            } else if (part.special == "decorated_pot") {
                pieces.push_back({"decorated_pot_sides", "decorated_pot/decorated_pot_side", ""});
                pieces.push_back({"decorated_pot_base", "decorated_pot/decorated_pot_base", "bottom"});  // (drawn over the sides: the bottom is not seen)
                flip = 1.0f;
            } else if (part.special == "shulker_box") {
                // ShulkerBoxRenderer at rest, facing up (the world's transform, with the item's own size): the lid pinned shut.
                const std::string texture = part.specialTexture.empty() ? std::string("shulker") : part.specialTexture;
                pieces.push_back({"shulker_box", "shulker/" + texture, "", 0xFFFFFFu, true});
                move = {0.5f, 0.5f + 0.9995f, 0.5f};
                scale = 0.9995f;
            } else if (part.special == "banner") {
                // BannerRenderer: the cloth and pole in white, the flag in the dye's colour, at two thirds of a block.
                // (a patterned one has its colours in the picture itself)
                const bool art = banner_art::isArtPath(part.specialTexture);
                const std::string picture = art ? part.specialTexture.substr(7) : std::string("banner/banner_base");
                pieces.push_back({"standing_banner#main", picture, ""});
                pieces.push_back({"standing_banner#flag", picture, "", art ? 0xFFFFFFu : dyeColor(part.specialDetail), false});
                move = {0.5f, 0.0f, 0.5f};
                scale = 0.6666667f;
            }
            Image whole = blankImage(size);
            bool drawn = !pieces.empty();
            for (const Piece& piece : pieces) {
                std::string error;
                const std::string key = std::string("minecraft:") + piece.model + (piece.model.find('#') != std::string::npos ? "" : "#main");
                const auto model = loadEntityModel(models_.resources().dataRoot(), key, error);
                const std::string textureName = std::string("entity/") + piece.picture;
                auto it = textures_.find(textureName);
                if (it == textures_.end()) {
                    Image image;
                    if (banner_art::isArtPath(textureName)) {
                        if (auto made = banner_art::compose(models_.resources(), textureName)) image = std::move(*made);
                    } else if (const auto bytes = models_.resources().readBytes(ResourceLocation("minecraft", "textures/" + textureName + ".png"))) {
                        if (auto decoded = decodePng(*bytes); decoded && !decoded->empty()) image = std::move(*decoded);
                    }
                    it = textures_.emplace(textureName, std::move(image)).first;
                }
                if (!model || it->second.empty()) {
                    drawn = false;
                    break;
                }
                std::vector<ModelQuad> quads;
                // ModelPart.translateAndRotate: a corner turns about X, then Y, then Z, then moves to the part's place in its parent.
                const auto addPart = [&](const auto& self, const EntityPart& p, const auto& place) -> void {
                    const auto here = [&](std::array<float, 3> v) {
                        for (int axis = 0; axis < 3; ++axis) {
                            const float c = std::cos(p.rotation[static_cast<std::size_t>(axis)]), s = std::sin(p.rotation[static_cast<std::size_t>(axis)]);
                            const std::size_t a = static_cast<std::size_t>((axis + 1) % 3), b = static_cast<std::size_t>((axis + 2) % 3);
                            const float va = v[a], vb = v[b];
                            v[a] = va * c - vb * s;
                            v[b] = va * s + vb * c;
                        }
                        for (std::size_t i = 0; i < 3; ++i) v[i] += p.offset[i];
                        return place(v);
                    };
                    for (const EntityPolygon& poly : p.polygons) {
                        ModelQuad q;
                        for (std::size_t i = 0; i < 4; ++i) {
                            const std::array<float, 3> v = here({poly.vertex[i][0], poly.vertex[i][1], poly.vertex[i][2]});
                            q.pos[i] = {scale * v[0] / 16.0f + move[0], flip * scale * v[1] / 16.0f + move[1], flip * scale * v[2] / 16.0f + move[2]};
                            q.uv[i] = {poly.vertex[i][3], poly.vertex[i][4]};
                        }
                        quads.push_back(q);
                    }
                    for (const EntityPart& child : p.children) {
                        if (child.name == piece.skip) continue;
                        if (piece.closedLid && child.name == "lid") {
                            EntityPart lid = child;  // the lid's offset is absolute in the game's pose (ShulkerBoxRenderer): 24 is shut
                            lid.offset[1] = 24.0f;
                            self(self, lid, std::function<std::array<float, 3>(std::array<float, 3>)>(here));
                        } else {
                            self(self, child, std::function<std::array<float, 3>(std::array<float, 3>)>(here));
                        }
                    }
                };
                addPart(addPart, *model, std::function<std::array<float, 3>(std::array<float, 3>)>([](std::array<float, 3> v) { return v; }));
                Image tinted;  // a flag in its dye: the picture with the colour multiplied in
                const Image* picture = &it->second;
                if (piece.tint != 0xFFFFFFu) {
                    tinted = it->second;
                    for (std::size_t i = 0; i + 2 < tinted.rgba.size(); i += 4) {
                        tinted.rgba[i] = static_cast<unsigned char>(tinted.rgba[i] * ((piece.tint >> 16) & 0xFFu) / 255u);
                        tinted.rgba[i + 1] = static_cast<unsigned char>(tinted.rgba[i + 1] * ((piece.tint >> 8) & 0xFFu) / 255u);
                        tinted.rgba[i + 2] = static_cast<unsigned char>(tinted.rgba[i + 2] * (piece.tint & 0xFFu) / 255u);
                    }
                    picture = &tinted;
                }
                drawOver(whole, rasterize(models_, quads, info->display.count("gui") != 0 ? info->display.at("gui") : defaultGui(), true, {}, size, picture));
            }
            if (drawn) {
                r.kind = "entity";
                r.image = std::move(whole);
                return r;
            }
        }
        // A model the game draws with code (or one without any geometry): a stand-in picture.
        r.kind = "stand-in";
        if (part.special == "banner") {
            r.image = bannerStandIn(size, part.specialDetail);
            return r;
        }
        if (part.special == "shield") {
            Image front;  // the shield's front face: pixels [1,13) x [1,23) of the 64x64 shield texture (iron rim + wood grain)
            if (const auto bytes = models_.resources().readBytes(ResourceLocation("minecraft", "textures/entity/shield/shield_base_nopattern.png"))) {
                if (auto decoded = decodePng(*bytes); decoded && !decoded->empty()) front = cropImage(*decoded, 1, 1, 12, 22);
            }
            r.image = shieldStandIn(size, front);
            return r;
        }
        std::uint16_t layer = info->particle.empty() ? std::uint16_t{0} : models_.layerFor(info->particle);
        if (layer == 0) {  // nothing to take a picture from
            missingCube();
            return r;
        }
        r.image = rasterize(models_, cubeQuads(layer), defaultGui(), true, tints, size);
        return r;
    }
    r.kind = "block";
    // The inventory hand wants the block as the 3D cube the slot already shows, not the tiny third-person scale.
    const std::string blockContext = context == "thirdperson_righthand" ? "gui" : context;
    const DisplayTransform shown = info->display.count(blockContext) != 0 ? info->display.at(blockContext) : (info->display.count("gui") != 0 ? info->display.at("gui") : DisplayTransform{});
    r.image = rasterize(models_, *info->quads, shown, info->guiLight != "front", tints, size);
    return r;
}

// What a picture is kept under: the item model, and the colour of the stack when it has one of its own (so dyed leather of two colours are two pictures).
std::string ItemIcons::iconKey(const ItemStack& stack) {
    const std::string& model = stack.modelName();
    std::string key = stack.tintColor >= 0 ? model + "#" + std::to_string(stack.tintColor) : model;
    if (!stack.isEmpty() && !stack.components.empty()) key += banner_art::pathFor(stack.type().name, stack.components);
    return key;
}

// The part of a cache key a state adds. The numbers are kept coarse on purpose: they only have to be fine enough that two
// states choosing different models are two keys, and a bow's draw changes at 13 and 18 ticks (a whole tick apart) while a
// crossbow's wind-up changes at 0.58 (a twentieth apart). The draw is capped at 40 ticks (two whole draws): a bow held drawn
// for longer picks the same model, and the key is what the resolution is cached under.
std::string ItemModelProperties::keySuffix() const {
    std::string out;
    if (hasCompass) {
        int frame = static_cast<int>(std::floor(compassAngle * 32.0f + 0.5f)) % 32;
        if (frame < 0) frame += 32;
        out += "c" + std::to_string(frame) + (lodestone ? "l" : "s");
    }
    if (hasClock) {
        // a clock's 64 frames, and the dimension (which picks its source and so its case)
        int frame = static_cast<int>(std::floor(clockAngle * 64.0f + 0.5f)) % 64;
        if (frame < 0) frame += 64;
        out += "k" + std::to_string(frame) + (dimension == 0 ? "o" : "d");
    }
    if (usingItem) out += "|u" + std::to_string(std::min<long long>(std::llround(useDuration), 40));  // the ticks of the use
    // A use_cycle model (a brush's stroke) changes every tick of the use, within its period of ten: the picture does too.
    if (usingItem) out += "|y" + std::to_string(static_cast<long long>(std::floor(useRemaining)) % 10);
    if (crossbowPull > 0.0f) out += "|p" + std::to_string(static_cast<long long>(std::llround(crossbowPull * 20.0f)));
    if (charged) out += "|C";
    if (fishingCast) out += "|F";
    if (broken) out += "|B";
    if (damaged) out += "|D";
    if (!trimMaterial.empty()) out += "|T" + trimMaterial;  // (a trimmed armour is another model: its own key)
    // The strings and floats of custom_model_data pick a model when a pack reads them, so they are part of the picture's key.
    for (const std::string& s : customModel.strings) out += "|M" + s;
    for (const float f : customModel.floats) out += "|m" + std::to_string(f);
    return out;
}

namespace {

// The clock's needle (Time.calculate). Falcon keeps one wobbler: the game keeps one per clock model, and only one of the two sources is
// read in any dimension. The wobbler moves once a tick (Wobbler.shouldUpdate: only for a tick it has not seen), and only where a clock is drawn.
struct ClockWorld {
    long long gameTick = 0;
    float sunTurn = 0.0f;
    int dimension = 0;
};
ClockWorld g_clockWorld;

struct ClockWobbler {
    long long lastUpdateTick = 0;
    float rotation = 0.0f;
    float deltaRotation = 0.0f;
};
ClockWobbler g_clockWobbler;

// Mth.positiveModulo
float positiveModulo(float x, float y) { return std::fmod(std::fmod(x, y) + y, y); }

// RandomSource.nextFloat, which the random source of the other dimensions reads.
float randomClockTurn() {
    static std::mt19937 rng{std::random_device{}()};
    return std::uniform_real_distribution<float>(0.0f, 1.0f)(rng);
}

// Time.calculate: the source's value (DAYTIME: the sun's turn, in the Overworld; RANDOM elsewhere), smoothed by the wobbler (standardWobbler,
// factor 0.9): the needle turns the short way towards the value and carries on a little past it.
float clockNeedle(int dimension, long long gameTick) {
    const float value = dimension == 0 ? g_clockWorld.sunTurn : randomClockTurn();
    ClockWobbler& w = g_clockWobbler;
    if (w.lastUpdateTick != gameTick) {
        w.lastUpdateTick = gameTick;
        const float diff = positiveModulo(value - w.rotation + 0.5f, 1.0f) - 0.5f;
        w.deltaRotation += diff * 0.1f;
        w.deltaRotation *= 0.9f;
        w.rotation = positiveModulo(w.rotation + w.deltaRotation, 1.0f);
    }
    return w.rotation;
}

}  // namespace

void ItemIcons::setWorldContext(long long gameTick, float sunTurn, int dimension) { g_clockWorld = ClockWorld{gameTick, sunTurn, dimension}; }

// What a stack is like by its own components: worn down, loaded, broken. The game answers these from the stack wherever it is
// drawn (ItemStack.nextDamageWillBreak, isDamaged, the charged_projectiles), with or without an owner.
ItemModelProperties ItemIcons::stackProperties(const ItemStack& stack) {
    ItemModelProperties properties;
    if (stack.isEmpty()) return properties;
    properties.broken = stack.isDamageable() && stack.damage >= stack.maxDamage() - 1;
    properties.damaged = stack.isDamaged();
    properties.charged = stack.charged;
    properties.customModel = stack.customModelData;
    {
        // ArmorTrim.getTrim: the trim component ({trim:{material:"minecraft:quartz",pattern:...}}), its material without the namespace.
        std::string_view material = compoundField(componentValue(stack.components, "trim"), "material");
        if (material.size() >= 2 && material.front() == '"') material = material.substr(1, material.size() - 2);
        if (material.starts_with("minecraft:")) material.remove_prefix(10);
        properties.trimMaterial = std::string(material);
    }
    if (stack.type().name == "clock") {
        // ItemProperties time: the needle of the clock in this dimension (ContextDimension picks the case, Time.calculate the turn).
        properties.hasClock = true;
        properties.dimension = g_clockWorld.dimension;
        properties.clockAngle = clockNeedle(properties.dimension, g_clockWorld.gameTick);
    }
    return properties;
}

// ArmorTrim.getTrim: the trim component's material and pattern, as strings ("minecraft:quartz", "minecraft:sentry"), namespace dropped.
std::string ItemIcons::armorTrimKey(const ItemStack& stack) {
    if (stack.isEmpty()) return {};
    const std::string_view trim = componentValue(stack.components, "trim");
    const auto plain = [](std::string_view text) {
        if (text.size() >= 2 && text.front() == '"') text = text.substr(1, text.size() - 2);
        if (text.starts_with("minecraft:")) text.remove_prefix(10);
        return std::string(text);
    };
    const std::string material = plain(compoundField(trim, "material"));
    const std::string pattern = plain(compoundField(trim, "pattern"));
    if (material.empty() || pattern.empty()) return {};
    return material + "/" + pattern;
}

// The same plus the local player's use state: the game's GUI resolves every item it draws against the player.
ItemModelProperties ItemIcons::propertiesFor(const ItemStack& stack) const {
    ItemModelProperties properties = stackProperties(stack);
    if (stack.isEmpty()) return properties;
    if (useState_.appliesTo(stack)) {
        properties.usingItem = true;
        properties.useDuration = useState_.elapsed;
        properties.useRemaining = useState_.remaining;
        properties.crossbowPull = useState_.pull;
    }
    return properties;
}

Image ItemIcons::render(const ItemStack& stack, int size) {
    if (stack.isEmpty()) return blankImage(size);
    return renderWith(stack, size, propertiesFor(stack));
}

Image ItemIcons::renderHeld(const ItemStack& stack, int size) {
    if (stack.isEmpty()) return blankImage(size);
    return renderModelWith(stack.modelName(), size, stack.tintColor, propertiesFor(stack), "thirdperson_righthand");
}

namespace {

// ItemModelGenerator: the picture pushed out one pixel, a front, a back, and a thin face on every edge.
void extrudeGenerated(const Image& tile, std::vector<ModelQuad>& quads) {
    constexpr float z0 = 7.5f / 16.0f, z1 = 8.5f / 16.0f;
    ModelQuad front;
    front.pos = {{{0.0f, 1.0f, z1}, {0.0f, 0.0f, z1}, {1.0f, 0.0f, z1}, {1.0f, 1.0f, z1}}};
    front.uv = {{{0.0f, 0.0f}, {0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}}};
    front.type = RenderType::Cutout;
    front.shade = false;
    quads.push_back(front);
    ModelQuad back;
    back.pos = {{{1.0f, 1.0f, z0}, {1.0f, 0.0f, z0}, {0.0f, 0.0f, z0}, {0.0f, 1.0f, z0}}};
    back.uv = {{{1.0f, 0.0f}, {1.0f, 1.0f}, {0.0f, 1.0f}, {0.0f, 0.0f}}};
    back.type = RenderType::Cutout;
    back.shade = false;
    quads.push_back(back);
    const int n = std::max(tile.width, 1);
    const float step = 1.0f / static_cast<float>(n);
    const auto opaque = [&](int x, int y) {
        return x >= 0 && y >= 0 && x < tile.width && y < tile.height && tile.rgba[(static_cast<std::size_t>(y) * static_cast<std::size_t>(tile.width) + static_cast<std::size_t>(x)) * 4 + 3] > 25;
    };
    for (int py = 0; py < tile.height; ++py) {
        for (int px = 0; px < tile.width; ++px) {
            if (!opaque(px, py)) continue;
            const float x0 = static_cast<float>(px) * step, x1 = x0 + step;
            const float yTop = 1.0f - static_cast<float>(py) * step, yBottom = yTop - step;
            const float cu = (static_cast<float>(px) + 0.5f) * step, cv = (static_cast<float>(py) + 0.5f) * step;
            const std::array<std::array<float, 2>, 4> centre = {{{cu, cv}, {cu, cv}, {cu, cv}, {cu, cv}}};
            const auto edge = [&](std::array<std::array<float, 3>, 4> pos) {
                ModelQuad q;
                q.pos = pos;
                q.uv = centre;
                q.type = RenderType::Cutout;
                q.shade = true;
                quads.push_back(q);
            };
            if (!opaque(px - 1, py)) edge({{{x0, yTop, z0}, {x0, yBottom, z0}, {x0, yBottom, z1}, {x0, yTop, z1}}});
            if (!opaque(px + 1, py)) edge({{{x1, yTop, z1}, {x1, yBottom, z1}, {x1, yBottom, z0}, {x1, yTop, z0}}});
            if (!opaque(px, py - 1)) edge({{{x0, yTop, z0}, {x0, yTop, z1}, {x1, yTop, z1}, {x1, yTop, z0}}});
            if (!opaque(px, py + 1)) edge({{{x0, yBottom, z1}, {x0, yBottom, z0}, {x1, yBottom, z0}, {x1, yBottom, z1}}});
        }
    }
}

DisplayTransform heldTransform(const ItemModelInfo& info) {
    DisplayTransform t = info.transform("thirdperson_righthand");
    if (!t.present) t = info.transform("thirdperson_lefthand");
    return t;
}

}  // namespace

HeldItemInHand ItemIcons::heldInHand(const ItemStack& stack) {
    HeldItemInHand out;
    if (stack.isEmpty()) return out;
    std::lock_guard<std::mutex> lock(renderMutex_);
    const ResolvedItemModel& model = resolved(stack.modelName(), "thirdperson_righthand", propertiesFor(stack));
    if (model.missing || model.parts.empty()) {
        HeldItemInHand::Piece piece;
        piece.picture = models_.layerImage(models_.layerFor("missingno"));
        piece.quads = cubeQuads(0);
        out.pieces.push_back(std::move(piece));
        return out;
    }
    const auto layerPicture = [this](const std::string& name) -> Image {
        auto it = textures_.find(name);
        if (it == textures_.end()) {
            Image image;
            const std::size_t layerColon = name.find(':');
            const ResourceLocation layerLocation = layerColon == std::string::npos ? ResourceLocation("minecraft", "textures/" + name + ".png")
                                                                                  : ResourceLocation(name.substr(0, layerColon), "textures/" + name.substr(layerColon + 1) + ".png");
            if (const auto bytes = models_.resources().readBytes(layerLocation)) {
                if (auto decoded = decodePng(*bytes); decoded && !decoded->empty()) image = firstFrame(*decoded);
            }
            if (image.empty()) image = models_.layerImage(models_.layerFor(name));
            if (image.empty()) image = models_.layerImage(models_.layerFor("missingno"));
            it = textures_.emplace(name, std::move(image)).first;
        }
        return it->second;
    };
    bool haveTransform = false;
    for (const IconPart& part : model.parts) {
        const auto info = models_.itemModelInfo(part.model);
        if (info && !haveTransform) {
            out.transform = heldTransform(*info);
            haveTransform = out.transform.present || info->generated || (info->quads && !info->quads->empty());
        }
        const std::vector<std::uint32_t> tints = part.tintsFor(stack.tintColor);
        if (info && info->generated) {
            for (std::size_t li = 0; li < info->layers.size(); ++li) {
                HeldItemInHand::Piece piece;
                piece.picture = layerPicture(info->layers[li]);
                if (li < tints.size()) tintImage(piece.picture, tints[li]);
                piece.translation = part.translation;
                extrudeGenerated(piece.picture, piece.quads);
                out.pieces.push_back(std::move(piece));
            }
            continue;
        }
        if (info && info->quads && !info->quads->empty() && part.special.empty()) {
            std::map<std::uint16_t, HeldItemInHand::Piece> byLayer;
            for (ModelQuad quad : *info->quads) {
                auto& piece = byLayer[quad.layer];
                if (piece.picture.empty()) {
                    piece.picture = models_.layerImage(quad.layer);
                    if (quad.tint >= 0 && static_cast<std::size_t>(quad.tint) < tints.size()) tintImage(piece.picture, tints[static_cast<std::size_t>(quad.tint)]);
                    piece.translation = part.translation;
                }
                piece.quads.push_back(quad);
            }
            for (auto& entry : byLayer) out.pieces.push_back(std::move(entry.second));
            continue;
        }
        if (part.special == "chest") {
            if (!chestModelTried_) {
                chestModelTried_ = true;
                std::string error;
                chestModel_ = loadEntityModel(models_.resources().dataRoot(), "minecraft:chest#main", error);
                if (!chestModel_) falcon::log::line("chest icon: %s\n", error.c_str());
            }
            const std::string textureName = "entity/chest/" + (part.specialTexture.empty() ? std::string("normal") : part.specialTexture);
            if (chestModel_) {
                HeldItemInHand::Piece piece;
                piece.picture = layerPicture(textureName);
                piece.translation = part.translation;
                const auto addPart = [&](const auto& self, const EntityPart& p, float ox, float oy, float oz) -> void {
                    const float px = ox + p.offset[0], py = oy + p.offset[1], pz = oz + p.offset[2];
                    for (const EntityPolygon& poly : p.polygons) {
                        ModelQuad q;
                        for (std::size_t i = 0; i < 4; ++i) {
                            q.pos[i] = {(poly.vertex[i][0] + px) / 16.0f, (poly.vertex[i][1] + py) / 16.0f, (poly.vertex[i][2] + pz) / 16.0f};
                            q.uv[i] = {poly.vertex[i][3], poly.vertex[i][4]};
                        }
                        piece.quads.push_back(q);
                    }
                    for (const EntityPart& c : p.children) self(self, c, px, py, pz);
                };
                addPart(addPart, *chestModel_, 0.0f, 0.0f, 0.0f);
                out.pieces.push_back(std::move(piece));
                continue;
            }
        }
        // A model the game draws with code still sits in the hand as its stand-in picture, pushed out like a generated item.
        HeldItemInHand::Piece piece;
        piece.picture = renderPart(part, 16, stack.tintColor, "gui").image;
        piece.translation = part.translation;
        if (!piece.picture.empty()) extrudeGenerated(piece.picture, piece.quads);
        if (!piece.quads.empty()) out.pieces.push_back(std::move(piece));
    }
    return out;
}

Image ItemIcons::renderInWorld(const ItemStack& stack, int size) {
    if (stack.isEmpty()) return blankImage(size);
    return renderWith(stack, size, stackProperties(stack));
}

Image ItemIcons::renderWith(const ItemStack& stack, int size, const ItemModelProperties& properties) {
    if (stack.isEmpty()) return blankImage(size);
    return renderModelWith(stack.modelName(), size, stack.tintColor, properties, "gui", banner_art::pathFor(stack.type().name, stack.components));
}

Image ItemIcons::renderModel(const std::string& itemModel, int size, int stackColor) { return renderModelWith(itemModel, size, stackColor, ItemModelProperties{}); }

Image ItemIcons::renderModelWith(const std::string& itemModel, int size, int stackColor, const ItemModelProperties& properties, const std::string& context, const std::string& art) {
    Image out = blankImage(size);
    std::lock_guard<std::mutex> lock(renderMutex_);
    const ResolvedItemModel& model = resolved(itemModel, context, properties);
    if (model.missing) {
        IconPart part;
        part.model = "builtin/missing";
        return renderPart(part, size).image;
    }
    // A composite (a bed's head and foot) is one picture: each piece keeps its translation, and the whole is fitted as one model.
    bool joined = false;
    for (const IconPart& part : model.parts) {
        joined = joined || part.translation[0] != 0.0f || part.translation[1] != 0.0f || part.translation[2] != 0.0f;
    }
    if (joined) {
        std::vector<ModelQuad> quads;
        DisplayTransform display = defaultGui();
        for (const IconPart& part : model.parts) {
            const auto info = models_.itemModelInfo(part.model);
            if (!info || !info->quads || info->quads->empty()) continue;
            if (info->display.count("gui") != 0) display = info->display.at("gui");
            for (ModelQuad quad : *info->quads) {
                for (auto& p : quad.pos) {
                    p[0] += part.translation[0];
                    p[1] += part.translation[1];
                    p[2] += part.translation[2];
                }
                quads.push_back(quad);
            }
        }
        if (!quads.empty()) return rasterize(models_, quads, display, true, {}, size);
    }
    for (const IconPart& part : model.parts) {
        if (art.empty() || (part.special != "banner" && part.special != "shield")) {
            drawOver(out, renderPart(part, size, stackColor, context).image);
            continue;
        }
        IconPart patterned = part;  // (the layers of this stack, not of the item)
        patterned.specialTexture = art;
        drawOver(out, renderPart(patterned, size, stackColor, context).image);
    }
    return out;
}

std::string ItemIcons::kindOf(const ItemStack& stack) {
    if (stack.isEmpty()) return "empty";
    return kindOfModel(stack.modelName());
}

std::string ItemIcons::kindOfModel(const std::string& itemModel) {
    std::lock_guard<std::mutex> lock(renderMutex_);
    const ResolvedItemModel& model = resolved(itemModel);
    if (model.missing) return "missing";
    if (model.parts.empty()) return "empty";
    std::string kind;
    for (const IconPart& part : model.parts) {
        const std::string k = renderPart(part, 8).kind;
        if (kind.empty() || k == "missing" || (k == "stand-in" && kind != "missing")) kind = k;
    }
    return kind;
}

void ItemIcons::setScale(int guiScale) {
    const int s = std::clamp(16 * guiScale, 16, kMaxSize);
    if (s == iconPixels_.load(std::memory_order_relaxed)) return;
    iconPixels_.store(s, std::memory_order_relaxed);
    // The icons were made at the old size; drop them so they are re-made at the new one (crisp at 1:1 again).
    cell_.clear();
    next_ = 0;
    std::lock_guard<std::mutex> lock(queueMutex_);
    ready_.clear();
    queued_.clear();
    queue_.clear();
}

void ItemIcons::reload() {
    cell_.clear();
    next_ = 0;
    {
        std::unique_lock<std::mutex> lock(queueMutex_);
        queue_.clear();
        idle_.wait(lock, [this] { return !busy_; });  // (the picture the worker is in the middle of is from the old packs)
        ready_.clear();
        queued_.clear();
    }
    std::lock_guard<std::mutex> lock(renderMutex_);
    resolved_.clear();
    textures_.clear();
    chestModel_.reset();
    chestModelTried_ = false;
    tridentModel_.reset();
    tridentModelTried_ = false;
}

// The atlas cell of a stack: the model it resolves to this frame, not the numbers that picked it, so that a bow drawn and a bow
// at rest that come to the same model share one picture and one cell.
std::string ItemIcons::pictureKey(const ItemStack& stack, const ItemModelProperties& properties) {
    std::string key = iconKey(stack);
    if (stack.isEmpty()) return key;
    const ResolvedItemModel& model = resolved(stack.modelName(), "gui", properties);
    for (const IconPart& part : model.parts) key += "|" + part.model + "/" + part.special + "/" + part.specialDetail + "/" + part.specialTexture;
    return key;
}

ItemIcons::Slot ItemIcons::slot(const ItemStack& stack) {
    if (atlas_.id() == 0) atlas_ = Texture2D::empty(kMaxSize * kColumns, kMaxSize * kRows, FilterMode::Nearest);  // (the first picture: now there is a GL context)
    const ItemModelProperties properties = propertiesFor(stack);
    std::string key;
    {
        std::lock_guard<std::mutex> lock(renderMutex_);  // (pictureKey reads the resolved models)
        key = pictureKey(stack, properties);
    }
    auto it = cell_.find(key);
    if (it == cell_.end()) {
        const int capacity = kColumns * kRows;
        const int index = next_ % capacity;
        if (next_ >= capacity) {  // reuse the oldest cell
            for (auto e = cell_.begin(); e != cell_.end(); ++e) {
                if (e->second == index) {
                    cell_.erase(e);
                    break;
                }
            }
        }
        ++next_;
        Image picture;
        bool prepared = false;
        {
            std::lock_guard<std::mutex> lock(queueMutex_);
            if (const auto r = ready_.find(key); r != ready_.end()) {  // made in the background already
                picture = std::move(r->second);
                ready_.erase(r);
                prepared = true;
            }
        }
        if (!prepared || picture.width != iconPixels_.load(std::memory_order_relaxed)) picture = renderWith(stack, iconPixels_.load(std::memory_order_relaxed), properties);
        atlas_.upload((index % kColumns) * kMaxSize, (index / kColumns) * kMaxSize, picture);
        std::vector<Span>& spans = spans_[index];
        spans.clear();
        for (int y = 0; y < picture.height && y < kMaxSize; ++y) {
            for (int x = 0, from = -1; x <= picture.width; ++x) {
                const bool solid = x < picture.width && picture.alphaAt(x, y) > 25;
                if (solid && from < 0) from = x;
                if (!solid && from >= 0) {
                    spans.push_back({static_cast<std::uint8_t>(y), static_cast<std::uint8_t>(from), static_cast<std::uint8_t>(x)});
                    from = -1;
                }
            }
        }
        it = cell_.emplace(key, index).first;
    }
    const int index = it->second;
    return {static_cast<float>((index % kColumns) * kMaxSize), static_cast<float>((index / kColumns) * kMaxSize), index};
}

const std::vector<ItemIcons::Span>& ItemIcons::opaqueSpans(int cell) const {
    static const std::vector<Span> none;
    const auto found = spans_.find(cell);
    return found == spans_.end() ? none : found->second;
}

}  // namespace falcon
