// SPDX-License-Identifier: GPL-3.0-or-later
// NoBitsLeft - verification before and after erasing
// Copyright (c) 2026 Markus Debus
#include "verify.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <thread>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <set>
#ifdef _WIN32
#include <malloc.h>
#endif

namespace nbl {

static const uint64_t MiB = 1ull << 20;
static const unsigned MAX_SAMPLE = 4u << 20;
static const unsigned READ_THREADS = 4;       // reads in flight while checking

const char * level_name(Level l)
{
  switch (l.kind) {
    case Level::None: return "none";
    case Level::Quick: return "quick";
    case Level::Random: if (l == Level(Level::Random)) return "random"; break;
    case Level::Extensive: if (l == Level(Level::Extensive)) return "extensive"; break;
    case Level::Full: return "full";
  }
  // Everybody expects a pointer that lives forever, so these names get a home
  static std::mutex mx;
  static std::set<std::string> names;
  std::lock_guard<std::mutex> g(mx);
  return names.insert((l.is(Level::Random) ? "random-" : "extensive-") + std::to_string(l.n)).first->c_str();
}

const char * const LEVELS = "none|quick|random[-N]|extensive[-N]|full";

bool parse_level(const std::string & s, Level & l)
{
  for (Level x : { Level::None, Level::Quick, Level::Random, Level::Extensive, Level::Full })
    if (s == level_name(x)) { l = x; return true; }
  for (Level::Kind k : { Level::Random, Level::Extensive }) {
    const std::string p = std::string(level_name(k)) + "-";
    if (s.compare(0, p.size(), p)) continue;
    const std::string v = s.substr(p.size());
    if (v.empty() || v.size() > 5 || v.find_first_not_of("0123456789") != std::string::npos) return false;
    const unsigned long n = strtoul(v.c_str(), nullptr, 10);
    if (k == Level::Random ? n < 16 || n > 65536 : n < 1 || n > 50) return false;
    l = Level(k, (uint32_t)n);
    return true;
  }
  return false;
}

unsigned sub_size(Level level, uint64_t bytes)
{
  // 4 KiB sub-blocks (fine "unchanged" detection); full uses 1 MiB so that the
  // checksum list stays small (4 TB: 4 Mi checksums, about 36 MB in memory) and
  // detects partly erased blocks by their mix of empty and data 4 KiB pieces
  // The same goes for a few percent of a really big drive: 32 GiB in 4 KiB pieces are 8 Mi entries of
  // 9 bytes, about 75 MB per snapshot. Beyond that, 1 MiB pieces
  return level.is(Level::Full) || bytes > (32ull << 30) ? 1024 * 1024 : 4096;
}

static uint64_t splitmix64(uint64_t & x)
{
  uint64_t z = (x += 0x9e3779b97f4a7c15ull);
  z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
  z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
  return z ^ (z >> 31);
}

static uint64_t align_down(uint64_t v, uint64_t a) { return v - v % a; }

std::vector<Sample> plan_samples(uint64_t size, unsigned sector, Level level, uint64_t seed,
                                 const std::vector<uint64_t> & extra)
{
  std::vector<Sample> s;
  if (level.is(Level::None) || size == 0)
    return s;
  const uint64_t al = std::max<uint64_t>(sector, 4096);   // alignment of positions
  auto add = [&](uint64_t off, uint64_t len) {
    off = align_down(off, al);
    if (off >= size) return;
    len = std::min<uint64_t>(len, size - off);
    len = align_down(len, sector);
    if (len) s.push_back({ off, (unsigned)len });
  };

  if (level.is(Level::Full)) {
    for (uint64_t off = 0; off < size; off += MAX_SAMPLE)
      add(off, MAX_SAMPLE);
    return s;
  }

  // First and last MiB: partition table, and the GPT backup everybody forgets
  add(0, MiB);
  if (size > 2 * MiB) {
    uint64_t last = size - MiB;
    last = align_down(last, sector);
    uint64_t llen = align_down(size - last, sector);   // a size that is not a whole number of sectors
    if (llen) s.push_back({ last, (unsigned)llen });
  }

  uint64_t count = 0, len = 0;
  switch (level.kind) {
    case Level::Quick: count = 16; len = MiB; break;
    case Level::Random: count = level.n; len = 256 * 1024; break;
    case Level::Extensive: count = std::max<uint64_t>(64, size / 100 * level.n / MAX_SAMPLE); len = MAX_SAMPLE; break;
    default: break;
  }
  if (size > 2 * MiB + len) {
    uint64_t span = size - 2 * MiB - len;   // between first and last MiB
    if (level.is(Level::Random)) {
      uint64_t x = seed;
      for (uint64_t i = 0; i < count; i++)
        add(MiB + splitmix64(x) % span, len);
    } else {
      for (uint64_t i = 1; i <= count; i++)
        add(MiB + span / (count + 1) * i, len);
    }
  }
  for (uint64_t e : extra) add(e, MiB);
  std::sort(s.begin(), s.end(), [](const Sample & a, const Sample & b) { return a.off < b.off; });
  // Overlapping samples (extra positions near others) would be counted twice: merge them, no double-dipping
  std::vector<Sample> m;
  for (const auto & x : s) {
    if (!m.empty() && x.off < m.back().off + m.back().len) {
      uint64_t end = std::max<uint64_t>(m.back().off + m.back().len, x.off + x.len);
      if (end - m.back().off <= MAX_SAMPLE) { m.back().len = (unsigned)(end - m.back().off); continue; }
      Sample y{ m.back().off + m.back().len, (unsigned)(end - (m.back().off + m.back().len)) };
      if (y.len) m.push_back(y);
      continue;
    }
    m.push_back(x);
  }
  return m;
}

uint64_t checksum64(const uint8_t * p, size_t n)
{
  // 4 independent lanes over 8-byte words, then mixed: keeps the CPU pipelines fed (fast, not cryptographic)
  uint64_t h[4] = { 0x243f6a8885a308d3ull, 0x13198a2e03707344ull, 0xa4093822299f31d0ull, 0x082efa98ec4e6c89ull };
  const uint64_t M = 0x9fb21c651e98df25ull;
  size_t i = 0;
  for (; i + 32 <= n; i += 32) {
    for (int k = 0; k < 4; k++) {
      uint64_t w;
      memcpy(&w, p + i + 8 * k, 8);
      h[k] = (h[k] ^ w) * M;
      h[k] ^= h[k] >> 29;
    }
  }
  uint64_t r = h[0] ^ (h[1] << 1) ^ (h[2] << 2) ^ (h[3] << 3) ^ n;
  for (; i < n; i++) r = (r ^ p[i]) * M;
  r ^= r >> 32; r *= M; r ^= r >> 29;
  return r;
}

// Class of a sub-block; larger sub-blocks are checked in 4 KiB pieces:
// some pieces empty and others with data = CLS_MIXED (partly erased)
static uint8_t classify_sub(const uint8_t * p, size_t n)
{
  if (n <= 4096) return classify(p, n);
  bool empty = false, data = false, all_ff = true;
  for (size_t o = 0; o < n; o += 4096) {
    uint8_t c = classify(p + o, std::min<size_t>(4096, n - o));
    if (c == CLS_DATA) data = true; else empty = true;
    if (c != CLS_FF) all_ff = false;
  }
  if (data) return empty ? CLS_MIXED : CLS_DATA;
  return all_ff ? CLS_FF : CLS_ZERO;
}

uint8_t classify(const uint8_t * p, size_t n)
{
  bool z = true, f = true;
  for (size_t i = 0; i < n && (z || f); i++) {
    if (p[i] != 0) z = false;
    if (p[i] != 0xff) f = false;
  }
  return z ? CLS_ZERO : f ? CLS_FF : CLS_DATA;
}

namespace {
struct AlignedBuf {
  uint8_t * p = nullptr;
  explicit AlignedBuf(size_t n)
  {
#ifdef _WIN32
    p = (uint8_t *)_aligned_malloc(n, 4096);
#else
    p = (uint8_t *)aligned_alloc(4096, n);
#endif
  }
  ~AlignedBuf()
  {
#ifdef _WIN32
    _aligned_free(p);
#else
    free(p);
#endif
  }
};
}

// Reads the samples with several reads in flight (BlockDev::read must be thread-safe).
// The results go straight to their fixed place in hash/cls, so the order does not matter.
static Snapshot read_samples(BlockDev & dev, Snapshot s, const Progress & progress, const Observer & observer = nullptr)
{
  auto t0 = std::chrono::steady_clock::now();
  const size_t ns = s.samples.size();
  std::vector<size_t> first(ns + 1, 0);       // index of the first sub-block of each sample
  uint64_t total = 0;
  for (size_t i = 0; i < ns; i++) {
    first[i + 1] = first[i] + (s.samples[i].len + s.sub - 1) / s.sub;
    total += s.samples[i].len;
  }
  if (!observer) s.hash.assign(first[ns], 0);
  s.cls.assign(first[ns], CLS_UNREADABLE);
  std::atomic<size_t> next(0);
  std::atomic<uint64_t> done(0);
  std::atomic<bool> stop(false);
  std::atomic<uint64_t> nz(0), nf(0), nd(0), nu(0);
  auto worker = [&]() {
    AlignedBuf buf(MAX_SAMPLE);
    uint64_t z = 0, f = 0, d = 0, u = 0;
    for (size_t i; !stop && (i = next++) < ns;) {
      const Sample & x = s.samples[i];
      bool ok = buf.p && dev.read(x.off, buf.p, x.len);
      if (observer && !observer(x.off, ok ? buf.p : nullptr, x.len)) stop = true;     // this sample still counts
      size_t k = first[i];
      for (unsigned o = 0; o < x.len; o += s.sub, k++) {
        unsigned n = std::min(s.sub, x.len - o);
        if (!ok) { u++; continue; }
        uint8_t c = classify_sub(buf.p + o, n);
        s.cls[k] = c;
        if (!observer) s.hash[k] = checksum64(buf.p + o, n);
        if (c == CLS_ZERO) z++; else if (c == CLS_FF) f++; else d++;
      }
      done += x.len;
    }
    nz += z; nf += f; nd += d; nu += u;
  };
  unsigned nt = (unsigned)std::min<size_t>(ns, READ_THREADS);
  std::vector<std::thread> th;
  if (nt <= 1) {
    worker();
  } else {
    try { for (unsigned i = 0; i < nt; i++) th.emplace_back(worker); }
    catch (...) { if (th.empty()) worker(); }     // no thread at all: read alone, slowly but surely
    // every sample adds its length to "done" (also unreadable ones), so this loop ends
    while (done < total && !stop) {
      if (progress && !progress(done, total)) stop = true;
      std::this_thread::sleep_for(std::chrono::milliseconds(250));
    }
  }
  for (auto & t : th) t.join();
  if (progress && !stop && !progress(done, total) && done < total) stop = true;
  s.cancelled = stop;
  s.n_zero = nz; s.n_ff = nf; s.n_data = nd; s.n_unreadable = nu;
  s.bytes = done;
  s.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
  return s;
}

Snapshot take_snapshot(BlockDev & dev, Level level, uint64_t seed, const Progress & progress,
                       const std::vector<uint64_t> & extra, const Observer & observer)
{
  Snapshot s;
  s.level = level;
  s.seed = seed;
  s.samples = plan_samples(dev.size(), dev.sector(), level, seed, extra);
  uint64_t bytes = 0;
  for (const auto & x : s.samples) bytes += x.len;
  s.sub = sub_size(level, bytes);
  return read_samples(dev, std::move(s), progress, observer);
}

uint64_t first_not_empty(const Snapshot & s, uint64_t size)
{
  // Samples are handed out in order, and everything that was handed out is read. So everything before
  // the first block that is not known to be empty is known to be empty
  size_t k = 0;
  for (const auto & x : s.samples)
    for (unsigned o = 0; o < x.len; o += s.sub, k++)
      if (s.cls[k] != CLS_ZERO && s.cls[k] != CLS_FF) return x.off;
  return size;
}

void add_place(BlockDev & dev, Snapshot & s, uint64_t off, unsigned len)
{
  Snapshot x;
  x.level = s.level;
  x.sub = s.sub;
  x.samples.push_back({ off, len });
  x = read_samples(dev, x, nullptr);
  s.samples.push_back(x.samples[0]);
  s.hash.insert(s.hash.end(), x.hash.begin(), x.hash.end());
  s.cls.insert(s.cls.end(), x.cls.begin(), x.cls.end());
  s.n_zero += x.n_zero; s.n_ff += x.n_ff; s.n_data += x.n_data; s.n_unreadable += x.n_unreadable;
  s.bytes += x.bytes;
}

// ---------------------------------------------------------------------------
// Overwriting

bool parse_passes(const std::string & s, std::vector<Pass> & r)
{
  std::vector<Pass> p;
  for (size_t a = 0; a <= s.size();) {
    size_t b = s.find(',', a);
    if (b == std::string::npos) b = s.size();
    std::string v = s.substr(a, b - a);
    if (v == "random") p.push_back({ true, 0 });
    else if (v == "zeros") p.push_back({ false, 0 });
    else if (v == "ones") p.push_back({ false, 0xff });
    else {
      if (v.size() == 4 && v[0] == '0' && (v[1] == 'x' || v[1] == 'X')) v = v.substr(2);
      if (v.size() != 2 || v.find_first_not_of("0123456789abcdefABCDEF") != std::string::npos) return false;
      p.push_back({ false, (uint8_t)strtoul(v.c_str(), nullptr, 16) });
    }
    a = b + 1;
  }
  if (!(p.back() == Pass())) p.push_back(Pass());
  if (p.size() > MAX_PASSES) return false;
  r = p;
  return true;
}

std::string pass_name(const Pass & p)
{
  static const char * h = "0123456789ABCDEF";
  return p.random ? std::string("random") : std::string{ h[p.byte >> 4], h[p.byte & 15] };
}

std::string passes_name(const std::vector<Pass> & p)
{
  std::string r;
  for (const auto & x : p) r += (r.empty() ? "" : ",") + pass_name(x);
  return r;
}

void fill_pass(const Pass & p, uint64_t seed, uint64_t off, uint8_t * buf, size_t n)
{
  if (!p.random) { memset(buf, p.byte, n); return; }
  // xoshiro256++, four of them side by side: noise faster than an SSD can write it. Not for secrets,
  // and there are none here; the noise only has to be boring
  uint64_t x = seed ^ (off * 0x9e3779b97f4a7c15ull), s[4][4], o[4];
  for (auto & a : s) for (auto & b : a) b = splitmix64(x);
  auto rot = [](uint64_t v, int k) { return (v << k) | (v >> (64 - k)); };
  for (size_t i = 0; i + 8 <= n; i += 32) {
    for (int k = 0; k < 4; k++) {
      o[k] = rot(s[0][k] + s[3][k], 23) + s[0][k];
      const uint64_t t = s[1][k] << 17;
      s[2][k] ^= s[0][k]; s[3][k] ^= s[1][k]; s[1][k] ^= s[2][k]; s[0][k] ^= s[3][k];
      s[2][k] ^= t;
      s[3][k] = rot(s[3][k], 45);
    }
    memcpy(buf + i, o, std::min<size_t>(32, (n - i) & ~(size_t)7));
  }
  if (!off && n >= 512) buf[510] = buf[511] = 0;     // must not look like a partition table, not even by accident
}

Snapshot take_snapshot_like(BlockDev & dev, const Snapshot & before, const Progress & progress)
{
  Snapshot s;
  s.level = before.level;
  s.sub = before.sub;
  s.seed = before.seed;
  s.samples = before.samples;
  return read_samples(dev, s, progress);
}

// What is at this sample now, as if it had always been there. p: nullptr if it could not be read
static void enter(Snapshot & s, size_t k, const uint8_t * p, unsigned n)
{
  for (unsigned o = 0; o < n; o += s.sub, k++) {
    const unsigned m = std::min(s.sub, n - o);
    switch (s.cls[k]) {
      case CLS_ZERO: s.n_zero--; break;
      case CLS_FF: s.n_ff--; break;
      case CLS_UNREADABLE: s.n_unreadable--; break;
      default: s.n_data--;
    }
    s.cls[k] = p ? classify_sub(p + o, m) : (uint8_t)CLS_UNREADABLE;
    s.hash[k] = p ? checksum64(p + o, m) : 0;
    switch (s.cls[k]) {
      case CLS_ZERO: s.n_zero++; break;
      case CLS_FF: s.n_ff++; break;
      case CLS_UNREADABLE: s.n_unreadable++; break;
      default: s.n_data++;
    }
  }
}

static std::vector<size_t> first_blocks(const Snapshot & s)
{
  std::vector<size_t> first(s.samples.size() + 1, 0);
  for (size_t i = 0; i < s.samples.size(); i++) first[i + 1] = first[i] + (s.samples[i].len + s.sub - 1) / s.sub;
  return first;
}

bool remove_test_data(BlockDev & dev, Snapshot & s, TestData & t)
{
  AlignedBuf zero(MiB), back(MiB);
  if (!zero.p || !back.p) return false;
  memset(zero.p, 0, MiB);
  const std::vector<size_t> first = first_blocks(s);
  bool good = true;
  auto length = [&](size_t i) { return (unsigned)std::min<uint64_t>(MiB, s.samples[i].len); };
  for (size_t i : t.samples) good = dev.write(s.samples[i].off, zero.p, length(i)) && good;
  dev.flush();
  for (size_t i : t.samples) {
    const bool ok = dev.read(s.samples[i].off, back.p, length(i));
    enter(s, first[i], ok ? back.p : nullptr, length(i));
    good = ok && !memcmp(back.p, zero.p, length(i)) && good;
  }
  return t.removed = good;
}

TestData write_test_data(BlockDev & dev, Snapshot & s, uint64_t seed, const Progress & progress)
{
  TestData t;
  // Only places that were read completely and are empty. Next to a sector that cannot be read there may be
  // somebody's data that nobody has seen yet
  std::vector<size_t> clean;
  {
    const std::vector<size_t> f = first_blocks(s);
    for (size_t i = 0; i < s.samples.size(); i++)
      if (std::all_of(s.cls.begin() + (ptrdiff_t)f[i], s.cls.begin() + (ptrdiff_t)f[i + 1], [](uint8_t c) { return c == CLS_ZERO || c == CLS_FF; })) clean.push_back(i);
  }
  const size_t ns = clean.size(), want = std::min<size_t>(ns, 64);
  AlignedBuf buf(MiB), back(MiB);
  if (!ns || !buf.p || !back.p) return t;
  const std::vector<size_t> first = first_blocks(s);
  // Whole sub-blocks, so that the checksums cover exactly what was written. The end of the drive may be a stub
  auto length = [&](size_t i) { return (unsigned)std::min<uint64_t>(MiB, s.samples[i].len); };
  auto fill = [&](uint64_t off, unsigned n) {
    uint64_t x = seed ^ (off * 0x9e3779b97f4a7c15ull);
    for (unsigned o = 0; o < n; o += 8) { uint64_t v = splitmix64(x); memcpy(buf.p + o, &v, std::min(8u, n - o)); }
    if (!off) buf.p[510] = buf.p[511] = 0;     // must not look like a partition table, not even by accident
  };
  std::vector<size_t> plan, & used = t.samples;
  uint64_t total = 0, done = 0;                // written and read back, so everything counts twice
  for (size_t k = 0; k < want; k++) {
    const size_t i = clean[want > 1 ? k * (ns - 1) / (want - 1) : 0];      // evenly spread, first and last included
    if (!plan.empty() && plan.back() == i) continue;
    plan.push_back(i);
    total += 2ull * length(i);
  }
  for (size_t i : plan) {
    if (progress && !progress(done, total)) return t;
    const unsigned n = length(i);
    fill(s.samples[i].off, n);
    used.push_back(i);                         // also if it fails: nobody knows what is there now
    if (!dev.write(s.samples[i].off, buf.p, n)) break;
    t.places++;
    t.bytes += n;
    done += n;
  }
  dev.flush();
  // Read back only after everything is written: a stick that claims more capacity than it has
  // writes in circles, and then the first places hold the data of the last ones
  for (size_t i : used) {
    if (progress && !progress(done, total)) return t;
    const unsigned n = length(i);
    done += n;
    const bool ok = dev.read(s.samples[i].off, back.p, n);
    fill(s.samples[i].off, n);
    if (ok && !memcmp(buf.p, back.p, n)) t.intact++;
    enter(s, first[i], ok ? back.p : nullptr, n);
  }
  return t;
}

Comparison compare(const Snapshot & b, const Snapshot & a)
{
  Comparison c;
  size_t n = std::min(b.cls.size(), a.cls.size());
  c.subblocks = n;
  // offsets of the sub-blocks, for the report
  std::vector<uint64_t> offs;
  offs.reserve(n);
  for (const auto & x : b.samples)
    for (unsigned o = 0; o < x.len; o += b.sub) offs.push_back(x.off + o);
  for (size_t i = 0; i < n; i++) {
    bool data_b = b.cls[i] == CLS_DATA || b.cls[i] == CLS_MIXED;
    if (data_b) c.data_before++;
    if (a.cls[i] == CLS_UNREADABLE) { c.unreadable_after++; continue; }
    bool empty_a = a.cls[i] == CLS_ZERO || a.cls[i] == CLS_FF;
    if (empty_a) { c.empty_after++; continue; }
    if (data_b) {
      if (a.hash[i] == b.hash[i] || a.cls[i] == CLS_MIXED) {   // unchanged, or partly erased
        c.unchanged_data++;
        if (c.unchanged_offsets.size() < 20 && i < offs.size()) c.unchanged_offsets.push_back(offs[i]);
      } else c.changed_after++;
    } else if (b.cls[i] == CLS_UNREADABLE) c.unverifiable++;
    else c.new_data++;
    if (a.cls[i] == CLS_MIXED) c.partial_after++;
  }
  c.meaningful = c.data_before > 0;
  c.erased = c.unchanged_data == 0 && c.unreadable_after == 0 && c.unverifiable == 0 && n > 0 && a.cls.size() == b.cls.size();
  return c;
}

bool all_empty(const Snapshot & s)
{
  return s.n_data == 0 && s.n_unreadable == 0 && !s.cls.empty();
}

} // namespace nbl
