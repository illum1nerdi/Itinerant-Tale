cmake_minimum_required(VERSION 3.20)
project(ItinerantTale LANGUAGES CXX)

# Itinerant Tale -- native port of Vagrant Story (USA, SLUS-01040) built on the
# vendored ps1-recomp runtime (ps1recomp/, GPLv3). The cached interpreter runs
# the game from the player's disc; no translated game code is linked. The
# static recompiler was archived at tag archive/recompiler-2026-12-08.
#
#   python -I tools/gen_metadata.py  -> generated/vagrant_story_recomp.toml
#   cmake --build                    -> build/.../ItinerantTale.exe
#   tools/check_no_game_code.py verifies the result.

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

# Linux release builds (tools/package_release.py linux, docs/linux.md) build
# SDL2 from source and ship it beside the executable: SDL then dlopens X11,
# Wayland, PipeWire/PulseAudio/ALSA and udev at run time, so the package's only
# hard dependencies are glibc and libGL. A plain build uses the system SDL2.
set(IT_SDL2_SOURCE_DIR "" CACHE PATH "Build this SDL2 source tree and ship it (Linux release builds)")
if(IT_SDL2_SOURCE_DIR)
    set(SDL_SHARED ON CACHE BOOL "" FORCE)
    set(SDL_STATIC OFF CACHE BOOL "" FORCE)
    set(SDL_TEST OFF CACHE BOOL "" FORCE)
    add_subdirectory("${IT_SDL2_SOURCE_DIR}" SDL2 EXCLUDE_FROM_ALL)
endif()

# `ctest` from the build root runs the unit tests (ps1recomp/ps1Test).
enable_testing()

# Vagrant Story never uses GOOL (Crash Bandicoot's scripting engine).
set(PS1RECOMP_GOOL OFF CACHE BOOL "" FORCE)
option(PS1RECOMP_BUILD_TESTS "Build ps1-recomp tests" OFF)
add_subdirectory(ps1recomp)

# The runtime executable is the game.
set_target_properties(ps1Runtime PROPERTIES OUTPUT_NAME "ItinerantTale")
if(MINGW)
    # Ship a self-contained exe (no libstdc++/libgcc DLL dependencies).
    target_link_options(ps1Runtime PRIVATE -static-libgcc -static-libstdc++)
elseif(UNIX AND NOT ANDROID AND NOT APPLE)
    # Linux: no libstdc++ version requirement on the player's system (Steam
    # Deck, older distros), and the shipped libSDL2 is found beside the exe.
    target_link_options(ps1Runtime PRIVATE -static-libgcc -static-libstdc++)
    set_target_properties(ps1Runtime PROPERTIES
        BUILD_RPATH "$ORIGIN" INSTALL_RPATH "$ORIGIN")
endif()

# tools/hr_gpu_test: the high-res pass's GPU replay against the CPU pass,
# headless through EGL (Linux; Mesa's llvmpipe is enough). Off by default.
option(PS1_HR_GPU_TEST "Build tools/hr_gpu_test (EGL)" OFF)
if(PS1_HR_GPU_TEST AND WIN32)
    # (Through the machine's own drivers: a hidden SDL window, vulkan-1.dll.)
    foreach(api gl vk)
        add_executable(hr_gpu_test_${api} tools/hr_gpu_test.cpp)
        target_include_directories(hr_gpu_test_${api} PRIVATE
            ${CMAKE_BINARY_DIR}/ps1recomp/ps1Runtime/shaders
            ps1recomp/third_party/Vulkan-Headers/include)
        target_link_libraries(hr_gpu_test_${api} PRIVATE ps1Runtime_lib)
        target_compile_features(hr_gpu_test_${api} PRIVATE cxx_std_20)
    endforeach()
    target_compile_definitions(hr_gpu_test_vk PRIVATE PS1_HR_TEST_VK=1)
    target_link_libraries(hr_gpu_test_gl PRIVATE opengl32)
elseif(PS1_HR_GPU_TEST)
    find_library(PS1_EGL_LIB EGL REQUIRED)
    find_package(OpenGL REQUIRED)
    foreach(api gl gles)
        # (The GLES one compiles its own replayer, with PS1_GLES's shaders.)
        add_executable(hr_gpu_test_${api} tools/hr_gpu_test.cpp
                       $<$<STREQUAL:${api},gles>:ps1recomp/ps1Runtime/src/gpu/hr_replay_gl.cpp>)
        target_include_directories(hr_gpu_test_${api} PRIVATE
            ${CMAKE_BINARY_DIR}/ps1recomp/ps1Runtime/shaders)
        target_link_libraries(hr_gpu_test_${api} PRIVATE ps1Runtime_lib ${PS1_EGL_LIB})
        target_compile_features(hr_gpu_test_${api} PRIVATE cxx_std_20)
    endforeach()
    find_library(PS1_GLES_LIB GLESv2 REQUIRED)
    target_compile_definitions(hr_gpu_test_gles PRIVATE PS1_GLES=1)
    target_link_libraries(hr_gpu_test_gles PRIVATE ${PS1_GLES_LIB})
    target_link_libraries(hr_gpu_test_gl PRIVATE OpenGL::GL)
    # The Vulkan replayer (no EGL: a headless device, libvulkan via dlopen).
    add_executable(hr_gpu_test_vk tools/hr_gpu_test.cpp)
    target_compile_definitions(hr_gpu_test_vk PRIVATE PS1_HR_TEST_VK=1)
    target_include_directories(hr_gpu_test_vk PRIVATE
        ps1recomp/third_party/Vulkan-Headers/include)
    target_link_libraries(hr_gpu_test_vk PRIVATE ps1Runtime_lib ${CMAKE_DL_LIBS})
    target_compile_features(hr_gpu_test_vk PRIVATE cxx_std_20)
endif()
