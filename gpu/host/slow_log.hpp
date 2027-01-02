// SPDX-License-Identifier: GPL-3.0-or-later

// What the slow seconds were spent on, in the host's log. The display's line says how many frames
// a second had, not why: a game that streams its world in, one short of a CPU and one whose memory
// went to swap all read as "17 frames". For each second with clearly fewer frames than the ones
// around it, one line gives the longest gap between two frames and, for the busiest app and for
// this host, the CPU time, the page faults that waited for storage or swap, what was read, and the
// threads that ran or waited for a CPU the most. One usual second a minute gets the same line, to
// compare with. A thread that neither ran nor waited was asleep: on the GPU, a lock or a read.
// The line also says what the GPU library was given in that second: a game that streams its world
// in commits thousands of small command buffers, which no count of frames shows.
//
// Once a minute of drawing a line says who holds the memory, as faults alone do not: what the
// device has left and has in swap, what of the busiest app and of this host is in memory and in
// swap, the Shared pool's pieces, which are neither process's and never go to swap, and all that
// the Adreno driver allocated, where its file can be read.
//
// A sample a second reads two small files for each thread of the two processes, and nothing of any
// other process but the apps ikernel named (Host::frame_thread).
#pragma once

#include <dirent.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

class SlowLog {
 public:
  using Say = void (*)(const char* fmt, ...);

  // What the GPU library was given to do so far, as its rvg_graphics_work() fills it in this order.
  struct Work {
    uint64_t command_buffers = 0, submissions = 0, encoders = 0, small_copies = 0, small_copy_bytes = 0,
             small_copy_signals = 0, barriers = 0, gpu_ns = 0;
  };
  using ReadWork = bool (*)(uint64_t* out);

  static constexpr size_t kThreadsShown = 7;
  static constexpr size_t kApps = 16;       // the most apps kept, the newest
  static constexpr size_t kSeconds = 60;    // the seconds that say what is usual
  static constexpr uint32_t kLeastFrames = 20;  // a usual rate under this is no animation to judge

  // A process or a thread, since it began.
  struct Counts {
    std::string name;
    uint64_t run_ns = 0, wait_ns = 0;  // on a CPU, and ready but without one
    uint64_t major = 0;                // faults that waited for storage or swap
  };
  using Threads = std::unordered_map<int32_t, Counts>;

  struct Process {
    int32_t pid = 0;
    Threads threads;
    uint64_t major = 0, minor = 0, read_bytes = 0;
  };

  // The name, faults and CPU ticks of a /proc stat line; false where it is no such line. The name
  // is between the first "(" and the last ")", as it may hold either.
  static bool parse_stat(const char* line, std::string* name, uint64_t* minor, uint64_t* major,
                         uint64_t* ticks) {
    const char* open = strchr(line, '(');
    const char* close = strrchr(line, ')');
    unsigned long long mi, ma, user, system;
    if (!open || !close || close < open ||
        sscanf(close + 1, " %*c %*d %*d %*d %*d %*d %*u %llu %*u %llu %*u %llu %llu", &mi, &ma, &user,
               &system) != 4)
      return false;
    name->assign(open + 1, close);
    *minor = mi, *major = ma, *ticks = user + system;
    return true;
  }

  // The seconds so far: whether one of `frames` is slow against them, or else is the minute's
  // usual one. The usual rate is the upper quartile's, which a long slow stretch does not lower.
  enum class Kind { kNone, kSlow, kUsual };
  Kind judge(uint32_t frames) {
    ++since_usual_;
    Kind kind = Kind::kNone;
    usual_ = 0;
    if (seconds_.size() >= 10) {
      std::vector<uint32_t> sorted = seconds_;
      std::sort(sorted.begin(), sorted.end());
      usual_ = sorted[sorted.size() * 3 / 4];
      if (usual_ >= kLeastFrames && frames) {
        if (frames * 5 < usual_ * 4) kind = Kind::kSlow;
        else if (since_usual_ >= kSeconds) kind = Kind::kUsual, since_usual_ = 0;
      }
    }
    if (!frames) return kind;  // nothing moved: says nothing of what is usual
    if (seconds_.size() < kSeconds) seconds_.push_back(frames);
    else seconds_[at_++ % kSeconds] = frames;
    return kind;
  }
  uint32_t usual() const { return usual_; }

  // A process's part of a line: what rose from `before` to `now`.
  static std::string part(const char* what, const Process& before, const Process& now) {
    struct Rose {
      const std::string* name;
      uint64_t run, wait, major;
    };
    std::vector<Rose> rose;
    uint64_t run = 0;
    for (const auto& [tid, n] : now.threads) {
      const auto it = before.threads.find(tid);
      const Counts was = it == before.threads.end() ? Counts{} : it->second;
      rose.push_back({&n.name, since(was.run_ns, n.run_ns) / 1000000, since(was.wait_ns, n.wait_ns) / 1000000,
                      since(was.major, n.major)});
      run += rose.back().run;
    }
    std::sort(rose.begin(), rose.end(), [](const Rose& a, const Rose& b) {
      return a.run + a.wait != b.run + b.wait ? a.run + a.wait > b.run + b.wait : *a.name < *b.name;
    });
    char text[160];
    snprintf(text, sizeof text, "%s: %llu ms of CPU, faults %llu major %llu minor, read %.1f MiB:", what,
             ull(run), ull(since(before.major, now.major)), ull(since(before.minor, now.minor)),
             static_cast<double>(since(before.read_bytes, now.read_bytes)) / (1 << 20));
    std::string out = text;
    for (size_t i = 0; i < rose.size() && i < kThreadsShown && rose[i].run + rose[i].wait; ++i) {
      snprintf(text, sizeof text, "%s %s ran %llu waited %llu", i ? "," : "", rose[i].name->c_str(),
               ull(rose[i].run), ull(rose[i].wait));
      out += text;
      if (rose[i].major) out += " faulted " + std::to_string(rose[i].major);
    }
    return out;
  }

  // The GPU library's part of a line: what rose from `before` to `now`.
  static std::string text(const Work& before, const Work& now) {
    char text[224];
    snprintf(text, sizeof text,
             "; GPU work: %llu command buffers (%llu of small copies, %.1f MiB, %llu that signal) in %llu submissions, %llu "
             "encoders, %llu barriers, %llu ms",
             ull(since(before.command_buffers, now.command_buffers)),
             ull(since(before.small_copies, now.small_copies)),
             static_cast<double>(since(before.small_copy_bytes, now.small_copy_bytes)) / (1 << 20),
             ull(since(before.small_copy_signals, now.small_copy_signals)),
             ull(since(before.submissions, now.submissions)), ull(since(before.encoders, now.encoders)),
             ull(since(before.barriers, now.barriers)), ull(since(before.gpu_ns, now.gpu_ns) / 1000000));
    return text;
  }

  // Memory in KiB; negative where it could not be read.
  struct Memory {
    long total = -1, available = -1, swap_total = -1, swap_free = -1;
    long app_resident = -1, app_swapped = -1, host_resident = -1, host_swapped = -1;
    long pool = 0, gpu = -1;
    uint32_t pool_added = 0, pool_removed = 0;
  };

  // The number of a "Name:   123 kB" line of a /proc file, or -1. `name` holds the colon.
  static long field(const char* text, const char* name) {
    const size_t len = strlen(name);
    for (const char* line = text; line; line = strchr(line, '\n')) {
      if (*line == '\n') ++line;
      if (strncmp(line, name, len) == 0) {
        char* end = nullptr;
        const long n = strtol(line + len, &end, 10);
        return end == line + len ? -1 : n;
      }
    }
    return -1;
  }

  // The memory's line; what could not be read is left out.
  static std::string text(const Memory& m) {
    std::string out;
    char part[128];
    auto add = [&] { out += (out.empty() ? "" : "; ") + std::string(part); };
    if (m.total > 0 && m.available >= 0) {
      snprintf(part, sizeof part, "%ld of %ld MiB available", m.available >> 10, m.total >> 10);
      add();
    }
    if (m.swap_total > 0 && m.swap_free >= 0) {
      snprintf(part, sizeof part, "swap %ld of %ld MiB used", (m.swap_total - m.swap_free) >> 10,
               m.swap_total >> 10);
      add();
    }
    auto process = [&](const char* what, long resident, long swapped) {
      if (resident < 0 || swapped < 0) return;
      snprintf(part, sizeof part, "%s %ld MiB resident, %ld swapped", what, resident >> 10, swapped >> 10);
      add();
    };
    process("app", m.app_resident, m.app_swapped);
    process("host", m.host_resident, m.host_swapped);
    if (m.pool_added) {
      snprintf(part, sizeof part, "Shared pool %ld MiB, %u pieces made, %u given back", m.pool >> 10,
               m.pool_added, m.pool_removed);
      add();
    }
    if (m.gpu >= 0) {
      snprintf(part, sizeof part, "GPU driver %ld MiB", m.gpu >> 10);
      add();
    }
    return out;
  }

  // The memory now, with `app` (0: none) for the app's part.
  Memory memory(int32_t app) const {
    Memory m;
    char path[48], file[4096];
    if (slurp("/proc/meminfo", file)) {
      m.total = field(file, "MemTotal:"), m.available = field(file, "MemAvailable:");
      m.swap_total = field(file, "SwapTotal:"), m.swap_free = field(file, "SwapFree:");
    }
    auto process = [&](int32_t pid, long* resident, long* swapped) {
      snprintf(path, sizeof path, "/proc/%d/status", pid);
      if (!pid || !slurp(path, file)) return;
      *resident = field(file, "VmRSS:"), *swapped = field(file, "VmSwap:");
    };
    process(app, &m.app_resident, &m.app_swapped);
    process(getpid(), &m.host_resident, &m.host_swapped);
    if (slurp("/sys/class/kgsl/kgsl/page_alloc", file)) {
      char* end = nullptr;
      const long long bytes = strtoll(file, &end, 10);
      if (end != file && bytes >= 0) m.gpu = static_cast<long>(bytes >> 10);
    }
    m.pool = static_cast<long>(pool_bytes_.load(std::memory_order_relaxed) >> 10);
    m.pool_added = pool_added_.load(std::memory_order_relaxed);
    m.pool_removed = pool_removed_.load(std::memory_order_relaxed);
    return m;
  }

  // A piece of the Shared pool came or went.
  void pool_piece(uint64_t len, bool added) {
    if (added) pool_bytes_.fetch_add(len, std::memory_order_relaxed);
    else pool_bytes_.fetch_sub(len, std::memory_order_relaxed);
    (added ? pool_added_ : pool_removed_).fetch_add(1, std::memory_order_relaxed);
  }

  // A frame went to the display. Called on the display's thread.
  void frame() {
    const uint64_t now = mono_ns(), last = last_ns_.exchange(now, std::memory_order_relaxed);
    if (last && now - last > gap_ns_.load(std::memory_order_relaxed))
      gap_ns_.store(now - last, std::memory_order_relaxed);
    frames_.fetch_add(1, std::memory_order_relaxed);
  }

  // `pid` is an app's.
  void app(int32_t pid) {
    std::lock_guard<std::mutex> hold(lock_);
    apps_.erase(std::remove(apps_.begin(), apps_.end(), pid), apps_.end());
    if (apps_.size() == kApps) apps_.erase(apps_.begin());
    apps_.push_back(pid);
  }

  // Samples for the process's life. `this` must live as long. `read_work` may be null.
  void start(Say say, ReadWork read_work = nullptr) {
    std::thread([this, say, read_work] {
      pthread_setname_np(pthread_self(), "rvg-slow");  // a background worker to FrameHint
      Process app, host;
      Work work;
      bool worked = false;  // `work` is the last second's
      std::unordered_map<int32_t, uint64_t> ticks;
      size_t drawn = 0;  // seconds with frames
      for (uint64_t then = mono_ns();; ) {
        sleep(1);
        const uint32_t frames = frames_.exchange(0, std::memory_order_relaxed);
        const uint64_t gap = gap_ns_.exchange(0, std::memory_order_relaxed);
        const uint64_t now = mono_ns();
        if (!frames) {  // the display is still: no scan
          app = {}, host = {}, then = now, worked = false;
          judge(0);
          continue;
        }
        Process app_now, host_now;
        app_now.pid = busiest(ticks);
        if (app_now.pid) read(app_now);
        host_now.pid = getpid();
        read(host_now);
        Work work_now;
        static_assert(sizeof work_now == 8 * sizeof(uint64_t));
        const bool works = read_work && read_work(&work_now.command_buffers);
        const Kind kind = judge(frames);
        if (kind != Kind::kNone && !host.threads.empty()) {
          const bool same = app.pid && app.pid == app_now.pid;
          say("the %s second: %u frames in %.2f s (usually %u), the longest gap %.0f ms; %s; %s%s",
              kind == Kind::kSlow ? "slow" : "usual", frames, static_cast<double>(now - then) / 1e9, usual_,
              static_cast<double>(gap) / 1e6,
              same ? part(("app " + std::to_string(app.pid)).c_str(), app, app_now).c_str() : "no app",
              part("host", host, host_now).c_str(), works && worked ? text(work, work_now).c_str() : "");
        }
        if (++drawn % kSeconds == 0) {
          const std::string line = text(memory(app_now.pid));
          if (!line.empty()) say("the memory: %s", line.c_str());
        }
        app = std::move(app_now), host = std::move(host_now), then = now;
        work = work_now, worked = works;
      }
    }).detach();
  }

  // Reads what `p.pid` and its threads counted so far; what cannot be read stays 0.
  static void read(Process& p) {
    char path[64], text[512];
    std::string name;
    uint64_t ticks;
    snprintf(path, sizeof path, "/proc/%d/stat", p.pid);
    if (slurp(path, text)) parse_stat(text, &name, &p.minor, &p.major, &ticks);
    snprintf(path, sizeof path, "/proc/%d/io", p.pid);
    if (slurp(path, text))
      if (const char* at = strstr(text, "\nread_bytes: ")) p.read_bytes = strtoull(at + 13, nullptr, 10);
    snprintf(path, sizeof path, "/proc/%d/task", p.pid);
    DIR* dir = opendir(path);
    if (!dir) return;
    while (const dirent* e = readdir(dir)) {
      const int tid = atoi(e->d_name);
      if (tid <= 0) continue;
      Counts c;
      uint64_t minor;
      snprintf(path, sizeof path, "/proc/%d/task/%d/stat", p.pid, tid);
      if (!slurp(path, text) || !parse_stat(text, &c.name, &minor, &c.major, &ticks)) continue;
      snprintf(path, sizeof path, "/proc/%d/task/%d/schedstat", p.pid, tid);
      unsigned long long run, wait;
      if (!slurp(path, text) || sscanf(text, "%llu %llu", &run, &wait) != 2) continue;
      c.run_ns = run, c.wait_ns = wait;
      p.threads.emplace(tid, std::move(c));
    }
    closedir(dir);
  }

 private:
  static unsigned long long ull(uint64_t n) { return n; }
  static uint64_t since(uint64_t before, uint64_t now) { return now > before ? now - before : 0; }

  static uint64_t mono_ns() {
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return static_cast<uint64_t>(t.tv_sec) * 1000000000 + static_cast<uint64_t>(t.tv_nsec);
  }

  template <size_t N>
  static bool slurp(const char* path, char (&text)[N]) {
    const int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    const ssize_t n = ::read(fd, text, N - 1);
    close(fd);
    text[n > 0 ? n : 0] = 0;
    return n > 0;
  }

  // The app that took the most CPU since the last call, or 0; forgets those that ended.
  int32_t busiest(std::unordered_map<int32_t, uint64_t>& ticks) {
    std::lock_guard<std::mutex> hold(lock_);
    int32_t best = 0;
    uint64_t most = 0;
    std::unordered_map<int32_t, uint64_t> next;
    apps_.erase(std::remove_if(apps_.begin(), apps_.end(), [&](int32_t pid) {
      char path[48], text[512];
      std::string name;
      uint64_t minor, major, now;
      snprintf(path, sizeof path, "/proc/%d/stat", pid);
      if (!slurp(path, text) || !parse_stat(text, &name, &minor, &major, &now)) return true;
      const auto it = ticks.find(pid);
      const uint64_t rose = it == ticks.end() ? 0 : since(it->second, now);
      if (rose > most) most = rose, best = pid;
      next[pid] = now;
      return false;
    }), apps_.end());
    ticks.swap(next);
    return best;
  }

  std::atomic<uint32_t> frames_{0};
  std::atomic<uint64_t> last_ns_{0}, gap_ns_{0};
  std::atomic<uint64_t> pool_bytes_{0};
  std::atomic<uint32_t> pool_added_{0}, pool_removed_{0};
  std::mutex lock_;
  std::vector<int32_t> apps_;  // oldest first
  std::vector<uint32_t> seconds_;
  size_t at_ = 0;
  size_t since_usual_ = 0;
  uint32_t usual_ = 0;
};
