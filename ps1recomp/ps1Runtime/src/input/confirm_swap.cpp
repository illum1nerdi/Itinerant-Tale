// ps1Runtime -- see runtime/input/confirm_swap.h.

#include <runtime/input/confirm_swap.h>
#include <runtime/input/input.h>

namespace ps1::input {

uint16_t ConfirmSwap::apply(uint16_t state, bool menu) {
  constexpr uint16_t kPair = BTN_CROSS | BTN_CIRCLE;
  const uint16_t down = static_cast<uint16_t>(~state & kPair);
  // A new press takes the current routing; a release drops it.
  const uint16_t pressed = down & ~down_;
  swapped_ = static_cast<uint16_t>((swapped_ & down) | (menu ? pressed : 0));
  down_ = down;
  uint16_t out = 0;
  for (uint16_t b : {static_cast<uint16_t>(BTN_CROSS), static_cast<uint16_t>(BTN_CIRCLE)})
    if (down & b)
      out |= (swapped_ & b) ? static_cast<uint16_t>(kPair & ~b) : b;
  return static_cast<uint16_t>((state | kPair) & ~out);
}

} // namespace ps1::input
