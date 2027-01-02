#include "falcon/render/hand_renderer.hpp"
#include "falcon/render/banner_art.hpp"

#include "falcon/render/async_cull.hpp"

#include "falcon/render/entity_model.hpp"
#include "falcon/render/world_renderer.hpp"
#include "falcon/util/log.hpp"
#include "falcon/world/enchantments.hpp"
#include "falcon/world/projectile_rules.hpp"
#include "falcon/worldgen/random.hpp"

#include <algorithm>
#include <cstdlib>
#include <array>
#include <chrono>
#include <cmath>
#include <exception>

namespace falcon {
namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kDeg = kPi / 180.0;

// The game's lighting for an item that stands up in the world (Lighting.Entry.ITEMS_3D with light.glsl): two lamps,
// normalize(0.2, 1, -0.7) and normalize(-0.2, 1, 0.7), which stay in the item's own axes, and
//   shade = min(1, (max(0, dot(L0, n)) + max(0, dot(L1, n))) * 0.6 + 0.4).
// A cube comes out at 1.0 on top, 0.74 on north and south, 0.50 on east and west and 0.4 underneath - not the chunk
// mesher's own table (faceShade), which is for a block standing in the world rather than for an item. The inventory's
// icons are lit the same way (ItemIcons::rasterize), because the game renders a held, dropped or menu item through one
// piece of code. An item whose model says "gui_light": "front" (a flat one) uses ITEMS_FLAT instead: its one lamp faces
// the item's own picture, so the picture has the full light and every thin edge the least.
float itemShade(const ModelQuad& q, bool frontLit) {
    const auto& a0 = q.pos[0];
    const auto& a1 = q.pos[1];
    const auto& a2 = q.pos[2];
    const double e1[3] = {static_cast<double>(a1[0] - a0[0]), static_cast<double>(a1[1] - a0[1]), static_cast<double>(a1[2] - a0[2])};
    const double e2[3] = {static_cast<double>(a2[0] - a0[0]), static_cast<double>(a2[1] - a0[1]), static_cast<double>(a2[2] - a0[2])};
    double n[3] = {e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2], e1[0] * e2[1] - e1[1] * e2[0]};
    const double length = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
    if (!(length > 1e-9)) return 1.0f;
    for (double& c : n) c /= length;
    if (frontLit) return static_cast<float>(std::min(1.0, std::abs(n[2]) * 0.6 + 0.4));
    constexpr double kL0[3] = {0.161696, 0.808479, -0.565936};
    constexpr double kL1[3] = {-0.161696, 0.808479, 0.565936};
    const auto dot = [&](const double* l) { return std::max(0.0, l[0] * n[0] + l[1] * n[1] + l[2] * n[2]); };
    return static_cast<float>(std::min(1.0, (dot(kL0) + dot(kL1)) * 0.6 + 0.4));
}

// An item lying in the world is lit like any entity: the level's two lamps against its faces as they stand now, so a plate darkens and
// brightens as it turns. (The shade baked into the model is the menu's, "gui_light" included, and stays with the model's own axes.)
void lightInWorld(std::vector<MeshVertex>& vertices, const Matrix4f& pose) {
    constexpr double kL0[3] = {0.161696, 0.808479, -0.565936};
    constexpr double kL1[3] = {-0.161696, 0.808479, 0.565936};
    for (std::size_t q = 0; q + 3 < vertices.size(); q += 4) {
        const MeshVertex& a = vertices[q];
        const MeshVertex& b = vertices[q + 1];
        const MeshVertex& c = vertices[q + 2];
        const double e1[3] = {static_cast<double>(b.x - a.x), static_cast<double>(b.y - a.y), static_cast<double>(b.z - a.z)};
        const double e2[3] = {static_cast<double>(c.x - a.x), static_cast<double>(c.y - a.y), static_cast<double>(c.z - a.z)};
        const double n[3] = {e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2], e1[0] * e2[1] - e1[1] * e2[0]};
        double w[3];
        for (std::size_t r = 0; r < 3; ++r) w[r] = pose.m[r] * n[0] + pose.m[4 + r] * n[1] + pose.m[8 + r] * n[2];
        const double length = std::sqrt(w[0] * w[0] + w[1] * w[1] + w[2] * w[2]);
        if (!(length > 1e-9)) continue;
        const auto lamp = [&](const double* l) { return std::max(0.0, (l[0] * w[0] + l[1] * w[1] + l[2] * w[2]) / length); };
        const auto shade = static_cast<std::uint8_t>(std::lround(std::min(1.0, (lamp(kL0) + lamp(kL1)) * 0.6 + 0.4) * 255.0));
        for (std::size_t i = q; i < q + 4; ++i) vertices[i].shade = shade;
    }
}

// A 4x4 matrix (column-major like Matrix4f) in doubles, for the chain of translations and rotations of the first-person hand.
struct M4 {
    std::array<double, 16> m{};
    static M4 id() {
        M4 r;
        r.m[0] = r.m[5] = r.m[10] = r.m[15] = 1.0;
        return r;
    }
    M4 operator*(const M4& b) const {
        M4 r;
        for (int c = 0; c < 4; ++c) {
            for (int row = 0; row < 4; ++row) {
                double s = 0.0;
                for (int k = 0; k < 4; ++k) s += m[static_cast<std::size_t>(k * 4 + row)] * b.m[static_cast<std::size_t>(c * 4 + k)];
                r.m[static_cast<std::size_t>(c * 4 + row)] = s;
            }
        }
        return r;
    }
    [[nodiscard]] std::array<double, 3> point(double x, double y, double z) const {
        return {m[0] * x + m[4] * y + m[8] * z + m[12], m[1] * x + m[5] * y + m[9] * z + m[13], m[2] * x + m[6] * y + m[10] * z + m[14]};
    }
    [[nodiscard]] std::array<double, 3> direction(double x, double y, double z) const {
        return {m[0] * x + m[4] * y + m[8] * z, m[1] * x + m[5] * y + m[9] * z, m[2] * x + m[6] * y + m[10] * z};
    }
    [[nodiscard]] Matrix4f toFloat() const {
        Matrix4f r;
        for (std::size_t i = 0; i < 16; ++i) r.m[i] = static_cast<float>(m[i]);
        return r;
    }
};
M4 translate(double x, double y, double z) {
    M4 r = M4::id();
    r.m[12] = x;
    r.m[13] = y;
    r.m[14] = z;
    return r;
}
M4 scaleBy(double x, double y, double z) {
    M4 r = M4::id();
    r.m[0] = x;
    r.m[5] = y;
    r.m[10] = z;
    return r;
}
M4 rotX(double deg) {
    const double c = std::cos(deg * kDeg), s = std::sin(deg * kDeg);
    M4 r = M4::id();
    r.m[5] = c;
    r.m[6] = s;
    r.m[9] = -s;
    r.m[10] = c;
    return r;
}
M4 rotY(double deg) {
    const double c = std::cos(deg * kDeg), s = std::sin(deg * kDeg);
    M4 r = M4::id();
    r.m[0] = c;
    r.m[2] = -s;
    r.m[8] = s;
    r.m[10] = c;
    return r;
}
M4 rotZ(double deg) {
    const double c = std::cos(deg * kDeg), s = std::sin(deg * kDeg);
    M4 r = M4::id();
    r.m[0] = c;
    r.m[1] = s;
    r.m[4] = -s;
    r.m[5] = c;
    return r;
}

// The model's own placement for a display context (translation in 1/16, rotation X then Y then Z as a
// quaternion rotationXYZ = Rx * Ry * Rz, scale). For the left hand the y and z rotations and the x shift are mirrored.
M4 applyTransform(const DisplayTransform& t, bool leftHand) {
    double rx = t.rotation[0], ry = t.rotation[1], rz = t.rotation[2];
    if (leftHand) {
        ry = -ry;
        rz = -rz;
    }
    const double tx = (leftHand ? -t.translation[0] : t.translation[0]) / 16.0;
    return translate(tx, t.translation[1] / 16.0, t.translation[2] / 16.0) * rotX(rx) * rotY(ry) * rotZ(rz) *
           scaleBy(t.scale[0], t.scale[1], t.scale[2]);
}

// The game's own light map (assets/shaders/core/lightmap.fsh) for a sky and a block light level; the same formula the
// world shader uses, see lightColor() there.
struct EntitySkyLight {
    float factor = 1.0f;
    std::array<float, 3> color{1.0f, 1.0f, 1.0f};
    std::array<float, 3> ambient{0.0f, 0.0f, 0.0f};
};
EntitySkyLight g_entitySky;

std::array<float, 3> lightMapColor(int sky, int block, float gamma) {
    const auto curve = [](float l) { return l / (4.0f - 3.0f * l); };
    const float skyLevel = static_cast<float>(sky) / 15.0f;
    const float blockLevel = static_cast<float>(block) / 15.0f;
    const float skyBrightness = curve(skyLevel) * g_entitySky.factor;
    const float blockBrightness = curve(blockLevel) * 1.4f;
    const float parabolic = (2.0f * blockLevel - 1.0f) * (2.0f * blockLevel - 1.0f);
    constexpr std::array<float, 3> kTint = {1.0f, 0.84705883f, 0.54901963f};  // #FFD88C
    std::array<float, 3> c{};
    for (int i = 0; i < 3; ++i) {
        const float tint = kTint[static_cast<std::size_t>(i)] + (1.0f - kTint[static_cast<std::size_t>(i)]) * (0.9f * parabolic);
        c[static_cast<std::size_t>(i)] = std::clamp(g_entitySky.ambient[static_cast<std::size_t>(i)] + g_entitySky.color[static_cast<std::size_t>(i)] * skyBrightness + tint * blockBrightness, 0.0f, 1.0f);
    }
    const float m = std::max({c[0], c[1], c[2]});
    if (m > 0.0f) {
        const float inverted = 1.0f - m;
        const float scaled = (1.0f - inverted * inverted * inverted * inverted) / m;
        for (float& v : c) v += (v * scaled - v) * gamma;
    }
    return c;
}

constexpr char kArmVertex[] = R"(// vk: arm.vert
#version 330 core
layout(location = 0) in vec3 aPos;   // camera space
layout(location = 1) in vec2 aUv;    // 0..1 on the 64x64 skin
layout(location = 2) in float aShade;
uniform mat4 uProj;
uniform vec3 uFogColor;
uniform vec2 uFogRange;
uniform vec2 uEnvFog;
out vec2 vUv;
out float vShade;
out float vDist;
void main() {
    gl_Position = uProj * vec4(aPos, 1.0);
    vUv = aUv;
    vShade = aShade;
    vDist = length(aPos);
}
)";

constexpr char kArmFragment[] = R"(// vk: arm.frag
#version 330 core
in vec2 vUv;
in float vShade;
in float vDist;
uniform sampler2D uSkin;
uniform vec3 uLight;
out vec4 frag;
uniform vec3 uFogColor;
uniform vec2 uFogRange;
uniform vec2 uEnvFog;
void main() {
    vec4 c = texture(uSkin, vUv);
    if (c.a < 0.1) discard;
    frag = vec4(c.rgb * vShade * uLight, 1.0);
    float fog = max(clamp((vDist - uFogRange.x) / max(uFogRange.y - uFogRange.x, 1.0e-4), 0.0, 1.0),
                    clamp((vDist - uEnvFog.x) / (uEnvFog.y - uEnvFog.x), 0.0, 1.0));
    frag = vec4(mix(frag.rgb, uFogColor, fog), frag.a);
}
)";

struct ArmVertex {
    float x, y, z, u, v, shade;
};

// One face of a cuboid of the player model: its four corners (top-left, top-right, bottom-left, bottom-right as seen from
// outside with the model's "up"), its skin rectangle, and the direction it faces.
struct BoxFace {
    std::array<double, 3> tl, tr, bl, br;
    double u0, v0, u1, v1;  // skin pixels
    std::array<double, 3> normal;
};

// The six faces of ModelPart.Cube: `texOffs` (u, v), the box at (x, y, z) of size (w, h, d), inflated. Model space has y pointing
// down, the front of the model is -z.
std::vector<BoxFace> boxFaces(double u, double v, double x, double y, double z, double w, double h, double d, double inflate) {
    const double x0 = x - inflate, x1 = x + w + inflate, y0 = y - inflate, y1 = y + h + inflate, z0 = z - inflate, z1 = z + d + inflate;
    std::vector<BoxFace> f;
    // -z, the front: u grows with +x.
    f.push_back({{x0, y0, z0}, {x1, y0, z0}, {x0, y1, z0}, {x1, y1, z0}, u + d, v + d, u + d + w, v + d + h, {0, 0, -1}});
    // +z, the back: u grows with -x.
    f.push_back({{x1, y0, z1}, {x0, y0, z1}, {x1, y1, z1}, {x0, y1, z1}, u + d + w + d, v + d, u + d + w + d + w, v + d + h, {0, 0, 1}});
    // -x: u grows toward the front (-z).
    f.push_back({{x0, y0, z1}, {x0, y0, z0}, {x0, y1, z1}, {x0, y1, z0}, u, v + d, u + d, v + d + h, {-1, 0, 0}});
    // +x: u grows toward the back (+z).
    f.push_back({{x1, y0, z0}, {x1, y0, z1}, {x1, y1, z0}, {x1, y1, z1}, u + d + w, v + d, u + d + w + d, v + d + h, {1, 0, 0}});
    // y min (the shoulder end): v grows toward the front (-z), u with +x.
    f.push_back({{x0, y0, z1}, {x1, y0, z1}, {x0, y0, z0}, {x1, y0, z0}, u + d, v, u + d + w, v + d, {0, -1, 0}});
    // y max (the hand end): v grows toward the back (+z).
    f.push_back({{x0, y1, z0}, {x1, y1, z0}, {x0, y1, z1}, {x1, y1, z1}, u + d + w, v, u + d + w + w, v + d, {0, 1, 0}});
    return f;
}

// Alpha blending for as long as it lives, then off again as the world's passes expect.
struct BlendedPass {
    BlendedPass() {
        gl::Enable(gl::BLEND);
        gl::BlendFuncSeparate(gl::SRC_ALPHA, gl::ONE_MINUS_SRC_ALPHA, gl::ONE, gl::ONE_MINUS_SRC_ALPHA);
    }
    ~BlendedPass() { gl::Disable(gl::BLEND); }
};

}  // namespace

// ItemTransform.apply for a model a display shows: translation in sixteenths, rotation X then Y then Z in degrees, then the scale, about the
// middle of the model. No left-hand mirroring: a display is not held in a hand.
Matrix4f itemTransformMatrix(const DisplayTransform& t) { return applyTransform(t, false).toFloat(); }

HandRenderer::HandRenderer(const ResourceManager& resources, BlockModels& models, ItemIcons& icons)
    : models_(models), icons_(icons), armShader_("hand", kArmVertex, kArmFragment) {
    uProj_ = armShader_.uniform("uProj");
    uLight_ = armShader_.uniform("uLight");
    uSkin_ = armShader_.uniform("uSkin");
    uFogColor_ = armShader_.uniform("uFogColor");
    uFogRange_ = armShader_.uniform("uFogRange");
    uEnvFog_ = armShader_.uniform("uEnvFog");
    // The skin: the default Steve (wide arms). The assets hold the other default skins as well.
    Image skin;
    if (const auto bytes = resources.readBytes(ResourceLocation("minecraft", "textures/entity/player/wide/steve.png"))) {
        if (auto image = decodePng(*bytes); image && image->width == 64 && image->height >= 32) skin = std::move(*image);
    }
    if (skin.empty()) {  // no skin file: a plain skin-coloured arm
        skin.width = 64;
        skin.height = 64;
        skin.rgba.assign(64 * 64 * 4, 0);
        for (std::size_t i = 0; i < skin.rgba.size(); i += 4) {
            skin.rgba[i] = 0xC6;
            skin.rgba[i + 1] = 0x92;
            skin.rgba[i + 2] = 0x6E;
            skin.rgba[i + 3] = 255;
        }
    }
    skin_ = Texture2D(skin, FilterMode::Nearest);
    gl::GenVertexArrays(1, &armVao_);
    gl::GenBuffers(1, &armVbo_);
    gl::BindVertexArray(armVao_);
    gl::BindBuffer(gl::ARRAY_BUFFER, armVbo_);
    gl::EnableVertexAttribArray(0);
    gl::VertexAttribPointer(0, 3, gl::FLOAT, 0, sizeof(ArmVertex), nullptr);
    gl::EnableVertexAttribArray(1);
    gl::VertexAttribPointer(1, 2, gl::FLOAT, 0, sizeof(ArmVertex), reinterpret_cast<const void*>(3 * sizeof(float)));
    gl::EnableVertexAttribArray(2);
    gl::VertexAttribPointer(2, 1, gl::FLOAT, 0, sizeof(ArmVertex), reinterpret_cast<const void*>(5 * sizeof(float)));
    gl::BindVertexArray(0);
}

HandRenderer::~HandRenderer() {
    if (armVao_ != 0) gl::DeleteVertexArrays(1, &armVao_);
    if (armVbo_ != 0) gl::DeleteBuffers(1, &armVbo_);
}

// ---------------------------------------------------------------------------------------------------------------
// Animation

// The phases of a spear's use (SpearAnimations.UseParams.fromKineticWeapon) at the ticks it has run. Each spear's kinetic_weapon is as
// tickSpearCharge has it (26.3 items.json): the delay before it is raised, then the dismount, knockback and damage conditions' durations,
// each counted from that delay.
struct SpearUse {
    double raise = 0.0, raiseStart = 0.0, raiseMiddle = 0.0, raiseEnd = 0.0, sway = 0.0, lower = 0.0, raiseBack = 0.0;
    double swayScaleSlow = 0.0, swayScaleFast = 0.0;
};

// SpearAnimations.progress: where time stands between start and end, 0..1.
static double spearProgress(double time, double start, double end) { return std::clamp((time - start) / (end - start), 0.0, 1.0); }

// net.minecraft.util.Ease (the ones a spear's use takes).
static double easeOutCubic(double t) { return 1.0 - (1.0 - t) * (1.0 - t) * (1.0 - t); }
static double easeInCirc(double t) { return 1.0 - std::sqrt(1.0 - t * t); }
static double easeOutCirc(double t) { return std::sqrt(1.0 - (t - 1.0) * (t - 1.0)); }
static double easeInOutBack(double t) {
    if (t < 0.5) return 4.0 * t * t * (7.189819 * t - 2.5949094) / 2.0;
    const double dt = 2.0 * t - 2.0;
    return (dt * dt * (3.5949094 * dt + 2.5949094) + 2.0) / 2.0;
}
static double easeInOutElastic(double t) {
    if (t == 0.0) return 0.0;
    if (t == 1.0) return 1.0;
    const double sine = std::sin((20.0 * t - 11.125) * kPi * 4.0 / 9.0);
    return t < 0.5 ? -(std::pow(2.0, 20.0 * t - 10.0) * sine) / 2.0 : std::pow(2.0, -20.0 * t + 10.0) * sine / 2.0 + 1.0;
}

static SpearUse spearUse(std::string_view name, double time) {
    struct Timing {
        std::string_view name;
        int delay, dismount, knockback, damage;
    };
    static constexpr Timing kTimings[] = {{"wooden_spear", 15, 100, 200, 300}, {"stone_spear", 14, 90, 180, 275}, {"copper_spear", 13, 80, 165, 250},
                                          {"iron_spear", 12, 50, 135, 225},    {"golden_spear", 14, 70, 170, 275}, {"diamond_spear", 10, 60, 130, 200},
                                          {"netherite_spear", 8, 50, 110, 175}};
    const Timing* timing = nullptr;
    for (const Timing& t : kTimings) {
        if (t.name == name) timing = &t;
    }
    SpearUse u;
    if (timing == nullptr) return u;
    const double finishRaising = timing->delay;
    const double finishSwaying = timing->dismount + timing->delay, startSwaying = finishSwaying - 20.0;
    const double finishLowering = timing->knockback + timing->delay, startLowering = finishLowering - 40.0;
    const double finishRaisingBack = timing->damage + timing->delay;
    u.raise = spearProgress(time, 0.0, finishRaising);
    u.raiseStart = spearProgress(u.raise, 0.0, 0.5);
    u.raiseMiddle = spearProgress(u.raise, 0.5, 0.8);
    u.raiseEnd = spearProgress(u.raise, 0.8, 1.0);
    u.sway = spearProgress(time, startSwaying, finishSwaying);
    u.lower = easeOutCubic(easeInOutElastic(spearProgress(time - 20.0, startLowering, finishLowering)));
    u.raiseBack = spearProgress(time, finishRaisingBack - 5.0, finishRaisingBack);
    const double intensity = 2.0 * easeOutCirc(u.sway) - 2.0 * easeInCirc(u.raiseBack);
    u.swayScaleSlow = std::sin(time * 19.0 * kPi / 180.0) * intensity;
    u.swayScaleFast = std::sin(time * 30.0 * kPi / 180.0) * intensity;
    return u;
}

// Items.spear: each spear's attack duration in seconds, and the ticks its ATTACK_ANIMATION lasts ((int)(attackDuration * 20)).
static int spearSwingTicks(std::string_view name) {
    struct Spear {
        std::string_view name;
        int ticks;
    };
    static constexpr Spear kSpears[] = {{"wooden_spear", 13},  {"stone_spear", 15},  {"copper_spear", 17}, {"iron_spear", 19},
                                        {"golden_spear", 19},  {"diamond_spear", 21}, {"netherite_spear", 23}};
    for (const Spear& spear : kSpears) {
        if (spear.name == name) return spear.ticks;
    }
    return 0;
}

void HandRenderer::swing(bool offhand, int durationChange) {
    if (!swinging_ || swingTime_ >= swingTicks_ / 2 || swingTime_ < 0) {  // (a swing past its middle starts over)
        swingTime_ = -1;
        swinging_ = true;
        swingOffHand_ = offhand;
        // LivingEntity.swing takes the held item's ATTACK_ANIMATION: a spear's is a longer STAB, everything else the six-tick WHACK. Then the
        // effects change it (getModifiedSwingDuration), never to less than one tick.
        const ItemStack& item = offhand ? heldOffhand_ : held_;
        const int spearTicks = item.isEmpty() ? 0 : spearSwingTicks(item.type().name);
        swingTicks_ = std::max(1, (spearTicks > 0 ? spearTicks : 6) + durationChange);
        swingStab_ = spearTicks > 0;
    }
}

void HandRenderer::tick(const ItemStack& held, const ItemStack& offhand, float yaw, float pitch) {
    held_ = held;
    heldOffhand_ = offhand;
    if (!started_) {
        started_ = true;
        xBob_ = xBobO_ = pitch;
        yBob_ = yBobO_ = yaw;
    }
    // The swing: its item's ATTACK_ANIMATION ticks (six for the usual WHACK; see swing()).
    oAttackAnim_ = attackAnim_;
    if (swinging_) {
        ++swingTime_;
        if (swingTime_ >= swingTicks_) {
            swingTime_ = 0;
            swinging_ = false;
        }
    } else {
        swingTime_ = 0;
    }
    attackAnim_ = static_cast<float>(swingTime_) / static_cast<float>(swingTicks_);
    // The arm follows the view slowly, so it sways when the player turns.
    xBobO_ = xBob_;
    yBobO_ = yBob_;
    xBob_ += (pitch - xBob_) * 0.5f;
    yBob_ += (yaw - yBob_) * 0.5f;
    ++attackTicker_;
    // The equip animation: the hand rises to the height the attack cooldown allows, or sinks when the item changed.
    oMainHandHeight_ = mainHandHeight_;
    oOffHandHeight_ = offHandHeight_;
    const bool same = (shown_.isEmpty() && held.isEmpty()) || (!shown_.isEmpty() && !held.isEmpty() && shown_.item == held.item);
    const bool sameOff = (shownOffhand_.isEmpty() && offhand.isEmpty()) || (!shownOffhand_.isEmpty() && !offhand.isEmpty() && shownOffhand_.item == offhand.item);
    const float speed = held.isEmpty() ? 4.0f : std::max(0.1f, held.attackSpeed());
    const float strength = std::clamp((static_cast<float>(attackTicker_) + 1.0f) / (20.0f / speed), 0.0f, 1.0f);
    const float target = same ? strength * strength * strength : 0.0f;
    const float targetOff = sameOff ? 1.0f : 0.0f;
    mainHandHeight_ += std::clamp(target - mainHandHeight_, -0.4f, 0.4f);
    offHandHeight_ += std::clamp(targetOff - offHandHeight_, -0.4f, 0.4f);
    if (same || mainHandHeight_ < 0.1f) shown_ = held;
    if (sameOff || offHandHeight_ < 0.1f) shownOffhand_ = offhand;
}

float HandRenderer::swingProgress(double partialTick, bool offhand) const {
    if (offhand != swingOffHand_) return 0.0f;
    float f = attackAnim_ - oAttackAnim_;
    if (f < 0.0f) f += 1.0f;
    return oAttackAnim_ + f * static_cast<float>(partialTick);
}

float HandRenderer::equipProgress(double partialTick, bool offhand) const {
    if (offhand) return 1.0f - (oOffHandHeight_ + (offHandHeight_ - oOffHandHeight_) * static_cast<float>(partialTick));
    return 1.0f - (oMainHandHeight_ + (mainHandHeight_ - oMainHandHeight_) * static_cast<float>(partialTick));
}

// ---------------------------------------------------------------------------------------------------------------
// Held items

const EntityPart* HandRenderer::entityModel(const std::string& key) {
    if (const auto it = entityModels_.find(key); it != entityModels_.end()) return &it->second;
    const std::string name = key.find('#') == std::string::npos ? key + "#main" : key;
    std::string error;
    auto root = loadEntityModel(models_.resources().dataRoot(), "minecraft:" + name, error);
    if (!root) {
        log::line("entity model %s: %s\n", key.c_str(), error.c_str());
        return nullptr;
    }
    return &entityModels_.emplace(key, std::move(*root)).first->second;
}

const EntitySheet* HandRenderer::entitySheet(const std::string& path) {
    if (const auto it = entitySheets_.find(path); it != entitySheets_.end()) return it->second.width > 0 ? &it->second : nullptr;
    EntitySheet sheet;
    std::optional<Image> image;
    if (banner_art::isArtPath(path)) {
        image = banner_art::compose(models_.resources(), path);
    } else if (const auto bytes = models_.resources().readBytes(ResourceLocation("minecraft", "textures/" + path + ".png"))) {
        image = decodePng(*bytes);
    }
    if (image && !image->empty()) {
        try {
            const int size = std::max(image->width, image->height);
            Image padded;
            padded.width = size;
            padded.height = size;
            padded.rgba.assign(static_cast<std::size_t>(size) * static_cast<std::size_t>(size) * 4, 0);
            for (int y = 0; y < image->height; ++y) {
                std::copy_n(image->rgba.data() + static_cast<std::size_t>(y) * static_cast<std::size_t>(image->width) * 4,
                            static_cast<std::size_t>(image->width) * 4,
                            padded.rgba.data() + static_cast<std::size_t>(y) * static_cast<std::size_t>(size) * 4);
            }
            sheet.array = TextureArray2D(size, 1);
            sheet.array.setLayer(0, padded);
            sheet.array.finish();
            sheet.image = Texture2D(*image, FilterMode::Nearest);
            sheet.width = image->width;
            sheet.height = image->height;
        } catch (const std::exception& error) {
            log::line("entity texture %s: %s\n", path.c_str(), error.what());
            sheet = EntitySheet{};
        }
    }
    auto [it, inserted] = entitySheets_.emplace(path, std::move(sheet));
    (void)inserted;
    return it->second.width > 0 ? &it->second : nullptr;
}

namespace {

// A held model the game draws with its block-entity renderer (a head, a shulker box, a banner, the conduit's shell): one piece is one
// entity model on one sheet, placed where renderWorldBlockEntities places it in its own cell.
struct HeldPiece {
    std::string model;       // the entity model key, e.g. "standing_banner#flag"
    std::string sheet;       // its texture, under textures/ and without .png
    M4 transform;            // in block units
    std::uint32_t tint = 0xFFFFFFu;
    bool closedLid = false;  // a shulker box's lid, pinned shut
};
std::vector<HeldPiece> heldBlockEntityPieces(const IconPart& part);
void appendHeldPiece(std::vector<MeshVertex>& out, const EntityPart& root, const HeldPiece& piece);

}  // namespace

HandRenderer::DisplayModel HandRenderer::buildHeldModel(const ItemStack& stack, const ItemModelProperties& properties, const std::string& context) {
    DisplayModel model;
    const ResolvedItemModel& resolved = icons_.resolved(stack.modelName(), context, properties);
    if (resolved.empty || resolved.parts.empty()) return model;
    const auto transform = [&](const ItemModelInfo& info) {
        DisplayTransform t = info.transform(context);
        if (!t.present && context == "firstperson_lefthand") t = info.transform("firstperson_righthand");
        if (!t.present && context == "thirdperson_lefthand") t = info.transform("thirdperson_righthand");
        return t;
    };
    const auto push = [&](std::vector<MeshVertex>& out, const std::array<std::array<float, 3>, 4>& pos, const std::array<std::array<float, 2>, 4>& uv,
                          int layer, std::uint32_t rgb, float shade) {
        for (int i = 0; i < 4; ++i) {
            MeshVertex v{};
            v.x = static_cast<std::int16_t>(std::lround(pos[static_cast<std::size_t>(i)][0] * kMeshScale));
            v.y = static_cast<std::int16_t>(std::lround(pos[static_cast<std::size_t>(i)][1] * kMeshScale));
            v.z = static_cast<std::int16_t>(std::lround(pos[static_cast<std::size_t>(i)][2] * kMeshScale));
            v.layer = static_cast<std::int16_t>(layer);
            v.u = static_cast<std::int16_t>(std::lround(uv[static_cast<std::size_t>(i)][0] * kMeshScale));
            v.v = static_cast<std::int16_t>(std::lround(uv[static_cast<std::size_t>(i)][1] * kMeshScale));
            v.r = static_cast<std::uint8_t>((rgb >> 16) & 0xFF);
            v.g = static_cast<std::uint8_t>((rgb >> 8) & 0xFF);
            v.b = static_cast<std::uint8_t>(rgb & 0xFF);
            v.shade = static_cast<std::uint8_t>(std::lround(std::clamp(shade, 0.0f, 1.0f) * 255.0f));
            out.push_back(v);
        }
    };
    for (const IconPart& part : resolved.parts) {
        const auto info = models_.itemModelInfo(part.model);
        if (!info) continue;
        const std::vector<std::uint32_t> tints = part.tintsFor(stack.tintColor);
        if (model.vertices.empty()) model.transform = transform(*info);
        if (!part.special.empty()) {
            std::string texture;
            const std::string art = banner_art::pathFor(stack.type().name, stack.components);
            if (part.special == "shield") texture = art.empty() ? std::string("entity/shield/shield_base_nopattern") : art;
            else if (part.special == "trident") texture = "entity/trident/trident";
            else if (part.special == "chest") texture = "entity/chest/" + (part.specialTexture.empty() ? std::string("normal") : part.specialTexture);
            else {
                // The heads, shulker boxes, banners and the conduit: the models renderWorldBlockEntities draws at the same places, in
                // the cell of the item instead of the world's. A held model has one texture, so a piece on another sheet is left out.
                if (resolved.parts.size() != 1) continue;
                IconPart drawn = part;
                if (part.special == "banner" && !art.empty()) drawn.specialTexture = art;
                for (const HeldPiece& piece : heldBlockEntityPieces(drawn)) {
                    const EntityPart* root = entityModel(piece.model);
                    const EntitySheet* pieceSheet = entitySheet(piece.sheet);
                    if (root == nullptr || pieceSheet == nullptr) continue;
                    if (model.sheet == nullptr) {
                        model.texture = &pieceSheet->array;
                        model.sheet = pieceSheet;
                    }
                    if (model.sheet != pieceSheet) continue;
                    appendHeldPiece(model.vertices, *root, piece);
                }
                continue;
            }

            const EntityPart* entity = entityModel(part.special);
            if (entity == nullptr) continue;
            // A 64-pixel entity sheet loses the shield rim and chest latch in the 16-pixel block atlas.
            const EntitySheet* sheet = resolved.parts.size() == 1 ? entitySheet(texture) : nullptr;
            if (sheet != nullptr) {
                model.texture = &sheet->array;
                model.sheet = sheet;
            }
            const int layer = sheet != nullptr ? 0 : models_.layerFor(texture);
            // Chest parts use block coordinates. Shields and tridents have the entity Y and Z axes inverted.
            const float sign = part.special == "chest" ? 1.0f : -1.0f;
            const auto addPart = [&](const auto& self, const EntityPart& p, float ox, float oy, float oz) -> void {
                const float px = ox + p.offset[0], py = oy + p.offset[1], pz = oz + p.offset[2];
                for (const EntityPolygon& poly : p.polygons) {
                    ModelQuad q;
                    for (std::size_t i = 0; i < 4; ++i) {
                        const auto& v = poly.vertex[i];
                        q.pos[i] = {(v[0] + px) / 16.0f, sign * (v[1] + py) / 16.0f, sign * (v[2] + pz) / 16.0f};
                        q.uv[i] = {v[3], v[4]};
                    }
                    push(model.vertices, q.pos, q.uv, layer, 0xFFFFFFu, itemShade(q, info->guiLight == "front"));
                }
                for (const EntityPart& child : p.children) self(self, child, px, py, pz);
            };
            addPart(addPart, *entity, 0.0f, 0.0f, 0.0f);
        } else if (info->generated) {
            // A flat item is its picture pushed out one pixel (ItemModelGenerator): a front and a back face, and a thin face
            // at every pixel edge next to a transparent pixel. The picture faces +Z, and "firstperson_righthand" turning it by
            // -90 about Y shows that picture to the player. ITEMS_FLAT lights the picture it faces at full and dims the edges.
            constexpr float z0 = 7.5f / 16.0f, z1 = 8.5f / 16.0f;
            constexpr float kFace = 1.0f, kEdge = 0.4f;
            for (std::size_t li = 0; li < info->layers.size(); ++li) {
                int layer = models_.layerFor(info->layers[li]);
                Image tile = models_.layerImage(static_cast<std::uint16_t>(layer));
                // A picture bigger than a block tile (a spear in the hand is 32 pixels) keeps its own sheet: the atlas would halve it.
                if (info->layers.size() == 1) {
                    std::string path = info->layers[li];
                    if (const std::size_t colon = path.find(':'); colon != std::string::npos) path.erase(0, colon + 1);
                    const auto bytes = models_.resources().readBytes(ResourceLocation("minecraft", "textures/" + path + ".png"));
                    const auto own = bytes ? decodePng(*bytes) : std::nullopt;
                    if (own && own->width > tile.width && own->width == own->height) {
                        if (const EntitySheet* sheet = entitySheet(path)) {
                            model.texture = &sheet->array;
                            model.sheet = sheet;
                            tile = *own;
                            layer = 0;
                        }
                    }
                }
                const std::uint32_t rgb = li < tints.size() ? tints[li] : 0xFFFFFFu;
                const int n = tile.width;
                const float step = 1.0f / static_cast<float>(n);
                push(model.vertices, {{{0, 1, z1}, {0, 0, z1}, {1, 0, z1}, {1, 1, z1}}}, {{{0, 0}, {0, 1}, {1, 1}, {1, 0}}}, layer, rgb, kFace);
                // Reverse the winding, not the picture: a texel must meet the same edge on both faces.
                push(model.vertices, {{{1, 1, z0}, {1, 0, z0}, {0, 0, z0}, {0, 1, z0}}}, {{{1, 0}, {1, 1}, {0, 1}, {0, 0}}}, layer, rgb, kFace);
                const auto opaque = [&](int x, int y) { return x >= 0 && y >= 0 && x < n && y < tile.height && tile.alphaAt(x, y) > 25; };
                for (int py = 0; py < tile.height; ++py) {
                    for (int px = 0; px < n; ++px) {
                        if (!opaque(px, py)) continue;
                        const float x0 = static_cast<float>(px) * step, x1 = x0 + step;
                        const float yTop = 1.0f - static_cast<float>(py) * step, yBottom = yTop - step;
                        const float cu = (static_cast<float>(px) + 0.5f) * step, cv = (static_cast<float>(py) + 0.5f) * step;
                        const std::array<std::array<float, 2>, 4> centre = {{{cu, cv}, {cu, cv}, {cu, cv}, {cu, cv}}};
                        if (!opaque(px - 1, py)) push(model.vertices, {{{x0, yTop, z0}, {x0, yBottom, z0}, {x0, yBottom, z1}, {x0, yTop, z1}}}, centre, layer, rgb, kEdge);
                        if (!opaque(px + 1, py)) push(model.vertices, {{{x1, yTop, z1}, {x1, yBottom, z1}, {x1, yBottom, z0}, {x1, yTop, z0}}}, centre, layer, rgb, kEdge);
                        if (!opaque(px, py - 1)) push(model.vertices, {{{x0, yTop, z0}, {x0, yTop, z1}, {x1, yTop, z1}, {x1, yTop, z0}}}, centre, layer, rgb, kEdge);
                        if (!opaque(px, py + 1)) push(model.vertices, {{{x0, yBottom, z1}, {x0, yBottom, z0}, {x1, yBottom, z0}, {x1, yBottom, z1}}}, centre, layer, rgb, kEdge);
                    }
                }
            }
        } else if (info->quads) {
            const bool frontLit = info->guiLight == "front";
            for (const ModelQuad& q : *info->quads) {
                const std::uint32_t rgb = q.tint >= 0 && static_cast<std::size_t>(q.tint) < tints.size() ? tints[static_cast<std::size_t>(q.tint)] : 0xFFFFFFu;
                auto pos = q.pos;  // (a composite's piece stands where its item model moves it: a bed's foot beside its head)
                for (auto& p : pos) {
                    for (std::size_t axis = 0; axis < 3; ++axis) p[axis] += part.translation[axis];
                }
                push(model.vertices, pos, q.uv, q.layer, rgb, q.shade ? itemShade(q, frontLit) : 1.0f);
            }
        }
    }
    model.empty = model.vertices.empty();
    return model;
}

namespace {

// The four corners of a face of a block, counter-clockwise seen from outside, as min (0) or max (1) of the cube on each axis: the mesher's own
// table, repeated here because a display draws one block rather than a section. (world/mesher.cpp, kFaceCorners.)
constexpr int kBlockFaceCorners[kFaceCount][4][3] = {
    /* east  */ {{1, 1, 1}, {1, 0, 1}, {1, 0, 0}, {1, 1, 0}},
    /* west  */ {{0, 1, 0}, {0, 0, 0}, {0, 0, 1}, {0, 1, 1}},
    /* up    */ {{0, 1, 0}, {0, 1, 1}, {1, 1, 1}, {1, 1, 0}},
    /* down  */ {{0, 0, 1}, {0, 0, 0}, {1, 0, 0}, {1, 0, 1}},
    /* south */ {{0, 1, 1}, {0, 0, 1}, {1, 0, 1}, {1, 1, 1}},
    /* north */ {{1, 1, 0}, {1, 0, 0}, {0, 0, 0}, {0, 1, 0}},
};
// The picture coordinates a point of a block has on a face (the mesher's naturalUv): textures line up from block to block, which a display of a
// single block does not need, but the orientation of the picture (which way the grass on a grass block's side runs) is the same.
std::array<float, 2> blockFaceUv(int face, float x, float y, float z) {
    switch (face) {
        case kDown: return {x, 1.0f - z};
        case kUp: return {x, z};
        case kNorth: return {1.0f - x, 1.0f - y};
        case kSouth: return {x, 1.0f - y};
        case kWest: return {z, 1.0f - y};
        default: return {1.0f - z, 1.0f - y};  // east
    }
}

}  // namespace

// The quads of one block state, as a BlockDisplayRenderer would draw it: the state's own model where it has one (stairs, slabs, fences, a turned
// log), and a plain cube's six faces where the state is a whole cube — the mesher merges those instead of keeping quads, so they are made here.
// The returned quads keep their tint index and layer; blockDisplayModel tints them for each display's own place.
const std::vector<ModelQuad>& HandRenderer::blockQuads(Block state) {
    const auto id = static_cast<std::uint16_t>(stateId(state));
    if (const auto it = blockQuads_.find(id); it != blockQuads_.end()) return it->second;
    std::vector<ModelQuad> quads;
    const StateRender& sr = models_.render(state);
    if (sr.kind == RenderKind::Cube) {
        for (int face = 0; face < kFaceCount; ++face) {
            ModelQuad q;
            q.layer = sr.faceLayer[static_cast<std::size_t>(face)];
            q.tint = sr.faceTint[static_cast<std::size_t>(face)];
            q.face = static_cast<std::uint8_t>(face);
            q.shade = true;
            q.cullFace = -1;  // (a display's block is alone: no neighbour hides a face)
            for (int i = 0; i < 4; ++i) {
                const int* corner = kBlockFaceCorners[face][i];
                const float x = corner[0] ? 1.0f : 0.0f, y = corner[1] ? 1.0f : 0.0f, z = corner[2] ? 1.0f : 0.0f;
                q.pos[static_cast<std::size_t>(i)] = {x, y, z};
                q.uv[static_cast<std::size_t>(i)] = blockFaceUv(face, x, y, z);
            }
            quads.push_back(q);
        }
    } else if (sr.kind == RenderKind::Model) {
        for (const ModelPart& part : sr.parts) {
            // The state's models pick between alternatives by where they stand (a fence's post); a display has no chunk position to weigh, so
            // the first alternative is used, which is what the game's blockstate gives a state with no weighted variants.
            if (part.variants.empty() || !part.variants.front().quads) continue;
            for (const ModelQuad& q : *part.variants.front().quads) quads.push_back(q);
        }
    }
    return blockQuads_.emplace(id, std::move(quads)).first->second;
}

// A block state's model for a display: the quads above, lit by the way each face looks (BlockModelLighter.getDirectionalBrightness) and tinted
// for where the display stands.
HandRenderer::DisplayModel HandRenderer::blockDisplayModel(Block state, int x, int y, int z) {
    DisplayModel model;
    const StateRender& sr = models_.render(state);
    if (sr.kind == RenderKind::Nothing || sr.kind == RenderKind::Fluid) return model;  // (air, or water and lava: nothing a block display shows here)
    const std::uint32_t tint = models_.tintColor(sr, x, y, z);
    for (const ModelQuad& q : blockQuads(state)) {
        const std::uint32_t rgb = q.tint >= 0 ? tint : 0xFFFFFFu;
        const float shade = q.shade ? faceShade(q.shadeFace >= 0 ? q.shadeFace : q.face) : 1.0f;
        for (int i = 0; i < 4; ++i) {
            MeshVertex v{};
            v.x = static_cast<std::int16_t>(std::lround(static_cast<double>(q.pos[static_cast<std::size_t>(i)][0]) * kMeshScale));
            v.y = static_cast<std::int16_t>(std::lround(static_cast<double>(q.pos[static_cast<std::size_t>(i)][1]) * kMeshScale));
            v.z = static_cast<std::int16_t>(std::lround(static_cast<double>(q.pos[static_cast<std::size_t>(i)][2]) * kMeshScale));
            v.layer = static_cast<std::int16_t>(q.layer);
            v.u = static_cast<std::int16_t>(std::lround(static_cast<double>(q.uv[static_cast<std::size_t>(i)][0]) * kMeshScale));
            v.v = static_cast<std::int16_t>(std::lround(static_cast<double>(q.uv[static_cast<std::size_t>(i)][1]) * kMeshScale));
            v.r = static_cast<std::uint8_t>((rgb >> 16) & 0xFF);
            v.g = static_cast<std::uint8_t>((rgb >> 8) & 0xFF);
            v.b = static_cast<std::uint8_t>(rgb & 0xFF);
            v.shade = static_cast<std::uint8_t>(std::lround(std::clamp(shade, 0.0f, 1.0f) * 255.0f));
            model.vertices.push_back(v);
        }
    }
    model.empty = model.vertices.empty();
    return model;
}

// An item's model as an ItemDisplayRenderer draws it: the held item's own vertices, resolved for the display's context, with the display
// transform that context gives (ItemDisplayContext.fixed stands it up, ground lays it flat, head wears it).
HandRenderer::DisplayModel HandRenderer::displayModel(const ItemStack& stack, const std::string& context) {
    return modelFor(stack, context, ItemIcons::stackProperties(stack));
}

const HandRenderer::DisplayModel& HandRenderer::modelFor(const ItemStack& stack, const std::string& context, const ItemModelProperties& properties) {
    static const DisplayModel empty;
    if (stack.isEmpty()) return empty;
    const std::string key = ItemIcons::iconKey(stack) + "|" + context + "|" + properties.keySuffix();
    if (const auto it = displayModels_.find(key); it != displayModels_.end()) return it->second;
    DisplayModel model = buildHeldModel(stack, properties, context);
    if (context == "ground" && !model.empty) {
        // ItemStackRenderState measures the model after its display transform, once per model.
        const M4 pose = applyTransform(model.transform, false) * translate(-0.5, -0.5, -0.5);
        double minY = 1e9, minZ = 1e9, maxZ = -1e9;
        for (const MeshVertex& v : model.vertices) {
            const auto p = pose.point(v.x / double(kMeshScale), v.y / double(kMeshScale), v.z / double(kMeshScale));
            minY = std::min(minY, p[1]);
            minZ = std::min(minZ, p[2]);
            maxZ = std::max(maxZ, p[2]);
        }
        model.minY = static_cast<float>(minY);
        model.depth = static_cast<float>(maxZ - minZ);
    }
    return displayModels_.emplace(key, std::move(model)).first->second;
}

// What an item's model asks of the stack and its owner while it is held: a compass's needle (the lodestone it is bound to in
// this dimension, or the world spawn) and the use state of the hand it is in — a bow being drawn, a crossbow winding up, a
// shield raised (IsUsingItem, UseDuration, CrossbowPull). The needle turns with the view, as the game's ItemProperties.COMPASS
// does.
static ItemModelProperties heldProperties(const ItemStack& stack, const HandFrame& frame, bool offhand) {
    ItemModelProperties properties = ItemIcons::stackProperties(stack);
    if (stack.isEmpty()) return properties;
    if (stack.type().name == "compass") {
        properties.hasCompass = true;
        properties.lodestone = stack.lodestone.present;
        // CompassAngleState.calculate: a lodestone compass points at its lodestone only in that lodestone's dimension, and a plain one at the
        // world spawn, which is in the Overworld. Anywhere else there is no valid target (isValidCompassTargetPos) and the needle spins.
        const bool hasTarget = properties.lodestone ? stack.lodestone.dimension == frame.dimension : frame.dimension == 0;
        if (hasTarget) {
            double tx = frame.spawn[0], tz = frame.spawn[2];
            if (properties.lodestone) {
                tx = static_cast<double>(stack.lodestone.x) + 0.5;
                tz = static_cast<double>(stack.lodestone.z) + 0.5;
            }
            properties.compassAngle = compassAngleFor(frame.player[0], frame.player[2], tx, tz, frame.yaw);
        } else {
            const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
            properties.compassAngle = static_cast<float>(std::fmod(seconds * 0.6, 1.0));
        }
    }
    if (stack.type().name == "recovery_compass") {
        // CompassItem's "recovery" target: the last death, in this dimension; with nothing to point at the needle wanders.
        properties.hasCompass = true;
        if (frame.lastDeath.present && frame.lastDeath.dimension == frame.dimension) {
            properties.compassAngle = compassAngleFor(frame.player[0], frame.player[2], static_cast<double>(frame.lastDeath.x) + 0.5,
                                                      static_cast<double>(frame.lastDeath.z) + 0.5, frame.yaw);
        } else {
            const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
            properties.compassAngle = static_cast<float>(std::fmod(seconds * 0.6, 1.0));
        }
    }
    if (frame.fishingOut && stack.type().name == "fishing_rod" && offhand == frame.fishingOffhand) properties.fishingCast = true;
    if (frame.useDuration > 0 && offhand == frame.useOffhand) {
        // The use has run for its duration less what is left, counted as the game does (the item hanging on the same number the
        // hand's animation reads: Item.getUseDuration less getUseItemRemainingTicks).
        const float elapsed = std::max(0.0f, static_cast<float>(frame.useDuration) - frame.useRemaining);
        properties.usingItem = true;
        properties.useDuration = elapsed;
        properties.useRemaining = frame.useRemaining;
        if (stack.type().name == "crossbow" && !stack.charged) {
            // CrossbowPull.get: the wind-up over the ticks the crossbow takes (five less a level of quick charge).
            const int chargeTicks = projectiles::crossbowChargeTicks(enchantmentLevel(stack, "minecraft:quick_charge"));
            properties.crossbowPull = chargeTicks > 0 ? std::clamp(elapsed / static_cast<float>(chargeTicks), 0.0f, 1.0f) : 0.0f;
        }
    }
    return properties;
}

// ---------------------------------------------------------------------------------------------------------------
// Drawing

// The hand's own view, as a pack's gbuffers_hand program reads it: Iris gives the first-person hand
// the hand's projection (a 70-degree lens of its own), not the world's, and the hand's vertices are
// already placed in that view.
namespace {
void setHandView(WorldRenderer& world, const HandFrame& frame) {
    if (world.iris() == nullptr) return;
    const float aspect = static_cast<float>(frame.width) / static_cast<float>(std::max(1, frame.height));
    world.iris()->setObjectView(frame.bob, perspective(70.0f, aspect, 0.05f, 128.0f));
}
falcon::IrisObject handKind(WorldRenderer& world, const HandFrame& frame) {
    // (a pack without gbuffers_hand_water draws the hand under water with gbuffers_hand, as Iris does)
    if (frame.underwater && world.packDraws(falcon::IrisObject::HandWater)) return falcon::IrisObject::HandWater;
    return falcon::IrisObject::Hand;
}

// Draws camera-space hand vertices with a picture on them: through the pack's hand program when the pack draws the hand (the
// picture as its `texture`, the vertex shade as the colour, the light where the player stands), and otherwise through the hand's
// own program with that light and the fog of the medium the eyes are in. The arm and the map in the hand are both drawn here.
void drawHandVertices(WorldRenderer& world, const HandFrame& frame, ShaderProgram& shader, gl::GLint uProj, gl::GLint uLight, gl::GLint uSkin, gl::GLint uFogColor,
                      gl::GLint uFogRange, gl::GLint uEnvFog, gl::GLuint vao, gl::GLuint vbo, const std::vector<ArmVertex>& vertices, const Texture2D& picture) {
    if (world.packDraws(handKind(world, frame))) {
        setHandView(world, frame);
        std::vector<IrisCloudVertex> stream;
        stream.reserve(vertices.size());
        for (const ArmVertex& v : vertices) {
            IrisCloudVertex point{};
            point.position[0] = v.x;
            point.position[1] = v.y;
            point.position[2] = v.z;
            point.uv[0] = v.u;
            point.uv[1] = v.v;
            point.normal[0] = 0.0f;
            point.normal[1] = 0.0f;
            point.normal[2] = 1.0f;
            point.color[0] = point.color[1] = point.color[2] = v.shade;
            point.color[3] = 1.0f;
            point.light[0] = static_cast<float>(frame.block) * (1.0f / 15.0f);
            point.light[1] = static_cast<float>(frame.sky) * (1.0f / 15.0f);
            stream.push_back(point);
        }
        if (world.drawPackObjects(handKind(world, frame), picture.id(), stream.data(), stream.size())) return;
    }
    const float aspect = static_cast<float>(frame.width) / static_cast<float>(std::max(1, frame.height));
    const Matrix4f proj = perspective(70.0f, aspect, 0.05f, 128.0f) * frame.bob;
    shader.use();
    gl::UniformMatrix4fv(uProj, 1, 0, proj.m.data());
    const auto color = lightMapColor(frame.sky, frame.block, frame.brightness);
    gl::Uniform3f(uLight, color[0], color[1], color[2]);
    picture.bind(0);
    gl::Uniform1i(uSkin, 0);
    if (uFogColor >= 0) gl::Uniform3f(uFogColor, frame.fogColor[0], frame.fogColor[1], frame.fogColor[2]);
    if (uFogRange >= 0) gl::Uniform2f(uFogRange, frame.fogRange[0], frame.fogRange[1]);
    if (uEnvFog >= 0) gl::Uniform2f(uEnvFog, frame.envFog[0], frame.envFog[1]);
    gl::BindVertexArray(vao);
    gl::BindBuffer(gl::ARRAY_BUFFER, vbo);
    gl::BufferData(gl::ARRAY_BUFFER, static_cast<gl::GLsizeiptr>(vertices.size() * sizeof(ArmVertex)), vertices.data(), gl::STREAM_DRAW);
    gl::DrawArrays(gl::TRIANGLES, 0, static_cast<gl::GLsizei>(vertices.size()));
    gl::BindVertexArray(0);
}

// One quad of a map in the hand, in the item model's own centred space: `half` is how far it reaches from the middle on each
// side (half of the map's 128 pixels, plus the seven the border adds), `z` where it sits in the plate, and `towardViewer`
// which way its picture faces (the back of a map is drawn from its own side, mirrored so the picture reads).
void pushMapQuad(std::vector<ArmVertex>& out, const M4& pose, float half, float z, bool towardViewer) {
    const float s = half;
    const std::array<std::array<float, 3>, 4> corners = towardViewer
        ? std::array<std::array<float, 3>, 4>{{{-s, s, z}, {-s, -s, z}, {s, -s, z}, {s, s, z}}}
        : std::array<std::array<float, 3>, 4>{{{s, s, z}, {s, -s, z}, {-s, -s, z}, {-s, s, z}}};
    const std::array<std::array<float, 2>, 4> uv = {{{0.0f, 0.0f}, {0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}}};
    std::array<std::array<float, 3>, 4> placed{};
    for (std::size_t i = 0; i < 4; ++i) {
        const auto p = pose.point(static_cast<double>(corners[i][0]), static_cast<double>(corners[i][1]), static_cast<double>(corners[i][2]));
        placed[i] = {static_cast<float>(p[0]), static_cast<float>(p[1]), static_cast<float>(p[2])};
    }
    const auto vert = [&](std::size_t i) { return ArmVertex{placed[i][0], placed[i][1], placed[i][2], uv[i][0], uv[i][1], 1.0f}; };  // (a picture: no shade of its own)
    out.push_back(vert(0));
    out.push_back(vert(2));
    out.push_back(vert(3));
    out.push_back(vert(0));
    out.push_back(vert(3));
    out.push_back(vert(1));
}
}  // namespace

void HandRenderer::drawArm(WorldRenderer& world, const HandFrame& frame, float side, float swing, float equip, float swayX, float swayY, bool sleeveVisible) {
    const double f = side;
    const double g = std::sqrt(static_cast<double>(swing));
    const double h = -0.3 * std::sin(g * kPi);
    const double i = 0.4 * std::sin(g * kPi * 2.0);
    const double j = -0.4 * std::sin(static_cast<double>(swing) * kPi);
    const double k = std::sin(static_cast<double>(swing) * static_cast<double>(swing) * kPi);
    const double l = std::sin(g * kPi);
    const M4 pose = rotX(swayX * 0.1) * rotY(swayY * 0.1) * translate(f * (h + 0.64000005), i - 0.6 + static_cast<double>(equip) * -0.6, j - 0.71999997) *
                    rotY(f * 45.0) * rotY(f * l * 70.0) * rotZ(f * k * -20.0) * translate(f * -1.0, 3.6, 3.5) * rotZ(f * 120.0) * rotX(200.0) *
                    rotY(f * -135.0) * translate(f * 5.6, 0.0, 0.0);

    // The arm and its sleeve, from the player model: pivot (+-5, 2 or 2.5, 0), arm 4 (3 slim) wide, 12 tall, 4 deep.
    const bool right = side > 0.0f;
    const double w = slim_ ? 3.0 : 4.0;
    const double pivotY = slim_ ? 2.5 : 2.0;
    const double px = right ? -5.0 : 5.0;
    const double bx = right ? (slim_ ? -2.0 : -3.0) : -1.0;
    std::vector<BoxFace> faces = boxFaces(right ? 40 : 32, right ? 16 : 48, bx, -2.0, -2.0, w, 12.0, 4.0, 0.0);
    if (sleeveVisible) {
        const auto sleeve = boxFaces(right ? 40 : 48, right ? 32 : 48, bx, -2.0, -2.0, w, 12.0, 4.0, 0.25);
        faces.insert(faces.end(), sleeve.begin(), sleeve.end());
    }
    const M4 model = pose * translate(px / 16.0, pivotY / 16.0, 0.0);
    const std::array<double, 3> l0 = {0.2, 1.0, -0.7}, l1 = {-0.2, 1.0, 0.7};
    const auto norm = [](std::array<double, 3> v) {
        const double len = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
        return std::array<double, 3>{v[0] / len, v[1] / len, v[2] / len};
    };
    const auto L0 = norm(l0), L1 = norm(l1);
    std::vector<ArmVertex> out;
    out.reserve(faces.size() * 6);
    for (const BoxFace& face : faces) {
        const auto place = [&](const std::array<double, 3>& p) { return model.point(p[0] / 16.0, p[1] / 16.0, p[2] / 16.0); };
        const auto a = place(face.tl), b = place(face.tr), c = place(face.bl), d = place(face.br);
        auto n = model.direction(face.normal[0], face.normal[1], face.normal[2]);
        n = norm(n);
        const double lit = std::min(1.0, 0.4 + 0.6 * (std::max(0.0, n[0] * L0[0] + n[1] * L0[1] + n[2] * L0[2]) + std::max(0.0, n[0] * L1[0] + n[1] * L1[1] + n[2] * L1[2])));
        const float shade = static_cast<float>(lit);
        const float u0 = static_cast<float>(face.u0 / 64.0), u1 = static_cast<float>(face.u1 / 64.0);
        const float v0 = static_cast<float>(face.v0 / 64.0), v1 = static_cast<float>(face.v1 / 64.0);
        const auto vert = [&](const std::array<double, 3>& p, float u, float v) {
            return ArmVertex{static_cast<float>(p[0]), static_cast<float>(p[1]), static_cast<float>(p[2]), u, v, shade};
        };
        // Two triangles per face; the arm is drawn with culling off, so the winding does not matter.
        out.push_back(vert(a, u0, v0));
        out.push_back(vert(c, u0, v1));
        out.push_back(vert(d, u1, v1));
        out.push_back(vert(a, u0, v0));
        out.push_back(vert(d, u1, v1));
        out.push_back(vert(b, u1, v0));
    }

    drawHandVertices(world, frame, armShader_, uProj_, uLight_, uSkin_, uFogColor_, uFogRange_, uEnvFog_, armVao_, armVbo_, out, skin_);
}

// ItemInHandRenderer.MAP_BACKGROUND_CHECKERBOARD: the parchment a map is drawn on, its border and the checkerboard that shows
// through the part of the map nothing has been drawn on. Read the first time a map is held.
const Texture2D* HandRenderer::mapBackground() {
    if (!mapBackgroundTried_) {
        mapBackgroundTried_ = true;
        if (const auto bytes = models_.resources().readBytes(ResourceLocation("minecraft", "textures/map/map_background_checkerboard.png"))) {
            if (auto image = decodePng(*bytes); image && !image->empty()) mapBackground_ = std::make_unique<Texture2D>(*image, FilterMode::Nearest);
        }
    }
    return mapBackground_.get();
}

void HandRenderer::render(WorldRenderer& world, const HandFrame& frame) {
    if (!frame.preserveDepth) gl::Clear(gl::DEPTH_BUFFER_BIT);
    const ItemStack& used = frame.useOffhand ? heldOffhand_ : held_;
    if (frame.useDuration > 0 && !used.isEmpty() && (used.type().name == "bow" || used.type().name == "crossbow")) {
        drawHand(world, frame, frame.useOffhand);
        return;
    }
    drawHand(world, frame, false);
    if (shownOffhand_.isEmpty()) return;
    if (frame.useDuration == 0 && held_.charged) return;
    if (frame.useDuration > 0 && !frame.useOffhand && heldOffhand_.charged) return;
    drawHand(world, frame, true);
}

void HandRenderer::drawHand(WorldRenderer& world, const HandFrame& frame, bool other) {
    const ItemStack& stack = other ? shownOffhand_ : shown_;
    const float swing = swingProgress(frame.partialTick, other);
    const float equip = equipProgress(frame.partialTick, other);
    const float swayX = frame.pitch - (xBobO_ + (xBob_ - xBobO_) * static_cast<float>(frame.partialTick));
    const float swayY = frame.yaw - (yBobO_ + (yBob_ - yBobO_) * static_cast<float>(frame.partialTick));
    const bool leftHand = other == frame.rightHanded;
    const float side = leftHand ? -1.0f : 1.0f;
    const auto properties = heldProperties(stack, frame, other);
    const DisplayModel& model = modelFor(stack, leftHand ? "firstperson_lefthand" : "firstperson_righthand", properties);

    if (frame.preserveDepth) {
        // (in front of the world without wiping depthtex0, and in the band Iris puts it in (MC_HAND_DEPTH 0.125): packs know the hand by it and undo it)
        gl::DepthRange(0.4375, 0.5625);
    }
    gl::Enable(gl::DEPTH_TEST);
    if (!stack.isEmpty() && stack.type().name == "shield") {
        gl::Disable(gl::CULL_FACE);  // (the shield's plate picture faces its -z side and is seen from both sides)
    } else if (!stack.isEmpty()) {
        gl::Enable(gl::CULL_FACE);
        gl::CullFace(gl::BACK);
        gl::FrontFace(gl::CCW);
    } else {
        gl::Disable(gl::CULL_FACE);
    }
    gl::Disable(gl::BLEND);

    if (stack.isEmpty()) {
        if (!other) drawArm(world, frame, side, swing, equip, swayX, swayY, frame.sleeve);
        if (frame.preserveDepth) gl::DepthRange(0.0, 1.0);
        return;
    }
    if (model.empty) {
        if (frame.preserveDepth) gl::DepthRange(0.0, 1.0);
        return;
    }
    const double s = side;
    const double sq = std::sqrt(static_cast<double>(swing));
    // renderArmWithItem for an item that is just held: the attack moves it, then applyItemArmTransform and the attack rotation.
    const double a = -0.4 * std::sin(sq * kPi), b = 0.2 * std::sin(sq * kPi * 2.0), c = -0.2 * std::sin(static_cast<double>(swing) * kPi);
    const double f1 = std::sin(static_cast<double>(swing) * static_cast<double>(swing) * kPi);
    const double g1 = std::sin(sq * kPi);
    const M4 sway = rotX(swayX * 0.1) * rotY(swayY * 0.1);
    const M4 arm = translate(s * 0.56, -0.52 + static_cast<double>(equip) * -0.6, -0.72);
    M4 pose = sway * arm;
    const std::string& name = stack.type().name;
    if (!properties.usingItem || (name == "crossbow" && stack.charged)) {
        if (swingStab_ && name.ends_with("_spear")) {
            // SpearAnimations.firstPersonAttack (a spear's STAB): it thrusts out over the first part of the swing and draws back by its end.
            // Ease.inOutSine, Ease.outBack and Ease.inOutExpo, as the game's Ease class has them.
            const auto progressOf = [](double t, double start, double end) { return std::clamp((t - start) / (end - start), 0.0, 1.0); };
            const auto inOutSine = [](double t) { return -(std::cos(kPi * t) - 1.0) / 2.0; };
            const auto outBack = [](double t) {
                const double u = t - 1.0;
                return 1.0 + 2.70158 * u * u * u + 1.70158 * u * u;
            };
            const auto inOutExpo = [](double t) {
                if (t < 0.5) return t == 0.0 ? 0.0 : std::pow(2.0, 20.0 * t - 10.0) / 2.0;
                return t == 1.0 ? 1.0 : (2.0 - std::pow(2.0, -20.0 * t + 10.0)) / 2.0;
            };
            const double attack = static_cast<double>(swing);
            const double starting = inOutSine(progressOf(attack, 0.0, 0.05));
            const double middle = outBack(progressOf(attack, 0.05, 0.2));
            const double ending = inOutExpo(progressOf(attack, 0.4, 1.0));
            pose = pose * translate(s * 0.1 * (starting - middle), -0.075 * (starting - ending), 0.65 * (starting - middle)) * rotX(-70.0 * (starting - ending)) *
                   translate(0.0, 0.0, -0.25 * (ending - middle));
        } else {
            pose = pose * translate(s * a, b, c) * rotY(s * (45.0 + f1 * -20.0)) * rotZ(s * g1 * -20.0) * rotX(g1 * -80.0) * rotY(s * -45.0);
        }
        if (name == "crossbow" && stack.charged && !other && swing < 0.001f) pose = pose * translate(s * -0.641864, 0.0, 0.0) * rotY(s * 10.0);
    } else if (name == "brush") {
        // ItemInHandRenderer.applyBrushTransform (ItemUseAnimation.BRUSH): the brush sweeps over the block once every ten ticks. The game's
        // remaining ticks are whole numbers, so the swipe is read at the tick in that ten, as the game reads it.
        const double remainingTicks = std::round(static_cast<double>(frame.useRemaining) + frame.partialTick - 1.0);
        const double inTen = std::fmod(remainingTicks, 10.0);
        const double scaled = 1.0 - (inTen - frame.partialTick + 1.0) / 10.0;
        const double swipe = -15.0 + 75.0 * std::cos(scaled * 2.0 * kPi);
        if (leftHand) {
            pose = pose * translate(0.1, 0.83, 0.35) * rotX(-80.0) * rotY(-90.0) * rotX(swipe) * translate(-0.3, 0.22, 0.35);
        } else {
            pose = pose * translate(-0.25, 0.22, 0.35) * rotX(-80.0) * rotY(90.0) * rotZ(0.0) * rotX(swipe);
        }
    } else if (stack.type().consumable) {
        const double remaining = frame.useRemaining;
        const double fraction = remaining / static_cast<double>(frame.useDuration);
        const double bob = fraction < 0.8 ? std::abs(std::cos(remaining / 4.0 * kPi) * 0.1) : 0.0;
        const double power = 1.0 - std::pow(fraction, 27.0);
        pose = sway * translate(power * 0.6 * s, bob - power * 0.5, 0.0) * rotY(s * power * 90.0) * rotX(power * 10.0) * rotZ(s * power * 30.0) * arm;
    } else if (name.ends_with("_spear")) {
        // SpearAnimations.firstPersonUse: the spear is raised, swayed and lowered as the use runs (invert is 1 for the right hand, -1 for the left).
        // Its hit feedback (the jolt after a spear has struck) is not modelled: Falcon keeps no timer for it.
        const SpearUse u = spearUse(name, static_cast<double>(properties.useDuration));
        const double invert = s;
        pose = pose * translate(invert * (u.raise * 0.15 + u.raiseEnd * -0.05 + u.sway * -0.1 + u.swayScaleSlow * 0.005),
                                u.raise * -0.075 + u.raiseMiddle * 0.075 + u.swayScaleFast * 0.01,
                                u.raiseStart * 0.05 + u.raiseEnd * -0.05 + u.swayScaleSlow * 0.005);
        // poseStack.rotateAround: about the point (0, 0.1, 0) for the raise, and about (invert * 0.15, 0, 0) for the sway
        pose = pose * translate(0.0, 0.1, 0.0) * rotX(-65.0 * easeInOutBack(u.raise) - 35.0 * u.lower + 100.0 * u.raiseBack - 0.5 * u.swayScaleFast) *
               translate(0.0, -0.1, 0.0);
        pose = pose * translate(invert * 0.15, 0.0, 0.0) *
               rotY(-invert * (-90.0 * spearProgress(u.raise, 0.5, 0.55) + 90.0 * u.sway + 2.0 * u.swayScaleSlow)) * translate(-invert * 0.15, 0.0, 0.0);
    } else if (name == "shield") {
        // ItemUseAnimation.BLOCK uses the base arm transform; shield_blocking.json provides the raised display transform.
    } else if (name == "bow" || name == "crossbow" || name == "trident") {
        const double elapsed = properties.useDuration;
        double pull = elapsed / 20.0;
        if (name == "crossbow") {
            pose = pose * translate(s * -0.4785682, -0.094387, 0.05731531) * rotX(-11.935) * rotY(s * 65.3);
            pull = properties.crossbowPull;
        } else if (name == "trident") {
            pose = pose * translate(s * -0.5, 0.7, 0.1) * rotX(-55.0) * rotY(s * 35.3);
            pull = std::min(1.0, elapsed / 10.0);
        } else {
            pose = pose * translate(s * -0.2785682, 0.18344387, 0.15731531) * rotX(-13.935) * rotY(s * 35.3);
            pull = std::min(1.0, (pull * pull + 2.0 * pull) / 3.0);
        }
        const double wobble = std::sin((elapsed - 0.1) * 1.3) * std::max(0.0, pull - 0.1) * 0.004;
        pose = pose * rotZ(s * -9.785) * translate(0.0, wobble, pull * (name == "trident" ? 0.2 : 0.04)) * scaleBy(1.0, 1.0, 1.0 + pull * 0.2) * rotY(s * -45.0);
    }
    pose = pose * applyTransform(model.transform, leftHand) * translate(-0.5, -0.5, -0.5);

    const float aspect = static_cast<float>(frame.width) / static_cast<float>(std::max(1, frame.height));
    // ItemInHandRenderer.renderArmWithItem takes a stack that carries a map_id (a filled map) out of the item's own model and draws
    // the map itself: its parchment border, then the picture the world has filled in, both flat where the item's model would be
    // (`renderMap` scales the map's 128 pixels into the plate). The item's model is only drawn when there is no picture yet.
    if (const Texture2D* picture = other ? frame.mapOff : frame.mapMain; picture != nullptr && stack.type().name == "filled_map") {
        if (const Texture2D* background = mapBackground(); background != nullptr) {
            // The map's border runs seven of its 128 pixels out on every side and the picture fills the plate; each is drawn from
            // both sides (the back mirrored), the border a hair behind the picture.
            constexpr float kBorder = 7.0f / 128.0f;
            std::vector<ArmVertex> border, filled;
            pushMapQuad(border, pose, 0.5f + kBorder, 0.02f, false);
            pushMapQuad(border, pose, 0.5f + kBorder, 0.03f, true);
            pushMapQuad(filled, pose, 0.5f, 0.04f, false);
            pushMapQuad(filled, pose, 0.5f, 0.05f, true);
            gl::Disable(gl::CULL_FACE);
            drawHandVertices(world, frame, armShader_, uProj_, uLight_, uSkin_, uFogColor_, uFogRange_, uEnvFog_, armVao_, armVbo_, border, *background);
            drawHandVertices(world, frame, armShader_, uProj_, uLight_, uSkin_, uFogColor_, uFogRange_, uEnvFog_, armVao_, armVbo_, filled, *picture);
            if (frame.preserveDepth) gl::DepthRange(0.0, 1.0);
            return;
        }
    }
    if (world.packDraws(handKind(world, frame))) setHandView(world, frame);
    const Matrix4f mvp = perspective(70.0f, aspect, 0.05f, 128.0f) * frame.bob * pose.toFloat();
    std::vector<MeshVertex> vertices = model.vertices;
    for (MeshVertex& v : vertices) {
        v.sky = static_cast<std::uint8_t>(frame.sky * 17);
        v.block = static_cast<std::uint8_t>(frame.block * 17);
    }
    world.drawHeld(mvp, pose.toFloat(), handKind(world, frame), vertices, frame.fogColor, frame.fogRange, frame.envFog, model.texture, model.sheet);
    drawItemGlint(world, stack, mvp, pose.toFloat(), vertices);
    if (frame.preserveDepth) gl::DepthRange(0.0, 1.0);
}


// ---------------------------------------------------------------------------------------------------------------
// Items lying in the world (ItemEntityRenderer)

void HandRenderer::renderGroundItems(WorldRenderer& world, const Matrix4f& viewProj, const std::array<double, 3>& cam, const std::vector<ItemEntity>& items, double partialTick,
                                     const std::vector<ItemPickup>& pickups) {
    if (items.empty() && pickups.empty()) return;
    gl::Enable(gl::DEPTH_TEST);
    gl::Enable(gl::CULL_FACE);
    gl::CullFace(gl::BACK);
    gl::FrontFace(gl::CCW);
    const BlendedPass blended;  // (stained glass and slime show what is behind them)
    // Frustum culling: an item outside the view is neither lit nor drawn (its simulation is not touched: ItemEntities::tick runs as before).
    // The planes come from the same camera-relative view-projection the items are drawn with, pushed out half a block, and the test is a
    // sphere of 1.5 blocks round the item's middle: the bob, the spin, a stack's scattered copies and the largest ground model (a trident)
    // all stay inside it, so nothing that can be seen is dropped. FALCON_NO_ITEM_CULL=1 turns it off, to compare the picture.
    static const bool cullEnabled = std::getenv("FALCON_NO_ITEM_CULL") == nullptr;
    const Frustum frustum = pushedOutFrustum(extractFrustum(viewProj), 0.5f);
    const auto draw = [&](const ItemEntity& e, const std::array<double, 3>& pos, double age) {
        const double px = pos[0] - cam[0], py = pos[1] - cam[1], pz = pos[2] - cam[2];
        if (px * px + py * py + pz * pz > 64.0 * 64.0) return;
        if (cullEnabled && !frustumContainsSphere(frustum, static_cast<float>(px), static_cast<float>(py + 0.25), static_cast<float>(pz), 1.5f)) return;
        const DisplayModel& model = modelFor(e.stack, "ground", ItemIcons::stackProperties(e.stack));
        if (model.empty) return;
        const double bob = e.noBob ? 0.0 : std::sin(age / 10.0 + e.bobOffset) * 0.1 + 0.1;
        const double spin = e.noBob ? age * 20.0 : (age / 20.0 + e.bobOffset) / kDeg;
        const M4 base = translate(px, py + bob + 0.0625 - model.minY, pz) * rotY(spin);
        const M4 transform = applyTransform(model.transform, false) * translate(-0.5, -0.5, -0.5);
        int sky = 15, block = 0;
        world.lightAtWithCarried(static_cast<int>(std::floor(e.x)), static_cast<int>(std::floor(e.y + 0.1)), static_cast<int>(std::floor(e.z)), sky, block);
        std::vector<MeshVertex> vertices = model.vertices;
        for (MeshVertex& v : vertices) {
            v.sky = static_cast<std::uint8_t>(sky * 17);
            v.block = static_cast<std::uint8_t>(block * 17);
        }
        // Flat copies are centred along Z. A three-dimensional item scatters in all three axes.
        const int copies = ItemEntities::renderedAmount(e.stack.count);
        worldgen::LegacyRandomSource random(e.stack.type().protocolId + e.stack.damage);
        const bool flat = model.depth <= 0.0625f;
        const auto offset = [&]() { return (random.nextFloat() * 2.0f - 1.0f) * (flat ? 0.075f : 0.15f); };
        for (int i = 0; i < copies; ++i) {
            const double x = i == 0 ? 0.0 : offset();
            const double y = i == 0 ? 0.0 : offset();
            const double z = flat ? model.depth * 1.5 * (i - (copies - 1) * 0.5) : (i == 0 ? 0.0 : offset());
            const Matrix4f pose = (base * translate(x, y, z) * transform).toFloat();
            if (i == 0) lightInWorld(vertices, pose);  // (the copies of a stack are only moved, not turned)
            world.drawHeld(viewProj * pose, pose, IrisObject::Entities, vertices, fogColor_, fogRange_, envFog_, model.texture, model.sheet);
            drawItemGlint(world, e.stack, viewProj * pose, pose, vertices);
        }
    };
    for (const ItemEntity& e : items) {
        if (e.stack.isEmpty() || !world.isChunkVisible(chunkOf(static_cast<int>(std::floor(e.x))), chunkOf(static_cast<int>(std::floor(e.z))))) continue;
        draw(e, {e.xo + (e.x - e.xo) * partialTick, e.yo + (e.y - e.yo) * partialTick, e.zo + (e.z - e.zo) * partialTick}, e.age + partialTick);
    }
    // ItemPickupParticle moves the last render state, without advancing the item's bob or spin.
    for (const ItemPickup& pickup : pickups) draw(pickup.item, pickup.position(partialTick), pickup.item.age + 1.0);
}

void HandRenderer::renderItemInHand(WorldRenderer& world, const Matrix4f& viewProj, const ItemStack& stack, const std::array<double, 16>& arm, bool left, int sky, int block,
                                   const ItemModelProperties& properties) {
    if (stack.isEmpty()) return;
    const DisplayModel& model = modelFor(stack, left ? "thirdperson_lefthand" : "thirdperson_righthand", properties);
    if (model.empty) return;
    gl::Enable(gl::DEPTH_TEST);
    // The item is a plate a pixel thick: a face for each side, wound opposite ways. It is drawn with the model's own
    // winding (the same as the first-person path, front-face CCW), so back-face culling keeps the far face out and
    // the item is seen once, not twice; a block is a closed box and shows its outside.
    gl::Enable(gl::CULL_FACE);
    gl::CullFace(gl::BACK);
    gl::FrontFace(gl::CCW);
    gl::Disable(gl::BLEND);
    M4 armPlace;
    armPlace.m = arm;
    // ItemInHandLayer: to the hand, X -90, Y 180, a sixteenth sideways, an eighth down, ten sixteenths forward; then
    // the item's own display transform and its 0..1 model centred (ItemTransform.apply already ends with -0.5). The
    // display transform's rotations are authored for the y-down space the hand matrix carries, so no extra mirror.
    const M4 pose = armPlace * rotX(-90.0) * rotY(180.0) * translate(left ? -1.0 / 16.0 : 1.0 / 16.0, 0.125, -0.625) * applyTransform(model.transform, left) *
                   translate(-0.5, -0.5, -0.5);
    std::vector<MeshVertex> vertices = model.vertices;
    for (MeshVertex& v : vertices) {
        v.sky = static_cast<std::uint8_t>(sky * 17);
        v.block = static_cast<std::uint8_t>(block * 17);
    }
    world.drawHeld(viewProj * pose.toFloat(), pose.toFloat(), IrisObject::Entities, vertices, fogColor_, fogRange_, envFog_, model.texture, model.sheet);
    drawItemGlint(world, stack, viewProj * pose.toFloat(), pose.toFloat(), vertices);
    gl::FrontFace(gl::CCW);
}

void HandRenderer::renderCarriedBlock(WorldRenderer& world, const Matrix4f& viewProj, Block carried, const std::array<double, 16>& place, int sky, int block) {
    const Item item = itemRegistry().itemOfBlock(blockRegistry().state(carried).block);
    if (item == Item::Air) return;
    const DisplayModel& model = modelFor(ItemStack(item, 1), "none", {});
    if (model.empty) return;
    gl::Enable(gl::DEPTH_TEST);
    gl::Disable(gl::CULL_FACE);  // (the place mirrors the block)
    M4 pose;
    pose.m = place;
    std::vector<MeshVertex> vertices = model.vertices;
    for (MeshVertex& v : vertices) {
        v.sky = static_cast<std::uint8_t>(sky * 17);
        v.block = static_cast<std::uint8_t>(block * 17);
    }
    world.drawHeld(viewProj * pose.toFloat(), pose.toFloat(), IrisObject::Entities, vertices, fogColor_, fogRange_, envFog_, model.texture, model.sheet);
}

void HandRenderer::renderItemAt(WorldRenderer& world, const Matrix4f& viewProj, const ItemStack& stack, const std::array<double, 16>& place, int sky, int block) {
    if (stack.isEmpty()) return;
    const DisplayModel& model = modelFor(stack, "ground", ItemIcons::stackProperties(stack));
    if (model.empty) return;
    gl::Enable(gl::DEPTH_TEST);
    gl::Enable(gl::CULL_FACE);
    gl::CullFace(gl::BACK);
    gl::FrontFace(gl::CCW);
    gl::Disable(gl::BLEND);
    M4 at;
    at.m = place;
    // The ground display is the one a dropped item uses (ItemStackRenderState for the fox's item), centred on its own 0..1 model.
    const M4 pose = at * applyTransform(model.transform, false) * translate(-0.5, -0.5, -0.5);
    std::vector<MeshVertex> vertices = model.vertices;
    for (MeshVertex& v : vertices) {
        v.sky = static_cast<std::uint8_t>(sky * 17);
        v.block = static_cast<std::uint8_t>(block * 17);
    }
    world.drawHeld(viewProj * pose.toFloat(), pose.toFloat(), IrisObject::Entities, vertices, fogColor_, fogRange_, envFog_, model.texture, model.sheet);
    drawItemGlint(world, stack, viewProj * pose.toFloat(), pose.toFloat(), vertices);
    gl::FrontFace(gl::CCW);
}

void HandRenderer::renderBlockEntities(WorldRenderer& world, const Matrix4f& viewProj, const std::vector<FallingBlock>& falling, const std::vector<PrimedTnt>& tnt,
                                       const std::array<double, 3>& cam, double partialTick) {
    if (falling.empty() && tnt.empty()) return;
    gl::Enable(gl::DEPTH_TEST);
    gl::Enable(gl::CULL_FACE);
    gl::CullFace(gl::BACK);
    gl::FrontFace(gl::CCW);
    const BlendedPass blended;
    const BlockRegistry& registry = blockRegistry();
    const auto lit = [&](std::vector<MeshVertex> vertices, double x, double y, double z) {
        int sky = 15, block = 0;
        world.lightAtWithCarried(static_cast<int>(std::floor(x)), static_cast<int>(std::floor(y + 0.5)), static_cast<int>(std::floor(z)), sky, block);
        for (MeshVertex& v : vertices) {
            v.sky = static_cast<std::uint8_t>(sky * 17);
            v.block = static_cast<std::uint8_t>(block * 17);
        }
        return vertices;
    };
    for (const FallingBlock& e : falling) {
        if (e.id < 0) continue;
        const int cx = chunkOf(static_cast<int>(std::floor(e.x)));
        const int cz = chunkOf(static_cast<int>(std::floor(e.z)));
        if (!world.isChunkVisible(cx, cz)) continue;
        const Item item = itemRegistry().itemOfBlock(registry.state(e.block).block);
        if (item == Item::Air) continue;
        const double px = e.xo + (e.x - e.xo) * partialTick, py = e.yo + (e.y - e.yo) * partialTick, pz = e.zo + (e.z - e.zo) * partialTick;
        if ((px - cam[0]) * (px - cam[0]) + (py - cam[1]) * (py - cam[1]) + (pz - cam[2]) * (pz - cam[2]) > 96.0 * 96.0) continue;
        const DisplayModel& model = modelFor(ItemStack(item, 1), "none", {});
        if (model.empty) continue;
        const M4 pose = translate(px - 0.5 - cam[0], py - cam[1], pz - 0.5 - cam[2]);
        world.drawHeld(viewProj * pose.toFloat(), pose.toFloat(), IrisObject::Block, lit(model.vertices, px, py, pz), fogColor_, fogRange_, envFog_, model.texture, model.sheet);
    }
    static const auto tntItem = itemRegistry().find("tnt");
    if (!tnt.empty() && tntItem) {
        const DisplayModel& model = modelFor(ItemStack(*tntItem, 1), "none", {});
        const std::uint16_t whiteLayer = models_.layerFor("minecraft:block/white_concrete");
        for (const PrimedTnt& e : tnt) {
            if (e.id < 0 || model.empty) continue;
            const int cx = chunkOf(static_cast<int>(std::floor(e.x)));
            const int cz = chunkOf(static_cast<int>(std::floor(e.z)));
            if (!world.isChunkVisible(cx, cz)) continue;
            const double px = e.xo + (e.x - e.xo) * partialTick, py = e.yo + (e.y - e.yo) * partialTick, pz = e.zo + (e.z - e.zo) * partialTick;
            if ((px - cam[0]) * (px - cam[0]) + (py - cam[1]) * (py - cam[1]) + (pz - cam[2]) * (pz - cam[2]) > 96.0 * 96.0) continue;
            // PrimedTntRenderer: it swells in the last half second, and every five ticks it is a white block.
            const double left = static_cast<double>(e.fuse) - partialTick + 1.0;
            double scale = 1.0;
            if (left < 10.0) {
                double g = std::clamp(1.0 - left / 10.0, 0.0, 1.0);
                g = g * g;
                g = g * g;
                scale = 1.0 + g * 0.3;
            }
            std::vector<MeshVertex> vertices = lit(model.vertices, px, py, pz);
            if ((e.fuse / 5) % 2 == 0) {
                for (MeshVertex& v : vertices) {
                    v.layer = static_cast<std::int16_t>(whiteLayer);
                    v.r = v.g = v.b = 255;
                    v.shade = 255;
                    v.sky = v.block = 255;
                }
            }
            const M4 pose = translate(px - cam[0], py + 0.5 - cam[1], pz - cam[2]) * scaleBy(scale, scale, scale) * translate(-0.5, -0.5, -0.5);
            world.drawHeld(viewProj * pose.toFloat(), pose.toFloat(), IrisObject::Block, vertices, fogColor_, fogRange_, envFog_, model.texture, model.sheet);
        }
    }
}

void HandRenderer::renderItemActivation(WorldRenderer& world, const ItemStack& stack, float age, float offX, float offY, float guiWidth, float guiHeight) {
    const DisplayModel model = displayModel(stack, "fixed");
    if (model.empty || guiWidth <= 0.0f || guiHeight <= 0.0f) return;
    const double f = std::min(1.0, static_cast<double>(age) / 40.0), f1 = f * f, f2 = f * f * f;
    const double curve = 10.25 * f2 * f1 - 24.95 * f1 * f1 + 25.5 * f2 - 13.8 * f1 + 4.0 * f;
    const double turn = curve * 3.14159265358979;
    const double swing = std::abs(std::sin(turn * 2.0));
    const double size = 50.0 + 175.0 * std::sin(turn);
    const M4 pose = translate(offX * (guiWidth / 4.0) * swing + guiWidth / 2.0, offY * (guiHeight / 4.0) * swing + guiHeight / 2.0, 0.0) *
                    scaleBy(size, -size, size) * rotY(900.0 * std::abs(std::sin(turn))) * rotX(6.0 * std::cos(f * 8.0)) * rotZ(6.0 * std::cos(f * 8.0)) *
                    applyTransform(model.transform, false) * translate(-0.5, -0.5, -0.5);
    M4 screen = M4::id();  // the GUI's own space: x to the right, y down, a deep enough box for the item to turn in
    screen.m[0] = 2.0 / guiWidth;
    screen.m[5] = -2.0 / guiHeight;
    screen.m[10] = -1.0 / 1000.0;
    screen.m[12] = -1.0;
    screen.m[13] = 1.0;
    std::vector<MeshVertex> vertices = model.vertices;
    for (MeshVertex& v : vertices) v.sky = v.block = 255;
    gl::Clear(gl::DEPTH_BUFFER_BIT);
    gl::Enable(gl::DEPTH_TEST);
    gl::Disable(gl::CULL_FACE);
    const BlendedPass blended;
    const std::array<float, 2> noFog{1.0e9f, 2.0e9f};
    world.drawHeld((screen * pose).toFloat(), pose.toFloat(), IrisObject::Basic, vertices, fogColor_, noFog, noFog, model.texture, model.sheet);
}

void HandRenderer::drawItemGlint(WorldRenderer& world, const ItemStack& stack, const Matrix4f& mvp, const Matrix4f& model, const std::vector<MeshVertex>& vertices) {
    // ItemStack.hasFoil: enchanted, a glint override (enchanted books, golden apples), or a compass bound to a lodestone.
    if (stack.isEmpty() || (stack.enchantments.empty() && !stack.type().glint && stack.components.find("lodestone_tracker") == std::string::npos)) return;
    if (!glintTried_) {
        glintTried_ = true;
        const auto bytes = models_.resources().readBytes(ResourceLocation("minecraft", "textures/misc/enchanted_glint_item.png"));
        if (const auto image = bytes ? decodePng(*bytes) : std::nullopt; image && image->width == image->height) {
            glintArray_ = TextureArray2D(image->width, 1);
            glintArray_.setLayer(0, *image);
            glintArray_.finish();
            glintArray_.bind(0);  // (it slides round: it has to repeat)
            gl::TexParameteri(gl::TEXTURE_2D_ARRAY, gl::TEXTURE_WRAP_S, static_cast<gl::GLint>(gl::REPEAT));
            gl::TexParameteri(gl::TEXTURE_2D_ARRAY, gl::TEXTURE_WRAP_T, static_cast<gl::GLint>(gl::REPEAT));
        }
    }
    if (glintArray_.id() == 0) return;
    world.drawHeldGlint(mvp, model, vertices, glintArray_, icons_.glintStrength(), icons_.glintSpeed());
}

void HandRenderer::renderSlidingBlocks(WorldRenderer& world, const Matrix4f& viewProj, const std::vector<SlidingBlock>& blocks, const std::array<double, 3>& cam) {
    gl::Enable(gl::DEPTH_TEST);
    gl::Enable(gl::CULL_FACE);
    gl::CullFace(gl::BACK);
    gl::FrontFace(gl::CCW);
    const BlendedPass blended;
    for (const SlidingBlock& block : blocks) {
        if (!world.isChunkVisible(chunkOf(block.cell[0]), chunkOf(block.cell[2]))) continue;
        const DisplayModel model = blockDisplayModel(block.state, block.cell[0], block.cell[1], block.cell[2]);
        if (model.empty) continue;
        int sky = 15, glow = 0;
        world.lightAtWithCarried(block.cell[0], block.cell[1], block.cell[2], sky, glow);
        std::vector<MeshVertex> vertices = model.vertices;
        for (MeshVertex& v : vertices) {
            v.sky = static_cast<std::uint8_t>(sky * 17);
            v.block = static_cast<std::uint8_t>(glow * 17);
        }
        const M4 pose = translate(block.x - cam[0], block.y - cam[1], block.z - cam[2]);
        world.drawHeld(viewProj * pose.toFloat(), pose.toFloat(), IrisObject::Block, vertices, fogColor_, fogRange_, envFog_, model.texture, model.sheet);
    }
}

namespace {

enum SpecialKind : std::uint8_t { kSpecialNone = 0, kSpecialShulker, kSpecialBanner, kSpecialSkull, kSpecialPot, kSpecialConduit, kSpecialBell, kSpecialGolem };

struct SpecialMeta {
    std::uint8_t kind = kSpecialNone;
    std::uint8_t variant = 0;
};

constexpr std::uint32_t kDyeRgb[16] = {0xF9FFFE, 0xF9801D, 0xC74EBD, 0x3AB3DA, 0xFED83D, 0x80C71F, 0xF38BAA, 0x474F52,
                                       0x9D9D97, 0x169C9C, 0x8932B8, 0x3C44AA, 0x835432, 0x5E7C16, 0xB02E26, 0x1D1D21};
constexpr const char* kDyeNames[16] = {"white", "orange", "magenta", "light_blue", "yellow", "lime", "pink", "gray",
                                       "light_gray", "cyan", "purple", "blue", "brown", "green", "red", "black"};

std::string_view bareBlockName(std::string_view name) {
    if (name.rfind("minecraft:", 0) == 0) name.remove_prefix(10);
    return name;
}

int dyeIndex(std::string_view name) {
    for (int i = 0; i < 16; ++i) {
        if (name == kDyeNames[i]) return i;
    }
    return -1;
}

const std::vector<SpecialMeta>& specialMeta() {
    struct Table {
        std::shared_ptr<const BlockRegistry> registry;
        std::vector<SpecialMeta> meta;
    };
    static Table table;
    const std::shared_ptr<const BlockRegistry> registry = currentBlockRegistry();
    if (!registry) {
        static const std::vector<SpecialMeta> empty;
        return empty;
    }
    if (table.registry.get() == registry.get() && table.meta.size() == registry->stateCount()) return table.meta;
    table.registry = registry;
    table.meta.assign(registry->stateCount(), {});
    const auto specialFor = [](std::string_view name) -> SpecialMeta {
        name = bareBlockName(name);
        // Shulker boxes.
        if (name == "shulker_box") return {kSpecialShulker, 16};
        if (name.size() > 12 && name.substr(name.size() - 12) == "_shulker_box") {
            const int dye = dyeIndex(name.substr(0, name.size() - 12));
            if (dye >= 0) return {kSpecialShulker, static_cast<std::uint8_t>(dye)};
        }
        // Banners (standing and wall): the colour is the block name's prefix.
        const bool wallBanner = name.size() > 12 && name.substr(name.size() - 12) == "_wall_banner";
        const bool standingBanner = !wallBanner && name.size() > 7 && name.substr(name.size() - 7) == "_banner";
        if (wallBanner || standingBanner) {
            const std::size_t suffix = wallBanner ? 12 : 7;
            const int dye = dyeIndex(name.substr(0, name.size() - suffix));
            if (dye >= 0) return {kSpecialBanner, static_cast<std::uint8_t>(dye)};
        }
        // Skulls and heads.
        if (name == "skeleton_skull" || name == "skeleton_wall_skull") return {kSpecialSkull, 0};
        if (name == "wither_skeleton_skull" || name == "wither_skeleton_wall_skull") return {kSpecialSkull, 1};
        if (name == "player_head" || name == "player_wall_head") return {kSpecialSkull, 2};
        if (name == "zombie_head" || name == "zombie_wall_head") return {kSpecialSkull, 3};
        if (name == "creeper_head" || name == "creeper_wall_head") return {kSpecialSkull, 4};
        if (name == "dragon_head" || name == "dragon_wall_head") return {kSpecialSkull, 5};
        if (name == "piglin_head" || name == "piglin_wall_head") return {kSpecialSkull, 6};
        if (name == "decorated_pot") return {kSpecialPot, 0};
        if (name == "conduit") return {kSpecialConduit, 0};
        if (name == "bell") return {kSpecialBell, 0};
        if (name == "copper_golem_statue" || name == "waxed_copper_golem_statue") return {kSpecialGolem, 0};
        if (name == "exposed_copper_golem_statue" || name == "waxed_exposed_copper_golem_statue") return {kSpecialGolem, 1};
        if (name == "weathered_copper_golem_statue" || name == "waxed_weathered_copper_golem_statue") return {kSpecialGolem, 2};
        if (name == "oxidized_copper_golem_statue" || name == "waxed_oxidized_copper_golem_statue") return {kSpecialGolem, 3};
        return {};
    };
    for (const BlockType& block : registry->blocks()) {
        const SpecialMeta special = specialFor(block.name);
        if (special.kind == kSpecialNone) continue;
        const std::size_t first = block.firstState;
        const std::size_t end = std::min<std::size_t>(registry->stateCount(), first + block.stateCount);
        for (std::size_t id = first; id < end; ++id) table.meta[id] = special;
    }
    return table.meta;
}

enum class Facing { Down, Up, North, South, West, East };

Facing facingFrom(std::string_view name, Facing fallback = Facing::North) {
    if (name == "down") return Facing::Down;
    if (name == "up") return Facing::Up;
    if (name == "north") return Facing::North;
    if (name == "south") return Facing::South;
    if (name == "west") return Facing::West;
    if (name == "east") return Facing::East;
    return fallback;
}
double facingYRot(Facing f) {
    switch (f) {
        case Facing::South: return 0.0;
        case Facing::West: return 90.0;
        case Facing::North: return 180.0;
        case Facing::East: return 270.0;
        default: return 0.0;
    }
}
void facingStep(Facing f, int& dx, int& dz) {
    dx = dz = 0;
    if (f == Facing::East) dx = 1;
    else if (f == Facing::West) dx = -1;
    else if (f == Facing::South) dz = 1;
    else if (f == Facing::North) dz = -1;
}
Facing facingOpposite(Facing f) {
    switch (f) {
        case Facing::Down: return Facing::Up;
        case Facing::Up: return Facing::Down;
        case Facing::North: return Facing::South;
        case Facing::South: return Facing::North;
        case Facing::West: return Facing::East;
        case Facing::East: return Facing::West;
    }
    return f;
}
// Direction.getRotation(): the quarter turn that lays a shulker box's model on its facing side.
M4 facingRotation(Facing f) {
    switch (f) {
        case Facing::Down: return rotX(180.0);
        case Facing::Up: return M4::id();
        case Facing::North: return rotX(90.0) * rotZ(180.0);
        case Facing::South: return rotX(90.0);
        case Facing::West: return rotX(90.0) * rotZ(90.0);
        case Facing::East: return rotX(90.0) * rotZ(-90.0);
    }
    return M4::id();
}

M4 rotAxis(double ax, double ay, double az, double deg) {
    const double len = std::sqrt(ax * ax + ay * ay + az * az);
    if (len > 1e-12) {
        ax /= len;
        ay /= len;
        az /= len;
    }
    const double c = std::cos(deg * kDeg), s = std::sin(deg * kDeg), t = 1.0 - c;
    M4 r = M4::id();
    r.m[0] = t * ax * ax + c;
    r.m[1] = t * ax * ay + s * az;
    r.m[2] = t * ax * az - s * ay;
    r.m[4] = t * ax * ay - s * az;
    r.m[5] = t * ay * ay + c;
    r.m[6] = t * ay * az + s * ax;
    r.m[8] = t * ax * az + s * ay;
    r.m[9] = t * ay * az - s * ax;
    r.m[10] = t * az * az + c;
    return r;
}

int floorDiv16(int v) {
    int q = v / 16;
    if (v % 16 < 0) --q;
    return q;
}

std::uint64_t blockAnimKey(int x, int y, int z) {
    return (static_cast<std::uint64_t>(static_cast<std::uint32_t>(x) & 0x3FFFFFFu) << 38) |
           (static_cast<std::uint64_t>(static_cast<std::uint32_t>(z) & 0x3FFFFFFu) << 12) |
           (static_cast<std::uint64_t>(static_cast<std::uint32_t>(y + 2048) & 0xFFFu));
}

struct SpecialPose {
    float offset[3];
    float rotation[3];  // radians
    float scale[3];
    explicit SpecialPose(const EntityPart& part) {
        for (int i = 0; i < 3; ++i) {
            offset[i] = part.offset[static_cast<std::size_t>(i)];
            rotation[i] = part.rotation[static_cast<std::size_t>(i)];
            scale[i] = part.scale[static_cast<std::size_t>(i)];
        }
    }
};

template <class PoseMod, class Emit>
void walkEntityPart(const EntityPart& part, const M4& parent, const PoseMod& mod, const Emit& emit) {
    SpecialPose pose(part);
    bool skip = false;
    mod(part, pose, skip);
    if (skip) return;
    const double radToDeg = 180.0 / kPi;
    const M4 local = translate(pose.offset[0] / 16.0, pose.offset[1] / 16.0, pose.offset[2] / 16.0) *
                     rotZ(pose.rotation[2] * radToDeg) * rotY(pose.rotation[1] * radToDeg) * rotX(pose.rotation[0] * radToDeg) *
                     scaleBy(pose.scale[0], pose.scale[1], pose.scale[2]);
    const M4 here = parent * local;
    emit(part, here);
    for (const EntityPart& child : part.children) walkEntityPart(child, here, mod, emit);
}

struct SpecialBatchKey {
    const EntitySheet* sheet = nullptr;
    int cx = 0, cy = 0, cz = 0;
    bool operator==(const SpecialBatchKey&) const = default;
};
struct SpecialBatchKeyHash {
    std::size_t operator()(const SpecialBatchKey& k) const {
        std::size_t h = std::hash<const void*>()(k.sheet);
        const auto mix = [&h](int v) { h ^= std::hash<int>()(v) + 0x9e3779b9u + (h << 6) + (h >> 2); };
        mix(k.cx);
        mix(k.cy);
        mix(k.cz);
        return h;
    }
};

int conduitFrameSize(const Level& world, const BlockRegistry& registry, int x, int y, int z) {
    for (int dx = -1; dx <= 1; ++dx) {
        for (int dy = -1; dy <= 1; ++dy) {
            for (int dz = -1; dz <= 1; ++dz) {
                if (!registry.state(world.block(x + dx, y + dy, z + dz)).has(kStateWater)) return 0;
            }
        }
    }
    int frame = 0;
    for (int dx = -2; dx <= 2; ++dx) {
        for (int dy = -2; dy <= 2; ++dy) {
            for (int dz = -2; dz <= 2; ++dz) {
                const int ax = std::abs(dx), ay = std::abs(dy), az = std::abs(dz);
                const bool ring = (dx == 0 && (ay == 2 || az == 2)) || (dy == 0 && (ax == 2 || az == 2)) || (dz == 0 && (ax == 2 || ay == 2));
                if ((ax <= 1 && ay <= 1 && az <= 1) || !ring) continue;
                const std::string& name = registry.type(world.block(x + dx, y + dy, z + dz)).name;
                if (name == "prismarine" || name == "prismarine_bricks" || name == "dark_prismarine" || name == "sea_lantern") ++frame;
            }
        }
    }
    return frame;
}

}  // namespace

namespace {

std::vector<HeldPiece> heldBlockEntityPieces(const IconPart& part) {
    std::vector<HeldPiece> pieces;
    if (part.special == "shulker_box") {
        // ShulkerBoxRenderer at rest, facing up: its lid is pinned shut (the lid's offset is absolute, and 24 is closed).
        const std::string texture = part.specialTexture.empty() ? std::string("shulker") : part.specialTexture;
        pieces.push_back(HeldPiece{"shulker_box#main", "entity/shulker/" + texture,
                                   translate(0.5, 0.5, 0.5) * scaleBy(0.9995, 0.9995, 0.9995) * scaleBy(1.0, -1.0, -1.0) * translate(0.0, -1.0, 0.0),
                                   0xFFFFFFu, true});
    } else if (part.special == "banner") {
        // BannerRenderer: the cloth and pole in white, and the flag in the dye's colour, standing on the item's own place.
        const int dye = dyeIndex(part.specialDetail);
        const M4 transform = translate(0.5, 0.0, 0.5) * scaleBy(0.6666667, -0.6666667, -0.6666667);
        const bool art = banner_art::isArtPath(part.specialTexture);
        const std::string sheet = art ? part.specialTexture : std::string("entity/banner/banner_base");
        pieces.push_back(HeldPiece{"standing_banner#main", sheet, transform, 0xFFFFFFu, false});
        pieces.push_back(HeldPiece{"standing_banner#flag", sheet, transform, art ? 0xFFFFFFu : kDyeRgb[std::clamp(dye, 0, 15)], false});
    } else if (part.special == "player_head" || part.special == "head") {
        // SkullBlockRenderer with no animation (no jaw, no ears moving, no powered skull).
        std::string model, sheet;
        if (part.special == "player_head") {
            model = "player_head#main";
            sheet = "entity/player/wide/steve";
        } else if (part.specialDetail == "skeleton") {
            model = "skeleton_skull#main";
            sheet = "entity/skeleton/skeleton";
        } else if (part.specialDetail == "wither_skeleton") {
            model = "wither_skeleton_skull#main";
            sheet = "entity/skeleton/wither_skeleton";
        } else if (part.specialDetail == "zombie") {
            model = "zombie_head#main";
            sheet = "entity/zombie/zombie";
        } else if (part.specialDetail == "creeper") {
            model = "creeper_head#main";
            sheet = "entity/creeper/creeper";
        } else if (part.specialDetail == "dragon") {
            model = "dragon_skull#main";
            sheet = "entity/enderdragon/dragon";
        } else if (part.specialDetail == "piglin") {
            model = "piglin_head#main";
            sheet = "entity/piglin/piglin";
        }
        if (!model.empty()) pieces.push_back(HeldPiece{model, sheet, translate(0.5, 0.0, 0.5) * scaleBy(-1.0, -1.0, 1.0), 0xFFFFFFu, false});
    } else if (part.special == "conduit") {
        // ConduitRenderer at rest: the shell alone (the eye and the cage come with an active frame).
        pieces.push_back(HeldPiece{"conduit#shell", "entity/conduit/base", translate(0.5, 0.5, 0.5), 0xFFFFFFu, false});
    }
    return pieces;
}

void appendHeldPiece(std::vector<MeshVertex>& out, const EntityPart& root, const HeldPiece& piece) {
    const auto pin = [&piece](const EntityPart& part, SpecialPose& pose, bool&) {
        if (piece.closedLid && part.name == "lid") pose.offset[1] = 24.0f;
    };
    const std::uint8_t tr = static_cast<std::uint8_t>((piece.tint >> 16) & 0xFF);
    const std::uint8_t tg = static_cast<std::uint8_t>((piece.tint >> 8) & 0xFF);
    const std::uint8_t tb = static_cast<std::uint8_t>(piece.tint & 0xFF);
    walkEntityPart(root, piece.transform, pin, [&](const EntityPart& part, const M4& full) {
        for (const EntityPolygon& poly : part.polygons) {
            ModelQuad q;
            for (std::size_t i = 0; i < 4; ++i) {
                const auto& v = poly.vertex[i];
                const std::array<double, 3> p = full.point(v[0] / 16.0, v[1] / 16.0, v[2] / 16.0);
                q.pos[i] = {static_cast<float>(p[0]), static_cast<float>(p[1]), static_cast<float>(p[2])};
                q.uv[i] = {v[3], v[4]};
            }
            const std::uint8_t shadeByte = static_cast<std::uint8_t>(std::lround(std::clamp(itemShade(q, false), 0.0f, 1.0f) * 255.0f));
            for (std::size_t i = 0; i < 4; ++i) {
                MeshVertex mv{};
                mv.x = static_cast<std::int16_t>(std::lround(q.pos[i][0] * kMeshScale));
                mv.y = static_cast<std::int16_t>(std::lround(q.pos[i][1] * kMeshScale));
                mv.z = static_cast<std::int16_t>(std::lround(q.pos[i][2] * kMeshScale));
                mv.u = static_cast<std::int16_t>(std::lround(q.uv[i][0] * kMeshScale));
                mv.v = static_cast<std::int16_t>(std::lround(q.uv[i][1] * kMeshScale));
                mv.layer = 0;
                mv.r = tr;
                mv.g = tg;
                mv.b = tb;
                mv.shade = shadeByte;
                out.push_back(mv);
            }
        }
    });
}

}  // namespace

void HandRenderer::rescanSpecialChunk(ChunkPos pos, const Chunk& chunk, SpecialChunkScan& scan) {
    scan.entries.clear();
    const std::vector<SpecialMeta>& meta = specialMeta();
    if (meta.empty()) return;
    for (int s = 0; s < kSectionCount; ++s) {
        const SectionPtr& section = chunk.sections[static_cast<std::size_t>(s)];
        if (!section) continue;
        bool candidate = false;
        if (section->isUniform()) {
            const std::size_t id = stateId(section->uniform);
            candidate = id < meta.size() && meta[id].kind != kSpecialNone;
        } else if (section->palette.empty()) {
            candidate = true;  // Wide: no palette to filter by
        } else {
            for (const Block entry : section->palette) {
                const std::size_t id = stateId(entry);
                if (id < meta.size() && meta[id].kind != kSpecialNone) {
                    candidate = true;
                    break;
                }
            }
        }
        if (!candidate) continue;
        for (int i = 0; i < kSectionVolume; ++i) {
            const Block b = section->atIndex(i);
            const std::size_t id = stateId(b);
            if (id >= meta.size() || meta[id].kind == kSpecialNone) continue;
            SpecialBlockEntry e;
            e.x = pos.x * 16 + (i & 15);
            e.z = pos.z * 16 + ((i >> 4) & 15);
            e.y = kMinY + s * 16 + ((i >> 8) & 15);
            e.state = b;
            e.kind = meta[id].kind;
            scan.entries.push_back(e);
        }
    }
}

void HandRenderer::renderWorldBlockEntities(WorldRenderer& world, const Matrix4f& viewProj, const std::array<double, 3>& cam, double partialTick,
                                            const std::array<int, 3>* openStorage, float viewYaw, float viewPitch, const std::vector<BellSwing>* bells) {
    if (!hasBlockRegistry()) return;
    const std::vector<SpecialMeta>& meta = specialMeta();
    if (meta.empty()) return;
    const BlockRegistry& registry = blockRegistry();
    const Level& level = world.level();
    const long long nowTick = static_cast<long long>(std::floor(world.levelGameTime()));

    // Keep one scan per visible chunk, rebuilt only after the chunk is reloaded or edited.
    for (const auto& [cpos, chunk] : level.chunks()) {
        if (!chunk || !world.isChunkVisible(cpos.x, cpos.z)) continue;
        const std::uint64_t identity = world.chunkIdentity(cpos);
        if (identity == 0) continue;
        const std::uint32_t stamp = world.chunkEditStamp(cpos);
        const auto it = specialScans_.find(cpos);
        if (it == specialScans_.end() || it->second.identity != identity || it->second.editStamp != stamp) {
            SpecialChunkScan scan;
            scan.identity = identity;
            scan.editStamp = stamp;
            rescanSpecialChunk(cpos, *chunk, scan);
            specialScans_[cpos] = std::move(scan);
        }
    }
    for (auto it = specialScans_.begin(); it != specialScans_.end();) {
        if (world.chunkIdentity(it->first) == 0) it = specialScans_.erase(it);
        else ++it;
    }

    std::unordered_map<SpecialBatchKey, std::vector<MeshVertex>, SpecialBatchKeyHash> batches;
    enum UvMode { kUvDirect = 0, kUvPotBaseClamp = 1, kUvConduitWind = 2 };
    const auto samePos = [](const std::array<int, 3>* p, int x, int y, int z) { return p != nullptr && (*p)[0] == x && (*p)[1] == y && (*p)[2] == z; };
    const auto clamp01 = [](double v) { return std::clamp(v, 0.0, 1.0); };

    for (const auto& [chunkPos, scan] : specialScans_) {
        if (!world.isChunkVisible(chunkPos.x, chunkPos.z)) continue;
        for (const SpecialBlockEntry& entry : scan.entries) {
            const std::size_t sid = stateId(entry.state);
            if (sid >= meta.size()) continue;
            const SpecialMeta m = meta[sid];
            if (m.kind == kSpecialNone) continue;
            const int x = entry.x, y = entry.y, z = entry.z;
            const double cx = static_cast<double>(x) + 0.5 - cam[0];
            const double cy = static_cast<double>(y) + 0.5 - cam[1];
            const double cz = static_cast<double>(z) + 0.5 - cam[2];
            if (cx * cx + cy * cy + cz * cz > 96.0 * 96.0) continue;

            int sky = 15, blockLight = 0;
            world.lightAtWithCarried(x, y, z, sky, blockLight);
            const int cellX = floorDiv16(x), cellY = floorDiv16(y), cellZ = floorDiv16(z);
            const int cellDx = x - cellX * 16, cellDy = y - cellY * 16, cellDz = z - cellZ * 16;

            const auto addModel = [&](const std::string& modelKey, const std::string& sheetPath, const M4& localTransform, std::uint32_t tint, int uvMode, int windFrame,
                                      auto&& poseMod) {
                const EntityPart* root = entityModel(modelKey);
                if (!root) return;
                const EntitySheet* sheet = entitySheet(sheetPath);
                if (!sheet) return;
                const M4 baseToCell = translate(cellDx, cellDy, cellDz) * localTransform;
                const SpecialBatchKey batchKey{sheet, cellX, cellY, cellZ};
                std::vector<MeshVertex>& out = batches[batchKey];
                const std::uint8_t tr = static_cast<std::uint8_t>((tint >> 16) & 0xFF), tg = static_cast<std::uint8_t>((tint >> 8) & 0xFF),
                                  tb = static_cast<std::uint8_t>(tint & 0xFF);
                const std::uint8_t skyByte = static_cast<std::uint8_t>(std::clamp(sky, 0, 15) * 17);
                const std::uint8_t blockByte = static_cast<std::uint8_t>(std::clamp(blockLight, 0, 15) * 17);
                walkEntityPart(*root, baseToCell, poseMod, [&](const EntityPart& part, const M4& full) {
                    for (const EntityPolygon& poly : part.polygons) {
                        float shade = 1.0f;
                        const std::array<double, 3> n = full.direction(poly.normal[0], poly.normal[1], poly.normal[2]);
                        const double len = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
                        if (len > 1e-6) {
                            const double nx = n[0] / len, ny = n[1] / len, nz = n[2] / len;
                            const double k0 = 1.0 / 1.42828568, k1 = 1.0 / 1.01980390;
                            const double d0 = std::max(0.0, (0.2 * nx + ny - 0.7 * nz) * k0);
                            const double d1 = std::max(0.0, (-0.2 * nx + ny + 0.7 * nz) * k1);
                            shade = static_cast<float>(std::min(1.0, (d0 + d1) * 0.6 + 0.4));
                        }
                        const std::uint8_t shadeByte = static_cast<std::uint8_t>(std::lround(std::clamp(shade, 0.0f, 1.0f) * 255.0f));
                        for (int corner = 0; corner < 4; ++corner) {
                            const auto& v = poly.vertex[static_cast<std::size_t>(corner)];
                            const std::array<double, 3> p = full.point(v[0] / 16.0, v[1] / 16.0, v[2] / 16.0);
                            double u = v[3], vv = v[4];
                            if (uvMode == kUvPotBaseClamp) {
                                u = clamp01(u);
                                vv = clamp01(vv);
                            } else if (uvMode == kUvConduitWind) {
                                u = clamp01(u);
                                vv = clamp01((vv + static_cast<double>(windFrame)) / 22.0);
                            }
                            MeshVertex mv{};
                            mv.x = static_cast<std::int16_t>(std::lround(p[0] * kMeshScale));
                            mv.y = static_cast<std::int16_t>(std::lround(p[1] * kMeshScale));
                            mv.z = static_cast<std::int16_t>(std::lround(p[2] * kMeshScale));
                            mv.layer = 0;
                            mv.u = static_cast<std::int16_t>(std::lround(u * kMeshScale));
                            mv.v = static_cast<std::int16_t>(std::lround(vv * kMeshScale));
                            mv.r = tr;
                            mv.g = tg;
                            mv.b = tb;
                            mv.shade = shadeByte;
                            mv.sky = skyByte;
                            mv.block = blockByte;
                            mv.face = 0;
                            mv.unused1 = 0;
                            out.push_back(mv);
                        }
                    }
                });
            };
            const auto noPoseMod = [](const EntityPart&, SpecialPose&, bool&) {};

            const std::uint64_t animKey = blockAnimKey(x, y, z);
            switch (static_cast<SpecialKind>(m.kind)) {
                case kSpecialShulker: {
                    const Facing facing = facingFrom(registry.get(entry.state, "facing"), Facing::Up);
                    const bool openTarget = samePos(openStorage, x, y, z);
                    EasedOpen& anim = shulkerProgress_[animKey];
                    if (anim.tick < 0 || nowTick < anim.tick) {
                        anim.tick = nowTick - 1;
                        anim.previous = anim.current;
                    }
                    while (anim.tick < nowTick) {
                        anim.previous = anim.current;
                        anim.current += std::clamp((openTarget ? 1.0f : 0.0f) - anim.current, -0.1f, 0.1f);
                        ++anim.tick;
                    }
                    const float progress = std::clamp(anim.previous + (anim.current - anim.previous) * static_cast<float>(partialTick), 0.0f, 1.0f);
                    const M4 shulkerTransform = translate(0.5, 0.5, 0.5) * scaleBy(0.9995, 0.9995, 0.9995) * facingRotation(facing) * scaleBy(1.0, -1.0, -1.0) *
                                                translate(0.0, -1.0, 0.0);
                    std::string texture = "entity/shulker/shulker";
                    if (m.variant < 16) texture += std::string("_") + kDyeNames[m.variant];
                    const auto shulkerPose = [progress](const EntityPart& part, SpecialPose& pose, bool&) {
                        if (part.name == "lid") {
                            pose.offset[1] = 24.0f - progress * 8.0f;
                            pose.rotation[1] = 270.0f * progress * static_cast<float>(kDeg);
                        }
                    };
                    addModel("shulker_box#main", texture, shulkerTransform, 0xFFFFFFu, kUvDirect, 0, shulkerPose);
                    break;
                }
                case kSpecialBanner: {
                    const bool wall = registry.get(entry.state, "rotation").empty();
                    double angle = 0.0;
                    if (wall) {
                        angle = facingYRot(facingFrom(registry.get(entry.state, "facing"), Facing::North));
                    } else {
                        int rotation = 0;
                        const std::string_view rs = registry.get(entry.state, "rotation");
                        if (!rs.empty()) {
                            try {
                                rotation = std::stoi(std::string(rs));
                            } catch (...) {
                                rotation = 0;
                            }
                        }
                        angle = rotation * 22.5;
                    }
                    const M4 bannerTransform = translate(0.5, 0.0, 0.5) * rotY(-angle) * scaleBy(0.6666667, -0.6666667, -0.6666667);
                    long long gt = static_cast<long long>(std::floor(world.levelGameTime()));
                    long long phaseTicks = static_cast<long long>(x) * 7 + static_cast<long long>(y) * 9 + static_cast<long long>(z) * 13 + gt;
                    phaseTicks %= 100;
                    if (phaseTicks < 0) phaseTicks += 100;
                    const float phase = static_cast<float>(phaseTicks + partialTick) / 100.0f;
                    const auto flagPose = [phase](const EntityPart& part, SpecialPose& pose, bool&) {
                        if (part.name == "flag") {
                            pose.rotation[0] = static_cast<float>((-0.0125 + 0.01 * std::cos(2.0 * kPi * phase)) * kPi);
                        }
                    };
                    const std::string art = bannerArt ? bannerArt(x, y, z, registry.type(entry.state).name) : std::string();
                    const std::string sheet = art.empty() ? std::string("entity/banner/banner_base") : art;
                    addModel(wall ? "wall_banner#main" : "standing_banner#main", sheet, bannerTransform, 0xFFFFFFu, kUvDirect, 0, noPoseMod);
                    addModel(wall ? "wall_banner#flag" : "standing_banner#flag", sheet, bannerTransform,
                            art.empty() ? kDyeRgb[std::min<int>(m.variant, 15)] : 0xFFFFFFu, kUvDirect, 0, flagPose);
                    break;
                }
                case kSpecialSkull: {
                    const bool wall = registry.get(entry.state, "rotation").empty();
                    const bool powered = registry.get(entry.state, "powered") == "true";
                    SkullAnim& anim = skullAnim_[animKey];
                    if (anim.tick < 0 || nowTick < anim.tick) {
                        anim.tick = nowTick - 1;
                        anim.animating = false;
                    }
                    while (anim.tick < nowTick) {
                        if (powered) {
                            anim.animating = true;
                            ++anim.tickCount;
                        } else {
                            anim.animating = false;
                        }
                        ++anim.tick;
                    }
                    const float animPos = static_cast<float>(anim.tickCount) + (anim.animating ? static_cast<float>(partialTick) : 0.0f);
                    M4 skullTransform;
                    if (wall) {
                        const Facing facing = facingFrom(registry.get(entry.state, "facing"), Facing::North);
                        int dx = 0, dz = 0;
                        facingStep(facing, dx, dz);
                        skullTransform = translate(0.5 - dx * 0.25, 0.25, 0.5 - dz * 0.25) * rotY(-facingYRot(facingOpposite(facing))) * scaleBy(-1.0, -1.0, 1.0);
                    } else {
                        int rotation = 0;
                        const std::string_view rs = registry.get(entry.state, "rotation");
                        if (!rs.empty()) {
                            try {
                                rotation = std::stoi(std::string(rs));
                            } catch (...) {
                                rotation = 0;
                            }
                        }
                        skullTransform = translate(0.5, 0.0, 0.5) * rotY(-rotation * 22.5) * scaleBy(-1.0, -1.0, 1.0);
                    }
                    static const char* const kSkullModel[7] = {"skeleton_skull#main", "wither_skeleton_skull#main", "player_head#main", "zombie_head#main",
                                                               "creeper_head#main", "dragon_skull#main", "piglin_head#main"};
                    static const char* const kSkullSheet[7] = {"entity/skeleton/skeleton", "entity/skeleton/wither_skeleton", "entity/player/wide/steve",
                                                               "entity/zombie/zombie", "entity/creeper/creeper", "entity/enderdragon/dragon", "entity/piglin/piglin"};
                    const int sv = std::clamp<int>(m.variant, 0, 6);
                    const auto skullPose = [animPos, sv](const EntityPart& part, SpecialPose& pose, bool&) {
                        if (sv == 5 && part.name == "jaw") {
                            pose.rotation[0] = static_cast<float>((std::sin(animPos * kPi * 0.2) + 1.0) * 0.2);
                        } else if (sv == 6 && part.name == "left_ear") {
                            pose.rotation[2] = static_cast<float>(-(std::cos(animPos * kPi * 0.2 * 1.2) + 2.5) * 0.2);
                        } else if (sv == 6 && part.name == "right_ear") {
                            pose.rotation[2] = static_cast<float>((std::cos(animPos * kPi * 0.2) + 2.5) * 0.2);
                        }
                    };
                    addModel(kSkullModel[sv], kSkullSheet[sv], skullTransform, 0xFFFFFFu, kUvDirect, 0, skullPose);
                    break;
                }
                case kSpecialPot: {
                    const Facing facing = facingFrom(registry.get(entry.state, "facing"), Facing::North);
                    const bool cracked = registry.get(entry.state, "cracked") == "true";
                    const M4 potTransform = translate(0.5, 0.5, 0.5) * rotY(180.0 - facingYRot(facing)) * translate(-0.5, -0.5, -0.5);
                    addModel("decorated_pot_base#main", "entity/decorated_pot/decorated_pot_base", potTransform, 0xFFFFFFu, kUvPotBaseClamp, 0, noPoseMod);
                    if (!cracked) {
                        addModel("decorated_pot_sides#main", "entity/decorated_pot/decorated_pot_side", potTransform, 0xFFFFFFu, kUvDirect, 0, noPoseMod);
                    }
                    break;
                }
                case kSpecialConduit: {
                    const int frame = conduitFrameSize(level, registry, x, y, z);
                    const bool active = frame >= 16;
                    const bool hunting = frame >= 42;
                    ConduitAnim& anim = conduitAnim_[animKey];
                    if (anim.lastTick < 0 || nowTick < anim.lastTick) {
                        anim.lastTick = nowTick - 1;
                        anim.tickCount = 0;
                        anim.activeRotation = 0;
                    }
                    while (anim.lastTick < nowTick) {
                        ++anim.tickCount;
                        if (active) ++anim.activeRotation;
                        ++anim.lastTick;
                    }
                    const float activeRotation = (static_cast<float>(anim.activeRotation) + (active ? static_cast<float>(partialTick) : 0.0f)) * -0.0375f;
                    if (!active) {
                        const M4 shellTransform = translate(0.5, 0.5, 0.5) * rotY(activeRotation);
                        addModel("conduit#shell", "entity/conduit/base", shellTransform, 0xFFFFFFu, kUvDirect, 0, noPoseMod);
                    } else {
                        const float rotationDegrees = activeRotation * (180.0f / static_cast<float>(kPi));
                        float hh = std::sin((static_cast<float>(anim.tickCount) + static_cast<float>(partialTick)) * 0.1f) / 2.0f + 0.5f;
                        hh = hh * hh + hh;
                        const M4 cageTransform = translate(0.5, 0.3 + hh * 0.2, 0.5) * rotAxis(0.5, 1.0, 0.5, rotationDegrees);
                        addModel("conduit#cage", "entity/conduit/cage", cageTransform, 0xFFFFFFu, kUvDirect, 0, noPoseMod);
                        const int phase = (anim.tickCount / 66) % 3;
                        const std::string windSheet = phase == 1 ? "entity/conduit/wind_vertical" : "entity/conduit/wind";
                        int windFrame = static_cast<int>(std::floor(world.levelGameTime() / 3.0)) % 22;
                        if (windFrame < 0) windFrame += 22;
                        const M4 wind1 = translate(0.5, 0.5, 0.5) * (phase == 1 ? rotX(90.0) : (phase == 2 ? rotZ(90.0) : M4::id()));
                        addModel("conduit#wind", windSheet, wind1, 0xFFFFFFu, kUvConduitWind, windFrame, noPoseMod);
                        const M4 wind2 = translate(0.5, 0.5, 0.5) * scaleBy(0.875, 0.875, 0.875) * rotX(180.0) * rotZ(180.0);
                        addModel("conduit#wind", windSheet, wind2, 0xFFFFFFu, kUvConduitWind, windFrame, noPoseMod);
                        const M4 eyeTransform = translate(0.5, 0.3 + hh * 0.2, 0.5) * scaleBy(0.5, 0.5, 0.5) * rotY(180.0 - viewYaw) * rotX(-viewPitch) * rotZ(180.0) *
                                               rotY(180.0) * scaleBy(1.3333334, 1.3333334, 1.3333334);
                        addModel("conduit#eye", hunting ? "entity/conduit/open_eye" : "entity/conduit/closed_eye", eyeTransform, 0xFFFFFFu, kUvDirect, 0, noPoseMod);
                    }
                    break;
                }
                case kSpecialBell: {
                    // BellRenderer.submit with BellModel.setupAnim: a swinging bell leans its body by sin(ticks / pi) / (4 + ticks / 3) radians, away from the
                    // side it was struck on. NORTH and SOUTH tilt it about X (xRot), EAST and WEST about Z (zRot). Its ticks are the swing's and the partial tick.
                    float bellX = 0.0f, bellZ = 0.0f;
                    if (bells != nullptr) {
                        for (const BellSwing& b : *bells) {
                            if (b.x != x || b.y != y || b.z != z) continue;
                            const double t = b.ticks + partialTick;
                            const double lean = std::sin(t / kPi) / (4.0 + t / 3.0);
                            switch (b.face) {
                                case kNorth: bellX = static_cast<float>(-lean); break;
                                case kSouth: bellX = static_cast<float>(lean); break;
                                case kEast: bellZ = static_cast<float>(-lean); break;
                                case kWest: bellZ = static_cast<float>(lean); break;
                                default: break;
                            }
                            break;
                        }
                    }
                    const auto bellSwing = [bellX, bellZ](const EntityPart& part, SpecialPose& sp, bool&) {
                        if (part.name == "bell_body") {  // (the part BellModel turns: its pivot is the bell's top, at (8, 12, 8))
                            sp.rotation[0] = bellX;
                            sp.rotation[2] = bellZ;
                        }
                    };
                    addModel("bell#main", "entity/bell/bell_body", M4::id(), 0xFFFFFFu, kUvDirect, 0, bellSwing);
                    break;
                }
                case kSpecialGolem: {
                    const Facing facing = facingFrom(registry.get(entry.state, "facing"), Facing::North);
                    const std::string_view pose = registry.get(entry.state, "copper_golem_pose");
                    const char* modelKey = pose == "running" ? "copper_golem_running#main"
                                          : pose == "sitting" ? "copper_golem_sitting#main"
                                          : pose == "star"    ? "copper_golem_star#main"
                                                              : "copper_golem#main";
                    const M4 golemTransform = translate(0.5, 0.0, 0.5) * rotY(-facingYRot(facingOpposite(facing)));
                    static const char* const kOxidation[4] = {"", "_exposed", "_weathered", "_oxidized"};
                    const std::string texture = std::string("entity/copper_golem/copper_golem") + kOxidation[std::clamp<int>(m.variant, 0, 3)];
                    const EntityPart* root = entityModel(modelKey);
                    const auto golemPose = [root](const EntityPart& part, SpecialPose& sp, bool&) {
                        if (&part == root) {
                            sp.offset[1] = 0.0f;
                            sp.rotation[2] = static_cast<float>(kPi);
                        }
                    };
                    addModel(modelKey, texture, golemTransform, 0xFFFFFFu, kUvDirect, 0, golemPose);
                    break;
                }
                default: break;
            }
        }
    }

    if (batches.empty()) return;
    gl::Enable(gl::DEPTH_TEST);
    gl::Disable(gl::CULL_FACE);
    gl::Disable(gl::BLEND);
    for (auto& [key, vertices] : batches) {
        if (vertices.empty() || key.sheet == nullptr) continue;
        const int ox = key.cx * 16, oy = key.cy * 16, oz = key.cz * 16;
        const M4 pose = translate(static_cast<double>(ox) - cam[0], static_cast<double>(oy) - cam[1], static_cast<double>(oz) - cam[2]);
        const Matrix4f model = pose.toFloat();
        world.drawHeld(viewProj * model, model, IrisObject::Block, vertices, fogColor_, fogRange_, envFog_, &key.sheet->array, key.sheet);
    }
}

std::array<float, 3> entityLightColor(int sky, int block, float gamma) { return lightMapColor(sky, block, gamma); }

void setEntitySkyLight(float factor, const std::array<float, 3>& color, const std::array<float, 3>& ambient) {
    g_entitySky.factor = factor;
    g_entitySky.color = color;
    g_entitySky.ambient = ambient;
}

}  // namespace falcon
