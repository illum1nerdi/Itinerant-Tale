#include "runtime/psyq/psyq_state.h"

namespace ps1::psyq {

void PsyqState::reset() {
  vsyncCounter.store(0, std::memory_order_relaxed);
  vblankPending.store(false, std::memory_order_relaxed);
  cdSyncByte.store(0, std::memory_order_relaxed);
  cdReadyByte.store(0, std::memory_order_relaxed);
  cdRemaining = 0;
  cdDestPtr   = 0;
  cdWordCount = 0;
  cdDataCb    = 0;
  cdNotifyCb  = 0;
  gpuSwapCb   = 0;
  drawSyncCb  = 0;
  intrMask    = 0;
  for (auto &cb : intrCallback) cb = 0;
  for (auto &cb : dmaCallback)  cb = 0;
  callbacksEnabled = true;
  drawSync = GpuDrawSync{};
  rcntTickAddr = 0;
  gpuEnvAddr = 0;
  rcntTicksPerVBlank = 0;
  intrStackTop = 0;
}

PsyqState &psyq_state() {
  static PsyqState instance;
  return instance;
}

namespace {
template <class Ar> void stateIo(Ar &a, PsyqState &s) {
  a.io(s.vsyncCounter);
  a.io(s.rootCounters);
  a.io(s.vblankPending);
  a.io(s.cdSyncByte);
  a.io(s.cdReadyByte);
  a.io(s.cdRemaining);
  a.io(s.cdDestPtr);
  a.io(s.cdWordCount);
  a.io(s.cdDataCb);
  a.io(s.cdNotifyCb);
  a.io(s.gpuSwapCb);
  a.io(s.drawSyncCb);
  a.io(s.intrMask);
  a.io(s.intrCallback);
  a.io(s.dmaCallback);
  a.io(s.callbacksEnabled);
  a.io(s.drawSync);
}
} // namespace

void psyq_save_state(state::Writer &w) {
  w.begin("PSYQ");
  stateIo(w, psyq_state());
  psyq_pad_save_state(w);
  psyq_font_save_state(w);
  psyq_libgpu_save_state(w);
  w.end();
}

void psyq_load_state(state::Reader &r) {
  r.begin("PSYQ");
  stateIo(r, psyq_state());
  psyq_pad_load_state(r);
  psyq_font_load_state(r);
  psyq_libgpu_load_state(r);
  if (r.ok() && psyq_state().drawSync.count > GpuDrawSync::kMaxSlots) {
    psyq_state().drawSync.count = GpuDrawSync::kMaxSlots;
    r.fail("PSYQ: bad DrawSync slot count");
  }
  r.end();
}

} // namespace ps1::psyq
