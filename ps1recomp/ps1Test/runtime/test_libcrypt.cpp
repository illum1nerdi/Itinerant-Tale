// LibCrypt sector sets: .sbi parsing and key -> sector mapping. No game data.

#include "runtime/cdrom/libcrypt.h"

#include <gtest/gtest.h>

using namespace ps1::cdrom::libcrypt;

TEST(LibCrypt, ParsesSbiRecordsOfEachType) {
  // 03:08:05 (frame 14105) type 1, 03:08:10 type 3, 09:20:45 type 2.
  std::vector<uint8_t> b = {'S', 'B', 'I', 0};
  b.insert(b.end(), {0x03, 0x08, 0x05, 1});
  b.insert(b.end(), 10, 0x00);
  b.insert(b.end(), {0x03, 0x08, 0x10, 3, 0, 0, 0});
  b.insert(b.end(), {0x09, 0x20, 0x45, 2, 0, 0, 0});
  auto s = parseSbi(b);
  ASSERT_TRUE(s);
  EXPECT_EQ(*s, (std::set<uint32_t>{14105 - 150, 14110 - 150, 42045 - 150}));
}

TEST(LibCrypt, RejectsMalformedSbi) {
  EXPECT_FALSE(parseSbi({'S', 'B', 'X', 0}));
  EXPECT_FALSE(parseSbi({'S', 'B', 'I', 0, 0x03, 0x08, 0x05, 9}));    // bad type
  EXPECT_FALSE(parseSbi({'S', 'B', 'I', 0, 0x03, 0x08, 0x05, 1, 0})); // short
  EXPECT_FALSE(parseSbi({'S', 'B', 'I', 0, 0x03, 0x0A, 0x05, 3, 0, 0, 0})); // not BCD
  EXPECT_TRUE(parseSbi({'S', 'B', 'I', 0}));
}

TEST(LibCrypt, KeyBitsMapToFourSectorsEach) {
  EXPECT_TRUE(sectorsForKey(0).empty());
  EXPECT_EQ(sectorsForKey(0x8000),
            (std::set<uint32_t>{14105 - 150, 14110 - 150, 42045 - 150, 42050 - 150}));
  EXPECT_EQ(sectorsForKey(0x0001),
            (std::set<uint32_t>{16167 - 150, 16172 - 150, 44312 - 150, 44317 - 150}));
  EXPECT_EQ(sectorsForKey(0xFF00).size(), 32u);
}

TEST(LibCrypt, UnknownSerialHasNoKey) {
  EXPECT_FALSE(knownKey("SLUS-01040"));
  EXPECT_TRUE(sectorsFor("does/not/exist.cue", "SLUS-01040", nullptr).empty());
}
