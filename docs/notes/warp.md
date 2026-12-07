# Debug warp (zone/room jump)

ROADMAP "Debug tools" → Warp. Code: `ps1recomp/ps1Runtime/src/psyq/vs_warp.cpp`
(guest side), `src/debug/vs_rooms.cpp` (disc parsers, unit-tested in
`ps1Test/runtime/test_vs_rooms.cpp`). Function and variable names are
rood-reverse's (CC0). The tool reads room names from the user's disc at
runtime; the zone and room names below are listed by request as plain
labels (titles only, no game data files or text dumps).

## Use

Debug mode only (`--debug` / `PS1_DEBUG=1`).

- `PS1_WARP=<zone>:<room>` warps once the field is idle. `<zone>:<room>:<x>:<z>`
  forces the arrival tile (0..31). A comma list warps room after room, each
  once the previous one has arrived.
- `PS1_WARP=list` (or `list,<zone>:<room>,...`) prints every room the map
  screen knows: `zone:room scene name`.
- Log lines: `[warp] vsync=N from Z:R (name) to zone Z room R (name), tile x,z
  (the door from Z:R)`, then `[warp] vsync=N arrived: zone Z room R (name), n
  VBlanks` and one `[warp]   exit -> Z:R name tile x,z door d lock f>=v` per
  exit of the room arrived in.
- For the room sweep (`tools/room_sweep.py`, [room-sweep.md](room-sweep.md)):
  `PS1_WARP_DWELL=<n>` keeps each room at least n VBlanks before the next
  warp of a list (the 30 idle frames still apply), and
  `PS1_WARP_SHOT=<dir>[:<n>]` writes the displayed frame to
  `<dir>/warp_<zone>_<room>.ppm` n VBlanks (default 120) after each arrival
  (log: `[warp] vsync=N shot Z:R`).
- Regress: `warp-snowfly` (wine-cellar fixture → 40:0), and the
  `snowfly-forest` fixture (a save in 40:0, made by regress.py from the
  wine-cellar save with the warp) with `snowfly-forest-map` (map screen opens
  there). Fixtures may now start from another fixture (`from_save` in a
  `[fixture.*]` table).

## Mechanism (USA addresses)

The warp does what stepping on a door tile does (BATTLE, the door branch of
the actor-movement code):

1. Wait until the field is idle for 30 frames: `D_800F196C` (control mode)
   == 1, `vs_battle_menuState.currentMenu` (0x800F51C0) == 0x3F,
   `vs_battle_screenTransitionStep` (0x800F1A48) == 0, and no ZND/MPD file
   loading (`zoneContext.zndCdFile` 0x800F18A0 and `.mpdCdFile` 0x800F18D8
   are NULL). Checked at the entry of BATTLE's frame swap (0x8007629C, the
   `vs_chest_debug` entry hook; `vs_warp_frame` runs first).
2. Write a 12-byte `vs_Warp` to 0x8000FF40 (kernel area the HLE BIOS leaves
   unused) and call `warpToMap` (0x8007C4E0, same zone) or `warpToZone`
   (0x8007C5C0, other zone) with `(warp, effect 0, speed 8)`, then
   `func_800A0ABC(0)` (clears Ashley's walk). `func_8008B8F8(warp)` (records
   the door entered: `D_800F1CC8`, `vs_battle_doorEntered`) is called only
   when the record is one of the current room's own doors: it looks the
   doorId up in the current room's scene data, so a foreign record would mark
   an unrelated map door as used (and saves keep that). Otherwise the warp
   routines' own `func_8008B8F8(NULL)` stands.
   `warpToZone` copies the record to `vs_battle_spawnPoint` (0x800F1AB0), sets
   the screen transition (step 2) and queues `MAP/ZONEnnn.ZND`; the game then
   loads the room as for a real door.
3. "Arrived" is the next idle frame; `zoneContext.zndId` (0x800F1880) and
   `zoneContext.mapId` (0x800F18B4) then name the room.

The `vs_Warp` is a real door record: the first door, in the target zone's
rooms and then in every other zone, whose destination is the wanted room. So
Ashley arrives on a door tile with the game's own facing. If no door leads in,
give a tile (`:<x>:<z>`).

Other routines seen: `func_8007C694(locationId, x, z, effect, speed)` is the
teleport by location id (`vs_main_locationZoneMapIds[]`, 512 (zone, map)
byte pairs in the boot EXE); `getLocationId` (0x8007C81C) maps back.
`warpToMapThroughDoor` 0x8007C580 / `warpToZoneThroughDoor` 0x8007C654 add a
door lookup around the player's tile.

## Ids

- **zone** = `zoneContext.zndId` = the `ZONEnnn.ZND` number. Wine Cellar is 9.
- **room** = `zoneContext.mapId` = index into the ZND's MPD list (0-based).
- The map screen's scene files (`SMALL/SCENnnn.ARM`) number rooms from 1 (the
  MPD's own section F id): ARM `zone:map` = our `zone:room+1`.

Zones with named rooms (scene number in brackets; `PS1_WARP=list` for the
per-room names): 9 Wine Cellar [1] (11 and 12 are single-room zones of the same
scene), 13/14 Catacombs [2], 15-17 Sanctum [3], 50 Abandoned Mines B1 [4],
51 Abandoned Mines B2 [5], 53 Limestone Quarry [6], 30/31 Temple of Kiltia [7],
22-25 Great Cathedral [8-12], 54 Forgotten Pathway [13], 52 Escapeway [14],
55/56 Iron Maiden [15-17], 48 Undercity West [19], 49 Undercity East [20],
29 The Keep [21], 28 City Walls [22-25], **40 Snowfly Forest [26]**,
41 Snowfly Forest East [27], 39 Town Center (Plateia Lumitar) [30],
42/47 workshops. Scene 18 (zones 32-38) has no readable names.

## Snowfly Forest (zone 40, `ZONE040.ZND`)

26 rooms, 0..25. Names (room: name): 0 The Hunt Begins, 1 Which Way Home,
2 The Giving Trees, 3 The Wounded Boar, 4 Golden Egg Way, 5 The Birds and the
Bees, 6 The Woodcutter's Run, 7 The Wolves' Choice, 8 Howl of the Wolf King,
9 Fluttering Hope, 10 Traces of the Beast, 11 The Yellow Wood, 12 They Also
Feed, 13 Where Soft Rains Fell, 14 The Spirit Trees, 15 The Silent Hedges,
16 Lamenting to the Moon, 17 The Hollow Hills, 18 Running with the Wolves,
19 You Are the Prey, 20 The Secret Path, 21 The Faerie Circle, 22 Return to
the Land, 23 Forest River, 24 Hewn from Nature, 25 The Wood Gate.
Snowfly Forest East is zone 41 (rooms 0-2).

### Room exits (which exit leads to which room)

Stored per room in its MPD, not in the map screen data:

- `MAP/ZONE040.ZND`: `ZndHeader { mpdOffset, mpdLen, ... }`; at `mpdOffset`,
  `mpdLen / 8` `{ lba, size }`: room *n*'s MPD.
- MPD: `MpdHeader.roomSectionOffset` (u32 at 0) → room section: 24 u32 section
  lengths (0x60 bytes) then the sections in order: geometry, collision map,
  tile map, **doors**, lighting, ... The door section is `doorLen / 12`
  `vs_Warp` records = the room's exits:
  - `+0` zndId, `+1` mpdId: the destination room;
  - `+2` u16 targetTile `{x:5, z:5, surface:3, arrivalSurface:3}`: where
    Ashley arrives **in the destination** (not where the exit is);
  - `+4` u16 `{unlockValue:8, x:5, facing:2, walkForward:1}`, `+6` u16
    `{unlockFlag:10, z:5, faceCamera:1}`: the exit is usable once state flag
    `unlockFlag` >= `unlockValue` (`getStateFlag`, 0x800BEBF4);
  - `+8` doorId.
- Which tile triggers which record: the tile map's door cells
  (`cell->unk0_14`) → `func_8008BAC8(x, z, surface)` returns the list of
  records for that tile. Each forest exit is two tiles wide, so a room lists
  each neighbour twice (one record per tile).
- At runtime the current room's records are at `vs_battle_roomData.doorSection`
  (count `header.doorSectionLen / 12`); `[warp]   exit ->` lines print them.

Seen (from the arrival log): 0 → 21 (twice), 1; 1 → 0, 2, 3, 5;
5 → 1, 12, 2, 10; 10 → 5, 9, 11, 4. Forest rooms are about 16x16 tiles with
exits mid-edge (arrival tiles like 8,14 / 7,0 / 0,8 / 15,8).

The map screen draws rooms from the scene file (`SCEN026.ARM`): per room
`{visited, size, zone, map}`, then outline data (vertices, polys, floor/wall
lines, `vs_RoomDoor {vertex, id, flags}` points), then `{name[32], prev,
next}`. Those door points mark exits on the drawn outline; the MPD records
above are what links rooms. (In the forest each room has just one door point,
flags 1, id 255: the exits aren't marked at all.)

### Visited rooms and the forest map (`vs_forestmap.cpp`)

- `visited` in the ARM (and in the MPD's section F scene, which the field
  minimap draws) is filled at load by `vs_battle_setRoomsUnk0` (BATTLE
  0x8008B4D8) from `vs_main_mapStatus.roomFlags` (0x8005FFD8, 16 words = 512
  bits by location id; `areaFlags[2]` at +0x40 by scene id; part of the save).
  `setRoomSeen` (BATTLE 0x8006F53C) sets the current room's bit on every room
  entered (gated by `recordRoomSeen` 0x800F19A0, which a room script can clear).
- Location id = `getLocationId(zone, map)` (0x8007C81C) over
  `vs_main_locationZoneMapIds` (0x8004F0CC). Zone 40 rooms 0..25 = 179..204,
  zone 41 rooms 0..2 = 348..350.
- So the original map has no forest special case: it shows every forest room
  entered in that save. A fixture made by warping has only its arrival room.
- The `+4`/`+6` x and z of a door record are the exit's own tile in the room
  it is in (one tile inside the reverse door's arrival tile). The tile grid
  runs opposite to the scene's x and z (low tile x = the room's +x side).
  The tile grid size is the collision map's first two u16s.
- Field minimap: BATTLE `func_80098F8C(roomData.sectionF)` (0x80098F8C), with
  translation (0, 0, 256) and the caller's rotation and screen offset; rooms[0]
  is the current room.

## Caveats

- A warp leaves story flags as they were: rooms may run their first-visit
  events, doors may stay locked, enemies are spawned by the room's own rules.
  The forest from the Wine Cellar save works: no crash or softlock seen
  (40:0, 1, 5, 10 and Undercity West 48:0).
- Seen in the forest (40:0, 40:10): the camera view is filled with tree
  canopy and Ashley is hidden. This is the original's behaviour for that
  camera angle, not a port bug (see battle-room-render.md, "Snowfly Forest
  canopy"): the field camera's yaw is the player's L1/R1 angle carried over
  from the previous room and the save (0xE00 in the wine-cellar save), and
  the forest's per-tile canopy hiding only covers another view sector. One
  or two R1 presses show Ashley.
