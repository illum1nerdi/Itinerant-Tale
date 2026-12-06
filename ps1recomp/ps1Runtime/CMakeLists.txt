find_package(SDL2 REQUIRED)
find_package(OpenGL REQUIRED)

# Runtime library (shared between exe and tests)
add_library(ps1Runtime_lib STATIC
    src/gte.cpp
    src/metrics.cpp
    src/gool/emu_compat.cpp
    src/gool/gool_interp.cpp
    src/cdrom/cue_parser.cpp
    src/cdrom/bin_reader.cpp
    src/cdrom/iso9660.cpp
    src/cdrom/exe_extractor.cpp
    src/cdrom/virtual_fs.cpp
    src/cdrom/cdrom_controller.cpp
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
    src/gpu/osd.cpp
    src/debug/cheats.cpp
    src/spu/spu.cpp
    src/dma/dma.cpp
    src/input/input.cpp
    src/input/host_bindings.cpp
    src/input/active_device.cpp
    src/input/input_script.cpp
    src/input/bindings.cpp
    src/mdec/mdec.cpp
    src/timers/timers.cpp
    src/save_state.cpp
    src/config.cpp
    src/step_control.cpp
    src/overlay_manager.cpp
    src/psyq/psyq_hle.cpp
    src/psyq/psyq_registry.cpp
    src/psyq/psyq_libapi.cpp
    src/psyq/psyq_diag.cpp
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
)

target_link_libraries(ps1Runtime_lib
    PUBLIC fmt::fmt SDL2::SDL2
    PRIVATE toml11::toml11
)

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

add_executable(ps1Runtime
    src/main_host.cpp
    ${RECOMP_SRC}
)

target_include_directories(ps1Runtime
    PUBLIC include
    PRIVATE src
)

target_link_libraries(ps1Runtime
    PRIVATE
        ps1Runtime_lib
        fmt::fmt
        SDL2::SDL2
        OpenGL::GL
        ps1Analyzer_lib
)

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
