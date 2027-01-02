#include "falcon/game/structure_block_edit_screen.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdio>
#include <iterator>
#include <string>

namespace falcon {
namespace {

constexpr int kKeyEnter = 257;
constexpr int kKeypadEnter = 335;
constexpr std::uint32_t kGray = 0xFFA0A0A0u;        // the labels (-6250336 in the game's screen)
constexpr std::uint32_t kDim = 0xC0101010u;         // the in-game screen's see-through background (Screen.renderTransparentBackground)
constexpr std::size_t kNoPos = std::string::npos;

// The modes in the order the mode button cycles them. The first three are the ones it shows by default; DATA joins when it is the block's mode or
// when Alt is held (the game's CycleButton.withValues(defaults, all)).
constexpr std::array<StructureMode, 4> kModes{StructureMode::Save, StructureMode::Load, StructureMode::Corner, StructureMode::Data};

// StructureBlockEditScreen.isValidCharacterForName (the game's Screen.isValidCharacterForName): a name is ResourceLocation-like. A colon comes once and
// before any slash; a slash comes after the colon; letters, digits, '_', '-' and '.' are always fine. `pos` is where the character goes.
bool isValidNameChar(const std::string& name, unsigned int ch, std::size_t pos) {
    const std::size_t colonAt = name.find(':');
    const std::size_t slashAt = name.find('/');
    if (ch == ':') {
        if (slashAt != kNoPos && pos > slashAt) return false;
        return colonAt == kNoPos;
    }
    if (ch == '/') return colonAt == kNoPos || pos > colonAt;
    return ch == '_' || ch == '-' || (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '.';
}

// The name box: a character the name cannot take is not typed. The caret is taken to be at the end, which is where a character is typed most of the time.
class NameEditBox : public EditBox {
public:
    using EditBox::EditBox;

    void charTyped(unsigned int codePoint) override {
        const std::string current = text();
        if (!isValidNameChar(current, codePoint, current.size())) return;
        EditBox::charTyped(codePoint);
    }
};

// Integer.parseInt: a number that does not parse is 0 (the game's StructureBlockEditScreen.parseCoordinate).
int parseCoordinate(const std::string& digits) {
    try {
        std::size_t used = 0;
        const int value = std::stoi(digits, &used);
        return used == digits.size() ? value : 0;
    } catch (...) {
        return 0;
    }
}

// Float.valueOf: a number that does not parse is 1 (parseIntegrity).
float parseIntegrity(const std::string& digits) {
    try {
        std::size_t used = 0;
        const float value = std::stof(digits, &used);
        return used == digits.size() ? value : 1.0f;
    } catch (...) {
        return 1.0f;
    }
}

// Long.valueOf: a seed that does not parse is 0 (parseSeed).
std::int64_t parseSeed(const std::string& digits) {
    try {
        std::size_t used = 0;
        const long long value = std::stoll(digits, &used);
        return used == digits.size() ? static_cast<std::int64_t>(value) : 0;
    } catch (...) {
        return 0;
    }
}

// DecimalFormat("0.0###") with Locale.ROOT: one to four decimals, the trailing zeros dropped but one kept (1.0, 0.5, 0.1235).
std::string formatIntegrity(float value) {
    char buf[64];
    std::snprintf(buf, sizeof buf, "%.4f", static_cast<double>(value));
    std::string out = buf;
    while (out.size() > 1 && out.back() == '0' && out[out.size() - 2] != '.') out.pop_back();
    return out;
}

int modeIndex(StructureMode mode) {
    return static_cast<int>(std::find(kModes.begin(), kModes.end(), mode) - kModes.begin());
}

}  // namespace

StructureBlockEditScreen::StructureBlockEditScreen(ScreenNavigator& navigator, const StructureBlockData& data, Done done)
    : Screen(navigator), data_(data), done_(std::move(done)) {
    name_ = data.name;
    posX_ = std::to_string(data.offset[0]);
    posY_ = std::to_string(data.offset[1]);
    posZ_ = std::to_string(data.offset[2]);
    sizeX_ = std::to_string(data.size[0]);
    sizeY_ = std::to_string(data.size[1]);
    sizeZ_ = std::to_string(data.size[2]);
    integrity_ = formatIntegrity(data.integrity);
    seed_ = std::to_string(data.seed);
    metaData_ = data.metadata;
}

void StructureBlockEditScreen::init() {
    const int cx = width_ / 2;

    // The bottom row: Done sends the settings, Cancel leaves them as they were.
    addButton(text("gui.done"), {cx - 154, 210, 150, 20}, [this] { finish(StructureBlockAction::UpdateData); });
    addButton(text("gui.cancel"), {cx + 4, 210, 150, 20}, [this] { onClose(); });

    // SAVE and LOAD (and DETECT) only act in their own mode, as the game's buttons do.
    saveButton_ = &addButton(text("structure_block.button.save"), {cx + 104, 185, 50, 20}, [this] {
        if (data_.mode == StructureMode::Save) finish(StructureBlockAction::SaveArea);
    });
    loadButton_ = &addButton(text("structure_block.button.load"), {cx + 104, 185, 50, 20}, [this] {
        if (data_.mode == StructureMode::Load) finish(StructureBlockAction::LoadArea);
    });
    modeButton_ = &addWidget<CycleButton>(
        cx - 154, 185, 50, 20, static_cast<int>((data_.mode == StructureMode::Data) ? kModes.size() : 3), modeIndex(data_.mode),
        [this](int index) { return text(std::string("structure_block.mode.") + structureModeName(kModes[static_cast<std::size_t>(index)])); },
        [this] { return navigator_.isShiftDown(); });
    modeButton_->onChange = [this](int index) {
        data_.mode = kModes[static_cast<std::size_t>(index)];
        updateMode(data_.mode);
    };
    detectButton_ = &addButton(text("structure_block.button.detect_size"), {cx + 104, 120, 50, 20}, [this] {
        if (data_.mode == StructureMode::Save) finish(StructureBlockAction::ScanArea);
    });

    // The tick-style buttons are ON/OFF pairs: ON is the first value.
    const auto onOffLabel = [this](int index) { return text(index == 0 ? "options.on" : "options.off"); };
    includeEntitiesButton_ = &addWidget<CycleButton>(cx + 104, 160, 50, 20, 2, data_.ignoreEntities ? 1 : 0, onOffLabel,
                                                     [this] { return navigator_.isShiftDown(); });
    includeEntitiesButton_->onChange = [this](int index) { data_.ignoreEntities = index != 0; };
    strictButton_ = &addWidget<CycleButton>(cx + 104, 120, 50, 20, 2, data_.strict ? 0 : 1, onOffLabel, [this] { return navigator_.isShiftDown(); });
    strictButton_->onChange = [this](int index) { data_.strict = index == 0; };
    mirrorButton_ = &addWidget<CycleButton>(
        cx - 20, 185, 40, 20, 3, data_.mirror,
        [this](int index) {
            static constexpr std::array<const char*, 3> kSymbols{"mirror.none", "mirror.left_right", "mirror.front_back"};
            return text(kSymbols[static_cast<std::size_t>(index)]);
        },
        [this] { return navigator_.isShiftDown(); });
    mirrorButton_->onChange = [this](int index) { data_.mirror = index; };
    toggleAirButton_ = &addWidget<CycleButton>(cx + 104, 80, 50, 20, 2, data_.showAir ? 0 : 1, onOffLabel, [this] { return navigator_.isShiftDown(); });
    toggleAirButton_->onChange = [this](int index) { data_.showAir = index == 0; };
    toggleBoundingBox_ = &addWidget<CycleButton>(cx + 104, 80, 50, 20, 2, data_.showBoundingBox ? 0 : 1, onOffLabel, [this] { return navigator_.isShiftDown(); });
    toggleBoundingBox_->onChange = [this](int index) { data_.showBoundingBox = index == 0; };

    // The rotation buttons: the rotation the block has is the one that cannot be pressed (updateDirectionButtons).
    rot0Button_ = &addButton("0", {cx - 102, 185, 40, 20}, [this] {
        data_.rotation = 0;
        updateDirectionButtons();
    });
    rot90Button_ = &addButton("90", {cx - 61, 185, 40, 20}, [this] {
        data_.rotation = 1;
        updateDirectionButtons();
    });
    rot180Button_ = &addButton("180", {cx + 21, 185, 40, 20}, [this] {
        data_.rotation = 2;
        updateDirectionButtons();
    });
    rot270Button_ = &addButton("270", {cx + 62, 185, 40, 20}, [this] {
        data_.rotation = 3;
        updateDirectionButtons();
    });

    // The boxes. Each keeps its text in the member it was made from, so a resize puts it back.
    const auto box = [this](int x, int y, int w, std::size_t maxLength, std::string& value) -> EditBox& {
        EditBox& edit = addWidget<EditBox>(font(), x, y, w, 20, std::string(), maxLength);
        edit.setText(value);
        edit.onChange = [&value](const std::string& typed) { value = typed; };
        return edit;
    };
    nameEdit_ = &addWidget<NameEditBox>(font(), cx - 152, 40, 300, 20, std::string(), std::size_t{128});
    nameEdit_->setText(name_);
    nameEdit_->onChange = [this](const std::string& typed) { name_ = typed; };
    posXEdit_ = &box(cx - 152, 80, 80, 15, posX_);
    posYEdit_ = &box(cx - 72, 80, 80, 15, posY_);
    posZEdit_ = &box(cx + 8, 80, 80, 15, posZ_);
    sizeXEdit_ = &box(cx - 152, 120, 80, 15, sizeX_);
    sizeYEdit_ = &box(cx - 72, 120, 80, 15, sizeY_);
    sizeZEdit_ = &box(cx + 8, 120, 80, 15, sizeZ_);
    integrityEdit_ = &box(cx - 152, 120, 80, 15, integrity_);
    seedEdit_ = &box(cx - 72, 120, 80, 31, seed_);
    dataEdit_ = &box(cx - 152, 120, 240, 128, metaData_);

    updateDirectionButtons();
    updateMode(data_.mode);
    if (nameEdit_->visible) setFocus(nameEdit_);  // setInitialFocus: the name box is where typing starts
}

void StructureBlockEditScreen::render(GuiGraphics& graphics, int mouseX, int mouseY, const FrameTime& time) {
    const int cx = width_ / 2;
    const StructureMode mode = data_.mode;

    // Alt shows the DATA mode in the mode button too (as the game's CycleButton does).
    const int count = (navigator_.isAltDown() || mode == StructureMode::Data) ? static_cast<int>(kModes.size()) : 3;
    if (modeButton_ != nullptr && modeButton_->valueCount() != count) modeButton_->setValues(count, modeIndex(mode));

    graphics.fill(0, 0, width_, height_, kDim);
    Screen::render(graphics, mouseX, mouseY, time);

    const auto label = [&](const char* key, int x, int y) { graphics.text(text(key), static_cast<float>(x), static_cast<float>(y), kGray); };
    // The labels that sit at the right edge of a box column end 4 pixels past the middle of the screen.
    const auto rightLabel = [&](const char* key, int y) {
        const std::string shown = text(key);
        graphics.text(shown, static_cast<float>(cx + 154 - graphics.textWidth(shown)), static_cast<float>(y), kGray);
    };

    const std::string title = text("block.minecraft.structure_block");
    graphics.text(title, static_cast<float>(cx - graphics.textWidth(title) / 2), 10.0f, kWhite);

    if (mode != StructureMode::Data) label("structure_block.structure_name", cx - 153, 30);
    if (mode == StructureMode::Load || mode == StructureMode::Save) {
        label("structure_block.position", cx - 153, 70);
        rightLabel("structure_block.include_entities", 150);
    }
    if (mode == StructureMode::Save) {
        label("structure_block.size", cx - 153, 110);
        rightLabel("structure_block.detect_size", 110);
        rightLabel("structure_block.show_air", 70);
    }
    if (mode == StructureMode::Load) {
        label("structure_block.integrity", cx - 153, 110);
        rightLabel("structure_block.strict", 110);
        rightLabel("structure_block.show_boundingbox", 70);
    }
    if (mode == StructureMode::Data) label("structure_block.custom_data", cx - 153, 110);

    // What the mode does, under the mode button (StructureMode.getDisplayName).
    graphics.text(text(std::string("structure_block.mode_info.") + structureModeName(mode)), static_cast<float>(cx - 153), 174.0f, kGray);
}

bool StructureBlockEditScreen::keyPressed(int key, int mods) {
    if (Screen::keyPressed(key, mods)) return true;
    if (key == kKeyEnter || key == kKeypadEnter) {  // the confirmation key is Done
        finish(StructureBlockAction::UpdateData);
        return true;
    }
    return false;
}

void StructureBlockEditScreen::finish(StructureBlockAction action) {
    if (done_) done_(collect(), action);
    onClose();
}

void StructureBlockEditScreen::updateMode(StructureMode mode) {
    // Everything is hidden first, then the mode's own fields and buttons come back (StructureBlockEditScreen.updateMode).
    for (EditBox* edit : {nameEdit_, posXEdit_, posYEdit_, posZEdit_, sizeXEdit_, sizeYEdit_, sizeZEdit_, integrityEdit_, seedEdit_, dataEdit_}) {
        edit->visible = false;
    }
    for (Button* button : {saveButton_, loadButton_, detectButton_, rot0Button_, rot90Button_, rot180Button_, rot270Button_}) button->visible = false;
    for (CycleButton* toggle : {includeEntitiesButton_, strictButton_, mirrorButton_, toggleAirButton_, toggleBoundingBox_}) toggle->visible = false;

    switch (mode) {
        case StructureMode::Save:
            for (EditBox* edit : {nameEdit_, posXEdit_, posYEdit_, posZEdit_, sizeXEdit_, sizeYEdit_, sizeZEdit_}) edit->visible = true;
            saveButton_->visible = true;
            detectButton_->visible = true;
            includeEntitiesButton_->visible = true;
            toggleAirButton_->visible = true;
            break;
        case StructureMode::Load:
            for (EditBox* edit : {nameEdit_, posXEdit_, posYEdit_, posZEdit_, integrityEdit_, seedEdit_}) edit->visible = true;
            loadButton_->visible = true;
            includeEntitiesButton_->visible = true;
            strictButton_->visible = true;
            mirrorButton_->visible = true;
            rot0Button_->visible = true;
            rot90Button_->visible = true;
            rot180Button_->visible = true;
            rot270Button_->visible = true;
            toggleBoundingBox_->visible = true;
            updateDirectionButtons();
            break;
        case StructureMode::Corner:
            nameEdit_->visible = true;
            break;
        case StructureMode::Data:
            dataEdit_->visible = true;
            break;
    }
}

void StructureBlockEditScreen::updateDirectionButtons() {
    for (Button* button : {rot0Button_, rot90Button_, rot180Button_, rot270Button_}) button->active = true;
    switch (data_.rotation) {
        case 0: rot0Button_->active = false; break;
        case 1: rot90Button_->active = false; break;
        case 2: rot180Button_->active = false; break;
        case 3: rot270Button_->active = false; break;
        default: break;
    }
}

StructureBlockData StructureBlockEditScreen::collect() const {
    StructureBlockData out = data_;
    out.name = name_;
    out.metadata = metaData_;
    out.offset = {parseCoordinate(posX_), parseCoordinate(posY_), parseCoordinate(posZ_)};
    out.size = {parseCoordinate(sizeX_), parseCoordinate(sizeY_), parseCoordinate(sizeZ_)};
    out.integrity = parseIntegrity(integrity_);
    out.seed = parseSeed(seed_);
    return out;
}

}  // namespace falcon
