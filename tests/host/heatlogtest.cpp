// SPDX-License-Identifier: GPL-3.0-or-later

// Host test of the heat's lines in the GPU host's log (gpu/host/heat_log.hpp): what one says, and
// when one is written.
//   scripts/test-host.sh
#include <cstdio>
#include <string>

#include "../../gpu/host/frame_hint.hpp"
#include "../../gpu/host/heat_log.hpp"

static int failures;

static void check(bool ok, const char* what) {
  printf("%s %s\n", ok ? "ok" : "FAIL", what);
  if (!ok) ++failures;
}

int main() {
  check(HeatLog::text({3, 1.05f, 680000000}) ==
            "thermal status severe, headroom 1.05 (1.00 is severe), GPU at 680 MHz", "every reading");
  check(HeatLog::text({0, NAN, 0}) == "thermal status none", "a status alone");
  check(HeatLog::text({-1, 0.5f, 0}) == "headroom 0.50 (1.00 is severe)", "a headroom alone");
  check(HeatLog::text({}).empty(), "nothing read, no line");
  check(HeatLog::text({9, NAN, 0}) == "thermal status unknown", "a status this does not know");

  HeatLog log;
  check(log.due({0, 0.5f, 0}), "the first sample");
  int lines = 0;
  for (int i = 1; i <= 2 * HeatLog::kSamplesPerLine; ++i) {
    const bool line = log.due({0, 0.5f, 0});
    if (line && i % HeatLog::kSamplesPerLine) ++failures;
    lines += line;
  }
  check(lines == 2, "then one a minute");
  check(log.due({2, 0.9f, 0}), "a new status at once");
  check(!log.due({2, 0.95f, 0}), "the same status waits");
  check(log.due({1, 0.8f, 0}), "a status back down at once");

  check(FrameHint::classify_comm("rvg-heat") == FrameHint::ThreadKind::kLibrary,
        "its thread stays out of the frame's hint session");
  printf("%s: %d failure(s)\n", failures ? "FAIL" : "ok", failures);
  return failures != 0;
}
