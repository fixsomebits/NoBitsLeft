// SPDX-License-Identifier: GPL-3.0-or-later
// Overwriting a simulated drive with broken places
#include "../../src/repair.h"
#include <algorithm>
#include <cstdio>
#include <cstring>
using namespace nbl;

static int fails = 0;
#define CHECK(x) do { if (!(x)) { fails++; printf("FAIL line %d: %s\n", __LINE__, #x); } } while (0)

static const unsigned CH = 8u << 20, SEC = 512;

struct Fake {
  std::vector<uint8_t> d;
  std::vector<BadRange> broken;
  int flaky = 0;                       // the first writes fail, wherever they go
  uint64_t dies_after = UINT64_MAX;    // bytes
  uint64_t written = 0;
  unsigned tries = 0;
  explicit Fake(uint64_t n) : d(n, 0xAA) {}
  bool write(uint64_t off, const uint8_t * p, unsigned n)
  {
    tries++;
    if (off + n > d.size() || off % SEC || n % SEC) { fails++; printf("FAIL: bad write %llu+%u\n", (unsigned long long)off, n); return false; }
    if (written >= dies_after) return false;
    if (flaky > 0) { flaky--; return false; }
    if (in_ranges(broken, off, n)) return false;
    memcpy(&d[off], p, n);
    written += n;
    return true;
  }
};

struct Result { bool gave_up; std::vector<BadRange> bad; uint64_t done; };

static Result pass(Fake & f, uint64_t from = 0, std::function<bool()> go = [] { return true; }, double narrow = 600)
{
  std::vector<uint8_t> zero(CH);
  WriteRepair r(f.d.size(), SEC, [&](uint64_t o, const uint8_t * p, unsigned n) { return f.write(o, p, n); }, go, narrow);
  uint64_t done = 0;
  for (uint64_t o = from; o < f.d.size() && !r.gave_up() && go(); o += CH) {
    const unsigned n = (unsigned)std::min<uint64_t>(CH, f.d.size() - o);
    if (f.write(o, zero.data(), n)) { r.good(); done += n; }
    else done += r.block(o, zero.data(), n);
  }
  return { r.gave_up(), r.bad(), done };
}

// Old data only where the result says so
static bool honest(const Fake & f, const Result & r)
{
  for (uint64_t o = 0; o < f.d.size(); o += SEC) if (f.d[o] && !in_ranges(r.bad, o, SEC)) return false;
  return r.done + range_bytes(r.bad) == f.d.size();
}

int main()
{
  { // one broken sector: only its 4 KiB are left
    Fake f(100u << 20); f.broken = { { 33u << 20 | 512, 512 } };
    Result r = pass(f);
    CHECK(!r.gave_up); CHECK(r.bad.size() == 1 && r.bad[0].off == 33u << 20 && r.bad[0].len == 4096 && r.bad[0].exact); CHECK(honest(f, r));
  }
  { // several, also the very first and the very last sector, and one across two blocks
    Fake f((100u << 20) + 1536); f.broken = { { 0, 512 }, { CH - 512, 1024 }, { 50u << 20, 20000 }, { f.d.size() - 512, 512 } };
    Result r = pass(f);
    CHECK(!r.gave_up); CHECK(r.bad.size() == 4); CHECK(range_bytes(r.bad) < 40000); CHECK(honest(f, r));
  }
  { // only a hiccup: nothing is left behind
    Fake f(32u << 20); f.flaky = 1;
    Result r = pass(f);
    CHECK(r.bad.empty()); CHECK(honest(f, r));
  }
  { // a big scratch: go on behind it, without thousands of attempts
    Fake f(600u << 20); f.broken = { { 40u << 20, 300u << 20 } };
    Result r = pass(f);
    CHECK(!r.gave_up); CHECK(r.bad.size() == 1); CHECK(range_bytes(r.bad) == 300u << 20); CHECK(honest(f, r)); CHECK(f.tries < 1500);
  }
  { // write protected: give up at once
    Fake f(600u << 20); f.dies_after = 0;
    Result r = pass(f);
    CHECK(r.gave_up); CHECK(!r.done); CHECK(f.tries < 300);
  }
  { // somebody pulls the plug
    Fake f(600u << 20); f.dies_after = 100u << 20;
    Result r = pass(f);
    CHECK(r.gave_up); CHECK(f.tries < 1000);
  }
  { // cancelled in the middle of the trouble: what was not tried counts as not overwritten
    Fake f(64u << 20); f.broken = { { 8u << 20, 8u << 20 } };
    int left = 40;
    Result r = pass(f, 0, [&] { return left-- > 0; });
    CHECK(f.tries < 60); CHECK(!in_ranges(r.bad, 0, CH)); CHECK(in_ranges(r.bad, 8u << 20, CH));
  }
  { // no time left for narrowing down: rough, but honest
    Fake f(64u << 20); f.broken = { { 20u << 20, 512 } };
    Result r = pass(f, 0, [] { return true; }, -1);
    CHECK(r.bad.size() == 1 && r.bad[0].len == 65536 && !r.bad[0].exact); CHECK(honest(f, r));
  }
  { // ranges
    auto j = join_ranges({ { 100, 10 }, { 0, 50 }, { 110, 5 }, { 40, 20 } });
    CHECK(j.size() == 2 && j[0].len == 60 && j[1].len == 15);
    CHECK(!in_ranges(j, 60, 40)); CHECK(in_ranges(j, 60, 41)); CHECK(in_ranges(j, 114, 1)); CHECK(!in_ranges(j, 115, 9)); CHECK(!in_ranges({}, 0, 9));
  }
  printf("repair_test: %s\n", fails ? "FAILED" : "all passed");
  return fails != 0;
}
