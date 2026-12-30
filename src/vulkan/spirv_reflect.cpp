#include "spirv_reflect.hpp"

#include <algorithm>
#include <functional>
#include <map>

namespace falcon::vulkan {

namespace {

constexpr std::uint32_t kMagic = 0x07230203u;

enum Op : std::uint32_t {
    OpName = 5,
    OpMemberName = 6,
    OpTypeBool = 20,
    OpTypeInt = 21,
    OpTypeFloat = 22,
    OpTypeVector = 23,
    OpTypeMatrix = 24,
    OpTypeImage = 25,
    OpTypeSampledImage = 27,
    OpTypeArray = 28,
    OpTypeStruct = 30,
    OpTypePointer = 32,
    OpConstant = 43,
    OpVariable = 59,
    OpDecorate = 71,
    OpMemberDecorate = 72,
};
enum Decoration : std::uint32_t {
    DecArrayStride = 6,
    DecMatrixStride = 7,
    DecBuiltIn = 11,
    DecLocation = 30,
    DecBinding = 33,
    DecDescriptorSet = 34,
    DecOffset = 35,
};
enum StorageClass : std::uint32_t { ScUniformConstant = 0, ScInput = 1, ScUniform = 2, ScOutput = 3 };

struct Type {
    std::uint32_t op = 0;
    std::uint32_t a = 0;  // scalar: width; vector: component type; matrix: column type; pointer: pointee; sampled image: image; array: element; struct: -
    std::uint32_t b = 0;  // vector/matrix: count; image: dim; pointer: storage class; array: length constant id
    std::uint32_t c = 0;  // image: arrayed
    std::uint32_t d = 0;  // image: depth (1 for a shadow sampler)
    std::vector<std::uint32_t> members;  // struct
};

std::string readString(const std::uint32_t* words, std::size_t count) {
    std::string out;
    for (std::size_t i = 0; i < count; ++i) {
        for (int byte = 0; byte < 4; ++byte) {
            const char ch = static_cast<char>((words[i] >> (8 * byte)) & 0xFF);
            if (ch == '\0') return out;
            out.push_back(ch);
        }
    }
    return out;
}

}  // namespace

bool reflectSpirv(const std::uint32_t* words, std::size_t count, SpirvInfo& out, std::string& error) {
    if (count < 5 || words[0] != kMagic) {
        error = "not a SPIR-V module";
        return false;
    }
    out = SpirvInfo{};
    std::map<std::uint32_t, std::string> names;
    std::map<std::pair<std::uint32_t, std::uint32_t>, std::string> memberNames;
    std::map<std::uint32_t, std::uint32_t> locations, bindings, sets;
    std::map<std::pair<std::uint32_t, std::uint32_t>, std::uint32_t> memberOffsets, memberStrides;
    std::map<std::uint32_t, std::uint32_t> arrayStrides;
    std::map<std::uint32_t, bool> builtIns;
    std::map<std::uint32_t, std::uint64_t> constants;
    std::map<std::uint32_t, Type> types;
    struct Variable {
        std::uint32_t id, type, storage;
    };
    std::vector<Variable> variables;

    for (std::size_t at = 5; at < count;) {
        const std::uint32_t head = words[at];
        const std::uint32_t op = head & 0xFFFFu;
        const std::size_t length = head >> 16;
        if (length == 0 || at + length > count) {
            error = "a broken SPIR-V instruction";
            return false;
        }
        const std::uint32_t* w = words + at;
        switch (op) {
            case OpName: names[w[1]] = readString(w + 2, length - 2); break;
            case OpMemberName: memberNames[{w[1], w[2]}] = readString(w + 3, length - 3); break;
            case OpDecorate:
                if (w[2] == DecLocation) locations[w[1]] = w[3];
                else if (w[2] == DecBinding) bindings[w[1]] = w[3];
                else if (w[2] == DecDescriptorSet) sets[w[1]] = w[3];
                else if (w[2] == DecArrayStride) arrayStrides[w[1]] = w[3];
                else if (w[2] == DecBuiltIn) builtIns[w[1]] = true;
                break;
            case OpMemberDecorate:
                if (w[3] == DecOffset) memberOffsets[{w[1], w[2]}] = w[4];
                else if (w[3] == DecMatrixStride) memberStrides[{w[1], w[2]}] = w[4];
                break;
            case OpTypeBool: {
                Type t;
                t.op = op;
                t.a = 4;
                types[w[1]] = std::move(t);
                break;
            }
            case OpTypeInt:
            case OpTypeFloat: {
                Type t;
                t.op = op;
                t.a = w[2] / 8;
                types[w[1]] = std::move(t);
                break;
            }
            case OpTypeVector: {
                Type t;
                t.op = op;
                t.a = w[2];
                t.b = w[3];
                types[w[1]] = std::move(t);
                break;
            }
            case OpTypeMatrix: {
                Type t;
                t.op = op;
                t.a = w[2];
                t.b = w[3];
                types[w[1]] = std::move(t);
                break;
            }
            case OpTypeImage: {
                Type t;
                t.op = op;
                t.a = w[2];  // sampled type
                t.b = w[3];  // dim
                t.d = w[4];  // depth
                t.c = w[5];  // arrayed
                types[w[1]] = std::move(t);
                break;
            }
            case OpTypeSampledImage: {
                Type t;
                t.op = op;
                t.a = w[2];
                types[w[1]] = std::move(t);
                break;
            }
            case OpTypeArray: {
                Type t;
                t.op = op;
                t.a = w[2];  // element
                t.b = w[3];  // length constant id
                types[w[1]] = std::move(t);
                break;
            }
            case OpTypeStruct: {
                Type t;
                t.op = op;
                for (std::size_t i = 2; i < length; ++i) t.members.push_back(w[i]);
                types[w[1]] = std::move(t);
                break;
            }
            case OpTypePointer: {
                Type t;
                t.op = op;
                t.a = w[3];  // pointee
                t.b = w[2];  // storage class
                types[w[1]] = std::move(t);
                break;
            }
            case OpConstant:
                if (length >= 4) {
                    std::uint64_t value = w[3];
                    if (length >= 5) value |= static_cast<std::uint64_t>(w[4]) << 32;
                    constants[w[2]] = value;
                }
                break;
            case OpVariable: variables.push_back({w[2], w[1], w[3]}); break;
            default: break;
        }
        at += length;
    }

    const auto constantOf = [&](std::uint32_t id) -> std::uint32_t {
        const auto it = constants.find(id);
        return it != constants.end() ? static_cast<std::uint32_t>(it->second) : 0;
    };

    // Size of a type in the block. A matrix is as tall as its column stride times its column count, an array as wide as its stride times its length, and a struct as wide as the
    // last of its members (offsets are part of the struct type, not passed in).
    std::function<std::uint32_t(std::uint32_t, std::uint32_t, bool&)> sizeOf = [&](std::uint32_t typeId, std::uint32_t stride, bool& ok) -> std::uint32_t {
        const auto it = types.find(typeId);
        if (it == types.end()) {
            ok = false;
            return 0;
        }
        const Type& t = it->second;
        if (t.op == OpTypeFloat || t.op == OpTypeInt || t.op == OpTypeBool) return t.a;
        if (t.op == OpTypeVector) {
            const auto scalar = types.find(t.a);
            if (scalar == types.end()) {
                ok = false;
                return 0;
            }
            return scalar->second.a * t.b;
        }
        if (t.op == OpTypeMatrix) return stride * t.b;
        if (t.op == OpTypeArray) {
            std::uint32_t elemStride = 0;
            if (const auto s = arrayStrides.find(typeId); s != arrayStrides.end()) elemStride = s->second;
            bool elemOk = true;
            const std::uint32_t elemSize = sizeOf(t.a, 0, elemOk);
            if (!elemOk || (elemStride == 0 && elemSize == 0)) {
                ok = false;
                return 0;
            }
            return (elemStride != 0 ? elemStride : elemSize) * constantOf(t.b);
        }
        if (t.op == OpTypeStruct) {
            std::uint32_t end = 0;
            for (std::size_t m = 0; m < t.members.size(); ++m) {
                const auto offset = memberOffsets.find({typeId, static_cast<std::uint32_t>(m)});
                const std::uint32_t childOffset = offset != memberOffsets.end() ? offset->second : 0;
                bool childOk = true;
                const std::uint32_t childSize = sizeOf(t.members[m], memberStrides[{typeId, static_cast<std::uint32_t>(m)}], childOk);
                if (!childOk) {
                    ok = false;
                    return 0;
                }
                end = std::max(end, childOffset + childSize);
            }
            return end;
        }
        ok = false;
        return 0;
    };

    for (const Variable& v : variables) {
        const auto pointer = types.find(v.type);
        if (pointer == types.end() || pointer->second.op != OpTypePointer) continue;
        const std::uint32_t pointee = pointer->second.a;
        const auto pointeeType = types.find(pointee);
        if (pointeeType == types.end()) continue;
        if (v.storage == ScUniform && sets[v.id] == 0 && bindings[v.id] == 0 && pointeeType->second.op == OpTypeStruct) {
            // Nested structs are flattened to the names the shader source uses ("irisFog.start"): the pack's passes look uniforms up by their GLSL name.
            std::function<bool(std::uint32_t, const std::string&, std::uint32_t)> flatten = [&](std::uint32_t structId, const std::string& prefix, std::uint32_t base) -> bool {
                const auto sit = types.find(structId);
                if (sit == types.end() || sit->second.op != OpTypeStruct) return false;
                const Type& st = sit->second;
                for (std::size_t m = 0; m < st.members.size(); ++m) {
                    const std::uint32_t memberIndex = static_cast<std::uint32_t>(m);
                    const auto name = memberNames.find({structId, memberIndex});
                    std::string field = name != memberNames.end() ? name->second : std::string();
                    const std::string full = prefix.empty() ? field : prefix + "." + field;
                    const auto offsetIt = memberOffsets.find({structId, memberIndex});
                    const std::uint32_t offset = offsetIt != memberOffsets.end() ? offsetIt->second : 0;
                    const std::uint32_t typeId = st.members[m];
                    const auto child = types.find(typeId);
                    if (child == types.end()) {
                        error = "the uniform block member '" + full + "' has a type this reader does not know";
                        return false;
                    }
                    if (child->second.op == OpTypeStruct) {
                        if (!flatten(typeId, full, base + offset)) return false;
                        continue;
                    }
                    bool ok = true;
                    const std::uint32_t size = sizeOf(typeId, memberStrides[{structId, memberIndex}], ok);
                    if (!ok) {
                        error = "the uniform block member '" + full + "' has a type this reader does not know";
                        return false;
                    }
                    SpirvInfo::Member member;
                    member.name = full;
                    member.offset = base + offset;
                    member.size = size;
                    out.blockSize = std::max(out.blockSize, member.offset + member.size);
                    out.block.push_back(std::move(member));
                }
                return true;
            };
            if (!flatten(pointee, std::string(), 0)) return false;
        } else if (v.storage == ScUniformConstant) {
            std::uint32_t sampledOrImage = pointee;
            const auto foundType = types.find(sampledOrImage);
            if (foundType != types.end() && foundType->second.op == OpTypeSampledImage) {
                sampledOrImage = foundType->second.a;
            } else if (foundType != types.end() && (foundType->second.op == OpTypeArray || foundType->second.op == OpTypeStruct)) {
                // An array of samplers still holds sampled-image types; the first element names the kind.
                if (foundType->second.op == OpTypeArray) sampledOrImage = foundType->second.a;
                const auto inner = types.find(sampledOrImage);
                if (inner != types.end() && inner->second.op == OpTypeSampledImage) sampledOrImage = inner->second.a;
            }
            const auto image = types.find(sampledOrImage);
            if (image != types.end() && image->second.op == OpTypeImage) {
                SpirvInfo::Sampler s;
                s.name = names[v.id];
                s.binding = bindings[v.id];
                const std::uint32_t dim = image->second.b;
                const bool arrayed = image->second.c != 0;
                s.kind = dim == 3 ? 3 : (dim == 2 ? 2 : (arrayed ? 1 : 0));
                s.shadow = image->second.d == 1;
                out.samplers.push_back(std::move(s));
            }
        } else if (v.storage == ScInput && builtIns.find(v.id) == builtIns.end() && locations.find(v.id) != locations.end()) {
            SpirvInfo::Input in;
            in.location = locations[v.id];
            in.components = pointeeType->second.op == OpTypeVector ? pointeeType->second.b : 1;
            out.inputs.push_back(in);
        } else if (v.storage == ScOutput && builtIns.find(v.id) == builtIns.end() && locations.find(v.id) != locations.end()) {
            std::uint32_t width = 1;
            std::uint32_t typeId = pointee;
            // (a fragment output array such as `out vec4 irisFragData[8]` occupies one location per element, or four per matrix column)
            while (typeId != 0) {
                const auto t = types.find(typeId);
                if (t == types.end()) break;
                if (t->second.op == OpTypeArray) {
                    width *= constantOf(t->second.b);
                    typeId = t->second.a;
                } else if (t->second.op == OpTypeMatrix) {
                    width *= t->second.b;
                    typeId = t->second.a;
                } else {
                    break;
                }
            }
            out.outputLocations = std::max(out.outputLocations, locations[v.id] + width);
        }
    }
    out.blockSize = (out.blockSize + 15) / 16 * 16;
    return true;
}

}  // namespace falcon::vulkan
