cmake_minimum_required(VERSION 3.25)
project(SonicHeroesRecomp LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_C_STANDARD 11)
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")

# Link-time optimisation in Release (ThinLTO with clang-cl / clang + lld): game, parse and present
# threads all cheaper. 4-core CPU at 200 FPS, Seaside Hill: half the seconds under 55 FPS.
# SH_LTO=OFF builds without (faster links).
option(SH_LTO "Link-time optimisation in Release builds" ON)
# Linux/macOS clang: link with lld (GNU ld + the LLVM gold plugin redid the whole ThinLTO codegen of
# the recompiled code on every relink, with no cache).
set(SH_USE_LLD OFF)
if(NOT MSVC AND CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    find_program(SH_LD_LLD NAMES ld.lld)
    if(SH_LD_LLD)
        set(SH_USE_LLD ON)
        add_link_options("-fuse-ld=lld")
    endif()
endif()
if(SH_LTO)
    include(CheckIPOSupported)
    check_ipo_supported(RESULT SH_IPO_OK OUTPUT SH_IPO_MSG LANGUAGES C CXX)
    if(SH_IPO_OK)
        set(CMAKE_INTERPROCEDURAL_OPTIMIZATION_RELEASE ON)
        # ThinLTO jobs: lld uses every hardware thread by default, which takes ~6 GB of RAM and the
        # whole CPU for a couple of minutes. Half the threads keeps the PC usable while it links.
        cmake_host_system_information(RESULT SH_NCPU QUERY NUMBER_OF_LOGICAL_CORES)
        math(EXPR SH_LTO_JOBS_DEFAULT "${SH_NCPU} / 2")
        if(SH_LTO_JOBS_DEFAULT LESS 2)
            set(SH_LTO_JOBS_DEFAULT 2)
        endif()
        set(SH_LTO_JOBS "${SH_LTO_JOBS_DEFAULT}" CACHE STRING "ThinLTO link jobs (0 = all threads)")
        # ThinLTO cache: a relink only recompiles the modules that changed.
        if(CMAKE_LINKER MATCHES "lld-link")
            add_link_options("$<$<CONFIG:Release>:/lldltocache:${CMAKE_BINARY_DIR}/lto.cache>")
            if(SH_LTO_JOBS GREATER 0)
                add_link_options("$<$<CONFIG:Release>:/opt:lldltojobs=${SH_LTO_JOBS}>")
            endif()
        elseif(SH_USE_LLD)
            add_link_options("$<$<CONFIG:Release>:-Wl,--thinlto-cache-dir=${CMAKE_BINARY_DIR}/lto.cache>")
            if(SH_LTO_JOBS GREATER 0)
                add_link_options("$<$<CONFIG:Release>:-Wl,--thinlto-jobs=${SH_LTO_JOBS}>")
            endif()
        endif()
    else()
        message(STATUS "SH_LTO: not supported here (${SH_IPO_MSG})")
    endif()
endif()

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
    # Profile-guided optimisation of the recompiled game code (clang). SH_PGO_GEN=ON: instrumented
    # build (run it, LLVM_PROFILE_FILE=...profraw, then llvm-profdata merge). SH_PGO_USE=<.profdata>:
    # optimised build laid out by that profile (functions it does not know build as usual).
    option(SH_PGO_GEN "Instrument the recompiled game code for PGO" OFF)
    set(SH_PGO_USE "" CACHE FILEPATH "Merged .profdata for the recompiled game code")
    if(SH_PGO_GEN)
        target_compile_options(sh_ppc PRIVATE -fprofile-instr-generate)
        if(MSVC)
            get_filename_component(SH_LLVM_BIN "${CMAKE_CXX_COMPILER}" DIRECTORY)
            file(GLOB SH_PGO_RT "${SH_LLVM_BIN}/../lib/clang/*/lib/windows/clang_rt.profile-x86_64.lib")
            target_link_libraries(sh_ppc PUBLIC ${SH_PGO_RT})
        else()
            target_link_options(sh_ppc PUBLIC -fprofile-instr-generate)
        endif()
    elseif(SH_PGO_USE)
        target_compile_options(sh_ppc PRIVATE "-fprofile-instr-use=${SH_PGO_USE}"
                               -Wno-profile-instr-unprofiled -Wno-profile-instr-out-of-date)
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
        runtime/src/movie_player.cpp
        runtime/src/movie_source.cpp
        runtime/src/settings.cpp
        runtime/src/advanced_actions.cpp
        runtime/src/perf.cpp
        runtime/src/hd_font.cpp
        runtime/src/button_icons.cpp
        runtime/src/pad_led.cpp
        runtime/src/stick_options.cpp
        runtime/src/coop.cpp
        runtime/src/skip_intro.cpp
        runtime/src/save_import.cpp
        runtime/src/updater.cpp
        runtime/src/pc_previews.cpp
        runtime/src/hd_text.cpp
        runtime/src/options_hex.cpp
        runtime/src/pause_options.cpp
        runtime/src/main_menu_exit.cpp
        runtime/src/cutscene_skip.cpp
        runtime/src/team_blast_homing.cpp
        runtime/src/cheats.cpp
        runtime/src/moveset.cpp
        runtime/src/anim_retarget.cpp
        runtime/src/stage_language.cpp
        runtime/src/menu_bgm.cpp
        runtime/src/maestro_card.cpp
        runtime/src/native_menu.cpp
        runtime/src/mods.cpp
        runtime/src/custom_assets.cpp
        runtime/src/pak.cpp
        runtime/src/menu_assets.cpp
        runtime/src/menu_title_font.cpp
        runtime/src/menu_words.cpp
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
        target_include_directories(${name} PRIVATE runtime/include runtime/src runtime/src/third_party/ffmpeg/include)
        # Release version (updater.cpp compares it with the latest GitHub release): bump per release.
        target_compile_definitions(${name} PRIVATE SH_VERSION="0.9.81")
        target_link_libraries(${name} PRIVATE sh_ppc sh_disc GXRuntime::runtime GXRuntime::aurora zstd::libzstd xxhash)
        if(WIN32)
            target_link_libraries(${name} PRIVATE winmm comctl32 comdlg32 gdiplus bcrypt dwmapi dbghelp shell32)
        else()
            target_link_libraries(${name} PRIVATE Threads::Threads ${CMAKE_DL_LIBS} imgui)  # imgui: launcher / update window draw lists
            # Finds its data (game/, mods/, ...) next to the executable; no install step.
            set_target_properties(${name} PROPERTIES BUILD_RPATH "$ORIGIN" INSTALL_RPATH "$ORIGIN")
        endif()
        if(MSVC)
            target_compile_options(${name} PRIVATE /arch:AVX2 /Z7)
            # /DEBUG turns off /OPT:REF and ICF: back on (dead code out, identical functions merged once).
            # /PDBALTPATH: the exe names its .pdb by file name only, not the folder it was built in.
            target_link_options(${name} PRIVATE /STACK:16777216 /DEBUG /OPT:REF /OPT:ICF /PDBALTPATH:%_PDB%)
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
endif()
