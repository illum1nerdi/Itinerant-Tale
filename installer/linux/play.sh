#!/bin/sh
# Itinerant Tale, portable Linux folder: the game reads configs/ and writes
# memcards/, settings.toml and game_assets/ relative to the working folder,
# so run it from here (as Play.bat does on Windows). Steam Deck: add this
# file to Steam as a non-Steam game (docs/linux.md).
cd "$(dirname "$(readlink -f "$0")")" || exit 1
exec ./ItinerantTale --config configs/vagrant_story.toml "$@"
