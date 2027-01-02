cmake_minimum_required(VERSION 3.20)

project(Falcon
    VERSION 1.5.2
    DESCRIPTION "Falcon - a C++ reimplementation of the Minecraft Java client"
    LANGUAGES CXX C
)

if(WIN32)
    enable_language(RC)  # for the exe icon resource
endif()
if(APPLE)
    # The launcher's window host is Objective-C++ (WKWebView) and GLFW's Cocoa backend is Objective-C. Both are set up here, at the top of the project,
    # because that is where CMake loads the rules a language needs: enabling one from inside launcher/CMakeLists.txt leaves CMAKE_OBJCXX_COMPILE_OBJECT
    # unset. Objective-C is needed beside it, or CMake hands GLFW's .m files to the Objective-C++ rules and they fail on C's void pointers.
    enable_language(OBJC OBJCXX)
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# Android: the game and the launcher are two libraries of one app (android/), built with the NDK's toolchain file. No tests run on the build machine.
if(ANDROID)
    set(FALCON_BUILD_TESTS OFF CACHE BOOL "" FORCE)
endif()

# Release unless asked otherwise: dist/ is what gets played, and a Debug exe is ten times bigger.
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()
# -O2 compiles noticeably faster than the default -O3 and runs the same for a GUI program;
# no debug info in Release keeps objects and archives small.
set(CMAKE_CXX_FLAGS_RELEASE "-O2 -DNDEBUG" CACHE STRING "" FORCE)
set(CMAKE_C_FLAGS_RELEASE   "-O2 -DNDEBUG" CACHE STRING "" FORCE)

option(FALCON_BUILD_TESTS "Build unit tests (only when asked: cmake --build --preset check)" ON)
option(FALCON_WARNINGS_AS_ERRORS "Treat compiler warnings as errors" OFF)
option(FALCON_CONSOLE "Keep a console window next to the game window (Windows)" OFF)
option(FALCON_PCH "Precompile the common headers (MinGW 64-bit): files compile up to twice as fast" ON)
option(FALCON_CCACHE "Use ccache when it is installed (instant rebuilds of unchanged files)" ON)

# ccache keeps compiled objects outside the project, so even a deleted build/ rebuilds in seconds.
if(FALCON_CCACHE AND NOT CMAKE_CXX_COMPILER_LAUNCHER)
    find_program(FALCON_CCACHE_EXE ccache)
    if(FALCON_CCACHE_EXE)
        # (5 GB: a full build is most of 1 GB, and a smaller cache threw out what it had just stored; the sloppiness is what lets it keep
        # results built with a precompiled header)
        set(_falcon_ccache "${CMAKE_COMMAND}" -E env CCACHE_MAXSIZE=5G "CCACHE_SLOPPINESS=pch_defines,time_macros" "${FALCON_CCACHE_EXE}")
        set(CMAKE_CXX_COMPILER_LAUNCHER ${_falcon_ccache})
        set(CMAKE_C_COMPILER_LAUNCHER   ${_falcon_ccache})
        message(STATUS "ccache: ${FALCON_CCACHE_EXE}")
    endif()
endif()

# ---------------------------------------------------------------------------
# Third-party dependencies (fetched at configure time, pinned)
# ---------------------------------------------------------------------------
include(FetchContent)
if(POLICY CMP0135)
    cmake_policy(SET CMP0135 NEW)  # extracted archives get the time of extraction
endif()
if(POLICY CMP0168)
    cmake_policy(SET CMP0168 NEW)  # fetch directly: no per-dependency sub-build, no second copy
endif()
set(FETCHCONTENT_QUIET ON)
set(FETCHCONTENT_UPDATES_DISCONNECTED ON)  # never touch the network once a dependency is present

# GLFW: window, input, OpenGL context
set(GLFW_BUILD_DOCS     OFF CACHE BOOL "" FORCE)
set(GLFW_BUILD_TESTS    OFF CACHE BOOL "" FORCE)
set(GLFW_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(GLFW_INSTALL        OFF CACHE BOOL "" FORCE)
# (on Android only GLFW's header is used: src/platform/android/glfw_android.cpp is the library)
set(_falcon_glfw_subdir "")
if(ANDROID)
    set(_falcon_glfw_subdir SOURCE_SUBDIR include)
endif()
FetchContent_Declare(glfw
    GIT_REPOSITORY https://github.com/glfw/glfw.git
    GIT_TAG        3.4
    GIT_SHALLOW    TRUE
    ${_falcon_glfw_subdir}
)

# nlohmann/json: font definitions, language files, sprite metadata
FetchContent_Declare(nlohmann_json
    URL      https://github.com/nlohmann/json/releases/download/v3.11.3/json.tar.xz
    URL_HASH SHA256=d6c65aca6b1ed68e7a182f4757257b107ae403032760ed6ef121c9d55e81757d
)

# stb: PNG decode / encode (single headers, pinned to a commit)
set(FALCON_STB_COMMIT 9600522de53973336fa033a289858a4354cbb04c)
FetchContent_Declare(stb_image
    URL      https://raw.githubusercontent.com/nothings/stb/${FALCON_STB_COMMIT}/stb_image.h
    URL_HASH SHA256=deb4f18c9ca21b751a1323019031c94c0bf5ca1d2929ef5913cc56f00aab6e91
    DOWNLOAD_NO_EXTRACT TRUE
)
FetchContent_Declare(stb_image_write
    URL      https://raw.githubusercontent.com/nothings/stb/${FALCON_STB_COMMIT}/stb_image_write.h
    URL_HASH SHA256=a8e7f77f0ccfdc9bac09a71268b131931ff81aafca82c393aeb6aaba10d9e7ca
    DOWNLOAD_NO_EXTRACT TRUE
)

# stb_vorbis: decodes the game's .ogg sounds and music
FetchContent_Declare(stb_vorbis
    URL      https://raw.githubusercontent.com/nothings/stb/${FALCON_STB_COMMIT}/stb_vorbis.c
    URL_HASH SHA256=b52cf518355f7b2d181f18b97b812f361ffeb26299d935c8cf29e842401d60a6
    DOWNLOAD_NO_EXTRACT TRUE
)

# miniaudio: audio output device (only the low-level device API is compiled in)
FetchContent_Declare(miniaudio
    URL      https://raw.githubusercontent.com/mackron/miniaudio/0.11.22/miniaudio.h
    URL_HASH SHA256=9019743287e443c55e5737a7297f38e5e358561701d6db2d905afb114390c410
    DOWNLOAD_NO_EXTRACT TRUE
)

FetchContent_MakeAvailable(glfw nlohmann_json stb_image stb_image_write stb_vorbis miniaudio)
if(ANDROID)
    add_library(glfw INTERFACE)
    target_include_directories(glfw SYSTEM INTERFACE "${glfw_SOURCE_DIR}/include")
    target_compile_definitions(glfw INTERFACE "GLFW_INCLUDE_NONE=")
endif()

# wasm3 (MIT, ~9k lines of C99): the interpreter Falcon's own mods run in (src/mods/wasm/, docs/mods/). It has no operating system interface of its own - no WASI is
# compiled in, and a module's only imports are the "falcon" host functions - which is what makes a mod sandboxable. Only its library is used, not its command-line tool
# (SOURCE_SUBDIR), and no machine-specific code generation (BUILD_NATIVE would put -march=native into a distributed binary).
option(FALCON_WASM_MODS "Load WebAssembly mods (fetches the wasm3 interpreter at configure time)" ON)
if(FALCON_WASM_MODS)
    set(BUILD_WASI "none" CACHE STRING "" FORCE)
    set(BUILD_NATIVE OFF CACHE BOOL "" FORCE)
    FetchContent_Declare(wasm3
        GIT_REPOSITORY https://github.com/wasm3/wasm3.git
        GIT_TAG        v0.9.0
        GIT_SHALLOW    TRUE
        SOURCE_SUBDIR  source
    )
    FetchContent_MakeAvailable(wasm3)
endif()

# OpenSSL on a Mac is Homebrew's, in a prefix that is not searched by default.
if(APPLE AND NOT OPENSSL_ROOT_DIR)
    foreach(_falcon_brew "/opt/homebrew/opt/openssl@3" "/usr/local/opt/openssl@3")
        if(EXISTS "${_falcon_brew}/lib/libssl.dylib")
            set(OPENSSL_ROOT_DIR "${_falcon_brew}")
        endif()
    endforeach()
endif()

# The Vulkan renderer (src/vulkan/): only the headers are needed to build it. The loader is looked for when the game starts, so a PC without Vulkan still runs the game on OpenGL.
# (macOS has no Vulkan driver: Metal is the only one, and going through MoltenVK is not something this build does.)
if(APPLE OR CMAKE_SIZEOF_VOID_P EQUAL 4)  # (32-bit is for Windows 2000 and XP, which have no Vulkan, and vk_core.cpp is written for 64-bit handles)
    set(_falcon_vulkan_default OFF)
else()
    set(_falcon_vulkan_default ON)
endif()
option(FALCON_VULKAN "Build the Vulkan renderer (the Graphics API setting's second choice)" ${_falcon_vulkan_default})
if(WIN32 AND NOT CMAKE_SIZEOF_VOID_P EQUAL 4)
    set(_falcon_d3d11_default ON)
else()
    set(_falcon_d3d11_default OFF)
endif()
option(FALCON_HAS_D3D11 "Build the Direct3D 11 renderer (Windows)" ${_falcon_d3d11_default})
# The Direct3D 9 renderer (src/d3d9/): Windows only, for old hardware. nothing is linked against it: d3d9.dll and the
# shader compiler (d3dcompiler_47.dll, else d3dcompiler_43.dll: Windows 7 and XP) are loaded when the renderer is used. Shader model 3.0, else 2.0.
if(WIN32)
    set(_falcon_d3d9_default ON)
else()
    set(_falcon_d3d9_default OFF)
endif()
option(FALCON_HAS_D3D9 "Build the Direct3D 9 renderer (the Graphics API setting's d3d9 choice)" ${_falcon_d3d9_default})
# Shader packs on Direct3D 9: the renderer translates a pack's GLSL to Shader Model 3.0 HLSL itself, in this program (no external
# tools): glslang makes the SPIR-V and SPIRV-Cross the HLSL (src/d3d9/sm3_translate.cpp). Both are built from source without their
# command-line programs, tests or optional parts; they are static libraries linked into the game, so it stays one file.
if(TRUE)  # (also what translates packs for OpenGL ES and Vulkan: every build)
    set(ENABLE_OPT OFF CACHE BOOL "" FORCE)
    set(ENABLE_HLSL OFF CACHE BOOL "" FORCE)
    set(ENABLE_GLSLANG_BINARIES OFF CACHE BOOL "" FORCE)
    set(ENABLE_SPVREMAPPER OFF CACHE BOOL "" FORCE)
    set(BUILD_EXTERNAL OFF CACHE BOOL "" FORCE)
    set(GLSLANG_TESTS OFF CACHE BOOL "" FORCE)
    set(GLSLANG_ENABLE_INSTALL OFF CACHE BOOL "" FORCE)
    FetchContent_Declare(glslang
        GIT_REPOSITORY https://github.com/KhronosGroup/glslang.git
        GIT_TAG        16.6.0
        GIT_SHALLOW    TRUE
    )
    FetchContent_MakeAvailable(glslang)
    set(SPIRV_CROSS_CLI OFF CACHE BOOL "" FORCE)
    set(SPIRV_CROSS_ENABLE_TESTS OFF CACHE BOOL "" FORCE)
    set(SPIRV_CROSS_ENABLE_GLSL ON CACHE BOOL "" FORCE)  # (the core library needs its type/name tables)
    set(SPIRV_CROSS_ENABLE_HLSL ON CACHE BOOL "" FORCE)
    set(SPIRV_CROSS_ENABLE_MSL OFF CACHE BOOL "" FORCE)
    set(SPIRV_CROSS_ENABLE_CPP OFF CACHE BOOL "" FORCE)
    set(SPIRV_CROSS_ENABLE_REFLECT OFF CACHE BOOL "" FORCE)
    set(SPIRV_CROSS_ENABLE_C_API OFF CACHE BOOL "" FORCE)
    set(SPIRV_CROSS_ENABLE_UTIL OFF CACHE BOOL "" FORCE)
    set(SPIRV_CROSS_SKIP_INSTALL ON CACHE BOOL "" FORCE)
    FetchContent_Declare(spirv_cross
        GIT_REPOSITORY https://github.com/KhronosGroup/SPIRV-Cross.git
        GIT_TAG        41c2648c7d1d45b9c97922af2f6ad75e26802c29
    )
    FetchContent_MakeAvailable(spirv_cross)
endif()
option(FALCON_STRIP "Strip the symbols from the Release exes (OFF for a build that tools/resolve_samples.mjs can read the profiler's samples of)" ON)
# A fixed PE timestamp (and the header versions every Windows program normally carries), so the same sources and the same compiler give the same
# bytes: a hash published with a release then means one file, not "another build of the same code".
option(FALCON_REPRODUCIBLE "Give the Windows exes a fixed timestamp, so a build is reproducible byte for byte" ON)
if(FALCON_VULKAN)
    FetchContent_Declare(vulkan_headers
        GIT_REPOSITORY https://github.com/KhronosGroup/Vulkan-Headers.git
        GIT_TAG        vulkan-sdk-1.4.350.0
        GIT_SHALLOW    TRUE
    )
    FetchContent_MakeAvailable(vulkan_headers)

    # Only for changing a Vulkan shader: -DFALCON_COMPILE_SHADERS=ON fetches glslang (its libraries only, built from source, no SPIRV-Tools and none of its Python) and adds the
    # target falcon_vk_shaders, which compiles src/vulkan/shaders/ into src/vulkan/spirv_data.cpp. That file is committed, so building the game needs none of this.
    option(FALCON_COMPILE_SHADERS "Build glslang and add the target falcon_vk_shaders (compiles the Vulkan shaders)" OFF)
    if(FALCON_COMPILE_SHADERS)
        find_program(FALCON_NODE node REQUIRED)
        if(NOT TARGET glslang::glslang)
            set(ENABLE_OPT OFF CACHE BOOL "" FORCE)
            set(ENABLE_HLSL OFF CACHE BOOL "" FORCE)
            set(ENABLE_GLSLANG_BINARIES OFF CACHE BOOL "" FORCE)
            set(ENABLE_SPVREMAPPER OFF CACHE BOOL "" FORCE)
            set(BUILD_EXTERNAL OFF CACHE BOOL "" FORCE)
            set(GLSLANG_TESTS OFF CACHE BOOL "" FORCE)
            set(GLSLANG_ENABLE_INSTALL OFF CACHE BOOL "" FORCE)
            FetchContent_Declare(glslang
                GIT_REPOSITORY https://github.com/KhronosGroup/glslang.git
                GIT_TAG        16.6.0
                GIT_SHALLOW    TRUE
            )
            FetchContent_MakeAvailable(glslang)
        endif()
        add_executable(falcon_compile_spirv EXCLUDE_FROM_ALL tools/compile_spirv.cpp)
        target_link_libraries(falcon_compile_spirv PRIVATE glslang::glslang glslang::SPIRV glslang::glslang-default-resource-limits)
        add_custom_target(falcon_vk_shaders
            COMMAND "${FALCON_NODE}" "${CMAKE_CURRENT_SOURCE_DIR}/tools/compile_vk_shaders.mjs" "$<TARGET_FILE:falcon_compile_spirv>"
            DEPENDS falcon_compile_spirv
            WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
            COMMENT "Compiling the Vulkan shaders"
            VERBATIM)
    endif()
endif()

add_library(falcon_stb INTERFACE)
target_include_directories(falcon_stb SYSTEM INTERFACE
    "${stb_image_SOURCE_DIR}"
    "${stb_image_write_SOURCE_DIR}"
    "${stb_vorbis_SOURCE_DIR}"
    "${miniaudio_SOURCE_DIR}"
)

# ---------------------------------------------------------------------------
# Warnings (applied to our own targets only)
# ---------------------------------------------------------------------------
add_library(falcon_warnings INTERFACE)
if(MSVC)
    target_compile_options(falcon_warnings INTERFACE /W4 /permissive-)
    if(FALCON_WARNINGS_AS_ERRORS)
        target_compile_options(falcon_warnings INTERFACE /WX)
    endif()
else()
    target_compile_options(falcon_warnings INTERFACE -Wall -Wextra -Wpedantic -Wshadow)
    if(FALCON_WARNINGS_AS_ERRORS)
        target_compile_options(falcon_warnings INTERFACE -Werror)
    endif()
endif()

# Smaller exe and objects: every function/variable in its own section, unused ones dropped at link.
add_library(falcon_build_flags INTERFACE)
if(NOT MSVC)
    target_compile_options(falcon_build_flags INTERFACE -pipe -ffunction-sections -fdata-sections)
    # The game's float arithmetic rounds after every operation. An ARM64 CPU can always fuse a multiply and an add, and Clang does so unless told not to,
    # which would move physics and terrain away from the game's. (x86-64 builds have no such instruction to use.)
    target_compile_options(falcon_build_flags INTERFACE -ffp-contract=off)
    if(APPLE)
        target_link_options(falcon_build_flags INTERFACE -Wl,-dead_strip)  # (ld64 has no --gc-sections)
    else()
        target_link_options(falcon_build_flags INTERFACE -Wl,--gc-sections)
    endif()
endif()

# Windows 2000 (NT 5.0) exists only in 32 bits. The imports its DLLs lack are replaced by src/compat/win2k_imports.cpp, which uses the system's function
# when there is one, and the exe's header asks for version 5.0 (its loader refuses a higher one).
set(_falcon_win2000_default OFF)
if(MINGW AND CMAKE_SIZEOF_VOID_P EQUAL 4)
    set(_falcon_win2000_default ON)
endif()
option(FALCON_WIN2000 "Make the client start on Windows 2000 (32-bit MinGW)" ${_falcon_win2000_default})

# PE header: OS and subsystem version 4.0, so that the Windows XP loader accepts the exe (a higher version than the running
# system's gives "is not a valid Win32 application"). src/compat/winxp.c replaces the imports XP does not have. A fixed
# timestamp lets the same sources be built twice to the same bytes. MSVC is left to the SDK defaults.
function(falcon_windows_link_options target)
    if(NOT WIN32 OR MSVC)
        return()
    endif()
    set(_major 4)
    set(_minor 0)
    if(FALCON_WIN2000)
        set(_major 5)
        set(_minor 0)
    endif()
    target_link_options(${target} PRIVATE -Wl,--major-os-version,${_major} -Wl,--minor-os-version,${_minor})
    target_link_options(${target} PRIVATE -Wl,--major-subsystem-version,${_major} -Wl,--minor-subsystem-version,${_minor})
    # A direct object of the exe, so that its symbols win over the import libraries.
    target_sources(${target} PRIVATE "${PROJECT_SOURCE_DIR}/src/compat/winxp.c")
    if(FALCON_REPRODUCIBLE)
        target_link_options(${target} PRIVATE -Wl,--no-insert-timestamp)
    endif()
endfunction()

# ---------------------------------------------------------------------------
# Generated version header
# ---------------------------------------------------------------------------
set(FALCON_GENERATED_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated")
configure_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/include/falcon/version.hpp.in"
    "${FALCON_GENERATED_DIR}/falcon/version.hpp"
    @ONLY
)

# ---------------------------------------------------------------------------
# Base library: reading assets, text and fonts, OpenGL and the window. No UI, no game.
# ---------------------------------------------------------------------------
add_library(falcon_base
    src/util/math.cpp
    src/util/text_util.cpp
    src/util/options_file.cpp
    src/util/log.cpp
    src/util/base64.cpp
    src/util/server_address.cpp
    src/assets/resource_location.cpp
    src/assets/asset_locator.cpp
    src/assets/asset_index.cpp
    src/assets/zip_archive.cpp
    src/assets/resource_source.cpp
    src/assets/resource_manager.cpp
    src/assets/nbt.cpp
    src/assets/image.cpp
    src/mods/mod_info.cpp
    src/mods/optimization_mods.cpp
    src/mods/wasm/manifest.cpp
    src/mods/wasm/module_file.cpp
    src/mods/wasm/runtime.cpp
    src/mods/wasm/host_functions.cpp
    src/mods/wasm/mod_host.cpp
    src/jvm/class_file.cpp
    src/jvm/vm.cpp
    src/jvm/interp.cpp
    src/jvm/natives.cpp
    src/jvm/shims.cpp
    src/jvm/shims_game.cpp
    src/jvm/host_natives.cpp
    src/jvm/reflect_natives.cpp
    src/jvm/mod_content.cpp
    src/jvm/mod_runtime.cpp
    src/text/text_layout.cpp
    src/text/styled_text.cpp
    src/text/language.cpp
    src/text/font.cpp
    src/gfx/gl.cpp
    src/gfx/shader.cpp
    src/gfx/texture.cpp
    src/gfx/texture_array.cpp
    src/gfx/mipmaps.cpp
    src/gfx/graphics_api.cpp
    src/gfx/gfx_backend.cpp
    src/gfx/backend_opengl.cpp
    src/software/sw_raster.cpp
    src/software/sw_gl.cpp
    src/software/sw_present.cpp
    src/gfx/texture_manager.cpp
    src/gfx/gui_renderer.cpp
    src/gfx/render_target.cpp
    src/gfx/panorama_renderer.cpp
    src/gfx/shader_pipeline.cpp
    src/gfx/glsl_preprocessor.cpp
    src/gfx/iris_compute.cpp
    src/gfx/shader_build.cpp
    src/gfx/iris_pipeline.cpp
    src/shaderpacks/shader_options.cpp
    src/shaderpacks/shader_packs.cpp
    src/shaderpacks/iris_programs.cpp
    src/shaderpacks/iris_blocks.cpp
    src/shaderpacks/iris_uniforms.cpp
    src/platform/window.cpp
    src/platform/dirs.cpp
    src/platform/key_names.cpp
    src/platform/dialog.cpp
    src/platform/clipboard.cpp
    src/platform/memory.cpp
    src/platform/system_info.cpp
    src/platform/discord_presence.cpp
    src/platform/ownership.cpp
    src/platform/http.cpp
    src/platform/image_decode.cpp
    src/platform/mapped_file.cpp
    src/platform/file_lock.cpp
    src/platform/sampling_profiler.cpp
)
if(ANDROID)
    target_sources(falcon_base PRIVATE src/platform/android/glfw_android.cpp)
    target_link_libraries(falcon_base PUBLIC EGL GLESv3 android log)
endif()
if(WIN32)
    target_link_libraries(falcon_base PRIVATE windowscodecs)  # the system's picture codecs, for the WebP pictures Modrinth serves
endif()
if(TARGET m3)
    # The WebAssembly interpreter for Falcon's own mods (src/mods/wasm/). Without it the client still builds and runs: the Mods screen then says that this build has no
    # WebAssembly runtime, and no .wasm mod is loaded (-DFALCON_WASM_MODS=OFF).
    target_compile_definitions(falcon_base PRIVATE FALCON_HAS_WASM3=1)
    target_link_libraries(falcon_base PRIVATE m3)
endif()
add_library(falcon::base ALIAS falcon_base)
if(FALCON_VULKAN)
    # (VK_NO_PROTOTYPES: every Vulkan function is loaded by hand, so nothing is linked against a Vulkan library.)
    target_sources(falcon_base PRIVATE
        src/vulkan/vk_api.cpp
        src/vulkan/vk_core.cpp
        src/vulkan/vk_swapchain.cpp
        src/vulkan/vk_backend.cpp
        src/vulkan/spirv_reflect.cpp
        src/vulkan/shader_registry.cpp
        src/vulkan/spirv_data.cpp
        src/vulkan/vk_compile.cpp
        src/vulkan/gl_buffers.cpp
        src/vulkan/gl_textures.cpp
        src/vulkan/gl_programs.cpp
        src/vulkan/gl_draw.cpp
        src/vulkan/gl_misc.cpp
    )
    target_compile_definitions(falcon_base PUBLIC FALCON_HAS_VULKAN=1)
    target_compile_definitions(falcon_base PRIVATE VK_NO_PROTOTYPES)
    target_link_libraries(falcon_base PRIVATE Vulkan::Headers)
endif()
if(FALCON_HAS_D3D11 AND WIN32)
    # The Direct3D 11 renderer (src/d3d11/): the OpenGL call table implemented on D3D11 with HLSL twins of the shaders. Every Direct3D
    # DLL is loaded by hand (d3d11, d3d12, dxgi, d3dcompiler_47/43): nothing is linked against them, so the executable still starts on
    # Windows versions that do not have Direct3D 12 or D3D11On12 (Windows 7 and 8.1), where only OpenGL and Direct3D 9 can run.
    target_sources(falcon_base PRIVATE
        src/d3d11/d3d11_backend.cpp
        src/d3d11/d3d12_backend.cpp
        src/d3d11/d3d11_core.cpp
        src/d3d11/d3d11_buffers.cpp
        src/d3d11/d3d11_textures.cpp
        src/d3d11/d3d11_programs.cpp
        src/d3d11/d3d11_draw.cpp
        src/d3d11/d3d11_shaders.cpp
    )
    target_compile_definitions(falcon_base PUBLIC FALCON_HAS_D3D11=1 FALCON_HAS_D3D12=1)
    target_link_libraries(falcon_base PRIVATE dxguid)
endif()
target_link_libraries(falcon_base PRIVATE
    glslang::glslang glslang::SPIRV glslang::glslang-default-resource-limits spirv-cross-glsl spirv-cross-core)
if(WIN32 AND FALCON_HAS_D3D9)
    target_sources(falcon_base PRIVATE
        src/d3d9/d3d9_backend.cpp
        src/d3d9/d3d9_buffers.cpp
        src/d3d9/d3d9_device.cpp
        src/d3d9/d3d9_draw.cpp
        src/d3d9/d3d9_programs.cpp
        src/d3d9/d3d9_shaders.cpp
        src/d3d9/d3d9_textures.cpp
        src/d3d9/d3d9_translated.cpp
        src/d3d9/sm3_glsl.cpp
        src/d3d9/sm3_hlsl.cpp
        src/d3d9/sm3_patches.cpp
        src/d3d9/sm3_runtime.cpp
        src/d3d9/sm3_translate.cpp
        src/d3d9/sm3_util.cpp
    )
    target_compile_definitions(falcon_base PUBLIC FALCON_HAS_D3D9=1)
    target_link_libraries(falcon_base PRIVATE
        glslang::glslang glslang::SPIRV glslang::glslang-default-resource-limits
        spirv-cross-hlsl spirv-cross-glsl spirv-cross-core)
    # The offline translator: the batch tool for a whole shader pack folder (the game translates its own programs in process).
    add_executable(falcon_sm3_translate tools/sm3/translate_cli.cpp)
    target_link_libraries(falcon_sm3_translate PRIVATE falcon::base)
    if(MINGW)
        target_link_options(falcon_sm3_translate PRIVATE -static)
    endif()
    # Draws translated shader-pack programs through the backend and reads the pixels back (tools/sm3/README.md).
    add_executable(falcon_d3d9_pack_test EXCLUDE_FROM_ALL tools/sm3/test/backend.cpp)
    target_link_libraries(falcon_d3d9_pack_test PRIVATE falcon::base glfw)
    target_link_options(falcon_d3d9_pack_test PRIVATE -static)
    add_executable(falcon_d3d9_iris_test EXCLUDE_FROM_ALL tools/sm3/test/iris.cpp)
    target_link_libraries(falcon_d3d9_iris_test PRIVATE falcon::base falcon_core glfw)
    target_link_options(falcon_d3d9_iris_test PRIVATE -static)
    add_executable(falcon_d3d9_geometry_test EXCLUDE_FROM_ALL tools/sm3/test/geometry.cpp)
    target_link_libraries(falcon_d3d9_geometry_test PRIVATE falcon::base glfw)
    target_link_options(falcon_d3d9_geometry_test PRIVATE -static)
    add_executable(falcon_d3d9_orientation_test EXCLUDE_FROM_ALL tools/sm3/test/orientation.cpp)
    target_link_libraries(falcon_d3d9_orientation_test PRIVATE falcon::base glfw)
    target_link_options(falcon_d3d9_orientation_test PRIVATE -static)
    add_executable(falcon_d3d9_depth_test EXCLUDE_FROM_ALL tools/sm3/test/depth.cpp)
    target_link_libraries(falcon_d3d9_depth_test PRIVATE falcon::base glfw)
    target_link_options(falcon_d3d9_depth_test PRIVATE -static)
else()
    # Without the Direct3D 9 renderer there is no shader translation: the OpenGL renderers compile a
    # pack's GLSL themselves, so the progress API is an idle stub (falcon/gfx/shader_translation.hpp).
    target_sources(falcon_base PRIVATE src/gfx/shader_translation_stub.cpp)
endif()
target_include_directories(falcon_base PUBLIC
    "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
    "$<BUILD_INTERFACE:${FALCON_GENERATED_DIR}>"
)
target_link_libraries(falcon_base
    PUBLIC  glfw nlohmann_json::nlohmann_json falcon_build_flags
    PRIVATE falcon_stb falcon_warnings
)
if(WIN32)
    target_link_libraries(falcon_base PRIVATE user32 shell32 psapi dwmapi winmm winhttp)  # message boxes, console attach; the helper's command line; memory use; dark title bar; the ownership check
    include(cmake/legacy_tls.cmake)  # TLS 1.2 where WinHTTP has none (XP)
elseif(APPLE)
    # A Mac: HTTPS (the ownership check, the session server, skins) and the cryptography of a server in online mode are OpenSSL's (Homebrew's); GLFW brings in the
    # Cocoa, IOKit and CoreVideo frameworks its window needs.
    find_package(Threads REQUIRED)
    option(FALCON_STATIC_OPENSSL "Link OpenSSL into the program (the released build does: the player needs no Homebrew)" OFF)
    if(FALCON_STATIC_OPENSSL)
        set(OPENSSL_USE_STATIC_LIBS TRUE)
    endif()
    find_package(OpenSSL 1.1.1 REQUIRED)
    target_sources(falcon_base PRIVATE src/platform/tls_http.cpp src/platform/http1.cpp)  # HTTPS: the part the game and the launcher share
    target_link_libraries(falcon_base PUBLIC OpenSSL::SSL OpenSSL::Crypto Threads::Threads ${CMAKE_DL_LIBS})
    target_link_libraries(falcon_base PRIVATE "-framework CoreFoundation" "-framework Security")
else()
    # Linux: HTTPS (the ownership check, the session server, skins) and the cryptography of a server in online mode are OpenSSL's; threads and dlopen for
    # the audio backends miniaudio loads at run time.
    find_package(Threads REQUIRED)
    option(FALCON_STATIC_OPENSSL "Link OpenSSL into the program (the released build does: no libssl on the player's PC is needed)" OFF)
    if(FALCON_STATIC_OPENSSL)
        set(OPENSSL_USE_STATIC_LIBS TRUE)
    endif()
    find_package(OpenSSL 1.1.1 REQUIRED)
    target_sources(falcon_base PRIVATE src/platform/tls_http.cpp src/platform/http1.cpp)  # HTTPS: the part the game and the launcher share
    target_link_libraries(falcon_base PUBLIC OpenSSL::SSL OpenSSL::Crypto Threads::Threads ${CMAKE_DL_LIBS})
endif()

# ---------------------------------------------------------------------------
# UI library: Minecraft-style widgets, screens and layout helpers. Depends only on falcon_base,
# never on game code (the compiler enforces it); see docs/UI.md.
# ---------------------------------------------------------------------------
add_library(falcon_ui
    src/ui/sprite_manager.cpp
    src/ui/gui_graphics.cpp
    src/ui/widgets.cpp
    src/ui/text_edit.cpp
    src/ui/screen.cpp
    src/ui/scroll_list.cpp
    src/ui/list_screen.cpp
    src/ui/confirm_screen.cpp
)
add_library(falcon::ui ALIAS falcon_ui)
target_link_libraries(falcon_ui
    PUBLIC  falcon_base
    PRIVATE falcon_warnings
)

# ---------------------------------------------------------------------------
# Game: sound, resource packs, worlds, every concrete screen, and the client loop.
# ---------------------------------------------------------------------------
add_library(falcon_core
    src/client.cpp
    src/client_options.cpp
    src/client_audio.cpp
    src/resource_reloader.cpp
    src/packs/pack_repository.cpp
    src/packs/pack_selection_model.cpp
    src/packs/mod_packs.cpp
    src/packs/server_packs.cpp
    src/world/level_summary.cpp
    src/world/new_world.cpp
    src/world/flat_settings.cpp
    src/game/debug_entries.cpp
    src/game/debug_screens.cpp
    src/game/game_session_f3.cpp
    src/world/vanilla_world.cpp
    src/world/block_registry.cpp
    src/world/item_registry.cpp
    src/world/item_stack.cpp
    src/world/inventory.cpp
    src/world/recipes.cpp
    src/world/components.cpp
    src/world/bundle.cpp
    src/world/recipes_special.cpp
    src/world/menu.cpp
    src/world/chunk.cpp
    src/world/light.cpp
    src/world/copper_golem.cpp
    src/world/decoration.cpp
    src/world/features.cpp
    src/world/proto_window.cpp
    src/world/feature_tree.cpp
    src/world/feature_kinds.cpp
    src/world/feature_helpers.cpp
    src/world/feature_simple.cpp
    src/world/feature_ores.cpp
    src/world/feature_caves.cpp
    src/world/feature_dripstone.cpp
    src/world/feature_large_dripstone.cpp
    src/world/feature_end.cpp
    src/world/feature_nether.cpp
    src/world/feature_geology.cpp
    src/world/feature_lake.cpp
    src/world/feature_iceberg.cpp
    src/world/feature_sculk.cpp
    src/world/feature_coral.cpp
    src/world/feature_extra.cpp
    src/world/feature_structure.cpp
    src/world/structures.cpp
    src/world/structure_lod.cpp
    src/world/structure_stronghold.cpp
    src/world/structure_nether_end.cpp
    src/world/data_packs.cpp
    src/world/structure_buildings.cpp
    src/world/structure_mansion.cpp
    src/world/structure_monument.cpp
    src/world/structure_piece.cpp
    src/world/structure_temples.cpp
    src/world/structure_templates.cpp
    src/world/structure_fortress.cpp
    src/world/structure_mineshaft.cpp
    src/world/terrain.cpp
    src/world/mesher.cpp
    src/world/level_info.cpp
    src/world/player.cpp
    src/world/player_movement.cpp
    src/world/boat.cpp
    src/world/minecart.cpp
    src/world/item_entity.cpp
    src/world/xp_orb.cpp
    src/world/display.cpp
    src/world/sign.cpp
    src/world/structure_block.cpp
    src/world/structure_block_files.cpp
    src/world/mod_entity.cpp
    src/world/day_cycle.cpp
    src/world/weather.cpp
    src/world/cauldron.cpp
    src/world/powder_snow.cpp
    src/world/mob.cpp
    src/world/mob_save.cpp
    src/world/mob_shots.cpp
    src/world/mob_species.cpp
    src/world/mob_tick.cpp
    src/world/breeding.cpp
    src/world/mob_path.cpp
    src/world/mount.cpp
    src/world/villager_breeding.cpp
    src/world/villager_gossip.cpp
    src/world/mob_spawn.cpp
    src/world/mob_special.cpp
    src/world/mob_dragon.cpp
    src/world/mob_goals.cpp
    src/world/spawn_tables.cpp
    src/world/wither_summon.cpp
    src/world/random_ticks.cpp
    src/world/plant_ticks.cpp
    src/world/block_growth.cpp
    src/world/block_ageing.cpp
    src/world/nether_decoration.cpp
    src/world/world_save.cpp
    src/world/maps.cpp
    src/world/books.cpp
    src/world/block_containers.cpp
    src/world/container_access.cpp
    src/world/collision_shapes.cpp
    src/world/block_outlines.cpp
    src/world/block_stacking.cpp
    src/world/block_support.cpp
    src/world/block_tags.cpp
    src/world/tag_index.cpp
    src/world/block_behaviours.cpp
    src/world/block_physics.cpp
    src/world/projectile_hits.cpp
    src/world/bubble_column.cpp
    src/world/scaffolding.cpp
    src/world/redstone.cpp
    src/world/analog_output.cpp
    src/world/dispenser.cpp
    src/world/loot.cpp
    src/world/melee.cpp
    src/world/trading.cpp
    src/world/potions.cpp
    src/world/enchantments.cpp
    src/world/anvil.cpp
    src/world/stations.cpp
    src/world/chunk_cache.cpp
    src/world/lod_store.cpp
    src/world/raycast.cpp
    src/world/mod_world.cpp
    src/world/water_fog.cpp
    src/world/fluids.cpp
    src/render/block_models.cpp
    src/render/block_icons.cpp
    src/render/hand_renderer.cpp
    src/render/post_effect.cpp
    src/render/banner_art.cpp
    src/render/item_icons.cpp
    src/render/entity_model.cpp
    src/render/player_preview.cpp
    src/render/player_body.cpp
    src/render/mob_renderer.cpp
    src/render/mob_anim.cpp
    src/render/keyframe_animation.cpp
    src/render/mob_animation_tables.cpp
    src/render/world_renderer.cpp
    src/render/lod_renderer.cpp
    src/render/sprite_renderer.cpp
    src/render/async_cull.cpp
    src/render/particle_kinds.cpp
    src/render/particle_system.cpp
    src/render/particle_emitters.cpp
    src/render/mod_world_draw.cpp
    src/world/server_list.cpp
    src/worldgen/random.cpp
    src/worldgen/json_tree.cpp
    src/render/world_renderer_draw.cpp
    src/render/world_renderer_edit.cpp
    src/worldgen/noise.cpp
    src/worldgen/random_state.cpp
    src/worldgen/density.cpp
    src/worldgen/density_build.cpp
    src/worldgen/beardifier.cpp
    src/worldgen/noise_router.cpp
    src/worldgen/biome.cpp
    src/worldgen/aquifer.cpp
    src/worldgen/legacy_noise.cpp
    src/worldgen/material.cpp
    src/worldgen/overworld_generator.cpp
    src/worldgen/underground.cpp
    src/worldgen/nether_carver.cpp
    src/worldgen/lod_surface.cpp
    src/worldgen/lod_real.cpp
    src/worldgen/lod_trees.cpp
    src/worldgen/structure_template.cpp
    src/worldgen/structure_place.cpp
    src/worldgen/structure_jigsaw.cpp
    src/worldgen/structure_jigsaw_place.cpp
    src/worldgen/structure_mineshaft.cpp
    src/worldgen/structure_mineshaft_place.cpp
    src/worldgen/structure_placement.cpp
    src/worldgen/structure_rings.cpp
    src/worldgen/structure_stronghold.cpp
    src/worldgen/structure_stronghold_place.cpp
    src/worldgen/java_random.cpp
    src/net/server_pinger.cpp
    src/net/lan_scanner.cpp
    src/net/connection.cpp
    src/net/protocol_data.cpp
    src/net/multiplayer_client.cpp
    src/net/crypto.cpp
    src/net/session_auth.cpp
    src/net/last_seen.cpp
    src/net/skin_fetcher.cpp
    src/net/server_commands.cpp
    src/net/resource_pack.cpp
    src/net/server_pack_downloader.cpp
    src/shaderpacks/modrinth.cpp
    src/audio/vorbis_impl.c
    src/audio/miniaudio_impl.cpp
    src/audio/ogg.cpp
    src/audio/audio_engine.cpp
    src/audio/sound_registry.cpp
    src/audio/sound_system.cpp
    src/audio/music_manager.cpp
    src/game/panorama.cpp
    src/game/edition_badge.cpp
    src/game/splash_manager.cpp
    src/game/title_screen.cpp
    src/game/options_screen.cpp
    src/game/touch_controls.cpp
    src/game/now_playing_toast.cpp
    src/game/advancement_toast.cpp
    src/game/tutorial.cpp
    src/game/menu_background.cpp
    src/game/game_options.cpp
    src/game/key_mappings.cpp
    src/game/game_options_screen.cpp
    src/game/options_screens.cpp
    src/game/options_video_screens.cpp
    src/game/advancements.cpp
    src/game/progress_screens.cpp
    src/game/language_screen.cpp
    src/game/select_world_screen.cpp
    src/game/key_binds_screen.cpp
    src/game/game_session.cpp
    src/game/in_game_screen.cpp
    src/game/mod_screen.cpp
    src/game/mod_screens.cpp
    src/game/death_screen.cpp
    src/game/win_screen.cpp
    src/game/lighting_audit.cpp
    src/game/vanilla_compare.cpp
    src/game/chat.cpp
    src/game/chat_screen.cpp
    src/game/gamemode_switcher_screen.cpp
    src/game/spectator_gui.cpp
    src/game/game_session_spectator.cpp
    src/game/block_placement.cpp
    src/game/mining.cpp
    src/game/command_tree.cpp
    src/game/selector.cpp
    src/game/snbt.cpp
    src/game/text_component.cpp
    src/game/game_commands.cpp
    src/game/game_commands_team.cpp
    src/game/game_commands_save.cpp
    src/game/game_commands_server.cpp
    src/game/game_commands_world.cpp
    src/game/game_commands_compute.cpp
    src/game/game_commands_dialog.cpp
    src/game/dialog_screen.cpp
    src/game/social_screen.cpp
    src/game/saved_hotbars.cpp
    src/game/game_commands_data.cpp
    src/game/game_commands_function.cpp
    src/game/game_commands_item.cpp
    src/game/game_commands_border.cpp
    src/game/game_rules.cpp
    src/game/overlays.cpp
    src/game/subtitles.cpp
    src/game/creative_tabs.cpp
    src/game/creative_inventory.cpp
    src/game/item_names.cpp
    src/game/item_tooltip.cpp
    src/game/game_session_player.cpp
    src/game/game_session_hoppers.cpp
    src/game/game_session_contact.cpp
    src/game/game_session_pistons.cpp
    src/game/game_session_conduits.cpp
    src/game/game_session_trials.cpp
    src/game/game_session_raids.cpp
    src/game/game_session_sculk.cpp
    src/game/game_session_sculk_spread.cpp
    src/game/game_session_bees.cpp
    src/game/game_session_arrows.cpp
    src/game/game_session_geysers.cpp
    src/game/game_session_golems.cpp
    src/game/game_session_boats.cpp
    src/game/game_session_minecarts.cpp
    src/game/game_session_fishing.cpp
    src/game/game_session_potions.cpp
    src/game/game_session_ambient.cpp
    src/game/game_session_thrown.cpp
    src/game/game_session_blockuse.cpp
    src/game/game_session_interact.cpp
    src/game/game_session_hanging.cpp
    src/game/game_session_stands.cpp
    src/game/game_session_dimensions.cpp
    src/game/game_session_portals.cpp
    src/game/game_session_dragon.cpp
    src/game/game_session_music.cpp
    src/game/game_session_brush.cpp
    src/game/game_session_buckets.cpp
    src/game/game_session_creaking.cpp
    src/game/game_session_cushion.cpp
    src/game/game_session_mannequin.cpp
    src/game/game_session_sulfur.cpp
    src/game/game_session_dispensers.cpp
    src/game/game_session_remote.cpp
    src/game/game_session_blocks.cpp
    src/game/game_session_tutorial.cpp
    src/game/game_session_containers.cpp
    src/game/game_session_spawners.cpp
    src/game/game_session_trading.cpp
    src/game/game_session_animals.cpp
    src/game/game_session_riding.cpp
    src/game/game_session_enchanting.cpp
    src/game/game_session_anvil.cpp
    src/game/game_session_stations.cpp
    src/game/game_session_use.cpp
    src/game/game_session_projectiles.cpp
    src/game/game_session_effects.cpp
    src/game/game_session_weather.cpp
    src/game/game_session_render.cpp
    src/game/game_session_displays.cpp
    src/game/game_session_signs.cpp
    src/game/game_session_structure_blocks.cpp
    src/game/game_session_mod_entities.cpp
    src/game/game_session_mod_screens.cpp
    src/game/wasm_mod_screen.cpp
    src/game/fps_test.cpp
    src/game/game_session_debug.cpp
    src/game/game_session_mods.cpp
    src/game/game_session_mod_world.cpp
    src/game/mod_content_apply.cpp
    src/game/mod_registration.cpp
    src/game/mod_player.cpp
    src/game/mods_screen.cpp
    src/game/item_render.cpp
    src/game/container_screen.cpp
    src/game/inventory_screen.cpp
    src/game/horse_screen.cpp
    src/game/recipe_book.cpp
    src/game/recipe_book_panel.cpp
    src/game/create_world_screen.cpp
    src/game/world_type_screens.cpp
    src/game/data_pack_screen.cpp
    src/game/edit_world_screen.cpp
    src/game/sign_edit_screen.cpp
    src/game/command_edit_screen.cpp
    src/game/structure_block_edit_screen.cpp
    src/game/game_session_structure_edit.cpp
    src/game/falcon_extras_screen.cpp
    src/game/join_multiplayer_screen.cpp
    src/game/server_screens.cpp
    src/game/safety_screen.cpp
    src/game/disconnected_screen.cpp
    src/game/remote_menu.cpp
    src/game/remote_container_screen.cpp
    src/game/sound_options_screen.cpp
    src/game/pack_selection_screen.cpp
)
add_library(falcon::core ALIAS falcon_core)
if(WIN32)
    # server status pings: sockets and the SRV lookup; the login of a server in online mode: RSA, AES, SHA; a server's resource packs: the download
    target_link_libraries(falcon_core PUBLIC ws2_32 dnsapi advapi32 winhttp)
    # The crypto is CNG (bcrypt.dll) on Windows Vista and later and CryptoAPI (advapi32, in the link line above) on Windows XP/Vista-less
    # systems: bcrypt.dll is loaded at run time so nothing imports from it and the executables still start on Windows XP.
elseif(APPLE)
    target_link_libraries(falcon_core PUBLIC resolv)  # the SRV lookup (res_query, in libresolv)
    # miniaudio plays through CoreAudio there, which is these frameworks; nothing else has to be installed.
    target_link_libraries(falcon_core PRIVATE "-framework CoreAudio" "-framework AudioToolbox" "-framework CoreFoundation" "-framework CoreMIDI")
elseif(NOT ANDROID)
    target_link_libraries(falcon_core PUBLIC resolv)  # the SRV lookup (res_query: in libc since glibc 2.34, in libresolv before)
endif()
target_link_libraries(falcon_core
    PUBLIC  falcon_ui
    PRIVATE falcon_stb falcon_warnings
)
# Most of the time a file of the game takes to compile is spent reading headers (6 s of 7.5), so they are compiled once. The
# files that include GameSession have a header of their own with it in (7.5 s -> 3.3 s each), in a target of their own: a change of
# game_session.hpp then rebuilds that header and them, not everything. MinGW 64-bit only, where it was measured.
if(FALCON_PCH AND MINGW AND CMAKE_SIZEOF_VOID_P EQUAL 8)
    set(_falcon_pch_headers
        <algorithm> <array> <atomic> <chrono> <cmath> <cstdint> <cstdlib> <cstring> <deque> <filesystem> <functional> <map>
        <memory> <mutex> <optional> <set> <span> <string> <string_view> <thread> <unordered_map> <unordered_set> <utility> <variant> <vector>
        <nlohmann/json.hpp>)
    get_target_property(_falcon_all_sources falcon_core SOURCES)
    set(_falcon_core_sources "")
    set(_falcon_session_sources "")
    foreach(_source IN LISTS _falcon_all_sources)
        file(STRINGS "${_source}" _uses_session REGEX "#include \"falcon/game/game_session\\.hpp\"")
        if(_uses_session)
            list(APPEND _falcon_session_sources "${_source}")
        else()
            list(APPEND _falcon_core_sources "${_source}")
        endif()
    endforeach()
    set_target_properties(falcon_core PROPERTIES SOURCES "${_falcon_core_sources}")
    add_library(falcon_session OBJECT ${_falcon_session_sources})
    target_link_libraries(falcon_session PRIVATE falcon_ui falcon_stb falcon_warnings)
    target_sources(falcon_core PRIVATE $<TARGET_OBJECTS:falcon_session>)
    # (falcon_core also has a C file, which must not be given C++ headers)
    foreach(_falcon_header IN LISTS _falcon_pch_headers)
        string(REPLACE ">" "$<ANGLE-R>" _falcon_header "${_falcon_header}")
        target_precompile_headers(falcon_core PRIVATE "$<$<COMPILE_LANGUAGE:CXX>:${_falcon_header}>")
    endforeach()
    target_precompile_headers(falcon_session PRIVATE ${_falcon_pch_headers} "${CMAKE_CURRENT_SOURCE_DIR}/include/falcon/game/game_session.hpp")
    target_compile_options(falcon_core PRIVATE $<$<COMPILE_LANGUAGE:CXX>:-fpch-preprocess>)
    target_compile_options(falcon_session PRIVATE -fpch-preprocess)
endif()

# miniaudio: only the playback device API (we decode with stb_vorbis and mix ourselves). These
# change struct layouts, so they live here and every file that includes miniaudio.h sees the same
# list. On Windows only WASAPI (with WinMM as a fallback) is compiled, which also makes the
# single-file implementation compile much faster.
target_compile_definitions(falcon_core PRIVATE
    MA_NO_DECODING MA_NO_ENCODING MA_NO_GENERATION MA_NO_ENGINE MA_NO_RESOURCE_MANAGER
    MA_NO_NODE_GRAPH)
if(WIN32)
    target_compile_definitions(falcon_core PRIVATE
        MA_ENABLE_ONLY_SPECIFIC_BACKENDS MA_ENABLE_WASAPI MA_ENABLE_WINMM)
elseif(APPLE)
    target_compile_definitions(falcon_core PRIVATE
        MA_ENABLE_ONLY_SPECIFIC_BACKENDS MA_ENABLE_COREAUDIO)  # (one backend to compile, as on Windows)
endif()
# Third-party single-file implementations: not ours to fix warnings in.
if(MSVC)
    set_source_files_properties(src/audio/vorbis_impl.c src/audio/miniaudio_impl.cpp
                                PROPERTIES COMPILE_OPTIONS "/w")
else()
    set_source_files_properties(src/audio/vorbis_impl.c src/audio/miniaudio_impl.cpp
                                PROPERTIES COMPILE_OPTIONS "-w")
endif()
# Terrain generation is bit-exact with the game's float arithmetic: never fuse a multiply and an add (GCC contracts
# by default), never use -ffast-math.
if(MSVC)
    set_source_files_properties(src/worldgen/noise.cpp src/worldgen/density.cpp src/worldgen/density_build.cpp src/worldgen/noise_router.cpp
                                src/worldgen/biome.cpp src/worldgen/aquifer.cpp src/worldgen/legacy_noise.cpp src/worldgen/material.cpp
                                src/worldgen/overworld_generator.cpp src/worldgen/underground.cpp src/worldgen/nether_carver.cpp
                                PROPERTIES COMPILE_OPTIONS "/fp:strict")
else()
    set_source_files_properties(src/worldgen/noise.cpp src/worldgen/density.cpp src/worldgen/density_build.cpp src/worldgen/noise_router.cpp
                                src/worldgen/biome.cpp src/worldgen/aquifer.cpp src/worldgen/legacy_noise.cpp src/worldgen/material.cpp
                                src/worldgen/overworld_generator.cpp src/worldgen/underground.cpp src/worldgen/nether_carver.cpp
                                PROPERTIES COMPILE_OPTIONS "-ffp-contract=off")
endif()

# ---------------------------------------------------------------------------
# Executable
# ---------------------------------------------------------------------------
if(ANDROID)
    # The game inside the app: main() runs on a thread the app starts (android/native/game_jni.cpp), and it is the licensed client.
    add_library(falcon_client SHARED src/main.cpp android/native/game_jni.cpp)
    set_source_files_properties(src/main.cpp PROPERTIES COMPILE_DEFINITIONS "main=falconMain")
    target_compile_definitions(falcon_client PRIVATE FALCON_REQUIRE_OWNERSHIP=1)
    set_target_properties(falcon_client PROPERTIES OUTPUT_NAME "falcon_game")
else()
    add_executable(falcon_client src/main.cpp)
    set_target_properties(falcon_client PROPERTIES OUTPUT_NAME "Falcon")
endif()
target_link_libraries(falcon_client PRIVATE falcon::core falcon_warnings)

if(MINGW)
    # Ship a self-contained exe: no dependency on the MinGW runtime DLLs being on PATH.
    target_link_options(falcon_client PRIVATE -static)
elseif(UNIX AND CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    # Linux: the C++ runtime goes inside the program, so it does not need the (newer) libstdc++ of the machine that built it. glibc stays dynamic.
    target_link_options(falcon_client PRIVATE -static-libstdc++ -static-libgcc)
endif()
if(NOT MSVC)
    # Release: strip symbols from the shipped exe (a large part of its size).
    if(FALCON_STRIP)
        target_link_options(falcon_client PRIVATE $<$<CONFIG:Release>:-s>)
    endif()
endif()
falcon_windows_link_options(falcon_client)

# Every build ends by replacing dist/ with the fresh game, wherever the intermediates live.
set(FALCON_DIST_DIR "${CMAKE_CURRENT_SOURCE_DIR}/dist" CACHE PATH "Where the finished game is placed")
if(NOT ANDROID)
    add_custom_command(TARGET falcon_client POST_BUILD
        COMMAND "${CMAKE_COMMAND}"
                "-DDIST_DIR=${FALCON_DIST_DIR}"
                "-DEXE=$<TARGET_FILE:falcon_client>"
                -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/UpdateDist.cmake"
        COMMENT "Replacing dist/ with the new build"
        VERBATIM
    )
endif()

# No terminal window behind the game. (main() keeps working: the linker's entry point calls it.)
if(WIN32 AND NOT FALCON_CONSOLE)
    if(MSVC)
        target_link_options(falcon_client PRIVATE /SUBSYSTEM:WINDOWS /ENTRY:mainCRTStartup)
    else()
        target_link_options(falcon_client PRIVATE -mwindows)
    endif()
endif()

# The Falcon mark (the red "F" on nothing at all) is packed into the program as bytes, so the client's own screens
# can draw it beside the name: resources/falcon_mark.png -> a generated source file. It is the same picture the
# launcher shows and the exe's icon is cut from, at a size that is right for the GUI (see include/falcon/game/falcon_mark.hpp).
# (cross-compiling, a tool that runs during the build has to come from the build machine: -DFALCON_HOST_MAKE_BLOB=<it>)
if(ANDROID)
    set(_falcon_make_blob "${FALCON_HOST_MAKE_BLOB}")
else()
    add_executable(falcon_make_blob tools/make_blob.cpp)
    set(_falcon_make_blob falcon_make_blob)
endif()
set(FALCON_MARK_CPP "${CMAKE_CURRENT_BINARY_DIR}/falcon_mark_data.cpp")
add_custom_command(
    OUTPUT "${FALCON_MARK_CPP}"
    COMMAND ${_falcon_make_blob} "${CMAKE_CURRENT_SOURCE_DIR}/resources/falcon_mark.png" "${FALCON_MARK_CPP}"
            "falcon/game/falcon_mark.hpp" "falcon::kFalconMarkPng" "falcon::kFalconMarkPngSize"
    DEPENDS ${_falcon_make_blob} "${CMAKE_CURRENT_SOURCE_DIR}/resources/falcon_mark.png"
    COMMENT "Packing the Falcon mark into the client"
    VERBATIM
)
target_sources(falcon_core PRIVATE "${FALCON_MARK_CPP}")

# The exe's own icon (Explorer, the pinned taskbar shortcut) and the window's title-bar / taskbar icon are
# the Falcon logo: resources/falcon_icon.png is scaled to the standard icon sizes at build time and packed
# into an .ico that is linked into the exe as a resource, together with the file's version information
# (the name Task Manager and the file's Properties dialog show).
if(WIN32)
    set(FALCON_ICON_PNG "${CMAKE_CURRENT_SOURCE_DIR}/resources/falcon_icon.png")
    add_executable(falcon_make_ico tools/make_ico.cpp)
    target_link_libraries(falcon_make_ico PRIVATE falcon_stb)
    set(FALCON_ICO "${CMAKE_CURRENT_BINARY_DIR}/falcon_icon.ico")
    add_custom_command(
        OUTPUT "${FALCON_ICO}"
        COMMAND falcon_make_ico "${FALCON_ICO}" "${FALCON_ICON_PNG}"
        DEPENDS falcon_make_ico "${FALCON_ICON_PNG}"
        COMMENT "Building the Falcon app icon"
        VERBATIM
    )
    # GLFW looks for a resource named GLFW_ICON for its window class, and Explorer shows the first icon in
    # the exe, which is this one. (The window also asks for its icon sizes by name at run time.)
    set(FALCON_RC "${CMAKE_CURRENT_BINARY_DIR}/falcon.rc")
    file(WRITE "${FALCON_RC}"
"GLFW_ICON ICON \"${FALCON_ICO}\"

1 VERSIONINFO
FILEVERSION ${PROJECT_VERSION_MAJOR},${PROJECT_VERSION_MINOR},${PROJECT_VERSION_PATCH},0
PRODUCTVERSION ${PROJECT_VERSION_MAJOR},${PROJECT_VERSION_MINOR},${PROJECT_VERSION_PATCH},0
{
    BLOCK \"StringFileInfo\"
    {
        BLOCK \"040904B0\"
        {
            VALUE \"FileDescription\", \"Falcon\"
            VALUE \"ProductName\", \"Falcon\"
            VALUE \"InternalName\", \"Falcon\"
            VALUE \"OriginalFilename\", \"Falcon.exe\"
            VALUE \"FileVersion\", \"${PROJECT_VERSION}\"
            VALUE \"ProductVersion\", \"${PROJECT_VERSION}\"
            VALUE \"CompanyName\", \"Falcon project\"
            VALUE \"LegalCopyright\", \"Copyright (c) 2026 Literal and the Falcon contributors. GPL-3.0.\"
            VALUE \"Comments\", \"https://github.com/itarqos5/Falcon\"
        }
    }
    BLOCK \"VarFileInfo\"
    {
        VALUE \"Translation\", 0x409, 1200
    }
}
")
    set_source_files_properties("${FALCON_RC}" PROPERTIES OBJECT_DEPENDS "${FALCON_ICO}")
    # Compiled in its own target so windres gets no -I flags: it splits quoted include paths
    # at spaces, which breaks when the checkout lives in a folder with a space in its name.
    add_library(falcon_rc OBJECT "${FALCON_RC}")
    # (the launcher's resource file uses the same icon file)
    add_custom_target(falcon_icon DEPENDS "${FALCON_ICO}")
    target_sources(falcon_client PRIVATE $<TARGET_OBJECTS:falcon_rc>)
endif()

# The client that goes into the launcher: the same game, but it only starts for an account that owns Minecraft: Java Edition. The launcher gives it the account's
# Minecraft access token and the client asks Mojang's servers about it itself (src/platform/ownership.cpp), so the check cannot be passed with a made-up answer. The
# Falcon.exe in dist/ has no such check, for development, tests and screenshots; anyone who builds Falcon from source can build either (it is a licence check, not
# copy protection). Built only as part of the launcher: cmake --build --preset launcher.
if(NOT ANDROID)
add_executable(falcon_client_licensed EXCLUDE_FROM_ALL src/main.cpp)
target_compile_definitions(falcon_client_licensed PRIVATE FALCON_REQUIRE_OWNERSHIP=1)
target_link_libraries(falcon_client_licensed PRIVATE falcon::core falcon_warnings)
set_target_properties(falcon_client_licensed PROPERTIES OUTPUT_NAME "Falcon" RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/licensed")
if(MINGW)
    target_link_options(falcon_client_licensed PRIVATE -static)
elseif(UNIX AND CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    target_link_options(falcon_client_licensed PRIVATE -static-libstdc++ -static-libgcc)
endif()
if(NOT MSVC)
    if(FALCON_STRIP)
        target_link_options(falcon_client_licensed PRIVATE $<$<CONFIG:Release>:-s>)
    endif()
endif()
falcon_windows_link_options(falcon_client_licensed)
if(WIN32 AND NOT FALCON_CONSOLE)
    if(MSVC)
        target_link_options(falcon_client_licensed PRIVATE /SUBSYSTEM:WINDOWS /ENTRY:mainCRTStartup)
    else()
        target_link_options(falcon_client_licensed PRIVATE -mwindows)
    endif()
endif()
if(TARGET falcon_rc)
    target_sources(falcon_client_licensed PRIVATE $<TARGET_OBJECTS:falcon_rc>)
endif()
endif()  # NOT ANDROID

# Linked as an object file into each exe, so that its symbols win over those of the import libraries.
if(FALCON_WIN2000 AND MINGW)
    add_library(falcon_win2k OBJECT src/compat/win2k_imports.cpp)
    target_link_libraries(falcon_win2k PRIVATE falcon_warnings)
    target_sources(falcon_client PRIVATE $<TARGET_OBJECTS:falcon_win2k>)
    target_sources(falcon_client_licensed PRIVATE $<TARGET_OBJECTS:falcon_win2k>)
endif()

# ---------------------------------------------------------------------------
# Tests
# ---------------------------------------------------------------------------
if(FALCON_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()

# ---------------------------------------------------------------------------
# The launcher: a native window with a React UI in the system's web view (WebView2 on Windows, WebKitGTK on Linux). Not part of the ordinary build (it needs Node, and builds
# the game first): cmake --build --preset launcher. See launcher/README.md.
# ---------------------------------------------------------------------------
if(WIN32 OR APPLE)
    set(_falcon_launcher_default ON)
else()
    set(_falcon_launcher_default OFF)  # (on Linux it needs GTK and WebKitGTK to be installed, which the game does not: ask for it with -DFALCON_BUILD_LAUNCHER=ON)
endif()
option(FALCON_BUILD_LAUNCHER "Make the launcher target available (cmake --build --preset launcher)" ${_falcon_launcher_default})
if(FALCON_BUILD_LAUNCHER)
    add_subdirectory(launcher)
endif()

