cmake_minimum_required(VERSION 3.20)
project(ItinerantTale LANGUAGES CXX)

# Itinerant Tale -- native PC recompilation of Vagrant Story (USA, SLUS-01040)
# built on the vendored ps1-recomp framework (ps1recomp/, GPLv3).
#
# Pipeline (see README.md):
#   tools/regen.py   -> generated/recompiled_out.cpp   (analyzer + recompiler)
#   cmake --build    -> build/.../ItinerantTale.exe

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

# ITINERANT_GAME_CODE=OFF is the release build: the stub is linked instead of
# generated/recompiled_out.cpp (a translation of the game's code, never
# shipped), so the cached interpreter runs the game from the player's disc.
# tools/check_no_game_code.py verifies the result. Default ON for development.
option(ITINERANT_GAME_CODE "Link the locally recompiled game code (development only)" ON)

set(IT_GENERATED_SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/generated/recompiled_out.cpp")
if(NOT ITINERANT_GAME_CODE)
    set(PS1RECOMP_USE_STUB ON CACHE BOOL "" FORCE)
    set(PS1RECOMP_RECOMPILED_SOURCE "" CACHE FILEPATH "" FORCE)
    message(STATUS "ITINERANT_GAME_CODE=OFF -- interpreter-only release build")
elseif(EXISTS "${IT_GENERATED_SOURCE}")
    set(PS1RECOMP_RECOMPILED_SOURCE "${IT_GENERATED_SOURCE}" CACHE FILEPATH "" FORCE)
else()
    message(WARNING "generated/recompiled_out.cpp not found -- building the "
                    "framework with the stub game. Run tools/regen.py first.")
endif()

# Vagrant Story never uses GOOL (Crash Bandicoot's scripting engine).
set(PS1RECOMP_GOOL OFF CACHE BOOL "" FORCE)
option(PS1RECOMP_BUILD_TESTS "Build ps1-recomp tests" OFF)
add_subdirectory(ps1recomp)

# The runtime executable is the game.
set_target_properties(ps1Runtime PROPERTIES OUTPUT_NAME "ItinerantTale")
if(MINGW)
    # Ship a self-contained exe (no libstdc++/libgcc DLL dependencies).
    target_link_options(ps1Runtime PRIVATE -static-libgcc -static-libstdc++)
endif()
