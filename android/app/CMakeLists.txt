# Native build for the Android app (driven by app/build.gradle).
# SDL2 is built from source (fetched by tools/android.py); the game is the
# repository's own CMake project, so the desktop and Android builds share it.
cmake_minimum_required(VERSION 3.22)
project(ItinerantTaleAndroid LANGUAGES C CXX)

if(NOT SDL2_SOURCE_DIR OR NOT EXISTS "${SDL2_SOURCE_DIR}/CMakeLists.txt")
    message(FATAL_ERROR "SDL2_SOURCE_DIR not set: run tools/android.py fetch")
endif()

set(SDL_SHARED ON CACHE BOOL "" FORCE)
set(SDL_STATIC OFF CACHE BOOL "" FORCE)
set(SDL_TEST OFF CACHE BOOL "" FORCE)
add_subdirectory("${SDL2_SOURCE_DIR}" SDL2)

set(IT_REPO_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../..")
# The `interp` flavour (PS1RECOMP_USE_STUB=ON) links the stub instead of the
# recompiled code: the cached interpreter runs the game from the player's
# disc, and the APK contains no game code (shippable). The `recomp` flavour
# is the development build with generated/recompiled_out.cpp.
if(NOT PS1RECOMP_USE_STUB AND NOT EXISTS "${IT_REPO_ROOT}/generated/recompiled_out.cpp")
    message(FATAL_ERROR "generated/recompiled_out.cpp not found: run "
                        "`python -I tools/regen.py` on this machine first, or build "
                        "the interp flavour")
endif()
add_subdirectory("${IT_REPO_ROOT}" game)
