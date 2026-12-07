// Vagrant Story items for the debug Fill inventory action (see
// runtime/debug/vs_items.h).
#include "runtime/debug/vs_items.h"

#include <fmt/format.h>

#include <algorithm>
#include <cstring>
#include <functional>
#include <map>
#include <set>

namespace ps1::debug::vs {
namespace {

uint32_t le32(const std::vector<uint8_t> &d, size_t off) {
  if (off + 4 > d.size())
    return 0;
  return d[off] | (d[off + 1] << 8) | (d[off + 2] << 16) | (static_cast<uint32_t>(d[off + 3]) << 24);
}
uint16_t le16(const uint8_t *p) { return static_cast<uint16_t>(p[0] | (p[1] << 8)); }
void put16(uint8_t *p, uint16_t v) {
  p[0] = static_cast<uint8_t>(v);
  p[1] = static_cast<uint8_t>(v >> 8);
}

// Item id ranges (USA; ITEMNAME.BIN order).
bool isBladeId(int id) { return id >= 1 && id <= 95; }
bool isGripId(int id) { return id >= 96 && id <= 126; }
bool isShieldId(int id) { return id >= 127 && id <= 142; }
bool isArmorId(int id) { return id >= 143 && id <= 255; }
bool isGemId(int id) { return id >= 256 && id <= 322; }

// vs_CharInitData (ZndEnemy, 0x464 bytes): weapon (vs_WeaponIntermediate)
// at +0x34, shield (vs_ShieldIntermediate) at +0x140, accessory
// (AccessoryIntermediate) at +0x204, limbs[6] (LimbInit, 0x5C) at +0x238
// with their ArmorIntermediate at +0x20.
constexpr size_t kEnemySize = 0x464;
constexpr size_t kEnemyWeapon = 0x34, kEnemyShield = 0x140, kEnemyAccessory = 0x204;
constexpr size_t kEnemyLimbs = 0x238, kLimbSize = 0x5C, kLimbArmor = 0x20;
// vs_WeaponIntermediate: blade, grip, gems[3] (0x30 each), material +0xF0,
// name[24] +0xF4. vs_ShieldIntermediate: base, gems[3], material +0xC0.
// ArmorIntermediate: equip, material +0x30.
constexpr size_t kUi = 0x30;
constexpr size_t kWeaponMaterial = 0xF0, kWeaponName = 0xF4, kShieldMaterial = 0xC0;

template <size_t N> using Rec = std::array<uint8_t, N>;

template <size_t N>
bool addOnce(std::vector<Rec<N>> &list, const uint8_t *p, size_t idOff, bool idIsByte = false) {
  const int id = idIsByte ? p[idOff] : le16(p + idOff);
  for (const auto &r : list)
    if ((idIsByte ? r[idOff] : le16(r.data() + idOff)) == id)
      return false;
  Rec<N> r;
  std::memcpy(r.data(), p, N);
  list.push_back(r);
  return true;
}

Rec<kUi> withMaterial(const uint8_t *ui, uint8_t material) {
  Rec<kUi> r;
  std::memcpy(r.data(), ui, kUi);
  r[0x13] = material;
  return r;
}

} // namespace

const CategoryLayout &layout(ItemCategory c) {
  static const CategoryLayout k[CategoryCount] = {
      {0x000, 32, 8, 0x00},  {0x280, 44, 16, 0x08}, {0x540, 16, 16, 0x18},
      {0x100, 48, 8, 0x28},  {0x640, 40, 16, 0x30}, {0x8C0, 28, 48, 0x40},
      {0xE00, 4, 64, 0x70},
  };
  return k[c];
}

int slotItemId(ItemCategory c, const uint8_t *r) {
  switch (c) {
  case Weapon: return r[1];      // .blade
  case Blade: return r[0];       // .id (u8)
  case Shield: return r[4];      // .base.id
  case Armor: return r[0];       // .id (u8)
  case Grip:
  case Gem:
  case Misc: return le16(r);     // .id (u16)
  default: return 0;
  }
}

void addZndItems(const std::vector<uint8_t> &znd, ItemCatalog &cat) {
  const uint32_t off = le32(znd, 8), len = le32(znd, 12);
  if (len == 0 || off + 4 > znd.size())
    return;
  const uint32_t n = le32(znd, off);
  if (n == 0 || n > 512)
    return;
  const size_t base = off + 4 + static_cast<size_t>(n) * 8;
  for (uint32_t k = 0; k < n; ++k) {
    const size_t r = base + k * kEnemySize;
    if (r + kEnemySize > znd.size())
      break;
    ++cat.enemies;
    const uint8_t *e = znd.data() + r;
    // The weapon: whole (blade and grip both set), and its parts.
    const uint8_t *w = e + kEnemyWeapon;
    const uint8_t material = w[kWeaponMaterial];
    if (isBladeId(le16(w)) && isGripId(le16(w + kUi))) {
      Rec<0x10C> rec;
      std::memcpy(rec.data(), w, rec.size());
      rec[0x13] = material; // the blade's material, as applyWeaponStats sets it
      bool seen = false;
      for (const auto &x : cat.weapons)
        seen = seen || le16(x.data()) == le16(w);
      if (!seen)
        cat.weapons.push_back(rec);
      const auto blade = withMaterial(w, material);
      addOnce(cat.blades, blade.data(), 0);
      addOnce(cat.grips, w + kUi, 0);
    }
    for (int g = 0; g < 3; ++g)
      if (isGemId(le16(w + kUi * (2 + g))))
        addOnce(cat.gems, w + kUi * (2 + g), 0);
    // The shield, with its gems.
    const uint8_t *s = e + kEnemyShield;
    if (isShieldId(le16(s))) {
      Rec<0xC4> rec;
      std::memcpy(rec.data(), s, rec.size());
      rec[0x13] = s[kShieldMaterial];
      bool seen = false;
      for (const auto &x : cat.shields)
        seen = seen || le16(x.data()) == le16(s);
      if (!seen)
        cat.shields.push_back(rec);
    }
    for (int g = 0; g < 3; ++g)
      if (isGemId(le16(s + kUi * (1 + g))))
        addOnce(cat.gems, s + kUi * (1 + g), 0);
    // Accessory (its own material byte) and the limbs' armour.
    const uint8_t *a = e + kEnemyAccessory;
    if (isArmorId(le16(a)))
      addOnce(cat.armor, a, 0);
    for (int l = 0; l < 6; ++l) {
      const uint8_t *ai = e + kEnemyLimbs + l * kLimbSize + kLimbArmor;
      if (isArmorId(le16(ai))) {
        const auto rec = withMaterial(ai, ai[kUi]);
        addOnce(cat.armor, rec.data(), 0);
      }
    }
  }
}

// vs_battle_copyUiBladeStats.
std::array<uint8_t, 44> bladeFromUi(const uint8_t *ui) {
  std::array<uint8_t, 44> b{};
  b[0] = ui[0];                       // id
  b[1] = ui[2];                       // subId
  b[2] = ui[3];                       // wepId
  b[3] = ui[4];                       // category
  put16(&b[4], le16(ui + 0x0A));      // maxDp
  put16(&b[6], le16(ui + 0x0E));      // maxPp
  put16(&b[8], le16(ui + 0x08));      // currentDp
  put16(&b[10], le16(ui + 0x0C));     // currentPp
  b[12] = ui[5];                      // strength
  b[13] = ui[6];                      // intelligence
  b[14] = ui[7];                      // agility
  b[15] = ui[0x12];                   // cost
  b[16] = static_cast<uint8_t>((ui[0x10] & 3) | ((ui[0x11] & 7) << 2)); // damageType, costType
  put16(&b[18], static_cast<uint16_t>(static_cast<int8_t>(ui[0x14]))); // unk12 = unk14
  std::memcpy(&b[20], ui + 0x18, 4);  // range
  std::memcpy(&b[24], ui + 0x20, 6);  // classes[0..5]
  std::memcpy(&b[32], ui + 0x28, 7);  // affinities[0..6]
  put16(&b[40], ui[0x13]);            // material
  return b;
}

// vs_battle_copyUiGripStats.
std::array<uint8_t, 16> gripFromUi(const uint8_t *ui) {
  std::array<uint8_t, 16> g{};
  put16(&g[0], le16(ui));             // id
  g[2] = ui[2];                       // subId
  g[3] = ui[4];                       // category
  g[4] = ui[0x15];                    // gemSlots
  g[5] = ui[5];
  g[6] = ui[6];
  g[7] = ui[7];
  std::memcpy(&g[8], ui + 0x1C, 4);   // types
  return g;
}

// vs_battle_copyUiGemStats.
std::array<uint8_t, 28> gemFromUi(const uint8_t *ui) {
  std::array<uint8_t, 28> g{};
  put16(&g[0], le16(ui));             // id
  g[2] = ui[2];                       // subId
  g[4] = ui[0x16];                    // gemEffects
  g[5] = ui[5];
  g[6] = ui[6];
  g[7] = ui[7];
  std::memcpy(&g[8], ui + 0x20, 6);   // classes[0..5]
  std::memcpy(&g[16], ui + 0x28, 7);  // affinities[0..6]
  return g;
}

// copyUiEquipmentStats (armour, accessories, a shield's base).
std::array<uint8_t, 40> armorFromUi(const uint8_t *ui) {
  std::array<uint8_t, 40> a{};
  a[0] = ui[0];
  a[1] = ui[2];
  a[2] = ui[3];
  a[3] = ui[4];
  put16(&a[4], le16(ui + 0x0A));
  put16(&a[6], le16(ui + 0x0E));
  put16(&a[8], le16(ui + 0x08));
  put16(&a[10], le16(ui + 0x0C));
  a[12] = ui[0x15];                   // gemSlots
  a[13] = ui[5];
  a[14] = ui[6];
  a[15] = ui[7];
  std::memcpy(&a[16], ui + 0x1C, 4);  // types
  std::memcpy(&a[20], ui + 0x20, 6);  // classes[0..5]
  std::memcpy(&a[28], ui + 0x28, 7);  // affinities[0..6]
  put16(&a[36], ui[0x13]);            // material
  return a;
}

std::vector<int> miscIds(const std::string &kind) {
  std::vector<int> out;
  auto range = [&](int a, int b) {
    for (int i = a; i <= b; ++i)
      out.push_back(i);
  };
  if (kind == "consumables") {
    range(323, 356);
  } else if (kind == "grimoires") {
    range(386, 395);
    for (int i = 399; i <= 419; i += 4)
      out.push_back(i);
    range(423, 456);
  } else if (kind == "keys") {
    range(458, 465);
  } else if (kind == "sigils") {
    range(466, 489);
  }
  return out;
}

namespace {

struct Bag {
  uint8_t *inv, *idx;
  uint8_t *rec(ItemCategory c, int slot) const {
    return inv + layout(c).offset + slot * layout(c).size;
  }
  int count(ItemCategory c) const {
    int n = 0;
    for (int i = 0; i < layout(c).capacity; ++i)
      n += slotItemId(c, rec(c, i)) != 0;
    return n;
  }
  int free(ItemCategory c) const { return layout(c).capacity - count(c); }
  int firstEmpty(ItemCategory c) const {
    for (int i = 0; i < layout(c).capacity; ++i)
      if (slotItemId(c, rec(c, i)) == 0)
        return i;
    return -1;
  }
  bool has(ItemCategory c, int id) const {
    for (int i = 0; i < layout(c).capacity; ++i)
      if (slotItemId(c, rec(c, i)) == id && id != 0)
        return true;
    return false;
  }
  // MAINMENU setItemIndex: the slot (1-based) goes to the first free entry
  // of the category's display order, unless it is listed already.
  void index(ItemCategory c, int slot) {
    uint8_t *list = idx + layout(c).indices;
    for (int i = 0; i < layout(c).capacity; ++i)
      if (list[i] == slot + 1)
        return;
    for (int i = 0; i < layout(c).capacity; ++i)
      if (list[i] == 0) {
        list[i] = static_cast<uint8_t>(slot + 1);
        return;
      }
  }
};

// Round-robin over a key (weapon type, armour kind): one of each first.
template <typename T> std::vector<const T *> spread(const std::vector<T> &items,
                                                    const std::function<int(const T &)> &key) {
  std::map<int, std::vector<const T *>> groups;
  for (const T &t : items)
    groups[key(t)].push_back(&t);
  std::vector<const T *> out;
  for (size_t round = 0; out.size() < items.size(); ++round)
    for (auto &[k, g] : groups)
      if (round < g.size())
        out.push_back(g[round]);
  return out;
}

int addGem(Bag &bag, const uint8_t *ui, int parent) {
  const int slot = bag.firstEmpty(Gem);
  if (slot < 0)
    return 0;
  auto g = gemFromUi(ui);
  put16(&g[24], static_cast<uint16_t>(parent)); // setItemIndex
  put16(&g[26], static_cast<uint16_t>(slot + 1));
  std::memcpy(bag.rec(Gem, slot), g.data(), g.size());
  bag.index(Gem, slot);
  return slot + 1;
}

int addBlade(Bag &bag, const uint8_t *ui, int weapon) {
  const int slot = bag.firstEmpty(Blade);
  if (slot < 0)
    return 0;
  auto b = bladeFromUi(ui);
  b[42] = static_cast<uint8_t>(weapon); // assembledWeaponIndex
  b[43] = static_cast<uint8_t>(slot + 1);
  std::memcpy(bag.rec(Blade, slot), b.data(), b.size());
  bag.index(Blade, slot);
  return slot + 1;
}

int addGrip(Bag &bag, const uint8_t *ui, int weapon) {
  const int slot = bag.firstEmpty(Grip);
  if (slot < 0)
    return 0;
  auto g = gripFromUi(ui);
  put16(&g[12], static_cast<uint16_t>(weapon));
  put16(&g[14], static_cast<uint16_t>(slot + 1));
  std::memcpy(bag.rec(Grip, slot), g.data(), g.size());
  bag.index(Grip, slot);
  return slot + 1;
}

int gemsIn(const uint8_t *first, int n) {
  int g = 0;
  for (int i = 0; i < n; ++i)
    g += isGemId(le16(first + kUi * i));
  return g;
}

} // namespace

FillReport fillInventory(uint8_t *inv, uint8_t *idx, const ItemCatalog &cat) {
  FillReport rep;
  Bag bag{inv, idx};
  for (int c = 0; c < CategoryCount; ++c)
    rep.before[c] = bag.count(static_cast<ItemCategory>(c));
  rep.catalogue[Weapon] = static_cast<int>(cat.weapons.size());
  rep.catalogue[Blade] = static_cast<int>(cat.blades.size());
  rep.catalogue[Grip] = static_cast<int>(cat.grips.size());
  rep.catalogue[Shield] = static_cast<int>(cat.shields.size());
  rep.catalogue[Armor] = static_cast<int>(cat.armor.size());
  rep.catalogue[Gem] = static_cast<int>(cat.gems.size());

  // Weapons, whole: one per blade type first. vs_mainMenu_copyItem's checks:
  // a weapon slot, a blade slot, a grip slot and room for its gems.
  using W = Rec<0x10C>;
  for (const W *w : spread<W>(cat.weapons, [](const W &x) { return x[4]; })) {
    const uint8_t *p = w->data();
    if (bag.has(Blade, le16(p)))
      continue; // that blade type is in the bag already
    if (bag.free(Weapon) == 0 || bag.free(Blade) == 0 || bag.free(Grip) == 0 ||
        bag.free(Gem) < gemsIn(p + 2 * kUi, 3)) {
      ++rep.skipped[Weapon];
      continue;
    }
    const int slot = bag.firstEmpty(Weapon);
    const int index = slot + 1;
    uint8_t *r = bag.rec(Weapon, slot);
    std::memset(r, 0, 32);
    r[0] = static_cast<uint8_t>(index);
    r[1] = static_cast<uint8_t>(addBlade(bag, p, index));
    r[2] = static_cast<uint8_t>(addGrip(bag, p + kUi, index));
    for (int g = 0; g < 3; ++g)
      if (isGemId(le16(p + kUi * (2 + g))))
        r[4 + g] = static_cast<uint8_t>(addGem(bag, p + kUi * (2 + g), index));
    std::memcpy(r + 8, p + kWeaponName, 24);
    bag.index(Weapon, slot);
  }
  // Loose blades and grips.
  using U = Rec<kUi>;
  for (const U *b : spread<U>(cat.blades, [](const U &x) { return x[4]; })) {
    if (bag.has(Blade, b->at(0)))
      continue;
    if (bag.free(Blade) == 0) {
      ++rep.skipped[Blade];
      continue;
    }
    addBlade(bag, b->data(), 0);
  }
  for (const U *g : spread<U>(cat.grips, [](const U &x) { return x[4]; })) {
    if (bag.has(Grip, le16(g->data())))
      continue;
    if (bag.free(Grip) == 0) {
      ++rep.skipped[Grip];
      continue;
    }
    addGrip(bag, g->data(), 0);
  }
  // Shields, with their gems (setItemIndex = index | 0x80). As the loot
  // screen leaves one: base.limb holds the slot too (copyShieldToInventory).
  for (const auto &s : cat.shields) {
    const uint8_t *p = s.data();
    if (bag.has(Shield, p[0]))
      continue;
    if (bag.free(Shield) == 0 || bag.free(Gem) < gemsIn(p + kUi, 3)) {
      ++rep.skipped[Shield];
      continue;
    }
    const int slot = bag.firstEmpty(Shield);
    const int index = slot + 1;
    uint8_t *r = bag.rec(Shield, slot);
    std::memset(r, 0, 48);
    r[0] = static_cast<uint8_t>(index);
    const auto base = armorFromUi(p);
    std::memcpy(r + 4, base.data(), base.size());
    r[4 + 38] = static_cast<uint8_t>(index);
    for (int g = 0; g < 3; ++g)
      if (isGemId(le16(p + kUi * (1 + g))))
        r[44 + g] = static_cast<uint8_t>(addGem(bag, p + kUi * (1 + g), index | 0x80));
    bag.index(Shield, slot);
  }
  // Armour and accessories: one of each kind (category) first.
  for (const U *a : spread<U>(cat.armor, [](const U &x) { return x[4]; })) {
    if (bag.has(Armor, a->at(0)))
      continue;
    if (bag.free(Armor) == 0) {
      ++rep.skipped[Armor];
      continue;
    }
    const int slot = bag.firstEmpty(Armor);
    auto r = armorFromUi(a->data());
    r[39] = static_cast<uint8_t>(slot + 1);
    std::memcpy(bag.rec(Armor, slot), r.data(), r.size());
    bag.index(Armor, slot);
  }
  // Loose gems.
  for (const auto &g : cat.gems) {
    if (bag.has(Gem, le16(g.data())))
      continue;
    if (bag.free(Gem) == 0) {
      ++rep.skipped[Gem];
      continue;
    }
    addGem(bag, g.data(), 0);
  }
  // Misc: keys and sigils (the loot screen's key flag too), consumables
  // (stacks of 99), grimoires, while slots last.
  for (const char *kind : {"keys", "sigils", "consumables", "grimoires"}) {
    const std::string k = kind;
    const int want = k == "consumables" ? 99 : 1;
    int added = 0, total = 0;
    for (int id : miscIds(k)) {
      ++total;
      bool done = false;
      for (int i = 0; i < layout(Misc).capacity && !done; ++i) {
        uint8_t *r = bag.rec(Misc, i);
        if (le16(r) == id) {
          r[2] = static_cast<uint8_t>(std::max<int>(r[2], want));
          done = true;
          ++added;
        }
      }
      if (done)
        continue;
      const int slot = bag.firstEmpty(Misc);
      if (slot < 0) {
        ++rep.skipped[Misc];
        continue;
      }
      uint8_t *r = bag.rec(Misc, slot);
      put16(r, static_cast<uint16_t>(id));
      r[2] = static_cast<uint8_t>(want);
      r[3] = static_cast<uint8_t>(slot + 1);
      bag.index(Misc, slot);
      if (id > 457)
        rep.newKeyItems.push_back(id);
      ++added;
    }
    rep.notes.push_back(fmt::format("{} {}/{}", kind, added, total));
  }
  for (int c = 0; c < CategoryCount; ++c)
    rep.after[c] = bag.count(static_cast<ItemCategory>(c));
  return rep;
}

std::string describeInventory(const uint8_t *inv) {
  static const char *kNames[CategoryCount] = {"weapons", "blades", "grips", "shields",
                                              "armor",   "gems",   "misc"};
  std::string s;
  for (int c = 0; c < CategoryCount; ++c) {
    const auto cc = static_cast<ItemCategory>(c);
    int n = 0;
    for (int i = 0; i < layout(cc).capacity; ++i)
      n += slotItemId(cc, inv + layout(cc).offset + i * layout(cc).size) != 0;
    s += fmt::format("{}{}={}/{}", c ? " " : "", kNames[c], n, layout(cc).capacity);
  }
  return s;
}

} // namespace ps1::debug::vs
