#include "runtime/cdrom/virtual_fs.h"
#include <fmt/core.h>
#include "runtime/profile.h"

#include <algorithm>

namespace ps1::cdrom {

VirtualFs::VirtualFs() {}

bool VirtualFs::loadDisc(const std::filesystem::path &imagePath) {
  std::lock_guard<std::recursive_mutex> lock(mutex_);
  unloadDisc();
  lastError_.clear();
  damageLogged_ = false;
  fileTable_.clear();
  fileTableBuilt_ = false;
  auto img = DiscImage::open(imagePath, &lastError_);
  if (!img) {
    fmt::print(stderr, "[CDROM] {}\n", lastError_);
    return false;
  }
  image_ = std::move(img);
  imagePath_ = imagePath;
  // An ECM image is still being indexed in the background: the track and
  // sector counts would make this wait for the whole file, so skip them.
  if (image_->resolved()) {
    fmt::print("[CDROM] {}: {}, {} track(s), {} sectors{}\n",
               imagePath.filename().string(), image_->format(),
               image_->tracks().size(), image_->getTotalSectors(),
               image_->hasSubchannel() ? ", subchannel" : "");
    for (const auto &w : image_->warnings())
      fmt::print(stderr, "[CDROM] WARNING: {}\n", w);
  } else {
    fmt::print("[CDROM] {}: {}, indexing in the background\n",
               imagePath.filename().string(), image_->format());
  }

  isoParser_ = std::make_unique<Iso9660Parser>(*image_);
  if (isoParser_->initialize()) {
    fmt::print("[CDROM] ISO 9660 file system mounted.\n");
    exeExtractor_ = std::make_unique<ExeExtractor>(*image_, *isoParser_);
  }
  return true;
}

std::optional<Sector> VirtualFs::readSector(uint32_t lba) {
  ps1::prof::Scope prof_(ps1::prof::Cd);
  std::lock_guard<std::recursive_mutex> lock(mutex_);
  if (!image_)
    return std::nullopt;
  auto sec = image_->readSector(lba);
  // A failed read on an image still being sized (ECM) may be damage found
  // after open; say so once, when the size is known.
  if (!sec && !damageLogged_ && image_->resolved()) {
    damageLogged_ = true;
    if (const std::string e = image_->error(); !e.empty())
      fmt::print(stderr, "[CDROM] {}\n", e);
  }
  return sec;
}

std::optional<std::vector<uint8_t>>
VirtualFs::readFile(const std::string &filepath) {
  std::lock_guard<std::recursive_mutex> lock(mutex_);
  if (!isoParser_ || !image_)
    return std::nullopt;

  auto entryOpt = isoParser_->findFile(filepath);
  if (!entryOpt)
    return std::nullopt;

  std::vector<uint8_t> data;
  data.reserve(entryOpt->data_length);

  uint32_t sectors_to_read =
      (entryOpt->data_length + SECTOR_SIZE_DATA - 1) / SECTOR_SIZE_DATA;

  for (uint32_t i = 0; i < sectors_to_read; ++i) {
    auto sector = image_->readSector(entryOpt->extent_lba + i);
    if (!sector)
      return std::nullopt;

    auto sectorData = sector->getDataMode2Form1();
    data.insert(data.end(), sectorData.begin(), sectorData.end());
  }

  data.resize(entryOpt->data_length);
  return data;
}

std::string VirtualFs::fileNameForLba(uint32_t lba) {
  std::lock_guard<std::recursive_mutex> lock(mutex_);
  if (!isoParser_ || !image_)
    return {};
  if (!fileTableBuilt_) {
    fileTableBuilt_ = true;
    struct Walk {
      Iso9660Parser &iso;
      std::vector<FileSpan> &out;
      void dir(uint32_t lba, uint32_t len, const std::string &prefix, int depth) {
        if (depth > 8)
          return;
        for (const auto &e : iso.readDirectory(lba, len)) {
          if (e.name.empty() || e.name == "." || e.name == ".." ||
              static_cast<unsigned char>(e.name[0]) < 0x20)
            continue;
          std::string name = e.name;
          if (const auto semi = name.find(';'); semi != std::string::npos)
            name.erase(semi);
          if (e.is_directory)
            dir(e.extent_lba, e.data_length, prefix + name + "/", depth + 1);
          else
            out.push_back({e.extent_lba, static_cast<uint32_t>((e.data_length + SECTOR_SIZE_DATA - 1) / SECTOR_SIZE_DATA),
                           prefix + name});
        }
      }
    } walk{*isoParser_, fileTable_};
    walk.dir(isoParser_->getRootLba(), isoParser_->getRootLength(), "", 0);
    std::sort(fileTable_.begin(), fileTable_.end(),
              [](const FileSpan &a, const FileSpan &b) { return a.lba < b.lba; });
  }
  auto it = std::upper_bound(fileTable_.begin(), fileTable_.end(), lba,
                             [](uint32_t l, const FileSpan &f) { return l < f.lba; });
  if (it == fileTable_.begin())
    return {};
  --it;
  return lba < it->lba + std::max<uint32_t>(it->sectors, 1) ? it->name : std::string();
}

std::optional<std::string> VirtualFs::getBootPath() {
  std::lock_guard<std::recursive_mutex> lock(mutex_);
  if (!exeExtractor_)
    return std::nullopt;
  auto bootOpt = exeExtractor_->getBootExecutablePath();
  if (bootOpt) {
    fmt::print("[CDROM] EXE encontrado em SYSTEM.CNF: {}\n", *bootOpt);
  }
  return bootOpt;
}

std::optional<std::vector<uint8_t>> VirtualFs::readBootExecutable() {
  std::lock_guard<std::recursive_mutex> lock(mutex_);
  if (!exeExtractor_)
    return std::nullopt;
  return exeExtractor_->extractExecutable();
}

void VirtualFs::unloadDisc() {
  std::lock_guard<std::recursive_mutex> lock(mutex_);
  exeExtractor_.reset();
  isoParser_.reset();
  image_.reset();
  tracks_.clear();
}

bool VirtualFs::swapDisc(const std::filesystem::path &newImagePath) {
  fmt::print("[CDROM] Swapping disc to: {}\n",
             newImagePath.filename().string());

  unloadDisc();

  // Track the new disc
  discPaths_.push_back(newImagePath);
  currentDiscIndex_ = discPaths_.size() - 1;

  // Reload with the new image
  return loadDisc(newImagePath);
}

} // namespace ps1::cdrom
