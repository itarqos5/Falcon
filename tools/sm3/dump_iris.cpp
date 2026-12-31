#include "falcon/shaderpacks/iris_programs.hpp"
#include "falcon/shaderpacks/shader_packs.hpp"
#include <cstdio>
#include <fstream>
int main(int argc, char** argv) {
    if (argc < 4) {
        std::puts("usage: dump_iris <packs_dir> <pack_id> <out_dir>");
        return 1;
    }
    falcon::ShaderPacks packs(argv[1]);
    const auto* pack = packs.find(argv[2]);
    if (!pack) { std::puts("pack not found"); return 1; }
    // The player's chosen option values are read from the pack's <pack>.txt beside the pack, as
    // ShaderPacks::chosen does, and applied to the sources by readShaderFile.
    for (const auto& p : falcon::readIrisPrograms(packs, *pack)) {
        if (!p.enabled || p.compute || p.fragmentSource.empty()) continue;
        const std::string& name = p.name;
        // Mirrors IrisPipeline::load: which vertex prelude each program is built with decides its cache hash.
        const bool coreGeometry = name == "gbuffers_terrain" || name == "gbuffers_terrain_solid" ||
                                  name == "gbuffers_terrain_cutout" || name == "gbuffers_water" ||
                                  name == "gbuffers_clouds" || name == "gbuffers_skybasic" ||
                                  name == "gbuffers_skytextured" || name == "shadow" || name == "shadow_solid" ||
                                  name == "shadow_cutout" || name == "shadow_water";
        const bool geometry = name.rfind("gbuffers", 0) == 0 || name.rfind("shadow_", 0) == 0 || name.rfind("dh_", 0) == 0;
        const bool fullscreen = !coreGeometry && !geometry;
        // The clouds, the sun and the moon use the standard Iris sprite stream; every per-object gbuffer does too.
        // gbuffers_skybasic and the other core gbuffers use the game's own stream (falcon vertex attributes).
        const bool sprite = coreGeometry ? (name == "gbuffers_clouds" || name == "gbuffers_skytextured") : geometry;
        for (bool vertex : {true, false}) {
            // Exactly the text IrisPipeline::buildPass hands to glShaderSource: the cache is keyed on it.
            const std::string fragment = falcon::irisProgramSource(p, false);
            const std::string src = !vertex ? fragment
                                    : fullscreen && p.vertexSource.empty() ? falcon::irisFullscreenVertexSource(fragment)
                                                                           : falcon::irisProgramSource(p, true, sprite);
            std::ofstream(std::string(argv[3]) + "/" + name + (vertex ? ".vert" : ".frag")) << src;
        }
    }
    return 0;
}
