// SPDX-License-Identifier: GPL-3.0-or-later
// NoBitsLeft - overwriting around the broken places
// Copyright (c) 2026 Markus Debus
#include "repair.h"
#include <algorithm>
#include <chrono>

namespace nbl {

static const unsigned PIECE = 64u << 10;
static const double PATIENCE = 60;                 // seconds for one block in which nothing works

static double now() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

std::vector<BadRange> join_ranges(std::vector<BadRange> v)
{
  std::sort(v.begin(), v.end(), [](const BadRange & a, const BadRange & b) { return a.off < b.off; });
  std::vector<BadRange> r;
  for (const auto & x : v) {
    if (!r.empty() && x.off <= r.back().off + r.back().len) {
      r.back().len = std::max(r.back().len, x.off + x.len - r.back().off);
      r.back().exact = r.back().exact && x.exact;
    } else r.push_back(x);
  }
  return r;
}

uint64_t range_bytes(const std::vector<BadRange> & v)
{
  uint64_t n = 0;
  for (const auto & x : v) n += x.len;
  return n;
}

bool in_ranges(const std::vector<BadRange> & v, uint64_t off, uint64_t len)
{
  auto it = std::upper_bound(v.begin(), v.end(), off, [](uint64_t o, const BadRange & x) { return o < x.off + x.len; });
  return it != v.end() && it->off < off + len;
}

// Pulled plug, write protection, or just a big scratch? Try places further on. They get their turn
// later anyway, so it does not matter what is written there now
bool WriteRepair::somewhere_else(uint64_t off, const uint8_t * p)
{
  const uint64_t a = off + (64ull << 20);          // the blocks right behind may be in the hands of other threads
  const unsigned n = std::max(4096u, sector_);
  if (a + n > end_) return ever_;                  // the end is near: just finish it
  for (uint64_t i = 0; i < 16; i++) {
    const uint64_t x = a + (end_ - n - a) / 16 * i / (1u << 20) * (1u << 20);
    if (!go_()) return true;
    if (write_(x, p, n)) return true;
  }
  return false;
}

uint64_t WriteRepair::block(uint64_t off, const uint8_t * p, unsigned len)
{
  if (gave_up_) return 0;
  const unsigned small = std::max(4096u, sector_);
  const double t0 = now();
  uint64_t ok = 0;
  // In the middle of a big scratch: only look whether its end has come
  if (dead_ >= 4 && len >= 2 * PIECE) {
    const bool first = go_() && write_(off, p, PIECE);
    const bool last = !first && go_() && write_(off + len - PIECE, p + len - PIECE, PIECE);
    if (!first && !last) {
      bad_.push_back({ off, len, false });
      if (++dead_ % 64 == 0 && !somewhere_else(off, p)) gave_up_ = true;
      return 0;
    }
  }
  bool hopeless = false;                           // a whole piece without one good sector: do not take the next ones apart as well
  for (unsigned o = 0; o < len; o += PIECE) {
    const unsigned n = std::min(PIECE, len - o);
    if (!go_()) { bad_.push_back({ off + o, len - o, false }); return ok; }
    if (!ok && now() - t0 > PATIENCE) { bad_.push_back({ off + o, len - o, false }); break; }
    if (write_(off + o, p + o, n)) { ok += n; hopeless = false; continue; }
    if (hopeless || used_ + now() - t0 > narrow_) { bad_.push_back({ off + o, n, false }); continue; }
    unsigned here = 0;
    for (unsigned k = 0; k < n; k += small) {
      const unsigned m = std::min(small, n - k);
      if (go_() && write_(off + o + k, p + o + k, m)) here += m;
      else bad_.push_back({ off + o + k, m, true });
    }
    ok += here;
    hopeless = !here;
  }
  used_ += now() - t0;
  if (ok) { good(); return ok; }
  dead_++;
  if ((!ever_ || dead_ == 4) && !somewhere_else(off, p)) gave_up_ = true;
  return 0;
}

} // namespace nbl
