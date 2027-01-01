# Falcon Launcher: a native app (C++20). On Windows it draws its own interface (src/ui/); on Linux and a Mac the interface is a React app shown by the
# system's web view (WebKitGTK, WKWebView). Windows uses its WebView2 only for Microsoft's sign-in page.
#
#   cmake --build --preset launcher        builds dist-launcher/FalconLauncher(.exe) (and the client, and off Windows the UI, it embeds)
#
# Not part of the ordinary build: it builds the game first, and off Windows needs Node (for the React UI). See launcher/README.md.
if(NOT WIN32 AND NOT UNIX)
    return()
endif()

# The Microsoft account's Azure application (client) id. Without one the launcher builds and runs but cannot sign anyone in: see
# launcher/README.md ("Registering the Azure app"). It can also be given at run time (FALCON_MS_CLIENT_ID, or launcher.json).
set(FALCON_LAUNCHER_MS_CLIENT_ID "" CACHE STRING "Azure application (client) id used for the Microsoft sign-in")

# The publisher the embedded client's Authenticode signature must be from, once releases are signed:
#   cmake --preset release -DFALCON_LAUNCHER_PUBLISHER="Falcon project"
# Left empty (the default, and every build made before a certificate exists) any valid signature is accepted, and an unsigned client is reported in
# the log and allowed. It has to match the signer name the certificate shows, which is what verifyFileSignature() reads.
set(FALCON_LAUNCHER_PUBLISHER "" CACHE STRING "Authenticode signer the Falcon client must be signed by (empty: any valid signature; unsigned allowed)")

# ---------------------------------------------------------------------------
# WebView2 SDK (Windows): the headers and the 190 KB loader DLL (which finds the runtime Windows already has).
# ---------------------------------------------------------------------------
if(WIN32)
    set(FALCON_WEBVIEW2_VERSION 1.0.4314.35)
    FetchContent_Declare(webview2
        URL           https://api.nuget.org/v3-flatcontainer/microsoft.web.webview2/${FALCON_WEBVIEW2_VERSION}/microsoft.web.webview2.${FALCON_WEBVIEW2_VERSION}.nupkg
        URL_HASH      SHA256=90778DEB1B77E36292828B4B5833C9255C27533F40E0DDD55891AE718944EDC4
        DOWNLOAD_NAME microsoft.web.webview2.${FALCON_WEBVIEW2_VERSION}.zip
    )
    FetchContent_MakeAvailable(webview2)
    set(WV2_INCLUDE "${webview2_SOURCE_DIR}/build/native/include")
    # The 32-bit launcher is the one for Windows 2000 and 32-bit XP (there is no 64-bit Windows 2000).
    if(CMAKE_SIZEOF_VOID_P EQUAL 4)
        set(FALCON_NATIVE_ARCH x86)
    else()
        set(FALCON_NATIVE_ARCH x64)
    endif()
    set(WV2_LOADER  "${webview2_SOURCE_DIR}/build/native/${FALCON_NATIVE_ARCH}/WebView2Loader.dll")

    # The native UI draws with Skia and shapes text with HarfBuzz: SkiaSharp's builds of them (MIT; the libraries themselves BSD and MIT), Skia
    # milestone 159, which is what the Chromium of today's WebView2 draws with. Carried zipped in the exe and unpacked on the player's PC.
    function(falcon_fetch_native name package version hash dll)
        FetchContent_Declare(${name}
            URL           https://api.nuget.org/v3-flatcontainer/${package}/${version}/${package}.${version}.nupkg
            URL_HASH      SHA256=${hash}
            DOWNLOAD_NAME ${package}.${version}.zip)
        FetchContent_MakeAvailable(${name})
        set(zip "${CMAKE_CURRENT_BINARY_DIR}/${dll}.zip")
        if(NOT EXISTS "${zip}")
            execute_process(COMMAND "${CMAKE_COMMAND}" -E tar cf "${zip}" --format=zip ${dll} WORKING_DIRECTORY "${${name}_SOURCE_DIR}/runtimes/win-${FALCON_NATIVE_ARCH}/native" COMMAND_ERROR_IS_FATAL ANY)
        endif()
    endfunction()
    if(FALCON_NATIVE_ARCH STREQUAL "x64")  # (32-bit always draws with the 2019 release below)
    falcon_fetch_native(skiasharp skiasharp.nativeassets.win32 4.159.0 a0cdf3230afccac5200eb4a982c9dfb203b599606e07a307f5554f98cc876b74 libSkiaSharp.dll)
    endif()
    falcon_fetch_native(harfbuzzsharp harfbuzzsharp.nativeassets.win32 15.0.0.100 e50fc6fba69db07dcea3ae33939a03709a0a0c7f4693184c3d4ad9071a6c8027 libHarfBuzzSharp.dll)
    # Windows XP draws with the 2019 release (src/ui/xp.hpp): the current one needs Vista.
    FetchContent_Declare(skiasharp_xp
        URL           https://api.nuget.org/v3-flatcontainer/skiasharp/1.68.0/skiasharp.1.68.0.nupkg
        URL_HASH      SHA256=a2314b21c582401d637df24c50f5570cfd0a6cf17b0056768745c693b8d3fd6e
        DOWNLOAD_NAME skiasharp.1.68.0.zip)
    FetchContent_MakeAvailable(skiasharp_xp)
    if(NOT EXISTS "${CMAKE_CURRENT_BINARY_DIR}/libSkiaSharp-xp.dll.zip")
        execute_process(COMMAND "${CMAKE_COMMAND}" -E tar cf "${CMAKE_CURRENT_BINARY_DIR}/libSkiaSharp-xp.dll.zip" --format=zip libSkiaSharp.dll
                        WORKING_DIRECTORY "${skiasharp_xp_SOURCE_DIR}/runtimes/win-${FALCON_NATIVE_ARCH}/native" COMMAND_ERROR_IS_FATAL ANY)
    endif()
endif()

# ---------------------------------------------------------------------------
# The logic (no window): HTTP, sign-in, game files, setup, the controller the UI talks to. Tested on its own.
# ---------------------------------------------------------------------------
add_library(falcon_launcher_core STATIC EXCLUDE_FROM_ALL
    src/util.cpp
    src/url.cpp
    src/sha1.cpp
    src/secure_store.cpp
    src/auth.cpp
    src/game_files.cpp
    src/setup.cpp
    src/update.cpp
    src/app.cpp
    src/avatar.cpp
    src/mods.cpp
    "${CMAKE_SOURCE_DIR}/src/mods/mod_info.cpp"
    "${CMAKE_SOURCE_DIR}/src/mods/optimization_mods.cpp"
    "${CMAKE_SOURCE_DIR}/src/assets/zip_archive.cpp"
    "${CMAKE_SOURCE_DIR}/src/platform/mapped_file.cpp"
)
target_include_directories(falcon_launcher_core PUBLIC src "${CMAKE_SOURCE_DIR}/include")
target_compile_definitions(falcon_launcher_core PUBLIC
    FALCON_LAUNCHER_MS_CLIENT_ID="${FALCON_LAUNCHER_MS_CLIENT_ID}"
    FALCON_LAUNCHER_PUBLISHER="${FALCON_LAUNCHER_PUBLISHER}"
    FALCON_LAUNCHER_VERSION="${PROJECT_VERSION}")
target_link_libraries(falcon_launcher_core PUBLIC nlohmann_json::nlohmann_json falcon_stb falcon_warnings falcon_core)
if(WIN32)
    target_sources(falcon_launcher_core PRIVATE src/http.cpp src/http_posix.cpp)  # WinHTTP, and HTTP over Falcon's own TLS for XP
    target_compile_definitions(falcon_launcher_core PUBLIC UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0A00)
    # (wintrust: the Authenticode check of the extracted client and of the WebView2 installer, src/setup.cpp; version: the version of a
    #  launcher file, src/update.cpp)
    target_link_libraries(falcon_launcher_core PUBLIC winhttp crypt32 ole32 shell32 shlwapi uuid advapi32 wintrust version)  # (bcrypt.dll is loaded at run time: see include/falcon/platform/bcrypt_runtime.hpp)
else()
    # HTTP/1.1 over OpenSSL (the part the game shares: src/platform/tls_http.cpp), SHA-1 and SHA-256 on OpenSSL, the folders by system.
    find_package(Threads REQUIRED)
    find_package(OpenSSL 1.1.1 REQUIRED)
    target_sources(falcon_launcher_core PRIVATE
        src/http_posix.cpp
        "${CMAKE_SOURCE_DIR}/src/platform/tls_http.cpp"
        "${CMAKE_SOURCE_DIR}/src/platform/http1.cpp"
        "${CMAKE_SOURCE_DIR}/src/platform/dirs.cpp")
    target_link_libraries(falcon_launcher_core PUBLIC OpenSSL::SSL OpenSSL::Crypto Threads::Threads ${CMAKE_DL_LIBS})
endif()

if(ANDROID)
    # The app's launcher half: the same logic, behind the Java activity that shows the UI (android/).
    add_library(falcon_launcher SHARED "${CMAKE_SOURCE_DIR}/android/native/launcher_jni.cpp")
    target_link_libraries(falcon_launcher PRIVATE falcon_launcher_core)
    # CI runs this on an emulator: can the launcher's own HTTPS reach the servers signing in needs?
    add_executable(falcon_tls_probe EXCLUDE_FROM_ALL "${CMAKE_SOURCE_DIR}/android/native/tls_probe.cpp")
    target_link_libraries(falcon_tls_probe PRIVATE falcon_launcher_core)
    return()
endif()

# ---------------------------------------------------------------------------
# The React UI (Linux and macOS): built by Vite into ONE html file (script and styles inline), which the program carries and serves from memory.
# ---------------------------------------------------------------------------
find_program(FALCON_NPM npm)
set(UI_DIR  "${CMAKE_CURRENT_SOURCE_DIR}/ui")
set(UI_DIST "${CMAKE_CURRENT_BINARY_DIR}/ui")
file(GLOB_RECURSE UI_SOURCES CONFIGURE_DEPENDS "${UI_DIR}/src/*" "${UI_DIR}/index.html" "${UI_DIR}/vite.config.ts" "${UI_DIR}/tsconfig.json")
if(FALCON_NPM)
    add_custom_command(
        OUTPUT "${UI_DIR}/node_modules/.falcon-installed"
        COMMAND "${FALCON_NPM}" install --no-audit --no-fund --loglevel=error
        COMMAND "${CMAKE_COMMAND}" -E touch "${UI_DIR}/node_modules/.falcon-installed"
        DEPENDS "${UI_DIR}/package.json"
        WORKING_DIRECTORY "${UI_DIR}"
        COMMENT "Installing the launcher UI's packages (npm)"
        VERBATIM)
    add_custom_command(
        OUTPUT "${UI_DIST}/index.html"
        COMMAND "${FALCON_NPM}" run build --silent -- --outDir "${UI_DIST}" --emptyOutDir
        DEPENDS "${UI_DIR}/node_modules/.falcon-installed" ${UI_SOURCES}
        WORKING_DIRECTORY "${UI_DIR}"
        COMMENT "Building the launcher UI (Vite, one html file)"
        VERBATIM)
    add_custom_target(falcon_launcher_ui DEPENDS "${UI_DIST}/index.html")
else()
    message(STATUS "launcher: npm not found, the launcher UI cannot be built")
    add_custom_target(falcon_launcher_ui COMMAND "${CMAKE_COMMAND}" -E false COMMENT "npm is needed to build the launcher UI")
endif()

# dist-launcher/ holds the finished launcher (the game's dist/ is emptied on every game build, so it cannot live there).
set(FALCON_LAUNCHER_DIST "${CMAKE_SOURCE_DIR}/dist-launcher" CACHE PATH "Where the finished launcher is placed")

if(WIN32)
    # -----------------------------------------------------------------------
    # The executable. Its resources: the drawing libraries, the game client (always bundled, extracted by the first-run setup) and the WebView2 loader.
    # -----------------------------------------------------------------------
    set(LAUNCHER_RC "${CMAKE_CURRENT_BINARY_DIR}/falcon_launcher.rc")
    set(LAUNCHER_X64_RC "")
    set(LAUNCHER_X64_DEPENDS "")
    if(FALCON_NATIVE_ARCH STREQUAL "x64")
        set(LAUNCHER_X64_RC "FALCON_SYNCH RCDATA \"$<TARGET_FILE:falcon_synch_shim>\"
FALCON_SKIA RCDATA \"${CMAKE_CURRENT_BINARY_DIR}/libSkiaSharp.dll.zip\"")
        set(LAUNCHER_X64_DEPENDS "${CMAKE_CURRENT_BINARY_DIR}/libSkiaSharp.dll.zip;${CMAKE_CURRENT_BINARY_DIR}/api-ms-win-core-synch-l1-2-0.dll")
    endif()
    file(GENERATE OUTPUT "${LAUNCHER_RC}" CONTENT
"1 ICON \"${FALCON_ICO}\"
1 24 \"${CMAKE_CURRENT_SOURCE_DIR}/src/launcher.manifest\"
FALCON_CLIENT RCDATA \"$<TARGET_FILE:falcon_client_licensed>\"
WEBVIEW2_LOADER RCDATA \"${WV2_LOADER}\"
${LAUNCHER_X64_RC}
FALCON_HARFBUZZ RCDATA \"${CMAKE_CURRENT_BINARY_DIR}/libHarfBuzzSharp.dll.zip\"
FALCON_SKIA_XP RCDATA \"${CMAKE_CURRENT_BINARY_DIR}/libSkiaSharp-xp.dll.zip\"
FALCON_XPSHIM RCDATA \"${CMAKE_CURRENT_BINARY_DIR}/fxkrnl32.dll\"

1 VERSIONINFO
FILEVERSION ${PROJECT_VERSION_MAJOR},${PROJECT_VERSION_MINOR},${PROJECT_VERSION_PATCH},0
PRODUCTVERSION ${PROJECT_VERSION_MAJOR},${PROJECT_VERSION_MINOR},${PROJECT_VERSION_PATCH},0
{
    BLOCK \"StringFileInfo\"
    {
        BLOCK \"040904B0\"
        {
            VALUE \"FileDescription\", \"Falcon Launcher\"
            VALUE \"ProductName\", \"Falcon Launcher\"
            VALUE \"InternalName\", \"FalconLauncher\"
            VALUE \"OriginalFilename\", \"FalconLauncher.exe\"
            VALUE \"FileVersion\", \"${PROJECT_VERSION}\"
            VALUE \"ProductVersion\", \"${PROJECT_VERSION}\"
            VALUE \"CompanyName\", \"Falcon project\"
            VALUE \"LegalCopyright\", \"Copyright (c) 2026 Literal and Falcon contributors. Falcon License.\"
            VALUE \"Comments\", \"https://github.com/itarqos5/Falcon\"
        }
    }
    BLOCK \"VarFileInfo\"
    {
        VALUE \"Translation\", 0x409, 1200
    }
}
")
    set_source_files_properties("${LAUNCHER_RC}" PROPERTIES GENERATED TRUE
        OBJECT_DEPENDS "${LAUNCHER_X64_DEPENDS};${CMAKE_CURRENT_BINARY_DIR}/libHarfBuzzSharp.dll.zip;${CMAKE_BINARY_DIR}/licensed/Falcon.exe;${WV2_LOADER};${FALCON_ICO};${CMAKE_CURRENT_BINARY_DIR}/fxkrnl32.dll;${CMAKE_CURRENT_BINARY_DIR}/libSkiaSharp-xp.dll.zip")
    # (Its own target so windres gets no -I flags, as with the game's resource file.)
    add_library(falcon_launcher_rc OBJECT EXCLUDE_FROM_ALL "${LAUNCHER_RC}")
    add_dependencies(falcon_launcher_rc falcon_client_licensed falcon_icon)

    # Windows 7: the two functions of Windows 8 that the drawing library imports (src/compat/synch_shim.c).
    add_library(falcon_synch_shim SHARED EXCLUDE_FROM_ALL src/compat/synch_shim.c)
    if(MSVC)
        target_sources(falcon_synch_shim PRIVATE src/compat/synch_shim.def)
    endif()
    set_target_properties(falcon_synch_shim PROPERTIES PREFIX "" OUTPUT_NAME "api-ms-win-core-synch-l1-2-0")
    if(MINGW)
        target_link_options(falcon_synch_shim PRIVATE -static)
    endif()
    if(FALCON_NATIVE_ARCH STREQUAL "x64")
        add_dependencies(falcon_launcher_rc falcon_synch_shim)
    endif()

    # Windows XP and 2000: what the drawing libraries need that those lack (src/compat/xp_shim.c).
    if(FALCON_NATIVE_ARCH STREQUAL "x86")
        set(XP_SHIM_DEF src/compat/xp_shim_x86.def)
    else()
        set(XP_SHIM_DEF src/compat/xp_shim.def)
    endif()
    add_library(falcon_xp_shim SHARED EXCLUDE_FROM_ALL src/compat/xp_shim.c ${XP_SHIM_DEF})
    set_target_properties(falcon_xp_shim PROPERTIES PREFIX "" OUTPUT_NAME "fxkrnl32")
    if(MINGW)
        target_link_options(falcon_xp_shim PRIVATE -static)
    endif()
    add_dependencies(falcon_launcher_rc falcon_xp_shim)

    # The design's pictures and fonts (assets/), turned into arrays in the program (src/ui/art.hpp).
    set(LAUNCHER_ASSET_SOURCES "")
    foreach(pair "icon.svg;kIconSvg" "wordmark.svg;kWordmarkSvg" "landscape.svg;kLandscapeSvg" "landscape-side.svg;kLandscapeSideSvg" "Inter-Regular.ttf;kInterRegular"
                 "Inter-SemiBold.ttf;kInterSemiBold" "Inter-Bold.ttf;kInterBold" "Montserrat-ExtraBold.ttf;kMontserratExtraBold")
        list(GET pair 0 asset)
        list(GET pair 1 symbol)
        set(out "${CMAKE_CURRENT_BINARY_DIR}/generated/${symbol}.cpp")
        add_custom_command(
            OUTPUT "${out}"
            COMMAND falcon_make_blob "${CMAKE_CURRENT_SOURCE_DIR}/assets/${asset}" "${out}" "art.hpp" "launcher::ui::${symbol}" "launcher::ui::${symbol}Size"
            DEPENDS falcon_make_blob "${CMAKE_CURRENT_SOURCE_DIR}/assets/${asset}"
            VERBATIM)
        list(APPEND LAUNCHER_ASSET_SOURCES "${out}")
    endforeach()
    file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/generated")

    add_executable(falcon_launcher WIN32 EXCLUDE_FROM_ALL
        src/main.cpp
        src/webview_host.cpp
        src/ui/paint.cpp
        src/ui/layout.cpp
        src/ui/views.cpp
        src/ui/native_ui.cpp
        src/ui/window.cpp
        src/ui/art.cpp
        src/ui/xp.cpp
        ${LAUNCHER_ASSET_SOURCES}
        $<TARGET_OBJECTS:falcon_launcher_rc>)
    target_include_directories(falcon_launcher SYSTEM PRIVATE "${WV2_INCLUDE}")
    target_include_directories(falcon_launcher PRIVATE src/ui)
    target_link_libraries(falcon_launcher PRIVATE falcon_launcher_core dwmapi gdi32 user32 comctl32 comdlg32 shell32)
    set_target_properties(falcon_launcher PROPERTIES OUTPUT_NAME "FalconLauncher")
    if(MINGW)
        target_link_options(falcon_launcher PRIVATE -static)
    endif()
    if(MSVC)
        # The manifest is already resource 24 of falcon_launcher.rc; MSVC's own embedded /MANIFEST:EMBED,ID=1 is a duplicate resource.
        target_link_options(falcon_launcher PRIVATE /MANIFEST:NO)
    endif()
    if(COMMAND falcon_windows_link_options)
        falcon_windows_link_options(falcon_launcher)  # (Windows header versions, fixed timestamp: see the root CMakeLists.txt)
    endif()
    if(FALCON_WIN2000 AND MINGW AND TARGET falcon_win2k)
        target_sources(falcon_launcher PRIVATE $<TARGET_OBJECTS:falcon_win2k>)
        target_link_libraries(falcon_launcher PRIVATE ws2_32)  # (the replacements for the address lookups)
    endif()
    if(NOT MSVC AND FALCON_STRIP)
        # Same switch as the game's exe: -DFALCON_STRIP=OFF keeps a launcher whose symbols a debugger (and the release process) can read.
        target_link_options(falcon_launcher PRIVATE $<$<CONFIG:Release>:-s>)
    endif()

    add_custom_command(TARGET falcon_launcher POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${FALCON_LAUNCHER_DIST}"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different "$<TARGET_FILE:falcon_launcher>" "${FALCON_LAUNCHER_DIST}/FalconLauncher.exe"
        COMMENT "Placing FalconLauncher.exe in dist-launcher/"
        VERBATIM)
elseif(APPLE)
    # -----------------------------------------------------------------------
    # The program (a Mac): AppKit and WKWebView, both frameworks of the system. The UI, the game client (always bundled, put in place by the first-run
    # setup) and the icon are in the program itself: an assembler file includes them between named symbols (see Blob in src/setup.hpp). The result is a
    # FalconLauncher.app bundle, which is what Finder launches and what a Mac release signs and notarises.
    # -----------------------------------------------------------------------
    if(NOT CMAKE_OBJCXX_COMPILER)
        enable_language(OBJCXX)  # (the project turns it on at the top; this is for a build that adds the launcher alone)
    endif()
    enable_language(ASM)

    set(LAUNCHER_ASM "${CMAKE_CURRENT_BINARY_DIR}/embedded_mac.S")
    file(GENERATE OUTPUT "${LAUNCHER_ASM}" CONTENT
".section __DATA,__const
.p2align 4
.globl _falcon_client_start
.globl _falcon_client_end
_falcon_client_start:
.incbin \"$<TARGET_FILE:falcon_client_licensed>\"
_falcon_client_end:
.p2align 4
.globl _falcon_ui_start
.globl _falcon_ui_end
_falcon_ui_start:
.incbin \"${UI_DIST}/index.html\"
_falcon_ui_end:
.p2align 4
.globl _falcon_icon_start
.globl _falcon_icon_end
_falcon_icon_start:
.incbin \"${CMAKE_SOURCE_DIR}/resources/falcon_icon.png\"
_falcon_icon_end:
")
    set_source_files_properties("${LAUNCHER_ASM}" PROPERTIES GENERATED TRUE
        OBJECT_DEPENDS "${UI_DIST}/index.html;${CMAKE_BINARY_DIR}/licensed/Falcon;${CMAKE_SOURCE_DIR}/resources/falcon_icon.png")
    add_library(falcon_launcher_embedded OBJECT EXCLUDE_FROM_ALL "${LAUNCHER_ASM}")
    add_dependencies(falcon_launcher_embedded falcon_launcher_ui falcon_client_licensed)

    # The Mac window host is Objective-C++ and is written under ARC.
    set_source_files_properties(src/webview_host_mac.mm PROPERTIES COMPILE_OPTIONS "-fobjc-arc")

    add_executable(falcon_launcher MACOSX_BUNDLE EXCLUDE_FROM_ALL
        src/main.cpp
        src/webview_host_mac.mm
        $<TARGET_OBJECTS:falcon_launcher_embedded>)
    set_target_properties(falcon_launcher PROPERTIES
        OUTPUT_NAME "FalconLauncher"
        OBJCXX_STANDARD 20
        OBJCXX_STANDARD_REQUIRED ON
        MACOSX_BUNDLE_BUNDLE_NAME "Falcon Launcher"
        MACOSX_BUNDLE_GUI_IDENTIFIER "xyz.literaluu.falcon.launcher"
        MACOSX_BUNDLE_BUNDLE_VERSION "${PROJECT_VERSION}"
        MACOSX_BUNDLE_SHORT_VERSION_STRING "${PROJECT_VERSION}"
        MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_SOURCE_DIR}/src/Info.plist.in")
    target_link_libraries(falcon_launcher PRIVATE falcon_launcher_core "-framework Cocoa" "-framework WebKit")
    target_link_options(falcon_launcher PRIVATE $<$<CONFIG:Release>:-s>)

    add_custom_command(TARGET falcon_launcher POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${FALCON_LAUNCHER_DIST}"
        COMMAND "${CMAKE_COMMAND}" -E rm -rf "${FALCON_LAUNCHER_DIST}/FalconLauncher.app"
        COMMAND "${CMAKE_COMMAND}" -E copy_directory "$<TARGET_BUNDLE_DIR:falcon_launcher>" "${FALCON_LAUNCHER_DIST}/FalconLauncher.app"
        COMMENT "Placing FalconLauncher.app in dist-launcher/"
        VERBATIM)
else()
    enable_language(ASM)
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(FALCON_GTK3 REQUIRED IMPORTED_TARGET gtk+-3.0)
    pkg_check_modules(FALCON_WEBKIT QUIET IMPORTED_TARGET webkit2gtk-4.1)
    if(NOT FALCON_WEBKIT_FOUND)
        pkg_check_modules(FALCON_WEBKIT REQUIRED IMPORTED_TARGET webkit2gtk-4.0)  # (the same API, with the older HTTP library)
    endif()

    set(LAUNCHER_ASM "${CMAKE_CURRENT_BINARY_DIR}/embedded.S")
    file(GENERATE OUTPUT "${LAUNCHER_ASM}" CONTENT
".section .rodata
.balign 16
.global falcon_client_start
.global falcon_client_end
falcon_client_start:
.incbin \"$<TARGET_FILE:falcon_client_licensed>\"
falcon_client_end:
.balign 16
.global falcon_ui_start
.global falcon_ui_end
falcon_ui_start:
.incbin \"${UI_DIST}/index.html\"
falcon_ui_end:
.balign 16
.global falcon_icon_start
.global falcon_icon_end
falcon_icon_start:
.incbin \"${CMAKE_SOURCE_DIR}/resources/falcon_icon.png\"
falcon_icon_end:
.section .note.GNU-stack,\"\",@progbits
")
    set_source_files_properties("${LAUNCHER_ASM}" PROPERTIES GENERATED TRUE
        OBJECT_DEPENDS "${UI_DIST}/index.html;${CMAKE_BINARY_DIR}/licensed/Falcon;${CMAKE_SOURCE_DIR}/resources/falcon_icon.png")
    add_library(falcon_launcher_embedded OBJECT EXCLUDE_FROM_ALL "${LAUNCHER_ASM}")
    add_dependencies(falcon_launcher_embedded falcon_launcher_ui falcon_client_licensed)

    add_executable(falcon_launcher EXCLUDE_FROM_ALL
        src/main.cpp
        src/webview_host_gtk.cpp
        $<TARGET_OBJECTS:falcon_launcher_embedded>)
    target_link_libraries(falcon_launcher PRIVATE falcon_launcher_core PkgConfig::FALCON_GTK3 PkgConfig::FALCON_WEBKIT)
    set_target_properties(falcon_launcher PROPERTIES OUTPUT_NAME "FalconLauncher")
    if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
        target_link_options(falcon_launcher PRIVATE -static-libstdc++ -static-libgcc)
    endif()
    target_link_options(falcon_launcher PRIVATE $<$<CONFIG:Release>:-s>)

    add_custom_command(TARGET falcon_launcher POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${FALCON_LAUNCHER_DIST}"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different "$<TARGET_FILE:falcon_launcher>" "${FALCON_LAUNCHER_DIST}/FalconLauncher"
        COMMENT "Placing FalconLauncher in dist-launcher/"
        VERBATIM)
endif()

# ---------------------------------------------------------------------------
# Tests of the logic (no window, no network: the HTTP client is faked).
# ---------------------------------------------------------------------------
if(FALCON_BUILD_TESTS)
    add_executable(falcon_launcher_tests EXCLUDE_FROM_ALL tests/launcher_tests.cpp)
    target_link_libraries(falcon_launcher_tests PRIVATE falcon_launcher_core)
    if(APPLE)
        # The tests carry none of the pieces embedded in the real launcher, and the symbols that mark them are weak (setup.cpp); Darwin's linker still wants
        # each one named and allowed to stay undefined, which is the empty blob the reader already handles.
        target_link_options(falcon_launcher_tests PRIVATE
            -Wl,-U,_falcon_client_start -Wl,-U,_falcon_client_end
            -Wl,-U,_falcon_ui_start -Wl,-U,_falcon_ui_end
            -Wl,-U,_falcon_icon_start -Wl,-U,_falcon_icon_end)
    endif()
    add_test(NAME falcon_launcher_tests COMMAND falcon_launcher_tests)
    if(TARGET check)
        add_dependencies(check falcon_launcher_tests)
    endif()
endif()
