#pragma once

#include "runtime/memory.h"
#include "runtime/state_io.h"
#include <cstdint>

namespace ps1::bios {

class Heap {
public:
  Heap(Memory &mem);
  ~Heap() = default;

  // Table A BIOS functions
  void initHeap(uint32_t address, uint32_t size);
  uint32_t malloc(uint32_t size);
  void free(uint32_t pointer);

  /// Save states: only the allocator's anchors; the block headers live in
  /// guest RAM, which is saved separately.
  void saveState(state::Writer &w) const {
    w.io(baseAddress_);
    w.io(totalSize_);
    w.io(firstBlock_);
  }
  void loadState(state::Reader &r) {
    r.io(baseAddress_);
    r.io(totalSize_);
    r.io(firstBlock_);
  }

private:
  struct Block {
    uint32_t size;    // excluding header size. In PS1, usually MSB indicates
                      // allocation status
    uint32_t next;    // Address of the next block header
    uint32_t prev;    // Address of the previous block header
    bool isAllocated; // To keep it simpler than mingling with size MSB for the
                      // emulation initially
  };

  Memory &mem_;
  uint32_t baseAddress_ = 0;
  uint32_t totalSize_ = 0;
  uint32_t firstBlock_ = 0;

  // Helper functions
  Block readBlock(uint32_t addr);
  void writeBlock(uint32_t addr, const Block &block);

  static constexpr uint32_t BLOCK_HEADER_SIZE =
      12; // size(4) + next(4) + prev(4)
};

} // namespace ps1::bios
