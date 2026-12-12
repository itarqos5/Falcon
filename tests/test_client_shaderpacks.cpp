// The GLSL preprocessor of the shader packs, and a pack whose shaders live in a folder inside its zip.
#include "test_support.hpp"

#include "falcon/gfx/glsl_preprocessor.hpp"
#include "falcon/gfx/iris_pipeline.hpp"
#include "falcon/shaderpacks/iris_blocks.hpp"
#include "falcon/shaderpacks/iris_programs.hpp"
#include "falcon/shaderpacks/iris_uniforms.hpp"
#include "falcon/shaderpacks/shader_packs.hpp"

#include <cmath>
#include <fstream>
#include <optional>

void test_glsl_preprocessor() {
    const std::map<std::string, std::string> files = {
        {"main.fsh",
         "#include \"/lib/a.glsl\"\n"
         "#define SCALE 2\n"
         "#define TWICE(x) ((x) + (x))\n"
         "#if ENABLED && SCALE > 1\n"
         "#include \"b.glsl\"\n"
         "#elif defined(ENABLED)\n"
         "#error the wrong branch was taken\n"
         "#else\n"
         "#error no branch was taken\n"
         "#endif\n"
         "#ifdef MISSING\n"
         "#error a name that is not defined\n"
         "#endif\n"
         "float c() { return TWICE(SCALE); }\n"},
        {"lib/a.glsl", "#ifndef A_GUARD\n#define A_GUARD\nfloat a() { return 1.0; }\n#endif\n"},
        {"b.glsl", "float b() { return SCALE * 2.0; }\n"},
        {"sub/relative.fsh", "#include \"../b.glsl\"\n"},
        {"missing.fsh", "#include \"/lib/nothing.glsl\"\n"},
    };
    const auto read = [&files](const std::string& path) -> std::optional<std::string> {
        const auto it = files.find(path);
        if (it == files.end()) return std::nullopt;
        return it->second;
    };

    falcon::GlslPreprocessor preprocessor(read, {{"ENABLED", "1"}});
    const     falcon::GlslPreprocessResult result = preprocessor.run("main.fsh");
    CHECK(result.errors.empty());
    CHECK(result.files.size() == 3);
    CHECK(result.source.find("float a() { return 1.0; }") != std::string::npos);
    CHECK(result.source.find("float b() { return 2 * 2.0; }") != std::string::npos);   // (the macro is expanded in the included file)
    CHECK(result.source.find("float c() { return ((2) + (2)); }") != std::string::npos);  // (a function-like macro)
    CHECK(result.source.find("#error") == std::string::npos);                            // (a branch that was not taken)

    // A path that does not start with '/' comes from the including file's own folder.
    falcon::GlslPreprocessor relative(read);
    CHECK(relative.run("sub/relative.fsh").source.find("float b()") != std::string::npos);

    // A missing include is reported with the place it was asked for, and the pack still loads.
    falcon::GlslPreprocessor missing(read);
    const falcon::GlslPreprocessResult broken = missing.run("missing.fsh");
    CHECK(broken.errors.size() == 1);
    CHECK(!broken.errors.empty() && broken.errors[0].find("lib/nothing.glsl") != std::string::npos);
}

void test_shader_pack_layouts() {
    const std::filesystem::path folder = std::filesystem::temp_directory_path() / "falcon_shader_pack_test";
    std::error_code ec;
    std::filesystem::remove_all(folder, ec);
    std::filesystem::create_directories(folder, ec);

    // A zip made by compressing the pack's folder: shaders/ is one level down.
    const std::vector<ZipFile> files = {
        {"Nested/shaders/shaders.properties", "oldHandLight = false\n"},
        {"Nested/shaders/lib/common.glsl", "#define SCALE 1.0\n"},
        {"Nested/shaders/program/final.glsl",
         "#include \"/lib/common.glsl\"\n"
         "#ifdef FRAGMENT_SHADER\n"
         "void main() { gl_FragColor = vec4(SCALE); }\n"
         "#endif\n"},
    };
    writeBytes(folder / "Nested.zip", makeZip(files));

    falcon::ShaderPacks packs(folder);
    const falcon::ShaderPackInfo* pack = packs.find("Nested.zip");
    CHECK(pack != nullptr);
    if (pack != nullptr) {
        CHECK(pack->root == "Nested/");
        CHECK(pack->iris);
        CHECK(packs.readShaderFile(*pack, "shaders/lib/common.glsl").has_value());

        const std::vector<falcon::IrisProgram> programs = falcon::readIrisPrograms(packs, *pack);
        CHECK(programs.size() == 1);
        if (!programs.empty()) {
            CHECK(programs[0].name == "final");
            CHECK(programs[0].fullscreen);
            CHECK(programs[0].vertexSource.empty());
            CHECK(programs[0].fragmentSource.find("float") == std::string::npos);  // (the include's #define left nothing else)
            CHECK(programs[0].fragmentSource.find("void main()") != std::string::npos);
            CHECK(falcon::irisProgramSource(programs[0], false).find("#version 330 core") == 0);
        }
    }

    std::filesystem::remove_all(folder, ec);
}

// The pack's own little language in shaders.properties: the values BSL's time of day and lighting
// are worked out with, and the #if blocks packs wrap them in.
void test_iris_computed_values() {
    CHECK(falcon::evaluateIrisExpression("(1.0 + 2.0) * 3.0", {}) == 9.0);
    CHECK(falcon::evaluateIrisExpression("clamp(5.0, 0.0, 1.0)", {}) == 1.0);
    CHECK(falcon::evaluateIrisExpression("in(7, 1, 7, 9)", {}) == 1.0);
    CHECK(falcon::evaluateIrisExpression("in(2, 1, 7, 9)", {}) == 0.0);
    CHECK(falcon::evaluateIrisExpression("if(1 > 0, 4, 5)", {}) == 4.0);
    CHECK(falcon::evaluateIrisExpression("smooth(3, 0.25, 10, 10)", {}) == 0.25);
    CHECK(falcon::evaluateIrisExpression("worldTime / 24000.0", {{"worldTime", 6000.0}}) == 0.25);
    CHECK(falcon::evaluateIrisExpression("MC_VERSION >= 11800", {}) == 1.0);
    // (a name Falcon has no value for must not match a 0 by accident: `biome` is 0)
    CHECK(falcon::evaluateIrisExpression("in(biome, BIOME_DESERT)", {}) == 0.0);

    const std::filesystem::path folder = std::filesystem::temp_directory_path() / "falcon_iris_uniforms_test";
    std::error_code ec;
    std::filesystem::remove_all(folder, ec);
    std::filesystem::create_directories(folder / "Plain" / "shaders", ec);
    {
        std::ofstream out(folder / "Plain" / "shaders" / "shaders.properties", std::ios::binary);
        out << "variable.float.half=worldTime / 48000.0\n"
               "#if MC_VERSION >= 11800\n"
               "uniform.float.timeAngle=(half + 0.5) * 0.5\n"
               "#else\n"
               "uniform.float.timeAngle=99.0\n"
               "#endif\n"
               "uniform.float.brightness=max(sin(timeAngle * 6.28318530718), 0.0)\n"
               "#uniform.float.commentedOut=1.0\n";
    }

    falcon::ShaderPacks packs(folder);
    const falcon::ShaderPackInfo* pack = packs.find("Plain");
    CHECK(pack != nullptr);
    if (pack != nullptr) {
        const std::vector<falcon::IrisComputedValue> values = falcon::readIrisComputedValues(packs, *pack);
        // (the helper variable comes first and is read by no program; the commented line is not read)
        CHECK(values.size() == 3);
        if (values.size() == 3) {
            CHECK(values[0].name == "half");
            CHECK(values[0].variable);
            CHECK(values[1].name == "timeAngle");
            CHECK(values[2].name == "brightness");
        }
        falcon::IrisFrame frame;
        frame.worldTime = 12000;
        const std::vector<double> now = falcon::evaluateIrisValues(values, frame);
        CHECK(now.size() == 3);
        if (now.size() == 3) {
            CHECK(std::fabs(now[0] - 0.25) < 1e-9);         // (half)
            CHECK(std::fabs(now[1] - 0.375) < 1e-9);        // (the 1.18 branch, not the 99)
            CHECK(std::fabs(now[2] - 0.70710678118) < 1e-6);  // (sin of the timeAngle)
        }
    }
    std::filesystem::remove_all(folder, ec);
}

// The flags of shaders.properties: which programs run, which of their outputs blend and the alpha
// test they throw cutouts away with (blend.<program>[.<buffer>], alphaTest.<program>,
// program.<program>.enabled).
void test_iris_program_flags() {
    const std::filesystem::path folder = std::filesystem::temp_directory_path() / "falcon_iris_flags_test";
    std::error_code ec;
    std::filesystem::remove_all(folder, ec);
    std::filesystem::create_directories(folder / "Flags" / "shaders" / "program", ec);
    {
        std::ofstream out(folder / "Flags" / "shaders" / "shaders.properties", std::ios::binary);
        out << "program.composite2.enabled=false\n"
               "world0/program.composite3.enabled=false\n"
               "blend.gbuffers_water=on\n"
               "blend.gbuffers_water.colortex3=off\n"
               "blend.gbuffers_terrain.colortex0=off\n"
               "alphaTest.gbuffers_terrain=0.5\n"
               "alphaTest.composite=off\n";
    }
    const auto writeProgram = [&folder](const char* name, const char* body) {
        std::ofstream out(folder / "Flags" / "shaders" / "program" / (std::string(name) + ".glsl"), std::ios::binary);
        out << "#ifdef VERTEX_SHADER\nvoid main() { gl_Position = vec4(0.0); }\n#endif\n"
            << "#ifdef FRAGMENT_SHADER\n" << body << "\n#endif\n";
    };
    writeProgram("gbuffers_water", "/* DRAWBUFFERS:03 */\nvoid main() { gl_FragData[0] = vec4(1.0); }");
    writeProgram("gbuffers_terrain", "/* DRAWBUFFERS:0 */\nvoid main() { gl_FragData[0] = vec4(1.0); }");
    writeProgram("composite", "void main() { gl_FragData[0] = vec4(1.0); }");
    writeProgram("composite2", "void main() { gl_FragData[0] = vec4(1.0); }");
    writeProgram("composite3", "void main() { gl_FragData[0] = vec4(1.0); }");

    falcon::ShaderPacks packs(folder);
    const falcon::ShaderPackInfo* pack = packs.find("Flags");
    CHECK(pack != nullptr);
    if (pack != nullptr) {
        const std::vector<falcon::IrisProgram> programs = falcon::readIrisPrograms(packs, *pack);
        const auto named = [&programs](const std::string& name) -> const falcon::IrisProgram* {
            for (const falcon::IrisProgram& program : programs) {
                if (program.name == name) return &program;
            }
            return nullptr;
        };
        const falcon::IrisProgram* water = named("gbuffers_water");
        CHECK(water != nullptr);
        if (water != nullptr) {
            CHECK(water->enabled);
            CHECK(water->drawBuffers == std::vector<int>({0, 3}));
            CHECK(water->blend.count(-1) == 1 && water->blend.at(-1));    // (blend.gbuffers_water=on)
            CHECK(water->blend.count(3) == 1 && !water->blend.at(3));     // (...colortex3=off)
            CHECK(!water->alphaTestOff);                                  // (the default 0.1)
            CHECK(std::fabs(water->alphaTest - 0.1f) < 1e-6f);
        }
        const falcon::IrisProgram* terrain = named("gbuffers_terrain");
        CHECK(terrain != nullptr);
        if (terrain != nullptr) {
            CHECK(terrain->blend.count(0) == 1 && !terrain->blend.at(0));
            CHECK(std::fabs(terrain->alphaTest - 0.5f) < 1e-6f);
        }
        const falcon::IrisProgram* composite = named("composite");
        CHECK(composite != nullptr);
        if (composite != nullptr) CHECK(composite->alphaTestOff);
        const falcon::IrisProgram* composite2 = named("composite2");
        CHECK(composite2 != nullptr);
        if (composite2 != nullptr) CHECK(!composite2->enabled);
        const falcon::IrisProgram* composite3 = named("composite3");
        CHECK(composite3 != nullptr);
        if (composite3 != nullptr) CHECK(!composite3->enabled);  // (a world0/ prefix is this overworld)
    }
    std::filesystem::remove_all(folder, ec);
}

// The ids a pack gives its blocks in shaders/block.properties: the number its shaders read as
// mc_Entity, which is how they know a leaf, water, glass or a material of their own.
void test_iris_block_ids() {
    const std::filesystem::path folder = std::filesystem::temp_directory_path() / "falcon_iris_blocks_test";
    std::error_code ec;
    std::filesystem::remove_all(folder, ec);
    std::filesystem::create_directories(folder / "Ids" / "shaders", ec);
    {
        std::ofstream out(folder / "Ids" / "shaders" / "block.properties", std::ios::binary);
        out << "# a comment\n"
               "block.3=minecraft:stone minecraft:gravel\n"
               "block.10009=dirt[axis=y]\n"
               "entity.1=minecraft:zombie\n"
               "block.0=bedrock\n"
               "block.7= \\\n"
               "   minecraft:sand\n";  // (a wrapped entry, as BSL writes its longer ones)
    }

    falcon::ShaderPacks packs(folder);
    const falcon::ShaderPackInfo* pack = packs.find("Ids");
    CHECK(pack != nullptr);
    if (pack != nullptr) {
        const std::shared_ptr<const falcon::IrisBlockIds> ids = falcon::readIrisBlockIds(packs, *pack);
        CHECK(ids != nullptr);
        if (ids != nullptr) {
            const falcon::BlockRegistry& registry = falcon::blockRegistry();
            const auto stone = registry.find("stone");
            const auto gravel = registry.find("gravel");
            const auto dirt = registry.find("dirt");
            const auto bedrock = registry.find("bedrock");
            const auto sand = registry.find("sand");
            CHECK(stone.has_value() && ids->of(*stone) == 3);
            CHECK(gravel.has_value() && ids->of(*gravel) == 3);
            CHECK(dirt.has_value() && ids->of(*dirt) == 10009);  // (a state's properties are dropped: the id is the block's)
            CHECK(bedrock.has_value() && ids->of(*bedrock) == 0);  // (0 is "no id": the entry names nothing)
            CHECK(sand.has_value() && ids->of(*sand) == 7);        // (the names on the line a '\\' wraps onto belong to it)
        }
    }
    std::filesystem::remove_all(folder, ec);
}
