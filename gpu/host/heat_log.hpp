// SPDX-License-Identifier: GPL-3.0-or-later

// How hot the device is, and how fast its GPU runs, in the host's log. A phone that has grown hot
// lowers its GPU's clock, and then the same frames take the GPU longer: in the log that looks like
// a heavier scene, and the one reading a log export has is from after the game. A line is written
// when the thermal status changes and otherwise once a minute.
//
// The status and the headroom are Android's (AThermal, looked up at run time; the headroom is
// Android 12's: 1.0 is where throttling is severe). The clock is the Adreno driver's file, which
// many devices keep from apps: what cannot be read is left out of the line.
#pragma once

#include <dlfcn.h>
#include <pthread.h>
#include <stdio.h>
#include <unistd.h>

#include <cmath>
#include <string>
#include <thread>

class HeatLog {
 public:
  using Say = void (*)(const char* fmt, ...);

  static constexpr int kSampleSeconds = 10;
  static constexpr int kSamplesPerLine = 6;

  struct Sample {
    int status = -1;          // AThermalStatus: 0 none … 6 shutdown; -1 unknown
    float headroom = NAN;     // NaN: unknown
    long gpu_hz = 0;          // 0: unknown
  };

  static const char* status_name(int status) {
    static constexpr const char* kNames[] = {"none",     "light",     "moderate", "severe",
                                             "critical", "emergency", "shutdown"};
    return status >= 0 && status < 7 ? kNames[status] : "unknown";
  }

  // The line's text, or an empty one where nothing could be read.
  static std::string text(const Sample& s) {
    std::string out;
    char part[64];
    auto add = [&](const char* what) { out += (out.empty() ? "" : ", ") + std::string(what); };
    if (s.status >= 0) {
      snprintf(part, sizeof part, "thermal status %s", status_name(s.status));
      add(part);
    }
    if (std::isfinite(s.headroom)) {
      snprintf(part, sizeof part, "headroom %.2f (1.00 is severe)", static_cast<double>(s.headroom));
      add(part);
    }
    if (s.gpu_hz > 0) {
      snprintf(part, sizeof part, "GPU at %ld MHz", s.gpu_hz / 1000000);
      add(part);
    }
    return out;
  }

  // Whether the sample gets a line: the first, a new status, or a minute since the last line.
  bool due(const Sample& s) {
    const bool line = since_ < 0 || s.status != last_status_ || ++since_ >= kSamplesPerLine;
    if (line) since_ = 0, last_status_ = s.status;
    return line;
  }

  // Samples for the process's life, on a thread of its own: each reading is a call to a service.
  static void start(Say say) {
    std::thread([say] {
      pthread_setname_np(pthread_self(), "rvg-heat");  // a background worker to FrameHint
      HeatLog log;
      const Source source;
      for (;; sleep(kSampleSeconds)) {
        const Sample s = source.read();
        const std::string line = text(s);
        if (line.empty()) return;  // nothing to be read on this device
        if (log.due(s)) say("the heat: %s", line.c_str());
      }
    }).detach();
  }

 private:
  struct Source {
    using Acquire = void* (*)();
    using Status = int (*)(void*);
    using Headroom = float (*)(void*, int);
    void* manager = nullptr;
    Status status = nullptr;
    Headroom headroom = nullptr;

    Source() {
      void* lib = dlopen("libandroid.so", RTLD_NOW);
      if (!lib) return;
      auto acquire = reinterpret_cast<Acquire>(dlsym(lib, "AThermal_acquireManager"));
      status = reinterpret_cast<Status>(dlsym(lib, "AThermal_getCurrentThermalStatus"));
      headroom = reinterpret_cast<Headroom>(dlsym(lib, "AThermal_getThermalHeadroom"));
      if (acquire) manager = acquire();
    }

    Sample read() const {
      Sample s;
      if (manager && status) s.status = status(manager);
      if (manager && headroom) s.headroom = headroom(manager, 0);
      if (FILE* f = fopen("/sys/class/kgsl/kgsl-3d0/gpuclk", "re")) {
        if (fscanf(f, "%ld", &s.gpu_hz) != 1) s.gpu_hz = 0;
        fclose(f);
      }
      return s;
    }
  };

  int last_status_ = -1;
  int since_ = -1;  // samples since the last line; -1: none yet
};
