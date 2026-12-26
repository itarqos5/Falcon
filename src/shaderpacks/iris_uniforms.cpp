#include "falcon/shaderpacks/iris_uniforms.hpp"

#include "falcon/gfx/iris_pipeline.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <map>
#include <vector>

namespace falcon {
namespace {

constexpr double kPi = 3.14159265358979323846;

bool identStart(char c) { return std::isalpha(static_cast<unsigned char>(c)) != 0 || c == '_'; }
bool identChar(char c) { return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_' || c == '.'; }

// A name Falcon has no value for: a block or biome id the pack compares against (BIOME_DESERT), or
// an option of the pack. It is given a value no real id has, so `in(biome, BIOME_DESERT)` is false
// for a missing id instead of true (`biome` is 0 here: Falcon's levels are one biome-less world).
double constantOf(const std::string& name) {
    unsigned int hash = 2166136261u;
    for (const char c : name) {
        hash ^= static_cast<unsigned char>(c);
        hash *= 16777619u;
    }
    return -static_cast<double>(hash % 100000u) - 1.0;
}

struct Value {
    std::array<double, 4> v{};
    int size = 1;
    Value() = default;
    Value(double x) : v{x, x, x, x} {}  // NOLINT: a number is a value
    [[nodiscard]] double x() const { return v[0]; }
};

struct Variables {
    std::map<std::string, double> named;

    // "name" as it stands: a number, or the vector stored as name.x, name.y, ...
    [[nodiscard]] Value whole(const std::string& name) const {
        if (!named.contains(name) && named.contains(name + ".x")) {
            Value out;
            out.size = 0;
            static constexpr const char* kPart[] = {".x", ".y", ".z", ".w"};
            for (std::size_t i = 0; i < 4; ++i) {
                const auto it = named.find(name + kPart[i]);
                if (it == named.end()) break;
                out.v[i] = it->second;
                out.size = static_cast<int>(i) + 1;
            }
            return out;
        }
        return Value(get(name));
    }

    [[nodiscard]] bool has(const std::string& name) const { return named.contains(name); }

    void put(const std::string& name, const std::array<double, 4>& value, int size) {
        static constexpr const char* kPart[] = {".x", ".y", ".z", ".w"};
        if (size > 1) {
            for (int i = 0; i < size; ++i) named[name + kPart[i]] = value[static_cast<std::size_t>(i)];
        } else {
            named[name] = value[0];
        }
    }

    [[nodiscard]] double get(const std::string& name) const {
        const auto it = named.find(name);
        if (it != named.end()) return it->second;
        if (name == "true") return 1.0;
        if (name == "false") return 0.0;
        if (name == "PI" || name == "pi") return kPi;
        if (name == "TAU") return kPi * 2.0;
        return identStart(name[0]) && std::isupper(static_cast<unsigned char>(name[0])) != 0 ? constantOf(name) : 0.0;
    }
};

template <typename Op>
Value each(const Value& a, const Value& b, Op op) {
    Value out;
    out.size = std::max(a.size, b.size);
    for (std::size_t i = 0; i < 4; ++i) out.v[i] = op(a.v[i], b.v[i]);
    return out;
}

struct Parser {
    const std::string& text;
    const Variables& variables;
    std::size_t pos = 0;

    void skip() {
        while (pos < text.size() && std::isspace(static_cast<unsigned char>(text[pos])) != 0) ++pos;
    }

    bool accept(char c) {
        skip();
        if (pos < text.size() && text[pos] == c) {
            ++pos;
            return true;
        }
        return false;
    }

    bool acceptText(const char* word) {
        skip();
        const std::size_t length = std::char_traits<char>::length(word);
        if (text.compare(pos, length, word) != 0) return false;
        // (not the beginning of a longer name: `or` of `order`)
        const std::size_t after = pos + length;
        if (after < text.size() && identChar(text[after])) return false;
        pos = after;
        return true;
    }

    Value expression();
    Value comparison();
    Value additive();
    Value multiplicative();
    Value unary();
    Value primary();
};

Value callFunction(const std::string& name, const std::vector<Value>& args);

Value Parser::expression() {
    const Value value = comparison();
    if (accept('?')) {  // (cond ? a : b, which packs write as if(cond, a, b))
        const Value whenTrue = expression();
        accept(':');
        const Value whenFalse = expression();
        return value.x() != 0.0 ? whenTrue : whenFalse;
    }
    return value;
}

Value Parser::comparison() {
    Value left = additive();
    while (true) {
        skip();
        if (acceptText("<=")) {
            left = Value(left.x() <= additive().x() ? 1.0 : 0.0);
        } else if (acceptText(">=")) {
            left = Value(left.x() >= additive().x() ? 1.0 : 0.0);
        } else if (acceptText("==")) {
            left = Value(left.x() == additive().x() ? 1.0 : 0.0);
        } else if (acceptText("!=")) {
            left = Value(left.x() != additive().x() ? 1.0 : 0.0);
        } else if (accept('<')) {
            left = Value(left.x() < additive().x() ? 1.0 : 0.0);
        } else if (accept('>')) {
            left = Value(left.x() > additive().x() ? 1.0 : 0.0);
        } else if (acceptText("&&") || acceptText("and")) {
            const double right = comparison().x();
            left = Value(left.x() != 0.0 && right != 0.0 ? 1.0 : 0.0);
        } else if (acceptText("||") || acceptText("or")) {
            const double right = comparison().x();
            left = Value(left.x() != 0.0 || right != 0.0 ? 1.0 : 0.0);
        } else {
            return left;
        }
    }
}

Value Parser::additive() {
    Value left = multiplicative();
    while (true) {
        skip();
        if (accept('+')) {
            left = each(left, multiplicative(), [](double a, double b) { return a + b; });
        } else if (accept('-')) {
            left = each(left, multiplicative(), [](double a, double b) { return a - b; });
        } else {
            return left;
        }
    }
}

Value Parser::multiplicative() {
    Value left = unary();
    while (true) {
        skip();
        if (accept('*')) {
            left = each(left, unary(), [](double a, double b) { return a * b; });
        } else if (accept('/')) {
            left = each(left, unary(), [](double a, double b) { return b == 0.0 ? 0.0 : a / b; });
        } else if (accept('%')) {
            left = each(left, unary(), [](double a, double b) { return b == 0.0 ? 0.0 : std::fmod(a, b); });
        } else {
            return left;
        }
    }
}

Value Parser::unary() {
    skip();
    if (accept('-')) return each(Value(0.0), unary(), [](double a, double b) { return a - b; });
    if (accept('+')) return unary();
    if (accept('!')) return Value(unary().x() == 0.0 ? 1.0 : 0.0);
    return primary();
}

Value Parser::primary() {
    skip();
    if (pos >= text.size()) return 0.0;
    const char c = text[pos];
    if (c == '(') {
        ++pos;
        const Value value = expression();
        accept(')');
        return value;
    }
    if (std::isdigit(static_cast<unsigned char>(c)) != 0 || (c == '.' && pos + 1 < text.size())) {
        char* end = nullptr;
        const double value = std::strtod(text.c_str() + pos, &end);
        if (end == nullptr || end == text.c_str() + pos) {
            ++pos;
            return 0.0;
        }
        pos = static_cast<std::size_t>(end - text.c_str());
        return value;
    }
    if (identStart(c)) {
        std::size_t end = pos;
        while (end < text.size() && identChar(text[end])) ++end;
        const std::string name = text.substr(pos, end - pos);
        pos = end;
        if (accept('(')) {
            std::vector<Value> args;
            if (!accept(')')) {
                do {
                    args.push_back(expression());
                } while (accept(','));
                accept(')');
            }
            return callFunction(name, args);
        }
        return variables.whole(name);
    }
    ++pos;
    return 0.0;
}

double callScalar(const std::string& name, const std::vector<double>& args) {
    const auto arg = [&args](std::size_t index) { return index < args.size() ? args[index] : 0.0; };
    if (name == "in") {
        for (std::size_t i = 1; i < args.size(); ++i) {
            if (args[i] == arg(0)) return 1.0;
        }
        return 0.0;
    }
    if (name == "clamp") return std::clamp(arg(0), arg(1), std::max(arg(1), arg(2)));
    if (name == "min") {
        double out = arg(0);
        for (const double a : args) out = std::min(out, a);
        return out;
    }
    if (name == "max") {
        double out = arg(0);
        for (const double a : args) out = std::max(out, a);
        return out;
    }
    if (name == "abs") return std::fabs(arg(0));
    if (name == "sign" || name == "signum") return arg(0) > 0.0 ? 1.0 : (arg(0) < 0.0 ? -1.0 : 0.0);
    if (name == "floor") return std::floor(arg(0));
    if (name == "ceil") return std::ceil(arg(0));
    if (name == "round") return std::round(arg(0));
    if (name == "fract" || name == "frac") return arg(0) - std::floor(arg(0));
    if (name == "mod" || name == "fmod") return arg(1) == 0.0 ? 0.0 : std::fmod(arg(0), arg(1));
    if (name == "sin") return std::sin(arg(0));
    if (name == "cos") return std::cos(arg(0));
    if (name == "tan") return std::tan(arg(0));
    if (name == "asin") return std::asin(std::clamp(arg(0), -1.0, 1.0));
    if (name == "acos") return std::acos(std::clamp(arg(0), -1.0, 1.0));
    if (name == "atan") return args.size() > 1 ? std::atan2(arg(0), arg(1)) : std::atan(arg(0));
    if (name == "atan2") return std::atan2(arg(0), arg(1));
    if (name == "sqrt") return arg(0) <= 0.0 ? 0.0 : std::sqrt(arg(0));
    if (name == "pow") return std::pow(arg(0), arg(1));
    if (name == "exp") return std::exp(arg(0));
    if (name == "exp2") return std::exp2(arg(0));
    if (name == "log") return arg(0) <= 0.0 ? 0.0 : std::log(arg(0));
    if (name == "log2") return arg(0) <= 0.0 ? 0.0 : std::log2(arg(0));
    if (name == "radians") return arg(0) * kPi / 180.0;
    if (name == "degrees") return arg(0) * 180.0 / kPi;
    if (name == "step") return arg(0) <= arg(1) ? 1.0 : 0.0;
    if (name == "smoothstep") {
        if (arg(0) == arg(1)) return arg(2) >= arg(1) ? 1.0 : 0.0;
        const double t = std::clamp((arg(2) - arg(0)) / (arg(1) - arg(0)), 0.0, 1.0);
        return t * t * (3.0 - 2.0 * t);
    }
    if (name == "mix") return arg(0) + (arg(1) - arg(0)) * arg(2);
    if (name == "equals") return arg(0) == arg(1) ? 1.0 : 0.0;
    if (name == "not") return arg(0) == 0.0 ? 1.0 : 0.0;
    if (name == "and") return arg(0) != 0.0 && arg(1) != 0.0 ? 1.0 : 0.0;
    if (name == "or") return arg(0) != 0.0 || arg(1) != 0.0 ? 1.0 : 0.0;
    if (name == "xor") return (arg(0) != 0.0) != (arg(1) != 0.0) ? 1.0 : 0.0;
    if (name == "between") return arg(0) >= arg(1) && arg(0) <= arg(2) ? 1.0 : 0.0;
    if (name == "random") return 0.5;
    return 0.0;  // (a function this build does not know: 0 rather than a broken frame)
}

Value callFunction(const std::string& name, const std::vector<Value>& args) {
    if (name == "vec2" || name == "vec3" || name == "vec4") {
        Value out(args.empty() ? 0.0 : args[0].x());
        out.size = name[3] - '0';
        std::size_t at = 0;
        for (std::size_t i = 0; args.size() > 1 && i < args.size(); ++i) {
            for (int c = 0; c < args[i].size && at < 4; ++c) out.v[at++] = args[i].v[static_cast<std::size_t>(c)];
        }
        if (args.size() == 1 && args[0].size > 1) out.v = args[0].v;
        return out;
    }
    if (name == "if" || name == "ifb") {  // (if(c1, v1, c2, v2, ..., else))
        std::size_t i = 0;
        for (; i + 1 < args.size(); i += 2) {
            if (args[i].x() != 0.0) return args[i + 1];
        }
        return i < args.size() ? args[i] : Value(0.0);
    }
    // smooth([id,] value, [fadeUp, [fadeDown]]): without the frames before this one, the value it is heading for is the value it has.
    if (name == "smooth") return args.empty() ? Value(0.0) : args[args.size() >= 4 ? 1 : 0];
    Value out;
    for (const Value& a : args) out.size = std::max(out.size, a.size);
    if (name == "in") out.size = 1;
    std::vector<double> scalars(args.size());
    for (std::size_t c = 0; c < 4; ++c) {
        for (std::size_t i = 0; i < args.size(); ++i) scalars[i] = args[i].v[c];
        out.v[c] = callScalar(name, scalars);
    }
    return out;
}

std::string trim(std::string text) {
    const std::size_t first = text.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) return {};
    const std::size_t last = text.find_last_not_of(" \t\r\n");
    return text.substr(first, last - first + 1);
}

// The variables the pack's expressions are given before the pack's own: the game's version, Iris,
// and the dimension. (What IrisFrame carries is added by evaluateIrisValues.)
Variables baseVariables() {
    Variables variables;
    variables.named["MC_VERSION"] = 260300;  // (Minecraft 26.3)
    variables.named["MC_GL_VERSION"] = 330;
    variables.named["MC_GLSL_VERSION"] = 330;
    variables.named["IS_IRIS"] = 1;
    variables.named["IRIS_VERSION"] = 11105;
    variables.named["OVERWORLD"] = 1;
    return variables;
}

}  // namespace

double evaluateIrisExpression(const std::string& expression, const std::vector<std::pair<std::string, double>>& variables) {
    Variables named = baseVariables();
    for (const auto& [name, value] : variables) named.named[name] = value;
    Parser parser{expression, named};
    return parser.expression().x();
}

std::vector<double> evaluateIrisValues(const std::vector<IrisComputedValue>& values, const IrisFrame& frame) {
    std::vector<double> out;
    for (const std::array<double, 4>& value : evaluateIrisVectors(values, frame)) out.push_back(value[0]);
    return out;
}

std::vector<std::array<double, 4>> evaluateIrisVectors(const std::vector<IrisComputedValue>& values, const IrisFrame& frame) {
    Variables variables = baseVariables();
    const auto set = [&variables](const char* name, double value) { variables.named[name] = value; };
    set("worldTime", frame.worldTime);
    set("worldDay", frame.worldDay);
    // (the 0..1 day Iris gives the shaders: what sunAngle is in the programs themselves)
    set("sunAngle", frame.sunAngle / 6.2831853f);
    // (the light that casts the shadows keeps going through the night: OptiFine's shadowAngle)
    set("shadowAngle", frame.sunAngle / 6.2831853f);
    set("frameCounter", frame.frameCounter);
    set("frameTime", frame.frameTime);
    set("frameTimeCounter", frame.time);
    set("rainStrength", frame.rainStrength);
    set("wetness", frame.wetness);
    set("thunderStrength", 0.0);
    set("blindness", 0.0);
    set("nightVision", 0.0);
    set("screenBrightness", 1.0);
    set("darknessFactor", 0.0);
    set("darknessLightFactor", 0.0);
    set("centerDepthSmooth", 1.0);
    set("isEyeInWater", frame.eyeInWater ? 1.0 : 0.0);
    set("moonPhase", 0.0);
    set("near", frame.nearPlane);
    set("far", frame.farPlane);
    set("aspectRatio", frame.viewHeight > 0.0f ? frame.viewWidth / frame.viewHeight : 1.0);
    set("cameraPosition.x", frame.camera[0]);
    set("cameraPosition.y", frame.camera[1]);
    set("cameraPosition.z", frame.camera[2]);
    set("eyeBrightness.x", frame.eyeBlockLight * 16.0);
    set("eyeBrightness.y", frame.eyeSkyLight * 16.0);
    set("eyeBrightnessSmooth.x", frame.eyeBlockLight * 16.0);
    set("eyeBrightnessSmooth.y", frame.eyeSkyLight * 16.0);
    set("heldBlockLightValue", 0.0);
    for (const IrisStateValue& state : irisStateValues(frame, frame.camera)) {
        if (state.size == 1) set(state.name, state.value[0]);
        else variables.put(state.name, {state.value[0], state.value[1], state.value[2], 0.0}, 3);
    }
    set("biome", 0.0);  // (Falcon's levels are not divided into biomes the game publishes ids for)
    set("viewWidth", frame.viewWidth);
    set("viewHeight", frame.viewHeight);
    // The vectors and the camera's matrix, as the programs have them.
    const float* m = frame.view.m.data();
    const double cosine = 100.0 * std::cos(frame.sunAngle), sine = 100.0 * std::sin(frame.sunAngle);
    const auto vector = [&variables](const char* name, double x, double y, double z) { variables.put(name, {x, y, z, 0.0}, 3); };
    const std::array<double, 3> sun = {m[0] * cosine + m[4] * sine, m[1] * cosine + m[5] * sine, m[2] * cosine + m[6] * sine};
    const double side = sine >= 0.0 ? 1.0 : -1.0;
    vector("sunPosition", sun[0], sun[1], sun[2]);
    vector("moonPosition", -sun[0], -sun[1], -sun[2]);
    vector("shadowLightPosition", side * sun[0], side * sun[1], side * sun[2]);
    vector("upPosition", 100.0 * m[4], 100.0 * m[5], 100.0 * m[6]);
    vector("fogColor", frame.fogColor[0], frame.fogColor[1], frame.fogColor[2]);
    vector("skyColor", frame.skyColor[0], frame.skyColor[1], frame.skyColor[2]);
    for (int column = 0; column < 4; ++column) {
        for (int row = 0; row < 4; ++row) {
            const std::string at = "." + std::to_string(column) + "." + std::to_string(row);
            variables.named["gbufferModelView" + at] = m[column * 4 + row];
            // (the view matrix is a turn and a shift: the inverse of the turn is its transpose)
            variables.named["gbufferModelViewInverse" + at] = column < 3 && row < 3 ? m[row * 4 + column] : (column == row ? 1.0 : 0.0);
            variables.named["gbufferProjection" + at] = frame.projection.m[static_cast<std::size_t>(column * 4 + row)];
        }
    }
    set("renderStage", 0.0);

    std::vector<std::array<double, 4>> out(values.size());
    // (twice: a pack may use a value in a line above the one that defines it)
    for (int pass = 0; pass < 2; ++pass) {
        for (std::size_t i = 0; i < values.size(); ++i) {
            Parser parser{values[i].expression, variables};
            const Value value = parser.expression();
            out[i] = value.v;
            const IrisComputedValue::Type type = values[i].type;
            const int size = type == IrisComputedValue::Type::Vec2 ? 2 : type == IrisComputedValue::Type::Vec3 ? 3 : type == IrisComputedValue::Type::Vec4 ? 4 : 1;
            if (!values[i].name.empty()) variables.put(values[i].name, value.v, size);
        }
    }
    return out;
}

std::vector<IrisComputedValue> readIrisComputedValues(const ShaderPacks& packs, const ShaderPackInfo& pack) {
    std::vector<IrisComputedValue> out;
    const auto file = packs.readShaderFile(pack, "shaders/shaders.properties");
    if (!file) return out;

    // The file's lines, with a trailing \ joining one to the next (BSL writes its biome values so).
    std::vector<std::string> lines;
    {
        std::string joined;
        std::size_t pos = 0;
        while (pos <= file->size()) {
            const std::size_t newline = file->find('\n', pos);
            std::string line = file->substr(pos, newline == std::string::npos ? std::string::npos : newline - pos);
            pos = newline == std::string::npos ? file->size() + 1 : newline + 1;
            std::string trimmed = trim(line);
            if (!trimmed.empty() && trimmed.back() == '\\') {
                joined += trimmed.substr(0, trimmed.size() - 1);
                continue;
            }
            lines.push_back(joined + line);
            joined.clear();
        }
        if (!joined.empty()) lines.push_back(joined);
    }

    Variables variables = baseVariables();
    struct Block {
        bool parent = true;
        bool taken = false;
        bool active = true;
    };
    std::vector<Block> blocks;

    for (const std::string& raw : lines) {
        const std::string line = trim(raw);
        const bool active = blocks.empty() || blocks.back().active;
        if (line.rfind("#if", 0) == 0) {
            const bool isIfdef = line.rfind("#ifdef", 0) == 0;
            const bool isIfndef = line.rfind("#ifndef", 0) == 0;
            const std::string rest = trim(line.substr(isIfdef ? 6 : isIfndef ? 7 : 3));
            bool condition = false;
            if (isIfdef || isIfndef) {
                condition = variables.named.find(rest) != variables.named.end();
                if (isIfndef) condition = !condition;
            } else if (!rest.empty()) {
                Parser parser{rest, variables};
                condition = parser.expression().x() != 0.0;
            }
            blocks.push_back(Block{active, condition, active && condition});
            continue;
        }
        if (line.rfind("#else", 0) == 0) {
            if (!blocks.empty()) {
                Block& block = blocks.back();
                block.active = block.parent && !block.taken;
                block.taken = true;
            }
            continue;
        }
        if (line.rfind("#endif", 0) == 0) {
            if (!blocks.empty()) blocks.pop_back();
            continue;
        }
        if (!active) continue;
        if (line.rfind("#define", 0) == 0) {
            const std::string rest = trim(line.substr(7));
            const std::size_t space = rest.find_first_of(" \t");
            if (space == std::string::npos) {
                variables.named[rest] = 1.0;
            } else {
                Parser parser{trim(rest.substr(space)), variables};
                variables.named[rest.substr(0, space)] = parser.expression().x();
            }
            continue;
        }
        if (line.empty() || line[0] == '#') continue;

        const bool isUniform = line.rfind("uniform.", 0) == 0;
        const bool isVariable = line.rfind("variable.", 0) == 0;
        if (!isUniform && !isVariable) continue;
        const std::size_t afterPrefix = isUniform ? 8 : 9;  // (just past "uniform." / "variable.")
        const std::size_t dot = line.find('.', afterPrefix);
        const std::size_t equals = line.find('=');
        if (dot == std::string::npos || equals == std::string::npos || dot > equals) continue;
        const std::string type = trim(line.substr(afterPrefix, dot - afterPrefix));
        const std::string name = trim(line.substr(dot + 1, equals - dot - 1));
        const std::string expression = trim(line.substr(equals + 1));
        if (name.empty() || expression.empty()) continue;
        IrisComputedValue::Type kind = IrisComputedValue::Type::Float;
        if (type == "float") kind = IrisComputedValue::Type::Float;
        else if (type == "int") kind = IrisComputedValue::Type::Int;
        else if (type == "bool") kind = IrisComputedValue::Type::Bool;
        else if (type == "vec2") kind = IrisComputedValue::Type::Vec2;
        else if (type == "vec3") kind = IrisComputedValue::Type::Vec3;
        else if (type == "vec4") kind = IrisComputedValue::Type::Vec4;
        else continue;
        out.push_back(IrisComputedValue{name, isVariable, kind, expression});
    }
    return out;
}

}  // namespace falcon