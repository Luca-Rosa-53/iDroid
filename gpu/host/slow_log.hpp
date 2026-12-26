// SPDX-License-Identifier: GPL-3.0-or-later

// What the slow seconds were spent on, in the host's log. The display's line says how many frames
// a second had, not why: a game that streams its world in, one short of a CPU and one whose memory
// went to swap all read as "17 frames". For each second with clearly fewer frames than the ones
// around it, one line gives the longest gap between two frames and, for the busiest app and for
// this host, the CPU time, the page faults that waited for storage or swap, what was read, and the
// threads that ran or waited for a CPU the most. One usual second a minute gets the same line, to
// compare with. A thread that neither ran nor waited was asleep: on the GPU, a lock or a read.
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

  // Samples for the process's life. `this` must live as long.
  void start(Say say) {
    std::thread([this, say] {
      pthread_setname_np(pthread_self(), "rvg-slow");  // a background worker to FrameHint
      Process app, host;
      std::unordered_map<int32_t, uint64_t> ticks;
      for (uint64_t then = mono_ns();; ) {
        sleep(1);
        const uint32_t frames = frames_.exchange(0, std::memory_order_relaxed);
        const uint64_t gap = gap_ns_.exchange(0, std::memory_order_relaxed);
        const uint64_t now = mono_ns();
        if (!frames) {  // the display is still: no scan
          app = {}, host = {}, then = now;
          judge(0);
          continue;
        }
        Process app_now, host_now;
        app_now.pid = busiest(ticks);
        if (app_now.pid) read(app_now);
        host_now.pid = getpid();
        read(host_now);
        const Kind kind = judge(frames);
        if (kind != Kind::kNone && !host.threads.empty()) {
          const bool same = app.pid && app.pid == app_now.pid;
          say("the %s second: %u frames in %.2f s (usually %u), the longest gap %.0f ms; %s; %s",
              kind == Kind::kSlow ? "slow" : "usual", frames, static_cast<double>(now - then) / 1e9, usual_,
              static_cast<double>(gap) / 1e6,
              same ? part(("app " + std::to_string(app.pid)).c_str(), app, app_now).c_str() : "no app",
              part("host", host, host_now).c_str());
        }
        app = std::move(app_now), host = std::move(host_now), then = now;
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
  std::mutex lock_;
  std::vector<int32_t> apps_;  // oldest first
  std::vector<uint32_t> seconds_;
  size_t at_ = 0;
  size_t since_usual_ = 0;
  uint32_t usual_ = 0;
};
