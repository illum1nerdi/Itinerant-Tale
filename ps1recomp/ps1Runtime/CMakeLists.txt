# Android (android/app/CMakeLists.txt) builds SDL2 from source first.
if(NOT TARGET SDL2::SDL2)
    find_package(SDL2 REQUIRED)
endif()
if(NOT ANDROID)
    find_package(OpenGL REQUIRED)
endif()

# The port's own text (docs/notes/international.md section 6): assets/lang/en.toml
# is embedded as a byte array, so the menus never depend on an assets folder.
# Re-generated when the file changes (it is a configure dependency).
set(PS1_STRINGS_EN "${CMAKE_CURRENT_SOURCE_DIR}/../../assets/lang/en.toml"
    CACHE FILEPATH "English string table embedded into the runtime")
set(PS1_STRINGS_CPP "${CMAKE_CURRENT_BINARY_DIR}/strings_en_embedded.cpp")
if(EXISTS "${PS1_STRINGS_EN}")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${PS1_STRINGS_EN}")
    file(READ "${PS1_STRINGS_EN}" PS1_STRINGS_HEX HEX)
    string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," PS1_STRINGS_HEX "${PS1_STRINGS_HEX}")
else()
    message(WARNING "${PS1_STRINGS_EN} not found: menus will show string ids")
    set(PS1_STRINGS_HEX "")
endif()
file(WRITE "${PS1_STRINGS_CPP}.tmp"
    "extern const unsigned char kEmbeddedEnToml[] = {${PS1_STRINGS_HEX}0};\n"
    "extern const unsigned long kEmbeddedEnTomlSize = sizeof(kEmbeddedEnToml) - 1;\n")
file(COPY_FILE "${PS1_STRINGS_CPP}.tmp" "${PS1_STRINGS_CPP}" ONLY_IF_DIFFERENT)

# The translations (assets/lang/<code>.toml), embedded the same way.
set(PS1_LANG_CODES fr it de es CACHE STRING "Languages embedded besides English")
set(PS1_LANG_CPP "${CMAKE_CURRENT_BINARY_DIR}/strings_lang_embedded.cpp")
set(PS1_LANG_ARRAYS "")
set(PS1_LANG_TABLE "")
set(PS1_LANG_COUNT 0)
foreach(code IN LISTS PS1_LANG_CODES)
    set(f "${CMAKE_CURRENT_SOURCE_DIR}/../../assets/lang/${code}.toml")
    if(EXISTS "${f}")
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${f}")
        file(READ "${f}" hex HEX)
        string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," hex "${hex}")
        string(APPEND PS1_LANG_ARRAYS "static const unsigned char kLang_${code}[] = {${hex}0};
")
        string(APPEND PS1_LANG_TABLE "  {\"${code}\", kLang_${code}, sizeof(kLang_${code}) - 1},
")
        math(EXPR PS1_LANG_COUNT "${PS1_LANG_COUNT} + 1")
    else()
        message(WARNING "${f} not found: that language is not available")
    endif()
endforeach()
file(WRITE "${PS1_LANG_CPP}.tmp"
    "struct EmbeddedLang { const char *code; const unsigned char *data; unsigned long size; };
"
    "${PS1_LANG_ARRAYS}"
    "extern const EmbeddedLang kEmbeddedLangs[] = {
${PS1_LANG_TABLE}  {nullptr, nullptr, 0}};
"
    "extern const int kEmbeddedLangCount = ${PS1_LANG_COUNT};
")
file(COPY_FILE "${PS1_LANG_CPP}.tmp" "${PS1_LANG_CPP}" ONLY_IF_DIFFERENT)

# Disc images (every format), ISO 9660 and dump verification.  No SDL, so
# command-line tools can use it.
add_library(ps1Disc_lib STATIC
    src/ui/strings.cpp
    ${PS1_STRINGS_CPP}
    ${PS1_LANG_CPP}
    src/cdrom/cue_parser.cpp
    src/cdrom/bin_reader.cpp
    src/cdrom/iso9660.cpp
    src/cdrom/exe_extractor.cpp
    src/cdrom/cd_sector.cpp
    src/cdrom/disc_image.cpp
    src/cdrom/disc_image_ecm.cpp
    src/cdrom/disc_image_chd.cpp
    src/cdrom/disc_image_pbp.cpp
    src/cdrom/disc_image_cso.cpp
    src/cdrom/disc_verify.cpp
    src/cdrom/game_files.cpp
)
target_include_directories(ps1Disc_lib
    PUBLIC include
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../third_party/libchdr/deps/miniz-3.1.2
)
target_link_libraries(ps1Disc_lib
    PUBLIC fmt::fmt
    PRIVATE toml11::toml11 chdr-static miniz
)

# Disc-image tool: info / verify / convert / list / file hashes.
add_executable(ps1disc src/tools/ps1disc.cpp)
target_link_libraries(ps1disc PRIVATE ps1Disc_lib fmt::fmt)
if(MINGW)
    target_link_options(ps1disc PRIVATE -static-libgcc -static-libstdc++ -static)
endif()

# Runtime library (shared between exe and tests)
add_library(ps1Runtime_lib STATIC
    src/gte.cpp
    src/metrics.cpp
    src/gool/emu_compat.cpp
    src/gool/gool_interp.cpp
    src/cdrom/virtual_fs.cpp
    src/cdrom/cdrom_controller.cpp
    src/cdrom/xa_adpcm.cpp
    src/bios/bios.cpp
    src/bios/syscall_a.cpp
    src/bios/syscall_b.cpp
    src/bios/syscall_c.cpp
    src/bios/heap.cpp
    src/bios/event_system.cpp
    src/bios/file_io.cpp
    src/bios/card_fs.cpp
    src/gpu/gpu.cpp
    src/gpu/renderer_opengl.cpp
    src/gpu/presenter.cpp
    src/gpu/presenter_vulkan.cpp
    src/gpu/vram_dump.cpp
    src/gpu/icon_swap.cpp
    src/gpu/texture_replace.cpp
    src/gpu/model_replace.cpp
    src/gpu/osd.cpp
    src/gpu/host_screen.cpp
    src/gpu/screen_filter.cpp
    src/gpu/display_layout.cpp
    src/gpu/frame_pacing.cpp
    src/gpu/widescreen.cpp
    src/debug/cheats.cpp
    src/debug/vs_rooms.cpp
    src/debug/vs_items.cpp
    src/debug/bug_report.cpp
    src/debug/log_ring.cpp
    src/debug/report_rings.cpp
    src/debug/log_level.cpp
    src/spu/spu.cpp
    src/dma/dma.cpp
    src/input/input.cpp
    src/input/host_bindings.cpp
    src/input/active_device.cpp
    src/input/input_script.cpp
    src/input/bindings.cpp
    src/input/confirm_swap.cpp
    src/input/menu_hold.cpp
    src/input/rumble.cpp
    src/mdec/mdec.cpp
    src/timers/timers.cpp
    src/save_state.cpp
    src/config.cpp
    src/release.cpp
    src/ui/menu.cpp
    src/ui/first_boot.cpp
    src/ui/first_boot_stills.cpp
    src/ui/game_files_page.cpp
    src/ui/settings_menu.cpp
    src/ui/debug_menu.cpp
    src/settings.cpp
    src/step_control.cpp
    src/overlay_manager.cpp
    src/cpu_exec.cpp
    src/interp/interpreter.cpp
    src/psyq/psyq_hle.cpp
    src/psyq/psyq_registry.cpp
    src/psyq/psyq_libapi.cpp
    src/psyq/psyq_diag.cpp
    src/psyq/vs_chest.cpp
    src/psyq/vs_warp.cpp
    src/psyq/vs_widescreen.cpp
    src/psyq/vs_actions.cpp
    src/psyq/vs_forestmap.cpp
    src/psyq/vs_confirm.cpp
    src/psyq/vs_listpage.cpp
    src/psyq/vs_title.cpp
    src/psyq/vs_menubar.cpp
    src/psyq/vs_savelist.cpp
    src/psyq/vs_text.cpp
    src/psyq/vs_text_codec.cpp
    src/psyq/vs_text_wrap.cpp
    src/psyq/psyq_libcd.cpp
    src/psyq/psyq_libetc.cpp
    src/psyq/psyq_libgte.cpp
    src/psyq/psyq_libgpu.cpp
    src/psyq/psyq_font.cpp
    src/psyq/psyq_pad.cpp
    src/psyq/psyq_libc.cpp
    src/psyq/psyq_state.cpp
)

target_include_directories(ps1Runtime_lib
    PUBLIC include
    PRIVATE src
    # Khronos Vulkan-Headers (Apache-2.0, submodule). Headers only: the
    # loader is reached at runtime through SDL (VK_NO_PROTOTYPES).
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../third_party/Vulkan-Headers/include
    # miniz (libchdr's copy, deflate on: see ../CMakeLists.txt) for the PNGs
    # in bug reports.
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../third_party/libchdr/deps/miniz-3.1.2
    # cgltf (MIT, single header) for model packs' glTF files.
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../third_party/cgltf
)

target_link_libraries(ps1Runtime_lib
    PUBLIC ps1Disc_lib fmt::fmt SDL2::SDL2
    PRIVATE toml11::toml11 miniz
)
# Android presents through Vulkan, with the OpenGL presenter built against
# GLES 3.0 (PS1_GLES) as the fallback.
if(ANDROID)
    target_compile_definitions(ps1Runtime_lib PUBLIC PS1_GLES=1)
    target_link_libraries(ps1Runtime_lib PUBLIC GLESv3)
endif()

if(NOT TARGET miniz)
    message(FATAL_ERROR "ps1Runtime needs libchdr's bundled miniz (bug-report PNGs); "
                        "build libchdr without WITH_SYSTEM_ZLIB")
endif()

# The commit a bug report names (runtime/debug/bug_report.h buildGitHash).
# Read at configure time; CMake re-runs when HEAD moves, and only
# bug_report.cpp sees the define, so a new commit recompiles one file.
find_package(Git QUIET)
set(PS1_BUILD_GIT "unknown")
if(GIT_FOUND)
    execute_process(COMMAND ${GIT_EXECUTABLE} rev-parse --short=10 HEAD
                    WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
                    OUTPUT_VARIABLE _ps1_git OUTPUT_STRIP_TRAILING_WHITESPACE
                    RESULT_VARIABLE _ps1_git_rc ERROR_QUIET)
    if(_ps1_git_rc EQUAL 0 AND _ps1_git)
        set(PS1_BUILD_GIT "${_ps1_git}")
        execute_process(COMMAND ${GIT_EXECUTABLE} status --porcelain --untracked-files=no
                        WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
                        OUTPUT_VARIABLE _ps1_dirty OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
        if(_ps1_dirty)
            string(APPEND PS1_BUILD_GIT "+dirty")
        endif()
        execute_process(COMMAND ${GIT_EXECUTABLE} rev-parse --absolute-git-dir
                        WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
                        OUTPUT_VARIABLE _ps1_gitdir OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
        if(EXISTS "${_ps1_gitdir}/logs/HEAD")
            set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_ps1_gitdir}/logs/HEAD")
        endif()
    endif()
endif()
set_source_files_properties(src/debug/bug_report.cpp PROPERTIES
    COMPILE_DEFINITIONS "PS1_BUILD_GIT=\"${PS1_BUILD_GIT}\"")

# ---------------------------------------------------------------------------
# Presenter shaders (screen filters). shaders/screen_filters.glsl is shared:
#  - OpenGL compiles it at runtime; it is embedded as a string below.
#  - Vulkan needs SPIR-V: present.vert/present.frag (which #include it) are
#    compiled at build time with glslangValidator (msys2:
#    mingw-w64-x86_64-glslang; Linux: glslang-tools), for Vulkan 1.0.
#    Without it, or if it cannot run or is too old, the build uses the
#    pre-built copies in shaders/spv/ (a shader error stops the build);
#    after changing a shader, run
#    `cmake --build <dir> --target update_spirv` to refresh them.
# ---------------------------------------------------------------------------
set(PS1_SHADER_DIR ${CMAKE_CURRENT_SOURCE_DIR}/shaders)
set(PS1_SHADER_OUT ${CMAKE_CURRENT_BINARY_DIR}/shaders)
file(MAKE_DIRECTORY ${PS1_SHADER_OUT})

file(READ ${PS1_SHADER_DIR}/screen_filters.glsl PS1_FILTER_GLSL)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
             ${PS1_SHADER_DIR}/screen_filters.glsl)
file(WRITE ${PS1_SHADER_OUT}/screen_filters_glsl.h.tmp
     "// Generated from shaders/screen_filters.glsl by CMake. Do not edit.\n"
     "#pragma once\n"
     "static const char kScreenFiltersGlsl[] = R\"glsl(\n${PS1_FILTER_GLSL})glsl\";\n")
configure_file(${PS1_SHADER_OUT}/screen_filters_glsl.h.tmp
               ${PS1_SHADER_OUT}/screen_filters_glsl.h COPYONLY)

find_program(PS1_GLSLANG NAMES glslangValidator glslang)
if(PS1_GLSLANG)
    set(PS1_SPV_DIR ${PS1_SHADER_OUT}/spv)
    file(MAKE_DIRECTORY ${PS1_SPV_DIR})
    set(PS1_SPV_HEADERS)
    foreach(stage vert frag)
        set(out ${PS1_SPV_DIR}/present_${stage}.spv.h)
        if(stage STREQUAL "vert")
            set(var kPresentVertSpv)
        else()
            set(var kPresentFragSpv)
        endif()
        # Falls back to the pre-built header only if glslangValidator cannot
        # run (or is too old); shader errors fail the build.
        add_custom_command(
            OUTPUT ${out}
            COMMAND ${CMAKE_COMMAND} -DGLSLANG=${PS1_GLSLANG}
                    -DSRC=${PS1_SHADER_DIR}/present.${stage} -DOUT=${out} -DVAR=${var}
                    -DINCLUDE_DIR=${PS1_SHADER_DIR}
                    -DFALLBACK=${PS1_SHADER_DIR}/spv/present_${stage}.spv.h
                    -P ${PS1_SHADER_DIR}/compile_spirv.cmake
            DEPENDS ${PS1_SHADER_DIR}/present.${stage} ${PS1_SHADER_DIR}/screen_filters.glsl
                    ${PS1_SHADER_DIR}/compile_spirv.cmake
            COMMENT "SPIR-V: present.${stage}"
            VERBATIM)
        list(APPEND PS1_SPV_HEADERS ${out})
    endforeach()
    add_custom_target(ps1_spirv DEPENDS ${PS1_SPV_HEADERS})
    add_dependencies(ps1Runtime_lib ps1_spirv)
    add_custom_target(update_spirv
        COMMAND ${CMAKE_COMMAND} -E copy ${PS1_SPV_HEADERS} ${PS1_SHADER_DIR}/spv/
        DEPENDS ps1_spirv
        COMMENT "Refreshing the pre-built SPIR-V in shaders/spv/")
else()
    set(PS1_SPV_DIR ${PS1_SHADER_DIR}/spv)
    message(WARNING "glslangValidator not found: the Vulkan presenter uses the "
                    "pre-built SPIR-V in ${PS1_SPV_DIR}, so edits to "
                    "shaders/screen_filters.glsl or present.* won't reach Vulkan "
                    "(OpenGL still gets them). Install glslang to rebuild them.")
endif()
target_include_directories(ps1Runtime_lib PRIVATE ${PS1_SPV_DIR} ${PS1_SHADER_OUT})

# Recompiled output generation (manual; see CONTRIBUTING.md)
# Auto-generation from spinningCube is disabled when using custom game configs.
# To regenerate manually:
#   cd build && ./ps1Recomp/ps1Recomp crash_config.toml ../ps1Runtime/src/recompiled_out.cpp
#
# add_custom_command(
#     OUTPUT ${CMAKE_CURRENT_SOURCE_DIR}/src/recompiled_out.cpp
#     COMMAND ps1Analyzer ${CMAKE_SOURCE_DIR}/test_roms/example08_spinningCube.elf config.toml
#     COMMAND ps1Recomp config.toml ${CMAKE_CURRENT_SOURCE_DIR}/src/recompiled_out.cpp
#     DEPENDS ps1Analyzer ps1Recomp ${CMAKE_SOURCE_DIR}/test_roms/example08_spinningCube.elf
#     WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}
#     COMMENT "Auto-generating recompiled_out.cpp via ps1Analyzer and ps1Recomp"
# )

# Runtime executable
# PS1RECOMP_USE_STUB: force stub mode even when recompiled_out.cpp exists.
# Useful for CI pipelines and contributors who don't have a game ROM.
option(PS1RECOMP_USE_STUB "Use stub recompiled_out instead of real game" OFF)

# PS1RECOMP_RECOMPILED_SOURCE: path to a generated recompiled_out.cpp kept
# outside this tree (e.g. a game project's generated/ directory).
set(PS1RECOMP_RECOMPILED_SOURCE "" CACHE FILEPATH "External recompiled_out.cpp")

if(PS1RECOMP_USE_STUB)
    set(RECOMP_SRC src/recompiled_out_stub.cpp)
    message(STATUS "PS1RECOMP_USE_STUB=ON -- using stub (no ROM required)")
elseif(PS1RECOMP_RECOMPILED_SOURCE AND EXISTS "${PS1RECOMP_RECOMPILED_SOURCE}")
    set(RECOMP_SRC "${PS1RECOMP_RECOMPILED_SOURCE}")
    message(STATUS "Using recompiled source: ${PS1RECOMP_RECOMPILED_SOURCE}")
elseif(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/src/recompiled_out.cpp")
    set(RECOMP_SRC src/recompiled_out.cpp)
else()
    set(RECOMP_SRC src/recompiled_out_stub.cpp)
    message(STATUS "recompiled_out.cpp not found -- using stub (CI/test build)")
endif()

if(ANDROID)
    # SDLActivity loads the game as a shared library and calls SDL_main
    # (src/platform/android_main.cpp), which runs main() on a big stack.
    add_library(ps1Runtime SHARED
        src/main_host.cpp
        src/ui/native_file_dialog.cpp
        src/platform/android_main.cpp
        ${RECOMP_SRC}
    )
else()
    add_executable(ps1Runtime
        src/main_host.cpp
        src/ui/native_file_dialog.cpp
        ${RECOMP_SRC}
    )
    # The exe's Explorer / taskbar icon (resource id 1), from the project's own
    # procedural icon set (tools/make_app_icons.py).
    set(IT_APP_ICO "${CMAKE_CURRENT_SOURCE_DIR}/../../assets/app_icon/itinerant_tale.ico")
    if(WIN32 AND EXISTS "${IT_APP_ICO}")
        enable_language(RC)
        file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/app_icon.rc" "1 ICON \"${IT_APP_ICO}\"\n")
        target_sources(ps1Runtime PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/app_icon.rc")
        set_property(SOURCE "${CMAKE_CURRENT_BINARY_DIR}/app_icon.rc"
                     APPEND PROPERTY OBJECT_DEPENDS "${IT_APP_ICO}")
    endif()
endif()

target_include_directories(ps1Runtime
    PUBLIC include
    PRIVATE src
)

target_link_libraries(ps1Runtime
    PRIVATE
        ps1Runtime_lib
        fmt::fmt
        SDL2::SDL2
        ps1Analyzer_lib
)
# Without the translated game code only the cached interpreter can run the
# game (docs/notes/interpreter.md): main_host defaults to it. This is the
# shippable build (Android's `interp` flavour, releases).
if(RECOMP_SRC STREQUAL "src/recompiled_out_stub.cpp")
    target_compile_definitions(ps1Runtime PRIVATE PS1RECOMP_NO_GAME_CODE=1)
endif()
if(ANDROID)
    target_link_libraries(ps1Runtime PRIVATE android log)
else()
    target_link_libraries(ps1Runtime PRIVATE OpenGL::GL)
endif()
if(WIN32)
    target_link_libraries(ps1Runtime PRIVATE comdlg32) # the native file dialog
endif()

# Windows reserves a 1 MB main-thread stack by default; Linux gives 8 MB.
# main() keeps the emulated RAM/VRAM objects on its stack and recompiled
# guest code nests deeply, so reserve 64 MB (threads inherit this default).
if(WIN32)
    if(MSVC)
        target_link_options(ps1Runtime PRIVATE /STACK:67108864)
    else()
        target_link_options(ps1Runtime PRIVATE -Wl,--stack,67108864)
    endif()
endif()
