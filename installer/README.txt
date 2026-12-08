Itinerant Tale
==============

A PC (and Android) port of Vagrant Story, built from the ground up on a
PlayStation 1 runtime. Project page and source code:
https://github.com/illum1nerdi/Itinerant-Tale

THIS DOWNLOAD CONTAINS NO PART OF THE GAME. You need your own copy of
Vagrant Story (the US release, serial SLUS-01040). Itinerant Tale runs the
game's own code from your disc image; nothing of Square Enix's is included
here, and your disc image never leaves your computer.

Getting started
---------------
1. Make a disc image of your own Vagrant Story disc (BIN/CUE or CHD is best;
   see "disc image goes here.txt" in the DISC folder for every accepted
   format). Use a full raw dump if you want movies and voices.
2. Copy the image into the DISC folder next to ItinerantTale.exe. Keep a
   .cue file and its .bin file(s) together, with their names unchanged.
3. Start "Itinerant Tale" (the shortcut, or Play.bat in the zip version).
   The first time, First Boot walks you through the rest: it checks your dump
   and builds the menu art and fonts from your own disc, on your computer.
   If no image is found in DISC, the Game files page lets you pick one from
   anywhere.

Windows requirements: 64-bit Windows 10 or later and a GPU with Vulkan or
OpenGL support. The game is played from the disc image by an
interpreter, so a reasonably modern CPU is recommended.

Files
-----
ItinerantTale.exe, *.dll   the program (the DLLs are SDL2 and the MinGW
                           threading library; their licences are in
                           LICENSES\)
configs\                   settings and metadata (addresses and names only)
assets\                    original art and text made for this project
DISC\                      put your disc image here
memcards\                  your saves (created on first run)
game_assets\               built from YOUR disc on first run; never shared
LICENSES\                  GPL-3.0-or-later text and third-party notices

Licence
-------
Itinerant Tale is free software under the GNU General Public License,
version 3 or later (LICENSES\LICENSE.txt). The complete corresponding source
code is at https://github.com/illum1nerdi/Itinerant-Tale (see the tag named
after this version). Vagrant Story is a trademark and copyright of Square
Enix; this project is not affiliated with or endorsed by them.
