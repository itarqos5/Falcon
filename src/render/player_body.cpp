#include "falcon/render/player_body.hpp"

#include "falcon/assets/image.hpp"
#include "falcon/assets/resource_manager.hpp"
#include "falcon/shaderpacks/iris_blocks.hpp"
#include "falcon/worldgen/random.hpp"

#include "entity_draw.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <map>
#include <optional>
#include <vector>

namespace falcon {

namespace {

using namespace entity_draw;

float quadraticArmUpdate(float f) { return -65.0f * f + f * f; }

// The armor layers follow the body's limbs: every part takes the pose of the part of the same name.
void copyPose(EntityPart& dst, const EntityPart& whole) {
    for (EntityPart& part : dst.children) {
        if (const EntityPart* src = const_cast<EntityPart&>(whole).find(part.name)) {
            part.offset = src->offset;
            part.rotation = src->rotation;
            part.scale = src->scale;
        }
    }
}


}  // namespace

std::unique_ptr<PlayerBodyRenderer> PlayerBodyRenderer::create(const ResourceManager& resources, const std::filesystem::path& dir, std::string& error) {
    auto out = std::unique_ptr<PlayerBodyRenderer>(new PlayerBodyRenderer());
    auto model = loadEntityModel(dir, "minecraft:player#main", error);
    if (!model) return nullptr;
    out->model_ = std::move(*model);
    const auto bytes = resources.readBytes(ResourceLocation("minecraft", "textures/entity/player/wide/steve.png"));
    auto skin = bytes ? decodePng(*bytes) : std::nullopt;
    if (!skin || skin->empty()) {
        error = "the default skin (entity/player/wide/steve.png) is not readable";
        return nullptr;
    }
    out->skin_ = Texture2D(*skin, FilterMode::Nearest);
    out->resources_ = &resources;
    {  // the model with slim arms, and its armor layers (without them the slim skins are drawn with the wide model)
        std::string slimError;
        if (auto slim = loadEntityModel(dir, "minecraft:player_slim#main", slimError)) {
            out->slimModel_ = std::move(*slim);
            out->haveSlim_ = true;
        }
        static const char* const kSlimLayers[4] = {"minecraft:player_slim#helmet", "minecraft:player_slim#chestplate", "minecraft:player_slim#leggings", "minecraft:player_slim#boots"};
        for (std::size_t i = 0; i < 4; ++i) {
            std::string armorError;
            if (auto armorModel = loadEntityModel(dir, kSlimLayers[i], armorError)) {
                out->armorModelsSlim_[i] = std::move(*armorModel);
                out->haveArmorSlim_[i] = true;
            }
        }
    }
    {  // the armor layers of the model (without them nothing is worn)
        static const char* const kLayers[4] = {"minecraft:player#helmet", "minecraft:player#chestplate", "minecraft:player#leggings", "minecraft:player#boots"};
        for (std::size_t i = 0; i < 4; ++i) {
            std::string armorError;
            if (auto armorModel = loadEntityModel(dir, kLayers[i], armorError)) {
                out->armorModels_[i] = std::move(*armorModel);
                out->haveArmorModel_[i] = true;
            }
        }
    }
    {  // the arrows stuck in the body (ArrowModel, ModelLayers.ARROW)
        std::string arrowError;
        if (auto arrow = loadEntityModel(dir, "minecraft:arrow#main", arrowError)) {
            out->arrowModel_ = std::move(*arrow);
            out->haveArrow_ = true;
        }
    }
    {  // the riptide's spin effect (SpinAttackEffectModel, ModelLayers.PLAYER_SPIN_ATTACK)
        std::string spinError;
        if (auto spin = loadEntityModel(dir, "minecraft:spin_attack#main", spinError)) {
            out->spinModel_ = std::move(*spin);
            out->haveSpin_ = true;
        }
    }
    {  // the cape
        std::string capeError;
        if (auto cape = loadEntityModel(dir, "minecraft:player#cape", capeError)) {
            out->capeModel_ = std::move(*cape);
            out->haveCape_ = true;
        }
    }
    {  // the wings, when the game has them
        std::string wingError;
        if (auto wings = loadEntityModel(dir, "minecraft:elytra#main", wingError)) {
            out->elytraModel_ = std::move(*wings);
            out->haveElytra_ = true;
        }
    }
    out->shader_ = ShaderProgram("player_body", kVertex, kFragment);
    out->uHurt_ = out->shader_.uniform("uHurt");
    out->uProj_ = out->shader_.uniform("uProj");
    out->uLight_ = out->shader_.uniform("uLight");
    out->uSkin_ = out->shader_.uniform("uSkin");
    out->uTint_ = out->shader_.uniform("uTint");
    out->uFogColor_ = out->shader_.uniform("uFogColor");
    out->uFogRange_ = out->shader_.uniform("uFogRange");
    out->uEnvFog_ = out->shader_.uniform("uEnvFog");
    gl::GenVertexArrays(1, &out->vao_);
    gl::GenBuffers(1, &out->vbo_);
    gl::BindVertexArray(out->vao_);
    gl::BindBuffer(gl::ARRAY_BUFFER, out->vbo_);
    gl::EnableVertexAttribArray(0);
    gl::VertexAttribPointer(0, 3, gl::FLOAT, 0, sizeof(Vertex), nullptr);
    gl::EnableVertexAttribArray(1);
    gl::VertexAttribPointer(1, 2, gl::FLOAT, 0, sizeof(Vertex), reinterpret_cast<const void*>(3 * sizeof(float)));
    gl::EnableVertexAttribArray(2);
    gl::VertexAttribPointer(2, 1, gl::FLOAT, 0, sizeof(Vertex), reinterpret_cast<const void*>(5 * sizeof(float)));
    gl::BindVertexArray(0);
    return out;
}

PlayerBodyRenderer::~PlayerBodyRenderer() {
    if (vao_ != 0) gl::DeleteVertexArrays(1, &vao_);
    if (vbo_ != 0) gl::DeleteBuffers(1, &vbo_);
}

// One of the default skins (see BodyPose::skin); the plain Steve for -1 or for a picture the game's files do not have.
const Texture2D& PlayerBodyRenderer::skinTexture(int index) {
    if (index < 0 || index > 17) return skin_;
    auto it = skins_.find(index);
    if (it == skins_.end()) {
        static const char* const kNames[9] = {"alex", "ari", "efe", "kai", "makena", "noor", "steve", "sunny", "zuri"};
        std::unique_ptr<Texture2D> texture;
        if (resources_ != nullptr) {
            const std::string path = std::string("textures/entity/player/") + (index < 9 ? "slim/" : "wide/") + kNames[index % 9] + ".png";
            const auto bytes = resources_->readBytes(ResourceLocation("minecraft", path));
            if (const auto image = bytes ? decodePng(*bytes) : std::nullopt) texture = std::make_unique<Texture2D>(*image, FilterMode::Nearest);
        }
        it = skins_.emplace(index, std::move(texture)).first;
    }
    return it->second ? *it->second : skin_;
}

// EquipmentLayerRenderer's trim: the pattern's picture for this layer (textures/trims/entity/<layer>/<pattern>), whose shades are the colours of
// the base palette (palettes/trim_base.png), each changed to the colour at the same place in the material's palette
// (palettes/trim/<material>.png): PalettedTextureManager with PaletteMapping.create. Null when a file is missing or the palettes differ in size.
std::unique_ptr<Texture2D> armorTrimTexture(const ResourceManager& resources, const std::string& layer, const std::string& material, const std::string& pattern) {
    {
        const auto readPicture = [&resources](const std::string& path) -> std::optional<Image> {
            const auto bytes = resources.readBytes(ResourceLocation("minecraft", path));
            return bytes ? decodePng(*bytes) : std::nullopt;
        };
        const auto shades = readPicture("textures/trims/entity/" + layer + "/" + pattern + ".png");
        const auto base = readPicture("textures/palettes/trim_base.png");
        const auto target = readPicture("textures/palettes/trim/" + material + ".png");
        if (shades && base && target && base->rgba.size() == target->rgba.size()) {
            const auto rgbAt = [](const std::vector<unsigned char>& px, std::size_t i) {
                return (static_cast<std::uint32_t>(px[i]) << 16) | (static_cast<std::uint32_t>(px[i + 1]) << 8) | static_cast<std::uint32_t>(px[i + 2]);
            };
            // PaletteMapping.create: an opaque colour of the base palette maps to the colour of the material's palette in the same place.
            std::map<std::uint32_t, std::size_t> mapping;  // the colour -> the byte offset of its target
            for (std::size_t i = 0; i + 3 < base->rgba.size(); i += 4) {
                if (base->rgba[i + 3] != 0) mapping[rgbAt(base->rgba, i)] = i;
            }
            Image mapped = *shades;
            for (std::size_t i = 0; i + 3 < mapped.rgba.size(); i += 4) {
                if (mapped.rgba[i + 3] == 0) continue;  // PaletteMapping.apply: a clear pixel stays clear
                const auto hit = mapping.find(rgbAt(mapped.rgba, i));
                if (hit == mapping.end()) continue;
                const std::size_t at = hit->second;
                mapped.rgba[i] = target->rgba[at];
                mapped.rgba[i + 1] = target->rgba[at + 1];
                mapped.rgba[i + 2] = target->rgba[at + 2];
                // ARGB.color(baseAlpha * valueAlpha / 255, targetRgb)
                mapped.rgba[i + 3] = static_cast<unsigned char>(static_cast<unsigned>(mapped.rgba[i + 3]) * target->rgba[at + 3] / 255u);
            }
            return std::make_unique<Texture2D>(mapped, FilterMode::Nearest);
        }
    }
    return nullptr;
}

const Texture2D* PlayerBodyRenderer::trimTexture(const std::string& layer, const std::string& material, const std::string& pattern) {
    const std::string key = layer + "/" + material + "/" + pattern;
    if (const auto found = trimTextures_.find(key); found != trimTextures_.end()) return found->second.get();
    std::unique_ptr<Texture2D> texture;
    if (resources_ != nullptr) texture = armorTrimTexture(*resources_, layer, material, pattern);
    const auto inserted = trimTextures_.emplace(key, std::move(texture)).first;
    return inserted->second.get();
}

// The picture of the riptide's spin (SpinAttackEffectLayer.TEXTURE, textures/entity/trident/trident_riptide.png); null when the game has none.
const Texture2D* PlayerBodyRenderer::riptideTexture() {
    if (!riptideTried_) {
        riptideTried_ = true;
        if (resources_ != nullptr) {
            const auto bytes = resources_->readBytes(ResourceLocation("minecraft", "textures/entity/trident/trident_riptide.png"));
            if (const auto image = bytes ? decodePng(*bytes) : std::nullopt) riptideTexture_ = std::make_unique<Texture2D>(*image, FilterMode::Nearest);
        }
    }
    return riptideTexture_.get();
}

// The picture of the elytra (textures/entity/equipment/wings/elytra.png); null when the game has none.
const Texture2D* PlayerBodyRenderer::elytraTexture() {
    if (!elytraTextureTried_) {
        elytraTextureTried_ = true;
        if (resources_ != nullptr) {
            const auto bytes = resources_->readBytes(ResourceLocation("minecraft", "textures/entity/equipment/wings/elytra.png"));
            if (const auto image = bytes ? decodePng(*bytes) : std::nullopt) elytraTexture_ = std::make_unique<Texture2D>(*image, FilterMode::Nearest);
        }
    }
    return elytraTexture_.get();
}

// The picture of an armor layer ("humanoid" or "humanoid_leggings") for a material ("iron"); null when the game has none.
const Texture2D* PlayerBodyRenderer::armorTexture(const std::string& layer, const std::string& material) {
    const std::string key = layer + "/" + material;
    auto it = armorTextures_.find(key);
    if (it == armorTextures_.end()) {
        std::unique_ptr<Texture2D> texture;
        if (resources_ != nullptr) {
            const auto bytes = resources_->readBytes(ResourceLocation("minecraft", "textures/entity/equipment/" + key + ".png"));
            if (const auto image = bytes ? decodePng(*bytes) : std::nullopt) texture = std::make_unique<Texture2D>(*image, FilterMode::Nearest);
        }
        it = armorTextures_.emplace(key, std::move(texture)).first;
    }
    return it->second.get();
}

void PlayerBodyRenderer::render(const Matrix4f& viewProj, const std::array<double, 3>& cam, const BodyPose& pose, BodyHands* hands) {
    // HumanoidModel.setupAnim on a copy of the model.
    const bool slim = haveSlim_ && (pose.customSkin != nullptr ? pose.customSlim : (pose.skin >= 0 && pose.skin < 9));
    EntityPart model = slim ? slimModel_ : model_;
    EntityPart* head = model.find("head");
    EntityPart* body = model.find("body");
    EntityPart* rightArm = model.find("right_arm");
    EntityPart* leftArm = model.find("left_arm");
    EntityPart* rightLeg = model.find("right_leg");
    EntityPart* leftLeg = model.find("left_leg");
    if (head != nullptr) {
        head->rotation[1] = pose.headYaw * kDegrees;
        head->rotation[0] = pose.headPitch * kDegrees;
        if (pose.fallFlying) head->rotation[0] = -kPi / 4.0f;  // looks along the flight
        else if (pose.swimAmount > 0.0f && pose.visuallySwimming) head->rotation[0] = rotlerp(pose.swimAmount, head->rotation[0], -kPi / 4.0f);  // looks along the swim
    }
    if (rightArm != nullptr && leftArm != nullptr && rightLeg != nullptr && leftLeg != nullptr && body != nullptr) {
        const float p = pose.walkPosition * 0.6662f, s = pose.walkSpeed / std::max(pose.limbScale, 1.0f);
        rightArm->rotation[0] = std::cos(p + kPi) * 2.0f * s * 0.5f;
        leftArm->rotation[0] = std::cos(p) * 2.0f * s * 0.5f;
        rightLeg->rotation[0] = std::cos(p) * 1.4f * s;
        leftLeg->rotation[0] = std::cos(p + kPi) * 1.4f * s;
        rightArm->rotation[1] = leftArm->rotation[1] = 0.0f;
        rightArm->rotation[2] = leftArm->rotation[2] = 0.0f;
        rightLeg->rotation[1] = leftLeg->rotation[1] = 0.0f;
        rightLeg->rotation[2] = leftLeg->rotation[2] = 0.0f;
        body->rotation[0] = body->rotation[1] = body->rotation[2] = 0.0f;
        if (pose.riding) {  // sitting: the arms a little forward, the legs out in front, a little apart
            rightArm->rotation[0] += -kPi / 5.0f;
            leftArm->rotation[0] += -kPi / 5.0f;
            rightLeg->rotation[0] = -1.4137167f;
            rightLeg->rotation[1] = kPi / 10.0f;
            rightLeg->rotation[2] = 0.07853982f;
            leftLeg->rotation[0] = -1.4137167f;
            leftLeg->rotation[1] = -kPi / 10.0f;
            leftLeg->rotation[2] = -0.07853982f;
        }
        // How each arm is held by what is in the hand and what it is doing
        const float headY = head != nullptr ? head->rotation[1] : 0.0f, headX = head != nullptr ? head->rotation[0] : 0.0f;
        const auto poseArm = [&](bool left) {
            EntityPart* arm = left ? leftArm : rightArm;
            const ArmPose armPose = left ? pose.leftArmPose : pose.rightArmPose;
            switch (armPose) {
                case ArmPose::Empty: arm->rotation[1] = 0.0f; break;
                case ArmPose::Item:  // ITEM leans the arm a little forward (a tenth of pi), the sword standing up in a hand that hangs by the side
                    arm->rotation[0] = arm->rotation[0] * 0.5f - 0.31415927f;
                    arm->rotation[1] = 0.0f;
                    break;
                case ArmPose::Block:
                    arm->rotation[0] = arm->rotation[0] * 0.5f - 0.9424779f;
                    arm->rotation[1] = left ? kPi / 6.0f : -kPi / 6.0f;
                    break;
                case ArmPose::ThrowTrident:
                    arm->rotation[0] = arm->rotation[0] * 0.5f - kPi;
                    arm->rotation[1] = 0.0f;
                    break;
                case ArmPose::BowAndArrow:  // both arms up along the look, the string hand a little in
                    rightArm->rotation[1] = (left ? -0.1f - 0.4f : -0.1f) + headY;
                    leftArm->rotation[1] = (left ? 0.1f : 0.1f + 0.4f) + headY;
                    rightArm->rotation[0] = -kPi / 2.0f + headX;
                    leftArm->rotation[0] = -kPi / 2.0f + headX;
                    break;
                case ArmPose::Spyglass:
                    arm->rotation[0] = std::clamp(headX - 1.9198622f - (pose.crouching ? 0.2617994f : 0.0f), -2.4f, 3.3f);
                    arm->rotation[1] = headY + (left ? 0.2617994f : -0.2617994f);
                    break;
                case ArmPose::TootHorn:
                    arm->rotation[0] = std::clamp(headX, -1.2f, 1.2f) - 1.4835298f;
                    arm->rotation[1] = headY + (left ? kPi / 6.0f : -kPi / 6.0f);
                    break;
                case ArmPose::Brush:
                    arm->rotation[0] = arm->rotation[0] * 0.5f - kPi / 5.0f;
                    arm->rotation[1] = 0.0f;
                    break;
                case ArmPose::Eating:
                case ArmPose::Drinking:  // The hand comes to the mouth, following the head
                    arm->rotation[0] = -1.5f + headX * 0.5f;
                    arm->rotation[1] = headY * 0.5f;
                    arm->rotation[2] = 0.0f;
                    break;
                case ArmPose::CrossbowHold: {  // AnimationUtils.animateCrossbowHold: the crossbow forward along the look in the main arm, the other arm under it
                    const bool rightHanded = !left;
                    EntityPart* holding = rightHanded ? rightArm : leftArm;
                    EntityPart* supporting = rightHanded ? leftArm : rightArm;
                    holding->rotation[1] = (rightHanded ? -0.3f : 0.3f) + headY;
                    supporting->rotation[1] = (rightHanded ? 0.6f : -0.6f) + headY;
                    holding->rotation[0] = -kPi / 2.0f + headX + 0.1f;
                    supporting->rotation[0] = -1.5f + headX;
                    break;
                }
                case ArmPose::CrossbowCharge: {  // AnimationUtils.animateCrossbowCharge: the other arm pulls the string back as the drawing goes on
                    const bool rightHanded = !left;
                    EntityPart* holding = rightHanded ? rightArm : leftArm;
                    EntityPart* pulling = rightHanded ? leftArm : rightArm;
                    holding->rotation[1] = rightHanded ? -0.8f : 0.8f;
                    holding->rotation[0] = -0.97079635f;
                    pulling->rotation[0] = holding->rotation[0];
                    const float drawn = std::clamp(pose.crossbowTicks, 0.0f, pose.crossbowMax);
                    const float g = pose.crossbowMax > 0.0f ? drawn / pose.crossbowMax : 0.0f;
                    pulling->rotation[1] = (0.4f + (0.85f - 0.4f) * g) * (rightHanded ? 1.0f : -1.0f);
                    pulling->rotation[0] = pulling->rotation[0] + (-kPi / 2.0f - pulling->rotation[0]) * g;
                    break;
                }
            }
        };
        const auto twoHanded = [](ArmPose a) { return a == ArmPose::BowAndArrow || a == ArmPose::CrossbowHold || a == ArmPose::CrossbowCharge; };
        if (twoHanded(pose.leftArmPose)) {  // (the arm that draws the bow or holds the crossbow is posed last: it sets both)
            poseArm(false);
            poseArm(true);
        } else {
            poseArm(true);
            poseArm(false);
        }
        // setupAttackAnim: the body turns a little and the swinging arm (the main one, or the other for the off hand) swings across.
        const float t = pose.attackProgress;
        const bool swingLeft = pose.leftHanded != pose.swingOffHand;
        EntityPart* swingArm = swingLeft ? leftArm : rightArm;
        if (t > 0.0f) {
            body->rotation[1] = std::sin(std::sqrt(t) * kPi * 2.0f) * (swingLeft ? -0.2f : 0.2f);
            const float by = body->rotation[1];
            rightArm->offset[2] = std::sin(by) * 5.0f;
            rightArm->offset[0] = -std::cos(by) * 5.0f;
            leftArm->offset[2] = -std::sin(by) * 5.0f;
            leftArm->offset[0] = std::cos(by) * 5.0f;
            rightArm->rotation[1] += by;
            leftArm->rotation[1] += by;
            leftArm->rotation[0] += by;
            float f = 1.0f - t;
            f = 1.0f - f * f * f * f;
            const float g = std::sin(f * kPi);
            const float h = std::sin(t * kPi) * -(head != nullptr ? head->rotation[0] - 0.7f : -0.7f) * 0.75f;
            swingArm->rotation[0] -= g * 1.2f + h;
            swingArm->rotation[1] += by * 2.0f;
            swingArm->rotation[2] += std::sin(t * kPi) * -0.4f;
        } else {
            rightArm->offset[0] = -5.0f;
            leftArm->offset[0] = 5.0f;
            rightArm->offset[2] = leftArm->offset[2] = 0.0f;
        }
        if (pose.crouching) {
            body->rotation[0] = 0.5f;
            rightArm->rotation[0] += 0.4f;
            leftArm->rotation[0] += 0.4f;
            rightLeg->offset[2] = leftLeg->offset[2] = 4.0f;
            rightLeg->offset[1] = leftLeg->offset[1] = 12.2f;
            if (head != nullptr) head->offset[1] = 4.2f;
            body->offset[1] = 3.2f;
            leftArm->offset[1] = rightArm->offset[1] = 5.2f;
        } else {
            rightLeg->offset[2] = leftLeg->offset[2] = 0.1f;
            rightLeg->offset[1] = leftLeg->offset[1] = 12.0f;
            if (head != nullptr) head->offset[1] = 0.0f;
            body->offset[1] = 0.0f;
            leftArm->offset[1] = rightArm->offset[1] = 2.0f;
        }
        // AnimationUtils.bobModelPart: the arms drift a little out and forward and back while standing.
        const float age = static_cast<float>(pose.ageTicks);
        rightArm->rotation[2] += std::cos(age * 0.09f) * 0.05f + 0.05f;
        rightArm->rotation[0] += std::sin(age * 0.067f) * 0.05f;
        leftArm->rotation[2] -= std::cos(age * 0.09f) * 0.05f + 0.05f;
        leftArm->rotation[0] -= std::sin(age * 0.067f) * 0.05f;
        // HumanoidModel.setupAnim, swimAmount > 0: the arms go over the head and make the crawl stroke (a 26-step cycle), the legs kick.
        if (pose.swimAmount > 0.0f) {
            const float sw = pose.swimAmount, m = std::fmod(pose.walkPosition, 26.0f);
            const float n = pose.attackProgress > 0.0f ? 0.0f : sw, o = sw;  // (the right arm keeps swinging when it attacks)
            const auto lerp = [](float a, float from, float to) { return from + a * (to - from); };
            const auto arms = [&](float xr, float zl, float zr) {
                leftArm->rotation[0] = rotlerp(o, leftArm->rotation[0], xr);
                rightArm->rotation[0] = lerp(n, rightArm->rotation[0], xr);
                leftArm->rotation[1] = rotlerp(o, leftArm->rotation[1], kPi);
                rightArm->rotation[1] = lerp(n, rightArm->rotation[1], kPi);
                leftArm->rotation[2] = rotlerp(o, leftArm->rotation[2], zl);
                rightArm->rotation[2] = lerp(n, rightArm->rotation[2], zr);
            };
            if (m < 14.0f) {
                const float q = quadraticArmUpdate(m) / quadraticArmUpdate(14.0f);
                arms(0.0f, kPi + 1.8707964f * q, kPi - 1.8707964f * q);
            } else if (m < 22.0f) {
                const float ph = (m - 14.0f) / 8.0f;
                arms(kPi / 2.0f * ph, 5.012389f - 1.8707964f * ph, 1.2707963f + 1.8707964f * ph);
            } else {
                const float ph = (m - 22.0f) / 4.0f;
                arms(kPi / 2.0f - kPi / 2.0f * ph, kPi, kPi);
            }
            leftLeg->rotation[0] = lerp(sw, leftLeg->rotation[0], 0.3f * std::cos(pose.walkPosition * 0.33333334f + kPi));
            rightLeg->rotation[0] = lerp(sw, rightLeg->rotation[0], 0.3f * std::cos(pose.walkPosition * 0.33333334f));
        }
    }

    // LivingEntityRenderer: to the player's place (a crouching player is 2/16 lower), turned about Y, the model's y-down mirrored space flipped,
    // shrunk to 0.9375 and dropped by 1.501.
    const double crouchDrop = pose.crouching ? -2.0 / 16.0 : 0.0;
    Xf entity = mul(scaling({-0.9375, -0.9375, 0.9375}), translation({0.0, -1.501, 0.0}));
    if (pose.sleeping) {  // Turned to the bed, laid down, turned along it (and moved toward the foot of the bed by 1.52, in submit)
        entity = mul(rotY(270.0 * static_cast<double>(kDegrees)), entity);
        entity = mul(rotZ(90.0 * static_cast<double>(kDegrees)), entity);
        entity = mul(rotY(static_cast<double>(pose.sleepYaw) * static_cast<double>(kDegrees)), entity);
        if (pose.hasBed) entity = mul(translation({-static_cast<double>(pose.bedStepX) * 1.52, 0.0, -static_cast<double>(pose.bedStepZ) * 1.52}), entity);
    } else if (pose.fallFlying) {  // Leaning into the flight, and turned toward where it is going
        entity = mul(mul(rotX(static_cast<double>(pose.glideLean) * static_cast<double>(kDegrees)), rotY(static_cast<double>(pose.glideTurn))), entity);
    } else if (pose.swimAmount > 0.0f) {  // PlayerRenderer.setupRotations: lying down by the pitch of the view (straight down out of the water), and lower and forward
        const float target = pose.inWater ? -90.0f - pose.headPitch : -90.0f;
        const float lie = target * pose.swimAmount;
        Xf lay = rotX(static_cast<double>(lie) * static_cast<double>(kDegrees));
        if (pose.visuallySwimming) lay = mul(lay, translation({0.0, -1.0, 0.3}));
        entity = mul(lay, entity);
    } else if (pose.autoSpin) {  // LivingEntityRenderer.setupRotations (isAutoSpinAttack): spun about Y at ageInTicks * -75, then tipped over about X to -90 - the pitch
        entity = mul(rotY(pose.ageTicks * -75.0 * static_cast<double>(kDegrees)), entity);
        entity = mul(rotX((-90.0 - static_cast<double>(pose.headPitch)) * static_cast<double>(kDegrees)), entity);
    }
    if (pose.deathAngle > 0.0f) entity = mul(rotZ(static_cast<double>(pose.deathAngle) * static_cast<double>(kDegrees)), entity);  // (a dying body falls over on its side)
    if (!pose.sleeping) entity = mul(rotY((180.0 - static_cast<double>(pose.bodyYaw)) * static_cast<double>(kDegrees)), entity);
    entity = mul(translation({pose.position[0] - cam[0], pose.position[1] - cam[1] + crouchDrop, pose.position[2] - cam[2]}), entity);
    if (hands != nullptr && rightArm != nullptr && leftArm != nullptr) {  // the arms as they are posed: what an item in the hand is placed from
        const auto column = [](const Xf& f, std::array<double, 16>& out) {
            for (int c = 0; c < 3; ++c) {
                for (int r = 0; r < 3; ++r) out[static_cast<std::size_t>(c * 4 + r)] = f.m[r][c];
                out[static_cast<std::size_t>(c * 4 + 3)] = 0.0;
            }
            out[12] = f.t.x;
            out[13] = f.t.y;
            out[14] = f.t.z;
            out[15] = 1.0;
        };
        const Xf root = mul(entity, partTransform(model));
        column(mul(root, partTransform(*rightArm)), hands->right);
        column(mul(root, partTransform(*leftArm)), hands->left);
        hands->valid = true;
    }
    std::vector<Vertex> vertices;
    vertices.reserve(2048);
    collect(model, Xf{}, entity, pose.parts, vertices);
    if (vertices.empty()) return;

    gl::Enable(gl::DEPTH_TEST);
    gl::Disable(gl::CULL_FACE);
    gl::Disable(gl::BLEND);
    // A pack with gbuffers_entities draws the body itself, the way it draws a mob.
    const auto drawPack = [&](const std::vector<Vertex>& list, const Texture2D& texture, float r, float g, float b) {
        if (pack_ == nullptr || !pack_->objectActive(IrisObject::Entities) || list.empty()) return false;
        std::vector<IrisCloudVertex> stream;
        stream.reserve(list.size());
        for (const Vertex& v : list) {
            IrisCloudVertex point{};
            point.position[0] = v.x;
            point.position[1] = v.y;
            point.position[2] = v.z;
            point.uv[0] = v.u;
            point.uv[1] = v.v;
            point.normal[1] = 1.0f;
            point.color[0] = r * v.shade;
            point.color[1] = g * v.shade;
            point.color[2] = b * v.shade;
            point.color[3] = 1.0f;
            point.light[0] = static_cast<float>(std::clamp(pose.blockLight, 0, 15)) * (1.0f / 15.0f);
            point.light[1] = static_cast<float>(std::clamp(pose.skyLight, 0, 15)) * (1.0f / 15.0f);
            stream.push_back(point);
        }
        int id = -1;
        if (const auto ids = currentIrisBlockIds(); ids != nullptr) id = ids->entityOf("player");
        return pack_->drawObjects(IrisObject::Entities, texture.id(), stream.data(), stream.size(), id, gl::TRIANGLES, pose.hurt > 0.0f);
    };
    const auto bindShader = [&] {
        shader_.use();
        gl::UniformMatrix4fv(uProj_, 1, 0, viewProj.m.data());
        gl::Uniform3f(uLight_, pose.light[0], pose.light[1], pose.light[2]);
        gl::Uniform1i(uSkin_, 0);
        gl::Uniform1f(uHurt_, pose.hurt);
        if (uFogColor_ >= 0) gl::Uniform3f(uFogColor_, fogColor_[0], fogColor_[1], fogColor_[2]);
        if (uFogRange_ >= 0) gl::Uniform2f(uFogRange_, fogRange_[0], fogRange_[1]);
        if (uEnvFog_ >= 0) gl::Uniform2f(uEnvFog_, envFog_[0], envFog_[1]);
        gl::BindVertexArray(vao_);
        gl::BindBuffer(gl::ARRAY_BUFFER, vbo_);
    };
    const auto draw = [&](const std::vector<Vertex>& list, const Texture2D& texture, float r, float g, float b) {
        if (list.empty()) return;
        if (drawPack(list, texture, r, g, b)) return;
        bindShader();
        texture.bind(0);
        gl::Uniform3f(uTint_, r, g, b);
        gl::BufferData(gl::ARRAY_BUFFER, static_cast<gl::GLsizeiptr>(list.size() * sizeof(Vertex)), list.data(), gl::STREAM_DRAW);
        gl::DrawArrays(gl::TRIANGLES, 0, static_cast<gl::GLsizei>(list.size()));
    };
    // The glowing outline (Entity.isCurrentlyGlowing): the body's shape again, 4 percent larger about its feet, in white, drawn with no depth test so it shows
    // through walls, as the mob renderer draws it. Only the faces that look at the viewer are drawn, so the body covers all but the rim.
    if (pose.glowing) {
        constexpr double kGrow = 1.04;
        if (whiteTexture_ == nullptr) {  // (a white pixel, as the other flat shapes use)
            Image white;
            white.width = white.height = 1;
            white.rgba = {255, 255, 255, 255};
            whiteTexture_ = std::make_unique<Texture2D>(white, FilterMode::Nearest);
        }
        const V3 feet = entity.t;
        const Xf grown = mul(translation(feet), mul(scaling({kGrow, kGrow, kGrow}), mul(translation({-feet.x, -feet.y, -feet.z}), entity)));
        std::vector<Vertex> shell;
        collect(model, Xf{}, grown, pose.parts, shell);
        if (!shell.empty()) {
            gl::Enable(gl::CULL_FACE);
            gl::CullFace(gl::BACK);
            gl::Disable(gl::DEPTH_TEST);
            bindShader();
            gl::Uniform3f(uLight_, 1.0f, 1.0f, 1.0f);
            whiteTexture_->bind(0);
            gl::Uniform3f(uTint_, 1.0f, 1.0f, 1.0f);
            gl::BufferData(gl::ARRAY_BUFFER, static_cast<gl::GLsizeiptr>(shell.size() * sizeof(Vertex)), shell.data(), gl::STREAM_DRAW);
            gl::DrawArrays(gl::TRIANGLES, 0, static_cast<gl::GLsizei>(shell.size()));
            gl::Enable(gl::DEPTH_TEST);
            gl::Disable(gl::CULL_FACE);
        }
    }
    // LivingEntityRenderer.submit: an invisible body is not drawn; one the viewer can see is drawn at 15% alpha. The shader has no alpha, so it is added
    // to what is behind at 15% brightness (the mob renderer does the same). The armor and the items are drawn below whatever the body does.
    const Texture2D& bodySkin = pose.customSkin != nullptr ? *pose.customSkin : skinTexture(pose.skin);
    if (!pose.invisible) {
        draw(vertices, bodySkin, 1.0f, 1.0f, 1.0f);
    } else if (!pose.invisibleToViewer) {
        gl::Enable(gl::BLEND);
        gl::BlendFuncSeparate(gl::ONE, gl::ONE, gl::ZERO, gl::ONE);
        draw(vertices, bodySkin, 0.15f, 0.15f, 0.15f);
        gl::BlendFuncSeparate(gl::SRC_ALPHA, gl::ONE_MINUS_SRC_ALPHA, gl::SRC_ALPHA, gl::ONE_MINUS_SRC_ALPHA);
        gl::Disable(gl::BLEND);
    }
    // The enchantment glint of a worn piece (HumanoidArmorLayer with an enchanted item: RenderTypes.ARMOR_CUTOUT_NO_CULL_GLINT): added to the lit colour
    // as (GlintAlpha * glint)^2 (entity.fsh), which the blend does with source colour times source colour, added to what is there. Not lit.
    const auto drawGlint = [&](const std::vector<Vertex>& list) {
        if (list.empty()) return;
        if (!glintTried_) {
            glintTried_ = true;
            if (resources_ != nullptr) {
                const auto bytes = resources_->readBytes(ResourceLocation("minecraft", "textures/misc/enchanted_glint_armor.png"));
                if (const auto image = bytes ? decodePng(*bytes) : std::nullopt) {
                    glintTexture_ = std::make_unique<Texture2D>(*image, FilterMode::Linear);
                    glintTexture_->bind(0);  // (the glint slides round: it has to repeat)
                    gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_WRAP_S, static_cast<gl::GLint>(gl::REPEAT));
                    gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_WRAP_T, static_cast<gl::GLint>(gl::REPEAT));
                }
            }
        }
        if (!glintTexture_) return;
        const std::vector<Vertex> glint = glintVertices(list, pose.glintSpeed);
        bindShader();
        gl::Uniform3f(uLight_, 1.0f, 1.0f, 1.0f);
        gl::Uniform1f(uHurt_, 0.0f);  // (the red of a hit is not on the glint)
        gl::Uniform3f(uTint_, pose.glintStrength, pose.glintStrength, pose.glintStrength);  // GlintAlpha
        glintTexture_->bind(0);
        gl::Enable(gl::BLEND);
        gl::BlendFuncSeparate(gl::SRC_COLOR, gl::ONE, gl::ZERO, gl::ONE);
        gl::BufferData(gl::ARRAY_BUFFER, static_cast<gl::GLsizeiptr>(glint.size() * sizeof(Vertex)), glint.data(), gl::STREAM_DRAW);
        gl::DrawArrays(gl::TRIANGLES, 0, static_cast<gl::GLsizei>(glint.size()));
        gl::BlendFuncSeparate(gl::SRC_ALPHA, gl::ONE_MINUS_SRC_ALPHA, gl::SRC_ALPHA, gl::ONE_MINUS_SRC_ALPHA);
        gl::Disable(gl::BLEND);
    };
    // The armor worn: each layer of the model in the posed body's pose, with its own picture (leather is brown unless dyed, with a plain overlay on top).
    for (std::size_t slot = 0; slot < 4; ++slot) {
        const std::string& item = pose.armor[slot];
        if (item.empty() || !haveArmorModel_[slot]) continue;
        const std::size_t cut = item.rfind('_');
        if (cut == std::string::npos) continue;
        std::string material = item.substr(0, cut);
        if (material == "golden") material = "gold";
        if (material == "turtle") material = "turtle_scute";
        const Texture2D* texture = armorTexture(slot == 2 ? "humanoid_leggings" : "humanoid", material);
        if (texture == nullptr) continue;
        EntityPart worn = slim && haveArmorSlim_[slot] ? armorModelsSlim_[slot] : armorModels_[slot];
        copyPose(worn, model);
        std::vector<Vertex> list;
        collect(worn, Xf{}, entity, pose.parts, list);
        const bool leather = material == "leather";
        // HumanoidArmorLayer: dyed leather takes its dye (DyedItemColor); undyed leather is 0xA06540.
        const std::uint32_t leatherColour = pose.armorTint[slot] >= 0 ? static_cast<std::uint32_t>(pose.armorTint[slot]) : 0xA06540u;
        draw(list, *texture, leather ? static_cast<float>((leatherColour >> 16) & 0xFFu) / 255.0f : 1.0f, leather ? static_cast<float>((leatherColour >> 8) & 0xFFu) / 255.0f : 1.0f,
             leather ? static_cast<float>(leatherColour & 0xFFu) / 255.0f : 1.0f);
        if (leather) {
            if (const Texture2D* overlay = armorTexture(slot == 2 ? "humanoid_leggings" : "humanoid", "leather_overlay")) draw(list, *overlay, 1.0f, 1.0f, 1.0f);
        }
        if (pose.armorGlint[slot]) drawGlint(list);
        // EquipmentLayerRenderer: a trimmed piece has its trim drawn over it, on the same model.
        const std::size_t slash = pose.armorTrim[slot].find('/');
        if (slash != std::string::npos) {
            if (const Texture2D* trim = trimTexture(slot == 2 ? "humanoid_leggings" : "humanoid", pose.armorTrim[slot].substr(0, slash), pose.armorTrim[slot].substr(slash + 1))) {
                draw(list, *trim, 1.0f, 1.0f, 1.0f);
            }
        }
    }
    // ArrowLayer (StuckInBodyLayer.submit, IN_CUBE): each arrow that stuck in the player sits on a random box of a random body part, at a random point
    // of that box, turned to the way it came in. The draws are the game's (a legacy random source, one per submit), seeded here with 0 rather than the
    // player's entity id, which Falcon does not keep; an invisible player shows none.
    if (pose.arrowCount > 0 && !pose.invisible && haveArrow_) {
        if (!arrowTried_) {
            arrowTried_ = true;
            if (resources_ != nullptr) {
                const auto bytes = resources_->readBytes(ResourceLocation("minecraft", "textures/entity/projectiles/arrow.png"));
                if (const auto image = bytes ? decodePng(*bytes) : std::nullopt) arrowTexture_ = std::make_unique<Texture2D>(*image, FilterMode::Nearest);
            }
        }
        if (arrowTexture_) {
            static const char* const kBodyParts[6] = {"head", "body", "left_arm", "right_arm", "left_leg", "right_leg"};  // PlayerModel.bodyParts
            worldgen::LegacyRandomSource random(0);
            for (int i = 0; i < pose.arrowCount; ++i) {
                Xf partXf;
                const EntityPart* bodyPart = findPartWorld(model, Xf{}, entity, kBodyParts[random.nextInt(6)], partXf);
                const std::vector<std::array<float, 6>> cubes = bodyPart != nullptr ? partCubes(*bodyPart) : std::vector<std::array<float, 6>>{};
                if (cubes.empty()) continue;
                const std::array<float, 6>& cube = cubes[static_cast<std::size_t>(random.nextInt(static_cast<std::int32_t>(cubes.size())))];
                const float midX = random.nextFloat(), midY = random.nextFloat(), midZ = random.nextFloat();
                // Mth.lerp of the box, in 1/16 of a block, then the part's own space.
                const V3 at = {(cube[0] + midX * (cube[3] - cube[0])) / 16.0, (cube[1] + midY * (cube[4] - cube[1])) / 16.0,
                               (cube[2] + midZ * (cube[5] - cube[2])) / 16.0};
                // submitStuckItem: the way it came in, from the point (the arrow's own direction, reversed), as a yaw (about Y, less 90 degrees) and a pitch.
                const double dx = -(static_cast<double>(midX) * 2.0 - 1.0), dy = -(static_cast<double>(midY) * 2.0 - 1.0), dz = -(static_cast<double>(midZ) * 2.0 - 1.0);
                const double yaw = std::atan2(dx, dz), pitch = std::atan2(dy, std::sqrt(dx * dx + dz * dz));
                const Xf placed = mul(partXf, mul(translation(at), mul(rotY(yaw - 1.5707963267948966), rotZ(pitch))));
                std::vector<Vertex> list;
                collect(arrowModel_, Xf{}, placed, pose.parts, list);
                draw(list, *arrowTexture_, 1.0f, 1.0f, 1.0f);
            }
        }
    }
    if (pose.autoSpin && haveSpin_) {  // SpinAttackEffectLayer: two boxes of the trident's picture, each turned about Y at its own pace (SpinAttackEffectModel.setupAnim)
        if (const Texture2D* spinTexture = riptideTexture()) {
            EntityPart spin = spinModel_;
            for (int i = 0; i < 2; ++i) {
                if (EntityPart* box = spin.find("box" + std::to_string(i))) {
                    box->rotation[1] = static_cast<float>(pose.ageTicks * -(45.0 + (i + 1) * 5.0) * static_cast<double>(kDegrees));
                }
            }
            std::vector<Vertex> list;
            collect(spin, Xf{}, entity, pose.parts, list);
            draw(list, *spinTexture, 1.0f, 1.0f, 1.0f);
        }
    }
    if (pose.cape != nullptr && pose.parts[0] && !pose.elytra && !pose.invisible && haveCape_) {  // CapeLayer (not for an invisible player): not drawn over elytra; a little out from the body under armor; posed by PlayerCapeModel.setupAnim
        EntityPart cloak = capeModel_;
        copyPose(cloak, model);
        if (EntityPart* cloakBody = cloak.find("body")) {
            if (EntityPart* cape = cloakBody->find("cape")) {
                // setupAnim: cape.rotateBy(identity.rotateY(-pi).rotateX((6 + lean / 2 + flap) deg).rotateZ(lean2 / 2 deg).rotateY((180 - lean2 / 2) deg)); the part's own turn is a half turn about Y
                const double toRad = static_cast<double>(kDegrees);
                const Xf q = mul(mul(mul(rotY(-static_cast<double>(kPi)), rotX((6.0 + static_cast<double>(pose.capeLean) / 2.0 + static_cast<double>(pose.capeFlap)) * toRad)),
                                     rotZ(static_cast<double>(pose.capeLean2) / 2.0 * toRad)),
                                 rotY((180.0 - static_cast<double>(pose.capeLean2) / 2.0) * toRad));
                const Xf total = mul(rotY(static_cast<double>(kPi)), q);  // (the part's turn, then the extra one)
                // the angles of Rz * Ry * Rx (ModelPart.rotateBy keeps the part's rotation as those)
                const double sy = -total.m[2][0];
                const float rx = static_cast<float>(std::atan2(total.m[2][1], total.m[2][2]));
                const float ry = static_cast<float>(std::asin(std::clamp(sy, -1.0, 1.0)));
                const float rz = static_cast<float>(std::atan2(total.m[1][0], total.m[0][0]));
                cape->rotation = {rx, ry, rz};
                std::vector<Vertex> list;
                const bool chestArmor = !pose.armor[1].empty();
                collect(cloak, Xf{}, chestArmor ? mul(entity, translation({0.0, -0.053125, 0.06875})) : entity, pose.parts, list);
                draw(list, *pose.cape, 1.0f, 1.0f, 1.0f);
            }
        }
    }
    if (pose.elytra && haveElytra_) {  // WingsLayer: the wings, two sixteenths behind the body, held as ElytraAnimationState says (lifted three when crouching)
        if (const Texture2D* wingTexture = pose.cape != nullptr && pose.parts[0] ? pose.cape : elytraTexture()) {  // (a cape's picture is also what the wings of its owner show)
            EntityPart wings = elytraModel_;
            EntityPart* leftWing = wings.find("left_wing");
            EntityPart* rightWing = wings.find("right_wing");
            if (leftWing != nullptr && rightWing != nullptr) {
                const float lift = pose.crouching ? 3.0f : 0.0f;
                leftWing->offset = {5.0f, lift, 0.0f};
                leftWing->rotation = {pose.elytraX, pose.elytraY, pose.elytraZ};
                rightWing->offset = {-5.0f, lift, 0.0f};
                rightWing->rotation = {pose.elytraX, -pose.elytraY, -pose.elytraZ};
                std::vector<Vertex> list;
                collect(wings, Xf{}, mul(entity, translation({0.0, 0.0, 0.125})), pose.parts, list);
                draw(list, *wingTexture, 1.0f, 1.0f, 1.0f);
            }
        }
    }
    gl::BindVertexArray(0);
}

}  // namespace falcon
