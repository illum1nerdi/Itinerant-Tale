Itinerant Tale (Linux)
======================

A PC (and Android) port of Vagrant Story, built from the ground up on a
PlayStation 1 runtime. Project page and source code:
https://github.com/illum1nerdi/Itinerant-Tale

THIS DOWNLOAD CONTAINS NO PART OF THE GAME. You need your own copy of
Vagrant Story (the US release, serial SLUS-01040). Itinerant Tale runs the
game's own code from your disc image; nothing of Square Enix's is included
here, and your disc image never leaves your computer.

Two packages, same game
-----------------------
* ItinerantTale-<version>-linux-x86_64.AppImage: one file. Make it executable
  (chmod +x, or Properties > Permissions in a file manager) and run it.
  Your saves, settings and disc folder live in
  ~/.local/share/ItinerantTale/ (set ITINERANT_TALE_HOME to move them).
* ItinerantTale-<version>-linux-x86_64.tar.gz: a portable folder, like the
  Windows zip. Unpack it anywhere you can write to and run play.sh. Saves
  and settings are kept in that folder.

Getting started
---------------
1. Make a disc image of your own Vagrant Story disc (BIN/CUE or CHD is best;
   see "disc image goes here.txt" in the DISC folder for every accepted
   format). Use a full raw dump if you want movies and voices.
2. Copy the image into the DISC folder (the data folder above for the
   AppImage, or the unpacked folder). Keep a .cue file and its .bin file(s)
   together, with their names unchanged.
3. Start the game. The first time, First Boot walks you through the rest: it
   checks your dump and builds the menu art and fonts from your own disc, on
   your computer. If no image is found in DISC, the Game files page lets you
   pick one from anywhere.

Steam Deck
----------
Desktop Mode: put the AppImage (or the unpacked folder) somewhere in your
home folder, e.g. ~/Games, and add it with Steam > Games > "Add a Non-Steam
Game to My Library" (Browse..., file type "All files", pick the AppImage or
play.sh). Copy your disc image into ~/.local/share/ItinerantTale/DISC/ (or
the folder's DISC/). Back in Gaming Mode it starts full screen at 1280x800;
the controls use Steam Input's default gamepad layout, so leave the
controller configuration on "Gamepad". The picture fits 800 lines exactly
with Settings > Video > Scaling: Fit.

Requirements: a 64-bit (x86_64) Linux with glibc 2.35 or newer (Ubuntu
22.04, Debian 12, Fedora 36, SteamOS 3 and later), and a GPU with Vulkan or
OpenGL 3.3. SDL2 is included; X11 and Wayland both work.

Files
-----
ItinerantTale, libSDL2-2.0.so.0   the program and SDL2 (zlib licence)
configs/                          settings and metadata (addresses and names only)
assets/                           original art and text made for this project
DISC/                             put your disc image here
memcards/                         your saves (created on first run)
game_assets/                      built from YOUR disc on first run; never shared
LICENSES/                         GPL-3.0-or-later text and third-party notices

Licence
-------
Itinerant Tale is free software under the GNU General Public License,
version 3 or later (LICENSES/LICENSE.txt). The complete corresponding source
code is at https://github.com/illum1nerdi/Itinerant-Tale (see the tag named
after this version). Vagrant Story is a trademark and copyright of Square
Enix; this project is not affiliated with or endorsed by them.
