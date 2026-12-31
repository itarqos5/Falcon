// falcon_sm3_translate: translates a dumped shader-pack folder (the dump_iris tool's .vert/.frag files) to Shader
// Model 3.0 HLSL for Direct3D 9, the way tools/sm3/translate.py did, but entirely in C++ with glslang and
// SPIRV-Cross linked in (src/d3d9/sm3_translate.cpp). One static executable: no Python, no glslangValidator, no
// spirv-cross, no sm3check beside it (it starts itself again with --falcon-sm3-check for compile checks).
//
//   falcon_sm3_translate <dump dir> <out dir> [--cache <dir>] [-j N] [--timeout S] [--exe <helper exe>]
//
// See tools/sm3/README.md.
#include "falcon/d3d9/sm3_translate.hpp"

#include <cstring>

int main(int argc, char** argv) {
#ifdef FALCON_HAS_D3D9
    if (argc >= 4 && std::strcmp(argv[1], "--falcon-sm3-check") == 0) return falcon::sm3::runCheckHelper(argc, argv);
    return falcon::sm3::translateCli(argc, argv);
#else
    (void)argc;
    (void)argv;
    return 2;
#endif
}
