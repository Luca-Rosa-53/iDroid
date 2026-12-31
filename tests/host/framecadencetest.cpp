// SPDX-License-Identifier: GPL-3.0-or-later

// Host test of which thread of an app draws its frames (kernel/frame_cadence.h).
#include <cstdint>
#include <cstdio>
#include <initializer_list>
#include "../../kernel/frame_cadence.h"

namespace fc = idroid::frame_cadence;
namespace {
int failures = 0;
void check(bool ok, const char* what) { printf("%s %s\n", ok ? "ok  " : "FAIL", what); failures += !ok; }

struct Caller {
  int32_t tid;
  fc::Thread self{};
  int takes = 0, gives = 0;
  bool hear(fc::Holder& holder, uint32_t now) {
    const auto change = fc::hear(holder, self, tid, now);
    takes += change == fc::Change::kTakes, gives += change == fc::Change::kGives;
    return self.holds;
  }
};
}  // namespace

int main() {
  {
    // 15 to 60 frames a second, the count of the milliseconds wrapping on the way.
    for (const uint32_t period : {66u, 33u, 16u}) {
      fc::Holder holder;
      Caller render{100};
      uint32_t first = 0;
      for (uint32_t t = 0; t < 20000; t += period)
        if (render.hear(holder, 0xfffff000u + t) && !first) first = t;
      check(render.takes == 1 && render.gives == 0 && holder.tid == 100 && first >= fc::kWindowMs &&
                first < fc::kWindowMs + 100,
            "a thread heard from for each frame takes the part after one window, once");
    }
  }
  {
    // Loads of a second and a half, thousands of uploads each, and seconds of nothing.
    fc::Holder holder;
    Caller load{200};
    for (uint32_t t = 0; t < 60000; ++t)
      if (t % 5000 < 1500) load.hear(holder, t);
    check(load.takes == 0 && holder.tid == 0, "bursts of uploads do not take the part");
  }
  {
    // Both at once: the drawing thread holds the part through a load of ten seconds.
    fc::Holder holder;
    Caller render{100}, load{200};
    for (uint32_t t = 0; t < 30000; ++t) {
      if (t % 33 == 0) render.hear(holder, t);
      if (t > 10000 && t < 20000) load.hear(holder, t);
    }
    check(render.takes == 1 && render.gives == 0 && load.takes == 0 && holder.tid == 100,
          "one thread of a process holds the part");
  }
  {
    // A load before the first frame may take it, and loses it as the load ends.
    fc::Holder holder;
    Caller render{100}, load{200};
    for (uint32_t t = 0; t < 40000; ++t) {
      if (t < 8000 || t == 30000) load.hear(holder, t);
      if (t > 6000 && t % 33 == 0) render.hear(holder, t);
    }
    check(load.takes == 1 && load.gives == 1 && !load.self.holds && render.takes == 1 && render.self.holds &&
              holder.tid == 100,
          "the drawing thread takes over from a thread gone silent, which gives the part up when next heard");
  }
  {
    // A drawing thread that slows to an upload now and then gives it up by itself.
    fc::Holder holder;
    Caller render{100};
    for (uint32_t t = 0; t < 8000; t += 33) render.hear(holder, t);
    const bool held = render.self.holds;
    for (uint32_t t = 8000; t < 20000; t += 700) render.hear(holder, t);
    check(held && render.gives == 1 && !render.self.holds && holder.tid == 0,
          "a thread that no longer draws gives the part up");
  }
  printf("framecadencetest: %s\n", failures ? "FAIL" : "PASS");
  return failures ? 1 : 0;
}
