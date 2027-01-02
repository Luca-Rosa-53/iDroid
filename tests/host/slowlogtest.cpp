// SPDX-License-Identifier: GPL-3.0-or-later

// Host test of the slow seconds' lines in the GPU host's log (gpu/host/slow_log.hpp): which
// seconds get one, what a /proc line says, and what a line shows.
//   scripts/test-host.sh
#include <unistd.h>

#include <cstdio>
#include <string>

#include "../../gpu/host/frame_hint.hpp"
#include "../../gpu/host/slow_log.hpp"

static int failures;

static void check(bool ok, const char* what) {
  printf("%s %s\n", ok ? "ok" : "FAIL", what);
  if (!ok) ++failures;
}

int main() {
  using Kind = SlowLog::Kind;
  std::string name;
  uint64_t minor = 0, major = 0, ticks = 0;
  check(SlowLog::parse_stat("12 (a) b(c) S 1 2 3 4 5 6 70 8 9 10 11 12 13 14 15", &name, &minor, &major, &ticks) &&
            name == "a) b(c" && minor == 70 && major == 9 && ticks == 23,
        "a stat line, its name with parentheses");
  check(!SlowLog::parse_stat("12 nothing", &name, &minor, &major, &ticks), "no stat line");

  {
    SlowLog log;
    bool quiet = true;
    for (int i = 0; i < 10; ++i) quiet &= log.judge(30) == Kind::kNone;
    check(quiet, "nothing is judged before there is a usual rate");
    check(log.judge(23) == Kind::kSlow && log.usual() == 30, "23 of 30 is slow");
    check(log.judge(24) == Kind::kNone, "24 of 30 is not");
    check(log.judge(0) == Kind::kNone, "a still display is not slow");
    int usual = 0;
    for (int i = 0; i < 120; ++i) usual += log.judge(30) == Kind::kUsual;
    check(usual == 2, "one usual second a minute");
  }
  {
    SlowLog log;
    bool quiet = true;
    for (int i = 0; i < 30; ++i) quiet &= log.judge(i % 2 ? 10 : 2) != Kind::kSlow;
    check(quiet, "a rate too low to be an animation is not judged");
  }

  SlowLog::Process before, now;
  before.threads[1] = {"game", 1000000000, 0, 5};
  now.threads[1] = {"game", 1900000000, 50000000, 7};
  now.threads[2] = {"new", 20000000, 0, 0};
  now.threads[3] = {"asleep", 0, 0, 0};
  before.major = 5, now.major = 7, now.minor = 40, now.read_bytes = 3 << 19;
  check(SlowLog::part("app 9", before, now) ==
            "app 9: 920 ms of CPU, faults 2 major 40 minor, read 1.5 MiB: game ran 900 waited 50 faulted 2, "
            "new ran 20 waited 0",
        "a process's part");

  check(SlowLog::text(SlowLog::Work{100, 50, 200, 10, 1 << 20, 0, 300, 5000000},
                      SlowLog::Work{4100, 350, 4400, 3510, 97 << 20, 12, 9300, 405900000}) ==
            "; GPU work: 4000 command buffers (3500 of small copies, 96.0 MiB, 12 that signal) in 300 submissions, 4200 "
            "encoders, 9000 barriers, 400 ms",
        "the GPU library's part");

  check(SlowLog::field("MemTotal:  12 kB\nMemAvailable:    7 kB\n", "MemAvailable:") == 7 &&
            SlowLog::field("MemTotal: 12 kB\n", "MemTotal:") == 12 &&
            SlowLog::field("XMemTotal: 12 kB\n", "MemTotal:") == -1 && SlowLog::field("", "MemTotal:") == -1,
        "a field of a /proc file");
  {
    SlowLog::Memory m;
    check(SlowLog::text(m).empty(), "nothing read, no line");
    m.total = 11 << 20, m.available = 1300 << 10, m.swap_total = 8 << 20, m.swap_free = 1 << 20;
    m.host_resident = 300 << 10, m.host_swapped = 200 << 10;
    m.pool = 96 << 10, m.pool_added = 7, m.pool_removed = 1, m.gpu = 3 << 20;
    check(SlowLog::text(m) ==
              "1300 of 11264 MiB available; swap 7168 of 8192 MiB used; host 300 MiB resident, 200 swapped; "
              "Shared pool 96 MiB, 7 pieces made, 1 given back; GPU driver 3072 MiB",
          "the memory's line");
    SlowLog log;
    log.pool_piece(16 << 20, true), log.pool_piece(32 << 20, true), log.pool_piece(16 << 20, false);
    m = log.memory(getpid());
    check(m.pool == 32 << 10 && m.pool_added == 2 && m.pool_removed == 1, "the pool's pieces are counted");
    check(m.total > 0 && m.available > 0 && m.app_resident > 0 && m.app_resident == m.host_resident,
          "this machine's memory is read");
  }

  SlowLog::Process self;
  self.pid = getpid();
  SlowLog::read(self);
  check(self.threads.count(self.pid) == 1 && !self.threads[self.pid].name.empty(), "this process is read");
  check(FrameHint::classify_comm("rvg-slow") == FrameHint::ThreadKind::kLibrary,
        "its thread stays out of the frame's hint session");
  printf("%s: %d failure(s)\n", failures ? "FAIL" : "ok", failures);
  return failures != 0;
}
