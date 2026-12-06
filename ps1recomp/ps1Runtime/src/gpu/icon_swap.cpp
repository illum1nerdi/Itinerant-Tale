// ps1Runtime -- swap a game's button-prompt icons in VRAM for our own.
// See runtime/gpu/icon_swap.h.

#include <runtime/gpu/gpu.h>
#include <runtime/gpu/icon_swap.h>

#include <fmt/format.h>
#include <toml.hpp>

#include <algorithm>
#include <cstdlib>
#include <tuple>
#include <fstream>
#include <iterator>

namespace ps1::gpu {

namespace {

// Below this max-min channel spread a colour counts as grey (quantize4).
constexpr int kGreyChroma = 48;

uint32_t be32(const uint8_t *p) {
  return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3];
}

std::array<uint16_t, 16> readClut(GPU &gpu, int x, int y) {
  std::array<uint16_t, 16> clut{};
  const Color16 *vram = gpu.getVRAM();
  for (int i = 0; i < 16; ++i)
    clut[i] = vram[y * GPU::VRAM_WIDTH + x + i].raw;
  return clut;
}

std::vector<uint8_t> readFile(const std::string &path) {
  std::ifstream f(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>()};
}

} // namespace

bool decodeStoredPng(std::span<const uint8_t> file, Image &out, std::string &err) {
  static const uint8_t sig[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
  if (file.size() < 8 || !std::equal(sig, sig + 8, file.begin())) {
    err = "not a PNG";
    return false;
  }
  std::vector<uint8_t> z;
  int w = 0, h = 0;
  for (size_t p = 8; p + 12 <= file.size();) {
    const uint32_t len = be32(&file[p]);
    if (p + 12 + len > file.size()) {
      err = "truncated chunk";
      return false;
    }
    const std::string type(reinterpret_cast<const char *>(&file[p + 4]), 4);
    const uint8_t *d = &file[p + 8];
    if (type == "IHDR") {
      w = static_cast<int>(be32(d));
      h = static_cast<int>(be32(d + 4));
      if (d[8] != 8 || d[9] != 6 || d[12] != 0) {
        err = "not 8-bit RGBA, non-interlaced";
        return false;
      }
    } else if (type == "IDAT") {
      z.insert(z.end(), d, d + len);
    } else if (type == "IEND") {
      break;
    }
    p += 12 + len;
  }
  if (w <= 0 || h <= 0 || z.size() < 2) {
    err = "no image data";
    return false;
  }
  std::vector<uint8_t> raw;
  size_t p = 2; // zlib header
  for (bool last = false; !last;) {
    if (p + 5 > z.size()) {
      err = "truncated deflate stream";
      return false;
    }
    const uint8_t hdr = z[p];
    last = hdr & 1;
    if ((hdr >> 1) & 3) {
      err = "compressed deflate block (regenerate with tools/make_button_icons.py)";
      return false;
    }
    const size_t n = z[p + 1] | z[p + 2] << 8;
    p += 5;
    if (p + n > z.size()) {
      err = "truncated stored block";
      return false;
    }
    raw.insert(raw.end(), z.begin() + p, z.begin() + p + n);
    p += n;
  }
  const size_t stride = size_t(w) * 4 + 1;
  if (raw.size() < stride * h) {
    err = "short image data";
    return false;
  }
  out.w = w;
  out.h = h;
  out.rgba.resize(size_t(w) * h * 4);
  for (int y = 0; y < h; ++y) {
    if (raw[y * stride] != 0) {
      err = "filtered row";
      return false;
    }
    std::copy_n(&raw[y * stride + 1], size_t(w) * 4, &out.rgba[size_t(y) * w * 4]);
  }
  return true;
}

std::vector<uint16_t> quantize4(const Image &img, int x, int y, int w, int h,
                                const std::array<uint16_t, 16> &clut) {
  int pal[16][3];
  for (int i = 0; i < 16; ++i) {
    pal[i][0] = (clut[i] & 31) << 3;
    pal[i][1] = ((clut[i] >> 5) & 31) << 3;
    pal[i][2] = ((clut[i] >> 10) & 31) << 3;
  }
  std::vector<uint16_t> words(size_t(w / 4) * h, 0);
  for (int j = 0; j < h; ++j)
    for (int i = 0; i < w; ++i) {
      const int sx = x + i, sy = y + j;
      int index = 0;
      if (sx >= 0 && sy >= 0 && sx < img.w && sy < img.h) {
        const uint8_t *px = &img.rgba[(size_t(sy) * img.w + sx) * 4];
        if (px[3] >= 128) {
          // Near-grey pixels only take near-grey entries: a sparse palette
          // (Vagrant Story's has no grey between 128 and 200) otherwise
          // turns light grey anti-aliasing pale blue.
          auto chroma = [](int r, int g, int b) {
            return std::max({r, g, b}) - std::min({r, g, b});
          };
          const bool grey = chroma(px[0], px[1], px[2]) < kGreyChroma;
          long best = -1;
          for (int k = 1; k < 16; ++k) {
            if (clut[k] == 0) // transparent black: not a colour we can use
              continue;
            if (grey && chroma(pal[k][0], pal[k][1], pal[k][2]) >= kGreyChroma)
              continue;
            const long dr = px[0] - pal[k][0], dg = px[1] - pal[k][1], db = px[2] - pal[k][2];
            const long d = 3 * dr * dr + 4 * dg * dg + 2 * db * db;
            if (best < 0 || d < best) {
              best = d;
              index = k;
            }
          }
        }
      }
      words[size_t(j) * (w / 4) + i / 4] |= static_cast<uint16_t>(index << (4 * (i % 4)));
    }
  return words;
}

uint32_t crc32Words(const uint16_t *words, size_t n) {
  uint32_t c = 0xFFFFFFFFu;
  for (size_t i = 0; i < n; ++i)
    for (int b = 0; b < 2; ++b) {
      c ^= (words[i] >> (8 * b)) & 0xFF;
      for (int k = 0; k < 8; ++k)
        c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1)));
    }
  return ~c;
}

bool IconSwap::load(const std::string &dir, std::string &err) {
  toml::value index;
  try {
    index = toml::parse(dir + "/icons.toml");
  } catch (const std::exception &e) {
    err = e.what();
    return false;
  }
  auto rect = [](const toml::value &v) {
    std::array<int, 4> r{};
    for (int i = 0; i < 4; ++i)
      r[i] = static_cast<int>(v.at(i).as_integer());
    return r;
  };
  for (const auto &[family, icons] : index.as_table()) {
    Image img;
    const auto bytes = readFile(dir + "/" + family + ".png");
    if (!decodeStoredPng(bytes, img, err)) {
      err = family + ".png: " + err;
      return false;
    }
    std::map<std::string, std::array<int, 4>> native, inl, shortRects;
    for (const auto &[name, v] : icons.as_table()) {
      native[name] = rect(v.at("native"));
      inl[name] = rect(v.at("inline"));
      if (v.contains("short"))
        shortRects[name] = rect(v.at("short"));
    }
    addFamily(family, std::move(img), std::move(native), std::move(inl), std::move(shortRects));
  }
  return true;
}

void IconSwap::addFamily(const std::string &family, Image atlas,
                         std::map<std::string, std::array<int, 4>> native,
                         std::map<std::string, std::array<int, 4>> inl,
                         std::map<std::string, std::array<int, 4>> shortRects) {
  families_[family] =
      Family{std::move(atlas), std::move(native), std::move(inl), std::move(shortRects)};
}

void IconSwap::setPage(int wordX, int wordY, int clutX, int clutY) {
  pageX_ = wordX;
  pageY_ = wordY;
  clutX_ = clutX;
  clutY_ = clutY;
}

void IconSwap::addSlot(const IconSlot &slot) { slots_.push_back(SlotState{slot, {}, 0, {}}); }

void IconSwap::setClutColours(const std::string &family, std::map<int, uint16_t> entries) {
  clutColours_[family] = std::move(entries);
}

bool parseClutColour(std::string_view key, int64_t value, int &entry, uint16_t &colour,
                     std::string &err) {
  const std::string k(key);
  char *end = nullptr;
  const long n = std::strtol(k.c_str(), &end, 10);
  if (k.empty() || *end || n < 1 || n > 15) {
    err = fmt::format("clut_colours: entry '{}' is not 1..15", key);
    return false;
  }
  if (value < 0 || value > 0x7FFF) {
    err = fmt::format("clut_colours: colour {:#x} for entry {} is not 15-bit BGR", value, n);
    return false;
  }
  entry = static_cast<int>(n);
  colour = static_cast<uint16_t>(value);
  return true;
}

bool IconSwap::applyClut(GPU &gpu, const std::string &family, std::array<uint16_t, 16> &clut) {
  if (!clutStockCrc_)
    return false;
  const uint32_t crc = crc32Words(clut.data(), clut.size());
  if (crc == clutStockCrc_) { // the game's own (perhaps re-uploaded)
    clutStock_ = clut;
    haveClutStock_ = true;
    clutOurs_ = 0;
  } else if (!clutOurs_ || crc != clutOurs_ || !haveClutStock_) {
    return false; // not the stock CLUT and not ours: leave it alone
  }
  std::array<uint16_t, 16> want = clutStock_;
  if (auto it = clutColours_.find(family); it != clutColours_.end())
    for (const auto &[k, v] : it->second)
      if (k >= 1 && k < 16) // keep the stock entry's semi-transparency bit
        want[k] = static_cast<uint16_t>((v & 0x7FFF) | (clutStock_[k] & 0x8000));
  clutOurs_ = want == clutStock_ ? 0 : crc32Words(want.data(), want.size());
  if (want == clut)
    return false;
  gpu.writeVramWords(clutX_, clutY_, 16, 1, want.data());
  clut = want;
  return true;
}

int IconSwap::apply(GPU &gpu, const Chooser &choose, const std::string &family) {
  const Color16 *vram = gpu.getVRAM();
  // Pass 1: which slots hold the stock icon or ours, and what each gets.
  struct Plan {
    bool live = false;
    std::vector<uint16_t> cur;
    std::string family, name;
    const Family *fam = nullptr;
    const std::array<int, 4> *rect = nullptr;
  };
  std::vector<Plan> plans(slots_.size());
  bool pageSlotLive = false, pageSlotStock = false;
  for (size_t n = 0; n < slots_.size(); ++n) {
    SlotState &s = slots_[n];
    Plan &p = plans[n];
    const IconSlot &sl = s.slot;
    const int wx = pageX_ + sl.tx / 4, wy = pageY_ + sl.ty, ww = sl.w / 4;
    p.cur.resize(size_t(ww) * sl.h);
    for (int j = 0; j < sl.h; ++j)
      for (int i = 0; i < ww; ++i)
        p.cur[size_t(j) * ww + i] = vram[(wy + j) * GPU::VRAM_WIDTH + wx + i].raw;
    const uint32_t crc = crc32Words(p.cur.data(), p.cur.size());
    if (crc == sl.stockCrc) {
      s.stock = p.cur; // the game (re)uploaded its own icon
      s.ours = 0;
      s.key.clear();
    } else if (!s.ours || crc != s.ours) {
      continue; // not the stock icon and not ours: leave it alone
    }
    p.live = true;
    std::tie(p.family, p.name) = choose(sl.button);
    if (!p.family.empty()) {
      auto f = families_.find(p.family);
      if (f != families_.end()) {
        // The rect of the slot's size: inline for text glyphs; otherwise
        // native, or the short variant (a 16x16 keycap in a 16x12 L1 slot).
        const std::map<std::string, std::array<int, 4>> *sets[2] = {
            sl.inlineStyle ? &f->second.inl : &f->second.native,
            sl.inlineStyle ? nullptr : &f->second.shortRects};
        for (const auto *rects : sets) {
          if (!rects)
            continue;
          auto it = rects->find(p.name);
          if (it != rects->end() && it->second[2] == sl.w && it->second[3] == sl.h) {
            p.fam = &f->second;
            p.rect = &it->second;
            break;
          }
        }
      }
    }
    if (!sl.palette) {
      pageSlotLive = true;
      pageSlotStock |= !p.rect;
    }
  }

  // The page CLUT: the family's colours only while its icons are on the page,
  // and never under a stock icon (which would show the recoloured entries).
  std::array<uint16_t, 16> pageClut = readClut(gpu, clutX_, clutY_);
  clutWritten_ =
      applyClut(gpu, pageSlotLive && !pageSlotStock ? family : std::string(), pageClut);

  // Pass 2: paint.
  int written = 0;
  for (size_t n = 0; n < slots_.size(); ++n) {
    SlotState &s = slots_[n];
    const Plan &p = plans[n];
    if (!p.live)
      continue;
    const IconSlot &sl = s.slot;
    const std::array<uint16_t, 16> &clut = sl.palette ? *sl.palette : pageClut;
    const uint32_t clutCrc = crc32Words(clut.data(), clut.size());
    const std::string key =
        p.rect ? fmt::format("{}/{}/{:08x}", p.family, p.name, clutCrc) : std::string();
    if (key == s.key)
      continue;
    std::vector<uint16_t> words =
        p.rect ? quantize4(p.fam->atlas, (*p.rect)[0], (*p.rect)[1], sl.w, sl.h, clut) : s.stock;
    if (words.size() != p.cur.size())
      continue;
    gpu.writeVramWords(pageX_ + sl.tx / 4, pageY_ + sl.ty, sl.w / 4, sl.h, words.data());
    s.ours = p.rect ? crc32Words(words.data(), words.size()) : 0;
    s.key = key;
    ++written;
  }
  return written;
}

} // namespace ps1::gpu
