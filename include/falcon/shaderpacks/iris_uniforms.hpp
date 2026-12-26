#pragma once

#include "falcon/shaderpacks/iris_programs.hpp"

#include <array>
#include <string>
#include <utility>
#include <vector>

namespace falcon {

struct IrisFrame;

// One evaluated line of a pack's shaders.properties: either a value a program reads as a uniform
// (`uniform.float.name=expression`), or a helper for those (`variable.float.name=expression`),
// which is kept for the lines below it and never handed to a program.
struct IrisComputedValue {
    enum class Type { Float, Int, Bool, Vec2, Vec3, Vec4 };

    std::string name;
    bool variable = false;  // (`variable.`: kept for the lines below it, never given to a program)
    Type type = Type::Float;
    std::string expression;
};

// The `uniform.` and `variable.` lines of shaders.properties, in the order the pack writes them
// (a later line may use an earlier one), with the #if blocks that hold them chosen for this game.
[[nodiscard]] std::vector<IrisComputedValue> readIrisComputedValues(const ShaderPacks& packs, const ShaderPackInfo& pack);

// One value per entry, in order: what each is for the frame being drawn. A line that cannot be
// worked out is 0.
[[nodiscard]] std::vector<double> evaluateIrisValues(const std::vector<IrisComputedValue>& values, const IrisFrame& frame);

// The same with every component of the vector values (a scalar is in all four).
[[nodiscard]] std::vector<std::array<double, 4>> evaluateIrisVectors(const std::vector<IrisComputedValue>& values, const IrisFrame& frame);

// A single expression of the pack's own little language, with the frame's variables in `variables`
// (see IrisFrame) and any earlier value the pack defined. Testable on its own.
[[nodiscard]] double evaluateIrisExpression(const std::string& expression, const std::vector<std::pair<std::string, double>>& variables);

}  // namespace falcon