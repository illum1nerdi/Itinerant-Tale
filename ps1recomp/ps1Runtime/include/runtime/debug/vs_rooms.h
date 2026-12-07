#pragma once
// Vagrant Story room data, read from the user's own disc at runtime (debug
// warp, src/psyq/vs_warp.cpp). Layouts from rood-reverse (CC0) names:
//
//   MAP/ZONEnnn.ZND  ZndHeader { mpdOffset, mpdLen, ... }; at mpdOffset,
//                    mpdLen / 8 vs_CdFile { lba, size }: the zone's rooms
//                    ("maps"), in map-id order.
//   MAP/MAPnnn.MPD   MpdHeader { roomSectionOffset, ... }; the room section
//                    starts with 24 u32 section lengths (0x60 bytes), then the
//                    sections in order: geometry, collision map, tile map,
//                    doors, ... The door section is doorLen / 12 vs_Warp:
//                    the room's exits and where each one leads.
//   SMALL/SCENnnn.ARM the map screen's scene: roomCount, roomCount
//                    { visited u32, size u32, zone u16, map u16 }, the rooms'
//                    outlines (sum of sizes), then roomCount { name[32],
//                    prev s16, next s16 }.
//
// vs_Warp (12 bytes): zndId u8, mpdId u8, targetTile u16 {x:5, z:5,
// surface:3, arrivalSurface:3}, u16 {unlockValue:8, x:5, facing:2,
// walkForward:1}, u16 {unlockFlag:10, z:5, faceCamera:1}, doorId u8, pad[3].

#include <array>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace ps1::debug::vs {

/// One exit of a room (a vs_Warp from its MPD's door section).
struct Door {
  std::array<uint8_t, 12> raw{};
  int zone = 0, map = 0;      // where it leads
  int x = 0, z = 0;           // arrival tile (targetTile.x/.z)
  int unlockFlag = 0, unlockValue = 0;
  int doorId = 0;
};

/// A room on the map screen: its zone/map ids and name.
struct SceneRoom {
  int scene = 0; // SCENnnn.ARM number
  int zone = 0, map = 0;
  std::string name;
};

/// PS1_WARP's one destination: "<zone>:<map>" or "<zone>:<map>:<x>:<z>".
struct WarpSpec {
  int zone = -1, map = -1;
  int x = -1, z = -1; // -1: arrive the way a door into the room does
};

/// Parses a comma-separated list of WarpSpecs; false on a bad entry.
bool parseWarpList(const std::string &text, std::vector<WarpSpec> &out);

/// The {lba, size} of each of a zone's MPDs, from its ZND file.
std::vector<std::pair<uint32_t, uint32_t>> zndMpdFiles(const std::vector<uint8_t> &znd);

/// The door section of an MPD file.
std::vector<Door> mpdDoors(const std::vector<uint8_t> &mpd);

/// Decodes a vs_Warp record.
Door decodeDoor(const uint8_t *p);

/// The rooms (and names) of a SCENnnn.ARM file.
std::vector<SceneRoom> sceneRooms(const std::vector<uint8_t> &arm, int scene);

/// Game text (the US table's letters, digits and punctuation) to ASCII;
/// stops at the terminator (0xE7), skips control codes.
std::string decodeText(const uint8_t *p, size_t n);

} // namespace ps1::debug::vs
