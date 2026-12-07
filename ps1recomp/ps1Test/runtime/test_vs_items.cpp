// Vagrant Story debug Fill inventory (runtime/debug/vs_items.h): synthetic
// records only.
#include <gtest/gtest.h>
#include <runtime/debug/vs_items.h>

#include <set>

namespace vs = ps1::debug::vs;

namespace {
void put16(uint8_t *p, int v) {
  p[0] = static_cast<uint8_t>(v);
  p[1] = static_cast<uint8_t>(v >> 8);
}
void put32(std::vector<uint8_t> &d, size_t at, uint32_t v) {
  for (int i = 0; i < 4; ++i)
    d[at + i] = static_cast<uint8_t>(v >> (8 * i));
}
// A vs_UiEquipment: id, category, DP, STR, material.
void ui(uint8_t *p, int id, int category, int dp = 1000, int str = 0, int material = 0) {
  put16(p, id);
  p[2] = static_cast<uint8_t>(id & 0x7F); // subId
  p[3] = 1;                               // wepId
  p[4] = static_cast<uint8_t>(category);
  p[5] = static_cast<uint8_t>(str);
  put16(p + 8, dp);
  put16(p + 0xA, dp);
  p[0x10] = 2;  // damageType
  p[0x11] = 5;  // costType
  p[0x12] = 7;  // cost
  p[0x13] = static_cast<uint8_t>(material);
  p[0x15] = 2;  // gemSlots
  p[0x16] = 9;  // gemEffects
  p[0x1C] = 3;  // types[0]
  p[0x20] = 11; // classes[0]
  p[0x28] = 12; // affinities[0]
}
// A ZND with `n` enemies: blade ids from `blade`, one grip, gem, shield,
// accessory and armour each.
std::vector<uint8_t> znd(int n, int blade) {
  const size_t base = 0x20 + 4 + n * 8;
  std::vector<uint8_t> d(base + n * 0x464);
  put32(d, 8, 0x20);
  put32(d, 12, static_cast<uint32_t>(d.size() - 0x20));
  put32(d, 0x20, static_cast<uint32_t>(n));
  for (int k = 0; k < n; ++k) {
    uint8_t *e = d.data() + base + k * 0x464;
    uint8_t *w = e + 0x34;
    ui(w, blade + k, 1 + k % 3, 1500, 4);
    ui(w + 0x30, 96 + k, 1);
    ui(w + 0x60, 260 + k, 0);
    w[0xF0] = 4; // material: iron
    w[0xF4] = 0x0B; // a name ("B")
    w[0xF5] = 0xE7;
    ui(e + 0x140, 127 + k, 0);
    ui(e + 0x170, 280 + k, 0);
    e[0x140 + 0xC0] = 5;
    ui(e + 0x204, 224 + k, 5);
    ui(e + 0x238 + 0x20, 143 + k, 2);
    e[0x238 + 0x20 + 0x30] = 6;
  }
  return d;
}
} // namespace

TEST(VsItems, ReadsEnemyEquipmentOncePerId) {
  vs::ItemCatalog cat;
  vs::addZndItems(znd(3, 10), cat);
  vs::addZndItems(znd(3, 10), cat); // the same ids again: no duplicates
  EXPECT_EQ(cat.enemies, 6);
  EXPECT_EQ(cat.weapons.size(), 3u);
  EXPECT_EQ(cat.blades.size(), 3u);
  EXPECT_EQ(cat.grips.size(), 3u);
  EXPECT_EQ(cat.gems.size(), 6u); // weapon and shield gems
  EXPECT_EQ(cat.shields.size(), 3u);
  EXPECT_EQ(cat.armor.size(), 6u); // accessories and limb armour
  EXPECT_EQ(cat.blades[0][0x13], 4);  // the weapon's material
  EXPECT_EQ(cat.shields[0][0x13], 5); // the shield's
  vs::ItemCatalog none;
  vs::addZndItems(std::vector<uint8_t>(8), none);
  EXPECT_EQ(none.enemies, 0);
}

TEST(VsItems, ConvertsLikeTheGamesCopyFunctions) {
  uint8_t u[0x30] = {};
  ui(u, 33, 4, 2500, -3, 5);
  const auto b = vs::bladeFromUi(u);
  EXPECT_EQ(b[0], 33);
  EXPECT_EQ(b[3], 4);
  EXPECT_EQ(b[4] | (b[5] << 8), 2500);           // maxDp
  EXPECT_EQ(static_cast<int8_t>(b[12]), -3);       // strength
  EXPECT_EQ(b[15], 7);                             // cost
  EXPECT_EQ(b[16], 2 | (5 << 2));                  // damageType, costType
  EXPECT_EQ(b[24], 11);                            // classes[0]
  EXPECT_EQ(b[32], 12);                            // affinities[0]
  EXPECT_EQ(b[40], 5);                             // material
  const auto g = vs::gripFromUi(u);
  EXPECT_EQ(g[0] | (g[1] << 8), 33);
  EXPECT_EQ(g[4], 2);  // gemSlots
  EXPECT_EQ(g[8], 3);  // types[0]
  const auto gem = vs::gemFromUi(u);
  EXPECT_EQ(gem[4], 9); // gemEffects
  EXPECT_EQ(gem[8], 11);
  const auto a = vs::armorFromUi(u);
  EXPECT_EQ(a[12], 2);  // gemSlots
  EXPECT_EQ(a[16], 3);  // types[0]
  EXPECT_EQ(a[36], 5);  // material
}

TEST(VsItems, MiscIdLists) {
  EXPECT_EQ(vs::miscIds("consumables").size(), 34u);
  EXPECT_EQ(vs::miscIds("grimoires").size(), 50u);
  EXPECT_EQ(vs::miscIds("keys").size(), 8u);
  EXPECT_EQ(vs::miscIds("sigils").size(), 24u);
  EXPECT_TRUE(vs::miscIds("other").empty());
}

TEST(VsItems, FillsFreeSlotsAndKeepsTheBagConsistent) {
  vs::ItemCatalog cat;
  vs::addZndItems(znd(40, 1), cat); // more of everything than the bag holds
  std::vector<uint8_t> inv(vs::kInventorySize), idx(vs::kIndicesSize);
  // Ashley's weapon: weapon 1 = blade 1 (id 1) + grip 1 (id 96), equipped;
  // and a stack of 5 of item 323.
  inv[0] = 1;
  inv[1] = 1;
  inv[2] = 1;
  inv[3] = 1;
  inv[0x280] = 1;
  inv[0x280 + 42] = 1;
  inv[0x280 + 43] = 1;
  put16(&inv[0x540], 96);
  inv[0x540 + 12] = 1;
  inv[0x540 + 14] = 1;
  put16(&inv[0xE00], 323);
  inv[0xE02] = 5;
  idx[0x00] = 1;
  idx[0x08] = 1;
  idx[0x18] = 1;
  idx[0x70] = 1;
  const vs::FillReport r = vs::fillInventory(inv.data(), idx.data(), cat);
  EXPECT_EQ(r.before[vs::Weapon], 1);
  EXPECT_EQ(r.after[vs::Weapon], 8);
  EXPECT_EQ(r.after[vs::Blade], 16);
  EXPECT_EQ(r.after[vs::Grip], 16);
  EXPECT_EQ(r.after[vs::Shield], 8);
  EXPECT_EQ(r.after[vs::Armor], 16);
  EXPECT_EQ(r.after[vs::Gem], 48);
  EXPECT_EQ(r.after[vs::Misc], 64);
  EXPECT_GT(r.skipped[vs::Misc], 0); // more misc ids than slots
  // Keys first: 458..465 and the 24 sigils are all in, with their flags.
  EXPECT_EQ(r.newKeyItems.size(), 32u);
  EXPECT_EQ(r.newKeyItems.front(), 458);
  // The stack already there was topped up, not added twice.
  EXPECT_EQ(inv[0xE02], 99);
  int stacks323 = 0;
  for (int i = 0; i < 64; ++i)
    stacks323 += (inv[0xE00 + 4 * i] | (inv[0xE01 + 4 * i] << 8)) == 323;
  EXPECT_EQ(stacks323, 1);
  // Ashley's weapon is untouched; every weapon's parts name it back.
  EXPECT_EQ(inv[3], 1);
  for (int w = 0; w < 8; ++w) {
    const uint8_t *wr = &inv[w * 32];
    ASSERT_NE(wr[1], 0);
    EXPECT_EQ(wr[0], w + 1);
    EXPECT_EQ(inv[0x280 + (wr[1] - 1) * 44 + 42], w + 1);
    EXPECT_EQ(inv[0x540 + (wr[2] - 1) * 16 + 12], w + 1);
    for (int g = 0; g < 3; ++g)
      if (wr[4 + g])
        EXPECT_EQ(inv[0x8C0 + (wr[4 + g] - 1) * 28 + 24], w + 1);
  }
  // Shield gems point at their shield with bit 7 set.
  for (int s = 0; s < 8; ++s) {
    const uint8_t *sr = &inv[0x100 + s * 48];
    EXPECT_EQ(sr[0], s + 1);
    if (sr[44])
      EXPECT_EQ(inv[0x8C0 + (sr[44] - 1) * 28 + 24], (s + 1) | 0x80);
  }
  // Blade ids are distinct (no type twice), and each category's display
  // order lists every filled slot exactly once.
  std::set<int> blades;
  for (int i = 0; i < 16; ++i)
    EXPECT_TRUE(blades.insert(inv[0x280 + i * 44]).second);
  for (int c = 0; c < vs::CategoryCount; ++c) {
    const auto &l = vs::layout(static_cast<vs::ItemCategory>(c));
    std::set<int> listed;
    for (int i = 0; i < l.capacity; ++i)
      if (idx[l.indices + i])
        EXPECT_TRUE(listed.insert(idx[l.indices + i]).second);
    EXPECT_EQ(static_cast<int>(listed.size()), r.after[c]) << "category " << c;
  }
  EXPECT_EQ(vs::describeInventory(inv.data()),
            "weapons=8/8 blades=16/16 grips=16/16 shields=8/8 armor=16/16 gems=48/48 misc=64/64");
  // A second fill finds the bag full and changes nothing.
  const auto before = inv;
  const vs::FillReport again = vs::fillInventory(inv.data(), idx.data(), cat);
  EXPECT_EQ(inv, before);
  EXPECT_TRUE(again.newKeyItems.empty());
}
