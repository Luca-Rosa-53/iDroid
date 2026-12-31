// SPDX-License-Identifier: GPL-3.0-or-later

// Which thread of an app draws its frames, told by what it does.
//
// UIKit draws on the main thread, which is of the user-interactive class from its start. A game
// often draws on a thread of its own, at the default priority: on an iPhone little competes with
// it there, but here it is as nice as every daemon and as the thread that streams its world in. In
// one game's session on an SM8650 that thread waited 130 to 180 ms of each second under 20 frames
// for a CPU, and 30 ms of a second at 30, while the loading thread waited 15.
//
// The thread that gives the GPU its work wakes the host for each frame, so it is heard from in
// nearly every tenth of a second, for seconds on end. A thread that uploads what it loaded is
// heard from in bursts. One thread of a process holds the part, the first found so; it keeps it
// while it goes on, and gives it up as it stops or once nothing was heard from it for a window.
#pragma once

#include <atomic>
#include <cstdint>

namespace idroid::frame_cadence {

constexpr uint32_t kSlotMs = 100, kSlots = 30, kWindowMs = kSlotMs * kSlots;
constexpr uint32_t kRegular = 24;  // the slots of a window a drawing thread is heard from in

// A process's: who holds the part, a host thread id or 0, and when it was last heard from.
struct Holder {
  std::atomic<int32_t> tid{0};
  std::atomic<uint32_t> heard_ms{0};
};

// A thread's own.
struct Thread {
  uint32_t began_ms = 0, slot = 0, heard = 0;
  bool counting = false, holds = false;
};

enum class Change { kNone, kTakes, kGives };

// `tid`, the calling thread, gave the GPU work at `now_ms` (monotonic; it may wrap).
inline Change hear(Holder& holder, Thread& self, int32_t tid, uint32_t now_ms) {
  Change change = Change::kNone;
  if (self.holds && holder.tid.load(std::memory_order_relaxed) != tid) {
    self.holds = false;  // taken by another while this one was silent
    change = Change::kGives;
  }
  if (self.holds) holder.heard_ms.store(now_ms, std::memory_order_relaxed);
  const uint32_t since = now_ms - self.began_ms;
  if (!self.counting) {
    self = {now_ms, 0, 1, true, self.holds};
    return change;
  }
  if (since < kWindowMs) {
    if (const uint32_t slot = since / kSlotMs; slot != self.slot) self.slot = slot, ++self.heard;
    return change;
  }
  const bool regular = self.heard >= kRegular;
  self = {now_ms, 0, 1, true, self.holds};
  if (self.holds && !regular) {
    self.holds = false;
    int32_t mine = tid;
    holder.tid.compare_exchange_strong(mine, 0, std::memory_order_relaxed);
    return Change::kGives;
  }
  if (self.holds || !regular) return change;
  int32_t was = holder.tid.load(std::memory_order_relaxed);
  if (was && now_ms - holder.heard_ms.load(std::memory_order_relaxed) < kWindowMs) return change;
  if (!holder.tid.compare_exchange_strong(was, tid, std::memory_order_relaxed)) return change;
  holder.heard_ms.store(now_ms, std::memory_order_relaxed);
  self.holds = true;
  return Change::kTakes;
}

}  // namespace idroid::frame_cadence
