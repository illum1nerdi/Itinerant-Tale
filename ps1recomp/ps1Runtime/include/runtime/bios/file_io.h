#pragma once

#include "runtime/cdrom/virtual_fs.h"
#include "runtime/memory.h"
#include "runtime/overlay_manager.h"
#include "runtime/state_io.h"
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace ps1::bios {

struct FileDescriptor {
  bool inUse;
  std::string path;
  std::vector<uint8_t> data;
  uint32_t cursor;
};

class FileIO {
public:
  FileIO(cdrom::VirtualFs &fs, Memory &mem);
  ~FileIO() = default;

  // BIOS API
  int32_t open(const char *path, int32_t mode);
  int32_t close(int32_t fd);
  int32_t read(int32_t fd, uint32_t dstAddr, int32_t length);
  int32_t lseek(int32_t fd, int32_t offset, int32_t whence);

  /// Set overlay manager for load-time overlay activation
  void setOverlayManager(OverlayManager *mgr) { overlayMgr_ = mgr; }

  /// Save states: the open descriptors (path, cursor and the file bytes read
  /// at open time).
  void saveState(state::Writer &w) const {
    w.io(static_cast<uint32_t>(fds_.size()));
    for (const FileDescriptor &fd : fds_) {
      w.io(fd.inUse);
      w.io(fd.path);
      w.io(fd.data);
      w.io(fd.cursor);
    }
  }
  void loadState(state::Reader &r) {
    uint32_t n = 0;
    r.io(n);
    if (!r.ok() || n != fds_.size()) {
      r.fail("BIOS: file descriptor table size mismatch");
      return;
    }
    for (FileDescriptor &fd : fds_) {
      r.io(fd.inUse);
      r.io(fd.path);
      r.io(fd.data);
      r.io(fd.cursor);
    }
  }

private:
  cdrom::VirtualFs &fs_;
  Memory &mem_;
  OverlayManager *overlayMgr_ = nullptr;

  std::vector<FileDescriptor> fds_;
  static constexpr int32_t MAX_FDS = 16;
};

} // namespace ps1::bios
