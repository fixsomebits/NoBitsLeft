// SPDX-License-Identifier: GPL-3.0-or-later
// Unit tests: reading a drive that has seen better days (Linux, in memory)
#include "surface.h"
#include <atomic>
#include <cstdio>
#include <mutex>
#include <set>
#include <thread>

using namespace nbl;

static int fails = 0;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)
static const uint64_t MB = 1u << 20;

struct Dev : BlockDev {
  uint64_t sz = 200 * MB + 512;
  std::set<uint64_t> bad;                // broken pieces of 4 KiB
  std::set<uint64_t> once;               // chunks that fail the first time
  std::set<uint64_t> cached;             // like lazy, but only the first time
  std::set<uint64_t> dying;              // slow, and after that broken
  std::set<uint64_t> lazy;               // chunks that take their time
  uint64_t pull_after = UINT64_MAX;      // bytes until somebody pulls the plug
  std::atomic<uint64_t> total{0};
  std::mutex m;
  uint64_t size() const override { return sz; }
  unsigned sector() const override { return 512; }
  bool read(uint64_t off, uint8_t *, unsigned n) override
  {
    if ((total += n) > pull_after) return false;
    if (off + n > sz) return false;
    if (n == MB) {
      bool wait;
      { std::lock_guard<std::mutex> g(m); wait = cached.erase(off / MB); if (dying.erase(off / MB)) { wait = true; bad.insert(off / 4096 + 3); } }
      if (wait) { std::this_thread::sleep_for(std::chrono::milliseconds(120)); return true; }
      if (lazy.count(off / MB)) std::this_thread::sleep_for(std::chrono::milliseconds(120));
      std::lock_guard<std::mutex> g(m);
      if (once.erase(off / MB)) return false;
    }
    std::lock_guard<std::mutex> g(m);
    auto it = bad.lower_bound(off / 4096);
    return it == bad.end() || *it * 4096 >= off + n;
  }
};

int main()
{
  { Dev d; SurfaceResult r = scan_surface(d, nullptr); CHECK(r.complete() && r.good == d.sz && std::string(surface_verdict(r)) == "no_errors"); }
  {
    // One piece, two neighbours across a chunk border, and the very end
    Dev d;
    d.bad = { 1000, 25599, 25600, (d.sz - 1) / 4096 };
    uint64_t told = 0;
    ScanLimits seen;
    std::atomic<uint64_t> looked{0};
    seen.look = [&](uint64_t, const uint8_t *, unsigned n) { looked += n; };
    SurfaceResult r = scan_surface(d, nullptr, [&](const BadRange & x) { told += x.len; }, seen);
    CHECK(looked == r.good);
    CHECK(r.bad.size() == 3 && r.complete() && std::string(surface_verdict(r)) == "read_errors");
    CHECK(r.bad[0].off == 4096000 && r.bad[0].len == 4096 && r.bad[0].exact);
    CHECK(r.bad[1].off == 25599 * 4096ull && r.bad[1].len == 8192);
    CHECK(r.bad[2].off == 200 * MB && r.bad[2].len == 512);
    CHECK(r.bad_bytes == 4096 + 8192 + 512 && told == r.bad_bytes && r.good + r.bad_bytes == d.sz);
  }
  {
    // The beginning is broken: that is not the same as a dead drive
    Dev d;
    for (uint64_t i = 0; i < 40 * 256; i++) d.bad.insert(i);
    SurfaceResult r = scan_surface(d, nullptr);
    CHECK(r.complete() && r.bad.size() == 1 && r.bad[0].off == 0 && r.bad[0].len == 40 * MB);
  }
  {
    // No time to narrow it down: 64 KiB instead of 4
    Dev d;
    d.bad = { 1000 };
    ScanLimits l;
    l.narrow = -1;
    SurfaceResult r = scan_surface(d, nullptr, nullptr, l);
    CHECK(r.bad.size() == 1 && r.bad[0].len == 65536 && !r.bad[0].exact && r.complete());
  }
  { Dev d; d.once = { 7, 90 }; SurfaceResult r = scan_surface(d, nullptr); CHECK(r.complete() && r.recovered == (std::vector<uint64_t>{ 7 * MB, 90 * MB }) && std::string(surface_verdict(r)) == "weak_places"); }
  {
    Dev d;
    d.lazy = { 150 };
    ScanLimits l;
    l.slow = 0.05;
    SurfaceResult r = scan_surface(d, nullptr, nullptr, l);
    CHECK(r.slow.size() == 1 && r.slow[0] == 150 * MB && std::string(surface_verdict(r)) == "weak_places");
  }
  {
    // Slow once and then fast from the cache: only suspicious if it was extreme
    ScanLimits l;
    l.slow = 0.05;
    { Dev d; d.cached = { 150 }; SurfaceResult r = scan_surface(d, nullptr, nullptr, l); CHECK(r.slow.empty() && r.complete()); }
    l.very_slow = 0.1;
    { Dev d; d.cached = { 150 }; SurfaceResult r = scan_surface(d, nullptr, nullptr, l); CHECK(r.slow.size() == 1 && std::string(surface_verdict(r)) == "weak_places"); }
    // The last words of a sector
    { Dev d; d.dying = { 150 }; SurfaceResult r = scan_surface(d, nullptr, nullptr, l); CHECK(r.bad.size() == 1 && r.bad[0].off == 150 * MB + 3 * 4096 && r.complete() && r.good + r.bad_bytes == d.sz && std::string(surface_verdict(r)) == "read_errors"); }
    // Time is up: in doubt suspicious
    l.very_slow = 9; l.recheck = -1;
    { Dev d; d.cached = { 150 }; SurfaceResult r = scan_surface(d, nullptr, nullptr, l); CHECK(r.slow.size() == 1); }
  }
  {
    // Cancelled while the slow places are being read again: they stay suspicious
    Dev d; d.lazy = { 20, 60, 100, 150 };
    ScanLimits l; l.slow = 0.05;
    std::atomic<bool> again{false};
    l.rechecking = [&] { again = true; };
    SurfaceResult r = scan_surface(d, [&](uint64_t n, uint64_t t) { return !(again && n < t); }, nullptr, l);
    CHECK(again && r.slow.size() == 4 && std::string(surface_verdict(r)) == "weak_places");
  }
  { Dev d; d.pull_after = 100 * MB; SurfaceResult r = scan_surface(d, nullptr); CHECK(r.gone && r.bad.empty() && !r.complete() && std::string(surface_verdict(r)) == "unreadable"); }
  { Dev d; d.pull_after = 0; SurfaceResult r = scan_surface(d, nullptr); CHECK(r.gone && r.bad.empty() && !r.good); }
  {
    Dev d;
    for (uint64_t i = 0; i < 200; i++) d.lazy.insert(i);
    SurfaceResult r = scan_surface(d, [](uint64_t n, uint64_t) { return n < 20 * MB; });
    CHECK(r.cancelled && !r.complete() && std::string(surface_verdict(r)) == "cancelled");
  }
  printf(fails ? "surface_test: %d FAILED\n" : "surface_test: all passed\n", fails);
  return fails ? 1 : 0;
}
