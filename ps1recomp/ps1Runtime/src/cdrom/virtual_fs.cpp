#include "runtime/cdrom/virtual_fs.h"
#include <fmt/core.h>

namespace ps1::cdrom {

VirtualFs::VirtualFs() {}

bool VirtualFs::loadDisc(const std::filesystem::path &imagePath) {
  std::lock_guard<std::recursive_mutex> lock(mutex_);
  unloadDisc();
  lastError_.clear();
  auto img = DiscImage::open(imagePath, &lastError_);
  if (!img) {
    fmt::print(stderr, "[CDROM] {}\n", lastError_);
    return false;
  }
  image_ = std::move(img);
  fmt::print("[CDROM] {}: {}, {} track(s), {} sectors{}\n",
             imagePath.filename().string(), image_->format(),
             image_->tracks().size(), image_->getTotalSectors(),
             image_->hasSubchannel() ? ", subchannel" : "");
  for (const auto &w : image_->warnings())
    fmt::print(stderr, "[CDROM] WARNING: {}\n", w);

  isoParser_ = std::make_unique<Iso9660Parser>(*image_);
  if (isoParser_->initialize()) {
    fmt::print("[CDROM] ISO 9660 file system mounted.\n");
    exeExtractor_ = std::make_unique<ExeExtractor>(*image_, *isoParser_);
  }
  return true;
}

std::optional<Sector> VirtualFs::readSector(uint32_t lba) {
  std::lock_guard<std::recursive_mutex> lock(mutex_);
  if (!image_)
    return std::nullopt;
  return image_->readSector(lba);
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
