#pragma once

// ps1Runtime -- gameplay bug reports (docs/notes/bug-reports.md).
//
// One key (F12) or a controller chord (L3+R3) freezes what we need to look at
// a bug without a live session: the pads since boot, the last half minute of
// pictures, the log, RAM/VRAM/SPU RAM and the CPU registers, both memory
// cards, the settings and a note to fill in. The game thread copies the state
// at a VBlank (a few MB, under a millisecond); BugReportWriter writes and
// encodes it on its own thread, so play doesn't stall.
//
// A report holds game data (RAM, VRAM, screenshots, saves): it lives under the
// ignored bug_reports/ folder and tools/guard_game_data.py refuses it.
//
// The ring buffer, pad log, naming, JSON and PNG parts are pure and unit
// tested (test_bug_report.cpp).

#include "runtime/debug/report_rings.h"
#include "runtime/save_state.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace ps1::debug {

/// A fixed-size ring: push() keeps the newest `capacity` items.
template <class T> class Ring {
public:
  explicit Ring(std::size_t capacity = 0) : buf_(capacity) {}
  std::size_t capacity() const { return buf_.size(); }
  std::size_t size() const { return count_; }
  bool empty() const { return count_ == 0; }
  void push(T v) {
    if (buf_.empty())
      return;
    buf_[head_] = std::move(v);
    head_ = (head_ + 1) % buf_.size();
    if (count_ < buf_.size())
      ++count_;
  }
  /// The i-th item, oldest first.
  const T &at(std::size_t i) const {
    return buf_[(head_ + buf_.size() - count_ + i) % buf_.size()];
  }
  /// Oldest first.
  std::vector<T> items() const {
    std::vector<T> out;
    out.reserve(count_);
    for (std::size_t i = 0; i < count_; ++i)
      out.push_back(at(i));
    return out;
  }
  void clear() { head_ = count_ = 0; }

private:
  std::vector<T> buf_;
  std::size_t head_ = 0, count_ = 0;
};

/// Every pad state the game saw since boot, stored as changes only (a few
/// hundred KB an hour of play).
class PadLog {
public:
  struct Change {
    uint32_t vblank;
    uint16_t pad1, pad2; // active low, as the pad reports them (0xFFFF = none)
  };
  /// Records the state at `vblank` if it differs from the last one.
  void record(uint32_t vblank, uint16_t pad1, uint16_t pad2);
  const std::vector<Change> &changes() const { return changes_; }
  /// `vblank,pad1,pad2,held1,held2` per change: hex words and button names
  /// ("cross+up"), one line each after a header.
  static std::string csv(const std::vector<Change> &changes);

private:
  std::vector<Change> changes_;
};

/// "cross+up" for an active-low pad word; "" when nothing is held.
std::string padButtonsText(uint16_t activeLow);

/// "2026-12-06_153012": the report folder's name for a local time.
std::string reportFolderName(const std::tm &local);
/// `root/name`, or `root/name-2`, `-3`... if that already exists.
std::filesystem::path uniqueReportDir(const std::filesystem::path &root, const std::string &name);

/// A flat JSON object, keys in insertion order. Strings are escaped; raw
/// values (numbers, true/false) are written as given.
class JsonObject {
public:
  JsonObject &str(std::string key, std::string_view value);
  JsonObject &raw(std::string key, std::string value);
  JsonObject &num(std::string key, double value);
  JsonObject &boolean(std::string key, bool value) { return raw(std::move(key), value ? "true" : "false"); }
  std::string text() const;

private:
  std::vector<std::pair<std::string, std::string>> fields_;
};
std::string jsonEscape(std::string_view s);

/// An RGB888 image as a PNG file (miniz deflate). Empty on failure.
std::vector<uint8_t> encodePng(const uint8_t *rgb, uint32_t w, uint32_t h);

/// The end of the process's log, at most `maxBytes`: taken from the in-RAM
/// log ring (log_ring.h) when it is running; otherwise (unit tests) from the
/// stdout file or the Windows console scrollback. Empty (and `where` says why)
/// when none is readable.
std::string readLogTail(std::size_t maxBytes, std::string &where);

/// A picture of the displayed frame, as the window shows it (no OSD).
struct BugReportFrame {
  uint32_t vblank = 0, w = 0, h = 0;
  std::vector<uint8_t> rgb;
};

/// What summary.txt says at the top of a report.
struct ReportSummary {
  std::string build, built, time, trigger;
  uint32_t vblank = 0;
  int zone = -1, room = -1;        // -1: unknown
  bool hasPos = false;             // Ashley's field position (report_rings.h)
  int posX = 0, posY = 0, posZ = 0, facing = 0;
  std::string roomName, areaTitle; // from the disc, "" when not known
  std::vector<std::string> lastEvents;
  /// The VBlanks inputs.txt covers (hasInputs: it is in the report).
  bool hasInputs = false;
  bool hasState = false; // start.state is in the report: inputs.txt follows it
  uint32_t inputsFrom = 0, inputsTo = 0;
};
/// summary.txt: what, when and where, the last events, and the files (name,
/// bytes; the shots folder as one entry).
std::string summaryText(const ReportSummary &s,
                        const std::vector<std::pair<std::string, uint64_t>> &files);

/// Everything a report holds, copied on the game thread at one VBlank.
struct BugReportCapture {
  std::string trigger; // "key", "pad", "script", "crash", "hang"
  ReportSummary summary;
  std::vector<StateRecord> states; // state.csv, oldest first
  std::string events;              // events.log
  std::string inputScript;         // inputs.txt: PS1_INPUT_SCRIPT, last 5 minutes
  /// start.state: the machine at the VBlank before inputs.txt starts (a save
  /// state file, compressed by the writer thread; null: replay from boot).
  std::shared_ptr<const std::vector<uint8_t>> stateBody;
  ps1::savestate::Info stateInfo;
  uint32_t vblank = 0;
  std::time_t wallTime = 0;
  JsonObject info; // report.json: build, settings, speed...
  std::vector<PadLog::Change> inputs;
  BugReportFrame current;
  std::vector<BugReportFrame> shots; // oldest first
  /// Raw files written as they are (ram.bin, vram.bin, card1.mcd, ...).
  std::vector<std::pair<std::string, std::vector<uint8_t>>> blobs;
  /// Text files written as they are (regs.json, env.txt, ...).
  std::vector<std::pair<std::string, std::string>> texts;
  /// Files copied in under settings/ (config, controls.toml): source paths.
  std::vector<std::filesystem::path> copies;
};

/// Writes captures on a background thread, one at a time.
class BugReportWriter {
public:
  BugReportWriter() = default;
  ~BugReportWriter();
  BugReportWriter(const BugReportWriter &) = delete;
  BugReportWriter &operator=(const BugReportWriter &) = delete;

  /// Where reports go (created on the first report).
  void setRoot(std::filesystem::path root) { root_ = std::move(root); }
  const std::filesystem::path &root() const { return root_; }
  /// Called on the writer thread when a report is finished (ok, its folder).
  std::function<void(bool, const std::filesystem::path &)> onDone;

  /// True while a report is being written (a new one is refused meanwhile).
  bool busy() const { return busy_.load(std::memory_order_acquire); }
  /// Starts writing `capture`; false if the previous one isn't done yet.
  bool submit(BugReportCapture capture);
  /// Writes `capture` on the calling thread (also what submit runs).
  /// Returns the folder, or an empty path on failure.
  std::filesystem::path write(const BugReportCapture &capture) const;
  /// Waits for the report in progress, if any (joins the thread: only from
  /// the thread that submits, or once nothing can submit any more).
  void wait();
  /// Waits up to `timeoutMs` for the report in progress to finish, from any
  /// thread (polls busy()). False if it is still being written.
  bool waitIdle(int timeoutMs) const;

private:
  std::filesystem::path root_ = "bug_reports";
  std::atomic<bool> busy_{false};
  std::mutex threadMtx_; // submit() runs on the game thread and, for a hang, the main thread
  std::thread thread_;
};

/// The source the runtime was built from: the git commit at configure time
/// ("abc1234", "+dirty" when the tree had changes; "unknown" outside git).
const char *buildGitHash();
/// When this file was compiled ("Dec  6 2026 15:30:12").
const char *buildDate();

/// The note.txt template a report starts with.
std::string noteTemplate(const BugReportCapture &capture);

} // namespace ps1::debug
