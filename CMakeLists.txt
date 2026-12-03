cmake_minimum_required(VERSION 3.25)
project(SonicHeroesRecomp LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_C_STANDARD 11)
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")

# Directory holding the C++ that HeroesRecomp generated from the user's own main.dol.
set(SH_PPC_DIR "" CACHE PATH "HeroesRecomp output directory (ppc/)")

# ---- Native platform layer: GX renderer (WebGPU -> D3D12/Vulkan), input, audio ----
set(BUILD_TESTING OFF CACHE BOOL "" FORCE)
set(AURORA_ENABLE_DVD ON CACHE BOOL "" FORCE)   # pulls in nod (disc image reader)
set(AURORA_DAWN_PROVIDER package CACHE STRING "" FORCE)
set(AURORA_NOD_PROVIDER package CACHE STRING "" FORCE)
set(AURORA_NOD_LINKAGE static CACHE STRING "" FORCE)
set(AURORA_SDL3_PROVIDER vendor CACHE STRING "" FORCE)
set(FETCHCONTENT_SOURCE_DIR_SDL "${CMAKE_CURRENT_SOURCE_DIR}/lib/SDL" CACHE PATH "" FORCE)
# Renderer libs: same ISA as the game code (the exe already requires AVX2) and
# CodeView line info so the sampling profiler can attribute lines.
if(MSVC)
    add_compile_options($<$<COMPILE_LANGUAGE:C,CXX>:/arch:AVX2> $<$<COMPILE_LANGUAGE:C,CXX>:/Z7>)
else()
    # Linux (Clang/GCC): AVX2 + FMA like /arch:AVX2, line tables only.
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        set(SH_LINE_INFO -gline-tables-only)
    else()
        set(SH_LINE_INFO -g1)
    endif()
    add_compile_options($<$<COMPILE_LANGUAGE:C,CXX>:-mavx2> $<$<COMPILE_LANGUAGE:C,CXX>:-mfma>
                        "$<$<COMPILE_LANGUAGE:C,CXX>:${SH_LINE_INFO}>")
endif()
add_subdirectory(lib/GXRuntime EXCLUDE_FROM_ALL)

# ---- Disc export (user's own disc image -> game/) ----
add_library(sh_disc STATIC common/disc_export.cpp)
target_include_directories(sh_disc PUBLIC common)
target_link_libraries(sh_disc PUBLIC aurora::dvd)

add_executable(shexport tools/shexport.cpp)
target_link_libraries(shexport PRIVATE sh_disc)

# ---- HeroesRecomp: static recompiler, Gekko PowerPC -> C++ ----
add_executable(heroesrecomp
    recomp/main.cpp
    recomp/dol.cpp
    recomp/analysis.cpp
    recomp/emitter.cpp)
target_include_directories(heroesrecomp PRIVATE recomp runtime/include)

# ---- The game ----
if(SH_PPC_DIR AND EXISTS "${SH_PPC_DIR}/ppc_config.h")
    file(GLOB SH_PPC_SOURCES CONFIGURE_DEPENDS "${SH_PPC_DIR}/ppc_recomp.*.cpp")
    add_library(sh_ppc STATIC ${SH_PPC_SOURCES} "${SH_PPC_DIR}/ppc_func_mapping.cpp")
    target_include_directories(sh_ppc PUBLIC "${SH_PPC_DIR}" runtime/include)
    if(MSVC)
        # FMA for the fmadd family; strict IEEE (no fast-math) to match Gekko results.
        # Recompiled code: line tables only (function names + lines for the profiler / crash logs).
        # Full /Z7 type info made a ~400 MB PDB and slowed every link.
        target_compile_options(sh_ppc PRIVATE /bigobj /w /arch:AVX2 -gline-tables-only)
    else()
        target_compile_options(sh_ppc PRIVATE -w)
    endif()

endif()
if(SH_PPC_DIR AND EXISTS "${SH_PPC_DIR}/ppc_config.h" AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/runtime/src/main.cpp")
    set(SH_RUNTIME_SOURCES
        runtime/src/main.cpp
        runtime/src/memory.cpp
        runtime/src/machine.cpp
        runtime/src/threads.cpp
        runtime/src/devices.cpp
        runtime/src/dvd.cpp
        runtime/src/dsp.cpp
        runtime/src/hle.cpp
        runtime/src/settings.cpp
        runtime/src/perf.cpp
        runtime/src/hd_font.cpp
        runtime/src/button_icons.cpp
        runtime/src/pad_led.cpp
        runtime/src/custom_team.cpp
        runtime/src/skip_intro.cpp
        runtime/src/updater.cpp
        runtime/src/pc_previews.cpp
        runtime/src/hd_text.cpp
        runtime/src/debug_watch.cpp
        runtime/src/options_hex.cpp
        runtime/src/pause_options.cpp
        runtime/src/mods.cpp
        runtime/src/custom_assets.cpp
        runtime/src/pak.cpp
        runtime/src/menu_assets.cpp
        runtime/src/menu_title_font.cpp
        runtime/src/profiler.cpp)
    if(WIN32)
        list(APPEND SH_RUNTIME_SOURCES runtime/src/platform_win.cpp runtime/src/installer.cpp runtime/src/update_window.cpp runtime/res/app.rc)
    else()
        list(APPEND SH_RUNTIME_SOURCES runtime/src/platform_posix.cpp runtime/src/installer_posix.cpp
             runtime/src/update_window_posix.cpp runtime/src/ui_posix.cpp)
        find_package(Threads REQUIRED)
    endif()
    function(sh_game_exe name)
        if(WIN32)
            add_executable(${name} WIN32 ${SH_RUNTIME_SOURCES} ${ARGN})
        else()
            add_executable(${name} ${SH_RUNTIME_SOURCES} ${ARGN})
        endif()
        target_include_directories(${name} PRIVATE runtime/include runtime/src)
        # Release version (updater.cpp compares it with the latest GitHub release): bump per release.
        target_compile_definitions(${name} PRIVATE SH_VERSION="0.9.3")
        target_link_libraries(${name} PRIVATE sh_ppc sh_disc GXRuntime::runtime GXRuntime::aurora zstd::libzstd)
        if(WIN32)
            target_link_libraries(${name} PRIVATE winmm comctl32 comdlg32 gdiplus bcrypt dwmapi dbghelp shell32)
        else()
            target_link_libraries(${name} PRIVATE Threads::Threads ${CMAKE_DL_LIBS} imgui)  # imgui: launcher / update window draw lists
            # Finds its data (game/, mods/, ...) next to the executable; no install step.
            set_target_properties(${name} PROPERTIES BUILD_RPATH "$ORIGIN" INSTALL_RPATH "$ORIGIN")
        endif()
        if(MSVC)
            target_compile_options(${name} PRIVATE /arch:AVX2 /Z7)
            target_link_options(${name} PRIVATE /STACK:16777216 /DEBUG)
        endif()
        if(WIN32)
            # WebGPU runtime (Dawn) and the D3D12 shader compiler ship next to the executable.
            file(GLOB SH_DAWN_DLLS "${CMAKE_BINARY_DIR}/_deps/dawn_prebuilt-src/bin/*.dll")
            foreach(dll ${SH_DAWN_DLLS})
                add_custom_command(TARGET ${name} POST_BUILD
                    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${dll}" "$<TARGET_FILE_DIR:${name}>")
            endforeach()
        endif()
    endfunction()
    sh_game_exe(SonicHeroes)
    # debugHeroes.exe: the same game plus the testing tools (stage / team picker, dialogue and victory
    # triggers). A separate target, so SonicHeroes.exe never contains them; never packaged.
    # Linux: no picker (--team/--stage or SH_DBG_TEAM / SH_DBG_STAGE), F-keys from SDL.
    option(SH_DEBUG_TOOLS "Also build debugHeroes (testing tools)" ON)
    if(SH_DEBUG_TOOLS)
        sh_game_exe(debugHeroes runtime/src/debug_tools.cpp)
        target_compile_definitions(debugHeroes PRIVATE SH_DEBUG_TOOLS=1)
    endif()
    # Previews of the startup windows, never packaged: debugLauncher.exe opens the install launcher
    # (even with game/ exported) and exits after it; debugUpdate.exe shows the update modal for a
    # made-up newer version and only reports the choice (no download, no ini change).
    # Windows only, small: the window code plus stubs (debug_ui.cpp), not the game.
    if(WIN32)
        foreach(ui debugLauncher debugUpdate)
            if(ui STREQUAL "debugUpdate")
                add_executable(${ui} WIN32 runtime/src/debug_ui.cpp runtime/src/pak.cpp runtime/src/update_window.cpp runtime/res/app.rc)
                target_compile_definitions(${ui} PRIVATE SH_DEBUG_UPDATE=1 SH_VERSION="0.9.3")
            else()
                add_executable(${ui} WIN32 runtime/src/debug_ui.cpp runtime/src/pak.cpp runtime/src/installer.cpp runtime/res/app.rc)
                target_compile_definitions(${ui} PRIVATE SH_DEBUG_LAUNCHER=1)
            endif()
            target_include_directories(${ui} PRIVATE runtime/include runtime/src)
            target_link_libraries(${ui} PRIVATE sh_disc zstd::libzstd gdiplus dwmapi shell32 comdlg32 bcrypt)
        endforeach()
    endif()
endif()
