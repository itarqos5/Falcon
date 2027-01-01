#include "falcon/game/world_type_screens.hpp"

#include <nlohmann/json.hpp>
#include "falcon/game/item_render.hpp"
#include "falcon/render/block_models.hpp"
#include "falcon/render/item_icons.hpp"
#include "falcon/ui/gui_graphics.hpp"
#include "falcon/world/item_registry.hpp"
#include "falcon/util/text_util.hpp"
#include "falcon/world/flat_settings.hpp"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <memory>

namespace falcon {
namespace {

constexpr int kHeader = 33;
constexpr std::uint32_t kText = 0xFFFFFFFFu, kDim = 0xFFA0A0A0u;

// A row of one or two texts: one on the left, one against the right edge.
class TextRow : public ScrollList::Entry {
public:
    TextRow(std::string left, std::string right = {}, int rowHeight = 18) : Entry(rowHeight), left_(std::move(left)), right_(std::move(right)) {}
    void render(GuiGraphics& graphics, const Rect& r, int, int, const ScrollList::RowState&) override {
        const float y = static_cast<float>(r.y + (r.height - 8) / 2);
        graphics.text(left_, static_cast<float>(r.x + 4), y, kText);
        if (!right_.empty()) graphics.text(right_, static_cast<float>(r.x + r.width - 4 - graphics.textWidth(right_)), y, kText);
    }

private:
    std::string left_, right_;
};

// CreateFlatWorldScreen.extractRenderState's rows: the item in a slot, its name, and what goes with it on the right.
class ItemRow : public ScrollList::Entry {
public:
    ItemRow(const ScreenServices& services, const std::string& id, std::string left, std::string right, int rowHeight)
        : Entry(rowHeight), services_(services), left_(std::move(left)), right_(std::move(right)) {
        std::string name = id.substr(id.find(':') + 1);
        if (name == "water" || name == "lava") name += "_bucket";  // (a fluid is shown as its bucket; air as an empty slot)
        if (const auto item = itemRegistry().find(name); item && *item != Item::Air) stack_ = ItemStack(*item, 1);
    }
    void render(GuiGraphics& graphics, const Rect& r, int, int, const ScrollList::RowState&) override {
        const int top = r.y + (r.height - 18) / 2;
        graphics.blitSprite("container/slot", r.x, top, 18, 18);
        if (!stack_.isEmpty() && services_.menuIcons) {
            if (ItemIcons* icons = services_.menuIcons()) drawItem(graphics, *icons, stack_, r.x + 1, top + 1);
        }
        const float y = static_cast<float>(r.y + (r.height - 8) / 2);
        graphics.text(left_, static_cast<float>(r.x + 23), y, kText);
        if (!right_.empty()) graphics.text(right_, static_cast<float>(r.x + r.width - 4 - graphics.textWidth(right_)), y, kText);
    }

private:
    const ScreenServices& services_;
    ItemStack stack_;
    std::string left_, right_;
};

std::string translated(const Language& language, const char* kind, const std::string& id) {
    const std::size_t colon = id.find(':');
    const std::string space = colon == std::string::npos ? "minecraft" : id.substr(0, colon);
    const std::string path = colon == std::string::npos ? id : id.substr(colon + 1);
    const std::string key = std::string(kind) + '.' + space + '.' + path;
    std::string name = language.get(key);
    return name == key ? id : name;
}

std::string lower(std::string text) {
    for (char& c : text) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return text;
}

// The .json files of a folder of the game's data, by name, sorted.
std::vector<std::string> jsonNames(const std::filesystem::path& dir) {
    std::vector<std::string> names;
    std::error_code ec;
    for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
        if (entry.path().extension() == ".json") names.push_back(utf8FromPath(entry.path().stem()));
    }
    std::sort(names.begin(), names.end());
    return names;
}

// A flat_level_generator_preset file's settings as preset text; empty when it cannot be read.
std::string presetText(const std::filesystem::path& file) {
    std::ifstream in(file, std::ios::binary);
    if (!in) return {};
    const nlohmann::json root = nlohmann::json::parse(in, nullptr, false);
    if (root.is_discarded() || !root.contains("settings")) return {};
    const nlohmann::json& settings = root["settings"];
    FlatSettings flat;
    flat.biome = settings.value("biome", std::string("minecraft:plains"));
    for (const auto& layer : settings.value("layers", nlohmann::json::array())) {
        flat.layers.push_back({layer.value("block", std::string("minecraft:air")), layer.value("height", 1)});
    }
    return flat.toString();
}

FlatSettings parsed(const std::string& text) {
    FlatSettings flat = FlatSettings::classic();
    if (!text.empty() && !FlatSettings::parse(text, flat)) flat = FlatSettings::classic();
    return flat;
}

void title(GuiGraphics& graphics, const std::string& text, int width, int y) {
    graphics.text(text, static_cast<float>((width - graphics.textWidth(text)) / 2), static_cast<float>(y), kText);
}

}  // namespace

FlatWorldScreen::FlatWorldScreen(ScreenNavigator& navigator, ScreenServices& services, std::string& settings)
    : Screen(navigator), services_(services), result_(settings), settings_(parsed(settings).toString()) {}

void FlatWorldScreen::init() {
    const Language& lang = services_.language;
    constexpr int footer = 64;
    list_ = &addWidget<ScrollList>(0, kHeader + 12, width_, height_ - kHeader - 12 - footer, 18, 240, ScrollList::ScrollbarPlacement::RightOfRow, false, true);
    list_->onSelectionChanged = [this](int index) { remove_->active = index >= 0; };

    const int left = width_ / 2 - 154, top = height_ - footer + 8;
    remove_ = &addButton(lang.get("createWorld.customize.flat.removeLayer"), {left, top, 150, 20}, [this] {
        FlatSettings flat = parsed(settings_);
        const int row = list_->selectedIndex(), count = static_cast<int>(flat.layers.size());
        if (row < 0 || row >= count) return;
        flat.layers.erase(flat.layers.begin() + (count - 1 - row));  // (the rows are the layers from the top)
        settings_ = flat.toString();
        fill();
        if (row < count - 1) list_->select(row);
    });
    addButton(lang.get("createWorld.customize.presets"), {left + 158, top, 150, 20},
              [this] { navigator_.push(std::make_unique<FlatPresetsScreen>(navigator_, services_, settings_)); });
    addButton(lang.get("gui.done"), {left, top + 24, 150, 20}, [this] {
        result_ = settings_;
        onClose();
    });
    addButton(lang.get("gui.cancel"), {left + 158, top + 24, 150, 20}, [this] { onClose(); });
    fill();
}

void FlatWorldScreen::fill() {
    const Language& lang = services_.language;
    const FlatSettings flat = parsed(settings_);
    list_->clearEntries();
    list_->setSelectedIndex(-1);
    const int count = static_cast<int>(flat.layers.size());
    for (int row = 0; row < count; ++row) {
        const FlatLayer& layer = flat.layers[static_cast<std::size_t>(count - 1 - row)];
        const char* key = row == 0 ? "createWorld.customize.flat.layer.top"
                                   : row == count - 1 ? "createWorld.customize.flat.layer.bottom" : "createWorld.customize.flat.layer";
        list_->addEntry<ItemRow>(services_, layer.block, translated(lang, "block", layer.block), formatLanguageString(lang.get(key), {std::to_string(layer.height)}), 18);
    }
    remove_->active = false;
}

void FlatWorldScreen::render(GuiGraphics& graphics, int mouseX, int mouseY, const FrameTime& time) {
    ui().drawBackdrop(graphics, width_, height_, time.deltaTicks);
    Screen::render(graphics, mouseX, mouseY, time);
    const Language& lang = services_.language;
    title(graphics, lang.get("createWorld.customize.flat.title"), width_, 12);
    graphics.text(lang.get("createWorld.customize.flat.tile"), static_cast<float>(width_ / 2 - 116), static_cast<float>(kHeader), kText);
    const std::string height = lang.get("createWorld.customize.flat.height");
    graphics.text(height, static_cast<float>(width_ / 2 + 116 - graphics.textWidth(height)), static_cast<float>(kHeader), kText);
}

FlatPresetsScreen::FlatPresetsScreen(ScreenNavigator& navigator, ScreenServices& services, std::string& settings)
    : Screen(navigator), services_(services), result_(settings), text_(settings) {}

void FlatPresetsScreen::init() {
    const Language& lang = services_.language;
    edit_ = &addEditBox({50, 40, width_ - 100, 20}, "", 1230);
    edit_->setText(text_);
    edit_->onChange = [this](const std::string& value) { text_ = value; };

    auto* list = &addWidget<ScrollList>(0, 80, width_, height_ - 80 - kHeader, 24, 220, ScrollList::ScrollbarPlacement::RightOfRow, false, true);
    const std::filesystem::path dir = services_.dataRoot / "minecraft" / "worldgen" / "flat_level_generator_preset";
    std::vector<std::string> names;
    // The order the game shows them in is the visible tag's.
    std::ifstream tag(services_.dataRoot / "minecraft" / "tags" / "worldgen" / "flat_level_generator_preset" / "visible.json", std::ios::binary);
    if (const nlohmann::json root = tag ? nlohmann::json::parse(tag, nullptr, false) : nlohmann::json(); root.is_object()) {
        for (const auto& value : root.value("values", nlohmann::json::array())) {
            if (value.is_string()) names.push_back(value.get<std::string>().substr(value.get<std::string>().find(':') + 1));
        }
    }
    if (names.empty()) names = jsonNames(dir);
    for (const std::string& name : names) {
        std::string display = "grass_block";  // the preset's own "display" item
        std::ifstream file(dir / (name + ".json"), std::ios::binary);
        if (const nlohmann::json root = file ? nlohmann::json::parse(file, nullptr, false) : nlohmann::json(); root.is_object()) display = root.value("display", display);
        list->addEntry<ItemRow>(services_, display, translated(lang, "flat_world_preset", name), "", 24);
    }
    list->onSelectionChanged = [this, dir, names](int index) {
        if (index < 0 || index >= static_cast<int>(names.size())) return;
        const std::string preset = presetText(dir / (names[static_cast<std::size_t>(index)] + ".json"));
        if (preset.empty()) return;
        text_ = preset;
        edit_->setText(preset);
    };

    const int left = width_ / 2 - 154;
    addButton(lang.get("createWorld.customize.presets.select"), {left, height_ - 28, 150, 20}, [this] {
        FlatSettings flat;
        if (FlatSettings::parse(text_, flat) && !flat.layers.empty()) result_ = flat.toString();
        onClose();
    });
    addButton(lang.get("gui.cancel"), {left + 158, height_ - 28, 150, 20}, [this] { onClose(); });
}

void FlatPresetsScreen::render(GuiGraphics& graphics, int mouseX, int mouseY, const FrameTime& time) {
    ui().drawBackdrop(graphics, width_, height_, time.deltaTicks);
    Screen::render(graphics, mouseX, mouseY, time);
    title(graphics, services_.language.get("createWorld.customize.presets.title"), width_, 8);
    graphics.text(services_.language.get("createWorld.customize.presets.share"), 50.0f, 28.0f, kDim);
    graphics.text(services_.language.get("createWorld.customize.presets.list"), 50.0f, 68.0f, kDim);
}

BuffetWorldScreen::BuffetWorldScreen(ScreenNavigator& navigator, ScreenServices& services, std::string& biome)
    : Screen(navigator), services_(services), result_(biome), selected_(biome.empty() ? "minecraft:plains" : biome) {}

void BuffetWorldScreen::init() {
    const Language& lang = services_.language;
    auto& search = addEditBox({width_ / 2 - 100, 24, 200, 15}, lang.get("createWorld.customize.buffet.search"));
    search.setText(filter_);
    search.onChange = [this](const std::string& value) {
        filter_ = value;
        fill();
    };
    list_ = &addWidget<ScrollList>(0, 48, width_, height_ - 48 - kHeader, 15, 220, ScrollList::ScrollbarPlacement::RightOfRow, false, true);
    list_->onSelectionChanged = [this](int index) {
        if (index >= 0 && index < static_cast<int>(shown_.size())) selected_ = shown_[static_cast<std::size_t>(index)];
    };
    const int left = width_ / 2 - 154;
    addButton(lang.get("gui.done"), {left, height_ - 28, 150, 20}, [this] {
        result_ = selected_;
        onClose();
    });
    addButton(lang.get("gui.cancel"), {left + 158, height_ - 28, 150, 20}, [this] { onClose(); });
    fill();
    setFocus(&search);
}

void BuffetWorldScreen::fill() {
    std::vector<std::pair<std::string, std::string>> biomes;  // (the name shown, the id)
    for (const std::string& name : jsonNames(services_.dataRoot / "minecraft" / "worldgen" / "biome")) {
        const std::string id = "minecraft:" + name;
        std::string label = translated(services_.language, "biome", id);
        if (!filter_.empty() && lower(label).find(lower(filter_)) == std::string::npos) continue;
        biomes.emplace_back(std::move(label), id);
    }
    std::sort(biomes.begin(), biomes.end());
    list_->clearEntries();
    list_->setSelectedIndex(-1);
    shown_.clear();
    for (const auto& [label, id] : biomes) {
        shown_.push_back(id);
        list_->addEntry<TextRow>(label, "", 15);
        if (id == selected_) list_->setSelectedIndex(static_cast<int>(shown_.size()) - 1);
    }
}

void BuffetWorldScreen::render(GuiGraphics& graphics, int mouseX, int mouseY, const FrameTime& time) {
    ui().drawBackdrop(graphics, width_, height_, time.deltaTicks);
    Screen::render(graphics, mouseX, mouseY, time);
    title(graphics, services_.language.get("createWorld.customize.buffet.title"), width_, 8);
}

}  // namespace falcon
