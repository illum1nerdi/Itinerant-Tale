// Vagrant Story room data parsers (see runtime/debug/vs_rooms.h).
#include "runtime/debug/vs_rooms.h"

#include <cstdlib>
#include <cstring>

namespace ps1::debug::vs {
namespace {

uint32_t le32(const std::vector<uint8_t> &d, size_t off) {
  if (off + 4 > d.size())
    return 0;
  return d[off] | (d[off + 1] << 8) | (d[off + 2] << 16) | (static_cast<uint32_t>(d[off + 3]) << 24);
}
uint16_t le16(const uint8_t *p) { return static_cast<uint16_t>(p[0] | (p[1] << 8)); }

bool parseInt(const std::string &s, int &v) {
  if (s.empty())
    return false;
  char *end = nullptr;
  const long n = std::strtol(s.c_str(), &end, 0);
  if (*end || n < 0 || n > 0xFFFF)
    return false;
  v = static_cast<int>(n);
  return true;
}

} // namespace

bool parseWarpList(const std::string &text, std::vector<WarpSpec> &out) {
  size_t start = 0;
  while (start <= text.size()) {
    size_t comma = text.find(',', start);
    if (comma == std::string::npos)
      comma = text.size();
    std::string item = text.substr(start, comma - start);
    start = comma + 1;
    if (item.empty()) {
      if (comma == text.size())
        break;
      continue;
    }
    std::vector<std::string> parts;
    for (size_t p = 0;;) {
      const size_t c = item.find(':', p);
      parts.push_back(item.substr(p, c == std::string::npos ? std::string::npos : c - p));
      if (c == std::string::npos)
        break;
      p = c + 1;
    }
    WarpSpec w;
    if ((parts.size() != 2 && parts.size() != 4) || !parseInt(parts[0], w.zone) ||
        !parseInt(parts[1], w.map) || w.zone > 255 || w.map > 255)
      return false;
    if (parts.size() == 4 && (!parseInt(parts[2], w.x) || !parseInt(parts[3], w.z) ||
                              w.x > 31 || w.z > 31))
      return false;
    out.push_back(w);
  }
  return true;
}

std::vector<std::pair<uint32_t, uint32_t>> zndMpdFiles(const std::vector<uint8_t> &znd) {
  std::vector<std::pair<uint32_t, uint32_t>> out;
  const uint32_t off = le32(znd, 0), len = le32(znd, 4);
  if (off >= znd.size() || len > znd.size() - off)
    return out;
  for (uint32_t i = 0; i + 8 <= len; i += 8)
    out.emplace_back(le32(znd, off + i), le32(znd, off + i + 4));
  return out;
}

Door decodeDoor(const uint8_t *p) {
  Door d;
  std::memcpy(d.raw.data(), p, 12);
  d.zone = p[0];
  d.map = p[1];
  const uint16_t tt = le16(p + 2), w4 = le16(p + 4), w6 = le16(p + 6);
  d.x = tt & 31;
  d.z = (tt >> 5) & 31;
  d.unlockValue = w4 & 0xFF;
  d.unlockFlag = w6 & 0x3FF;
  d.doorId = p[8];
  return d;
}

std::vector<Door> mpdDoors(const std::vector<uint8_t> &mpd) {
  std::vector<Door> out;
  const uint32_t room = le32(mpd, 0);
  if (room == 0 || room + 0x60 > mpd.size())
    return out;
  uint64_t at = room + 0x60;
  for (int i = 0; i < 3; ++i)
    at += le32(mpd, room + 4 * i); // geometry, collision map, tile map
  const uint32_t len = le32(mpd, room + 12);
  if (at + len > mpd.size())
    return out;
  for (uint32_t i = 0; i + 12 <= len; i += 12)
    out.push_back(decodeDoor(mpd.data() + at + i));
  return out;
}

std::vector<SceneRoom> sceneRooms(const std::vector<uint8_t> &arm, int scene) {
  std::vector<SceneRoom> out;
  const uint32_t count = le32(arm, 0);
  if (count == 0 || count > 256 || 4 + 12ull * count > arm.size())
    return out;
  uint64_t names = 4 + 12ull * count;
  for (uint32_t i = 0; i < count; ++i)
    names += le32(arm, 4 + 12 * i + 4);
  for (uint32_t i = 0; i < count; ++i) {
    const uint8_t *h = arm.data() + 4 + 12 * i;
    SceneRoom r;
    r.scene = scene;
    r.zone = le16(h + 8);
    r.map = le16(h + 10);
    const uint64_t at = names + 36ull * i;
    if (at + 32 <= arm.size())
      r.name = decodeText(arm.data() + at, 32);
    out.push_back(r);
  }
  return out;
}

std::string decodeText(const uint8_t *p, size_t n) {
  static const char *kPunct = " !\"#$%&'()=@[];:,./\\<>?_-+*`{}"; // 0x8F..0xAC
  std::string s;
  for (size_t i = 0; i < n; ++i) {
    const uint8_t c = p[i];
    if (c == 0xE7)
      break;
    if (c < 10)
      s += static_cast<char>('0' + c);
    else if (c < 36)
      s += static_cast<char>('A' + c - 10);
    else if (c < 62)
      s += static_cast<char>('a' + c - 36);
    else if (c >= 0x8F && c < 0x8F + std::strlen(kPunct))
      s += kPunct[c - 0x8F];
    else if (c == 0xE8)
      s += ' ';
    else if (c == 0xEC || c >= 0xED) {
      ++i; // a control code or a Japanese glyph: two bytes
    }
  }
  // Trim the spaces the layout codes leave.
  while (!s.empty() && s.back() == ' ')
    s.pop_back();
  size_t b = 0;
  while (b < s.size() && s[b] == ' ')
    ++b;
  return s.substr(b);
}

} // namespace ps1::debug::vs
