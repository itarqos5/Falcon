#pragma once

#include "falcon/assets/image.hpp"
#include "falcon/assets/resource_manager.hpp"
#include "falcon/game/screen_services.hpp"
#include "falcon/gfx/texture.hpp"
#include "falcon/render/sprite_renderer.hpp"
#include "falcon/ui/screen.hpp"

#include <array>
#include <cstdint>
#include <vector>

namespace falcon {

// Falcon's startup animation, over the title screen: white blocks tumble together into the name on a red wall, the camera pulls back out of it
// into a cave, the wall breaks away and the name rises to the top. The scene is made here, block by block, and painted with the block pictures of
// the player's own game files. Any key or click skips it.
class IntroScreen : public Screen {
public:
    IntroScreen(ScreenNavigator& navigator, ScreenServices& services, const ResourceManager& resources);

    void render(GuiGraphics& graphics, int mouseX, int mouseY, const FrameTime& time) override;
    bool mouseClicked(double x, double y, int button) override;
    bool keyPressed(int key, int mods) override;
    [[nodiscard]] bool shouldCloseOnEsc() const override { return false; }

protected:
    void init() override {}

private:
    struct Face {  // one side of a cave block that has air against it
        std::int16_t x, y, z;
        std::uint8_t side, tile;
        std::uint8_t warm, cool, red;  // the light of the air it faces, 0..15, by its colour
    };
    struct Piece {  // a cube that moves: one of the name's, or one of the wall's
        std::array<float, 3> home{}, from{}, axis{};
        float delay = 0.0f, spin = 0.0f, shade = 1.0f;
    };

    void buildAtlas(const ResourceManager& resources);
    void buildCave();
    void buildPieces(float startDistance);
    void playSounds(float before, float now);
    void drawScene(float aspect);
    void drawCube(const std::array<float, 3>& centre, float size, const std::array<float, 3>& axis, float angle, int tile, const std::array<float, 3>& tint);
    void drawSpaced(GuiGraphics& graphics, const char* text, float centreY, float scale, float alpha);
    void finish();

    ScreenServices& services_;
    SpriteRenderer sprites_;
    Texture2D atlas_;
    std::vector<Image> lavaFrames_;
    int lavaFrame_ = -1;
    std::vector<Face> faces_;
    std::vector<Piece> letters_, wall_;
    std::vector<std::array<float, 3>> embers_;  // lava surfaces that give off sparks
    std::array<float, 3> camera_{};
    float elapsed_ = 0.0f;
    float startDistance_ = 0.0f;  // (zero until the first frame says how wide the window is)
    bool finished_ = false;
};

}  // namespace falcon
