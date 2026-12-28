// SPDX-License-Identifier: GPL-3.0-or-later
// NoBitsLeft - reading every sector once
// Copyright (c) 2026 Markus Debus
#include "surface.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <map>
#include <mutex>
#include <thread>
#ifdef _WIN32
#include <malloc.h>
#endif

namespace nbl {

static const unsigned CHUNK = 1u << 20;
static const unsigned PIECE = 64u << 10;
static const unsigned THREADS = 4;
static const uint64_t FORGET = 512u << 20;         // more than any drive has as a cache

namespace {
struct Buffer {
  uint8_t * p;
#ifdef _WIN32
  Buffer() : p((uint8_t *)_aligned_malloc(CHUNK, 4096)) {}
  ~Buffer() { _aligned_free(p); }
#else
  Buffer() : p((uint8_t *)aligned_alloc(4096, CHUNK)) {}
  ~Buffer() { free(p); }
#endif
  Buffer(const Buffer &) = delete;
  Buffer & operator=(const Buffer &) = delete;
};

struct Scan {
  BlockDev & dev;
  const ScanLimits lim;
  const uint64_t size;
  std::atomic<uint64_t> next{0}, done{0}, good{0};
  std::atomic<bool> stop{false}, gone{false}, rechecking{false};
  std::atomic<unsigned> running{0}, reading{THREADS};
  std::mutex mx;                         // everything below
  std::map<uint64_t, BadRange> bad;
  std::vector<BadRange> fresh;           // not reported yet
  std::vector<uint64_t> recovered, slow;
  struct Suspect { uint64_t off; unsigned len; double seconds; };
  std::vector<Suspect> suspects;         // slow once
  uint64_t first_good = UINT64_MAX, last_good = UINT64_MAX, n_good = 0;
  double usual = 0;                      // seconds for one chunk
  std::mutex trouble_mx;                 // one patient at a time: a broken drive does not get better by being hurried
  double narrowing = 0;

  Scan(BlockDev & d, const ScanLimits & l) : dev(d), lim(l), size(d.size() / d.sector() * d.sector()) {}

  static double now() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

  void add_bad(uint64_t off, uint64_t len, bool exact)
  {
    std::lock_guard<std::mutex> g(mx);
    fresh.push_back({ off, len, exact });
    BadRange x{ off, len, exact };
    auto it = bad.upper_bound(off);
    if (it != bad.begin()) {
      auto p = std::prev(it);
      if (p->second.off + p->second.len == off) { x.off = p->second.off; x.len += p->second.len; x.exact = x.exact && p->second.exact; bad.erase(p); }
    }
    if (it != bad.end() && it->second.off == off + len) { x.len += it->second.len; x.exact = x.exact && it->second.exact; bad.erase(it); }
    bad[x.off] = x;
  }

  // Is it the place or the whole drive? Somebody may have pulled the plug, and then everything is "broken"
  bool alive(uint8_t * buf)
  {
    uint64_t a, b;
    { std::lock_guard<std::mutex> g(mx); a = first_good; b = last_good; }
    const unsigned n = std::max(4096u, dev.sector());
    if (a != UINT64_MAX) {
      for (int i = 0; i < 3; i++) {
        if (dev.read(b, buf, n) || dev.read(a, buf, n)) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
      }
      return false;
    }
    // Nothing could be read so far. Look around before giving up
    for (uint64_t i = 0; i < 16; i++) {
      const uint64_t off = size / 16 * i / CHUNK * CHUNK;
      if (off + n > size || !dev.read(off, buf, n)) continue;
      std::lock_guard<std::mutex> g(mx);
      if (first_good == UINT64_MAX) first_good = last_good = off;
      return true;
    }
    return false;
  }

  // seen: lim.look has already got it
  void trouble(uint64_t off, unsigned len, uint8_t * buf, bool seen = false)
  {
    std::lock_guard<std::mutex> one(trouble_mx);
    if (stop) return;
    if (!alive(buf)) { gone = true; stop = true; return; }
    const double t0 = now();
    const unsigned small = std::max(4096u, dev.sector());
    uint64_t lost = 0;
    for (unsigned o = 0; o < len && !stop; o += PIECE) {
      const unsigned n = std::min(PIECE, len - o);
      if (dev.read(off + o, buf, n)) { good += n; if (!seen && lim.look) lim.look(off + o, buf, n); continue; }
      if (narrowing + now() - t0 > lim.narrow) { add_bad(off + o, n, false); lost += n; continue; }
      for (unsigned k = 0; k < n && !stop; k += small) {
        const unsigned m = std::min(small, n - k);
        if (dev.read(off + o + k, buf, m)) { good += m; if (!seen && lim.look) lim.look(off + o + k, buf, m); }
        else { add_bad(off + o + k, m, true); lost += m; }
      }
    }
    narrowing += now() - t0;
    // Pulled while we were looking at it: then none of this was the fault of the place
    if (lost && !stop && !alive(buf)) {
      gone = true;
      stop = true;
      std::lock_guard<std::mutex> g(mx);
      for (auto it = bad.lower_bound(off); it != bad.end() && it->first < off + len;) it = bad.erase(it);
      fresh.erase(std::remove_if(fresh.begin(), fresh.end(), [&](const BadRange & x) { return x.off >= off && x.off < off + len; }), fresh.end());
      return;
    }
    if (!lost && !stop) { std::lock_guard<std::mutex> g(mx); recovered.push_back(off); }
  }

  void timed(uint64_t off, unsigned len, double t)
  {
    bool odd;
    {
      std::lock_guard<std::mutex> g(mx);
      if (first_good == UINT64_MAX) first_good = off;
      last_good = off;
      const double u = usual;
      odd = n_good >= 32 && t > lim.slow && t > 8 * u;
      // The usual speed may change (another drive on the same hub), so the odd ones count a little as well
      usual = !n_good ? t : odd ? u * 0.95 + t * 0.05 : u * 0.9 + t * 0.1;
      n_good++;
    }
    if (!odd || stop) return;
    std::lock_guard<std::mutex> g(mx);
    suspects.push_back({ off, len, t });
  }

  // Was it the place, or was somebody else in the way? Asking again at once is useless: the drive would answer
  // from its cache, fast as lightning. So this comes at the end, when it has long forgotten
  void recheck(uint8_t * buf)
  {
    std::vector<Suspect> v;
    { std::lock_guard<std::mutex> g(mx); v.swap(suspects); }
    if (v.empty()) return;
    rechecking = true;
    // Cancelled before anybody has looked again: then the suspicion remains
    struct Rest {
      Scan & s; const std::vector<Suspect> & v; size_t judged = 0;
      ~Rest() { std::lock_guard<std::mutex> g(s.mx); for (size_t i = judged; i < v.size(); i++) s.slow.push_back(v[i].off); }
    } rest{ *this, v };
    // The last ones may still be in the cache. Then let it think about something else first
    uint64_t last = 0;
    for (const auto & x : v) last = std::max(last, x.off);
    if (size > 4 * FORGET && last > size - FORGET)
      for (uint64_t o = 0; o < FORGET && !stop; o += CHUNK) dev.read(o, buf, CHUNK);
    const double t0 = now();
    for (const auto & x : v) {
      if (stop) return;
      rest.judged++;
      bool slow_again = now() - t0 > lim.recheck;                 // no time left: in doubt it is suspicious
      if (!slow_again) {
        const double t1 = now();
        if (!dev.read(x.off, buf, x.len)) {
          good -= x.len;                                          // counted already; trouble() counts it again
          trouble(x.off, x.len, buf, true);
          continue;
        }
        slow_again = now() - t1 >= std::max(lim.slow / 2, 4 * usual);
      }
      // Seconds for one MiB: the drive has fought for it, and may have repaired the place since then
      if (!slow_again && x.seconds < lim.very_slow) continue;
      std::lock_guard<std::mutex> g(mx);
      slow.push_back(x.off);
    }
  }

  void work()
  {
    Buffer b;
    while (b.p && !stop) {
      const uint64_t off = next++ * CHUNK;
      if (off >= size) break;
      const unsigned len = (unsigned)std::min<uint64_t>(CHUNK, size - off);
      const double t0 = now();
      if (dev.read(off, b.p, len)) { good += len; timed(off, len, now() - t0); if (lim.look) lim.look(off, b.p, len); }
      else trouble(off, len, b.p);
      done += len;
    }
    if (--reading == 0 && b.p) recheck(b.p);      // the last one turns off the light
    running--;
  }
};
}

SurfaceResult scan_surface(BlockDev & dev, const Progress & progress, const std::function<void(const BadRange &)> & found, const ScanLimits & limits)
{
  SurfaceResult r;
  Scan s(dev, limits);
  const double t0 = s.now();
  r.size = s.size;
  auto report = [&] {
    std::vector<BadRange> f;
    { std::lock_guard<std::mutex> g(s.mx); f.swap(s.fresh); }
    std::sort(f.begin(), f.end(), [](const BadRange & a, const BadRange & b) { return a.off < b.off; });
    for (size_t i = 0; found && i < f.size();) {
      BadRange x = f[i++];
      for (; i < f.size() && f[i].off == x.off + x.len; i++) { x.len += f[i].len; x.exact = x.exact && f[i].exact; }
      found(x);
    }
  };
  std::vector<std::thread> th;
  for (unsigned i = 0; i < THREADS; i++) {
    s.running++;
    try { th.emplace_back([&s] { s.work(); }); }
    catch (...) { s.running--; s.reading -= THREADS - i; break; }
  }
  if (th.empty()) { s.running++; s.reading = 1; s.work(); }
  bool told = false;
  for (int tick = 0; s.running; tick++) {
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    if (tick % 12) continue;
    report();
    if (s.rechecking && limits.rechecking && !told) { told = true; limits.rechecking(); }
    // Not quite finished as long as somebody is still reading
    if (progress && !progress(std::min<uint64_t>(s.done, s.size - 1), s.size)) { r.cancelled = true; s.stop = true; }
  }
  for (auto & t : th) t.join();
  report();
  if (progress && !r.cancelled && !s.gone) progress(s.done, s.size);
  r.good = s.good;
  r.gone = s.gone;
  for (const auto & x : s.bad) { r.bad.push_back(x.second); r.bad_bytes += x.second.len; }
  r.recovered = s.recovered;
  r.slow = s.slow;
  std::sort(r.recovered.begin(), r.recovered.end());
  std::sort(r.slow.begin(), r.slow.end());
  if (r.cancelled && r.good + r.bad_bytes >= r.size) r.cancelled = false;      // too late, it was finished
  r.seconds = s.now() - t0;
  return r;
}

const char * surface_verdict(const SurfaceResult & r)
{
  // What is broken stays broken, also if somebody has cancelled afterwards
  if (r.gone || !r.size) return "unreadable";
  if (!r.bad.empty()) return "read_errors";
  if (r.cancelled) return "cancelled";
  if (!r.recovered.empty() || !r.slow.empty()) return "weak_places";
  return r.complete() ? "no_errors" : "unreadable";
}

} // namespace nbl
