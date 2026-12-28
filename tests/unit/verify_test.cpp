// SPDX-License-Identifier: GPL-3.0-or-later
// Unit tests for the verification core (Linux, image in memory)
//   g++ -std=c++17 -O2 -Wall -Wextra -I../../src verify_test.cpp ../../src/verify.cpp -o verify_test && ./verify_test
#include "verify.h"
#include <cstdio>
#include <cstring>
#include <atomic>
#include <random>

using namespace nbl;

struct MemDev : BlockDev {
  std::vector<uint8_t> d;
  unsigned sec = 512;
  std::vector<std::pair<uint64_t, uint64_t>> bad;   // unreadable ranges
  std::atomic<uint64_t> reads{0};
  bool writable = true;
  uint64_t real = 0;                                // fake stick: writes in circles after this many bytes
  uint64_t size() const override { return d.size(); }
  unsigned sector() const override { return sec; }
  bool read(uint64_t off, uint8_t * buf, unsigned n) override
  {
    reads++;
    if (off % sec || n % sec || off + n > d.size()) return false;
    for (auto & b : bad) if (off < b.second && off + n > b.first) return false;
    if (real) { for (unsigned i = 0; i < n; i++) buf[i] = d[(off + i) % real]; return true; }
    memcpy(buf, d.data() + off, n);
    return true;
  }
  bool write(uint64_t off, const uint8_t * buf, unsigned n) override
  {
    if (!writable || off % sec || n % sec || off + n > d.size()) return false;
    for (unsigned i = 0; i < n; i++) d[real ? (off + i) % real : off + i] = buf[i];
    return true;
  }
};

static int fails = 0;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

static void fill_random(MemDev & m, uint64_t seed)
{
  std::mt19937_64 r(seed);
  for (size_t i = 0; i + 8 <= m.d.size(); i += 8) { uint64_t v = r(); memcpy(&m.d[i], &v, 8); }
}

int main()
{
  const uint64_t SZ = 300ull << 20;   // 300 MiB
  for (Level lv : { Level::Quick, Level::Random, Level::Extensive, Level::Full }) {
    MemDev m;
    m.d.assign(SZ, 0);
    fill_random(m, 1);

    auto s = plan_samples(SZ, 512, lv, 42);
    CHECK(!s.empty());
    CHECK(s.front().off == 0);
    uint64_t covered = 0;
    for (auto & x : s) { CHECK(x.off % 4096 == 0 || x.off == SZ - (SZ - x.off)); CHECK(x.off + x.len <= SZ); covered += x.len; }
    if (lv == Level::Full) CHECK(covered == SZ);
    CHECK(s.back().off + s.back().len == SZ);   // last MiB included

    Snapshot b = take_snapshot(m, lv, 42, nullptr);
    CHECK(b.n_data > 0 && b.n_zero == 0 && b.n_unreadable == 0);
    CHECK(!all_empty(b));

    // 1) nothing done -> not erased
    Snapshot a = take_snapshot_like(m, b, nullptr);
    Comparison c = compare(b, a);
    CHECK(!c.erased && c.unchanged_data == c.data_before && c.meaningful);

    // 2) zeroed -> erased, all empty
    std::vector<uint8_t> keep = m.d;
    std::fill(m.d.begin(), m.d.end(), 0);
    a = take_snapshot_like(m, b, nullptr);
    c = compare(b, a);
    CHECK(c.erased && c.empty_after == c.subblocks && all_empty(a));

    // 3) crypto erase (new random data everywhere) -> erased, not empty
    fill_random(m, 2);
    a = take_snapshot_like(m, b, nullptr);
    c = compare(b, a);
    CHECK(c.erased && c.changed_after == c.data_before && !all_empty(a));

    // 4) 0xFF -> erased
    std::fill(m.d.begin(), m.d.end(), 0xff);
    a = take_snapshot_like(m, b, nullptr);
    CHECK(compare(b, a).erased);

    // 5) erased except the last MiB (e.g. GPT backup left) -> NOT erased
    std::fill(m.d.begin(), m.d.end(), 0);
    memcpy(&m.d[SZ - (1 << 20)], &keep[SZ - (1 << 20)], 1 << 20);
    a = take_snapshot_like(m, b, nullptr);
    c = compare(b, a);
    CHECK(!c.erased && c.unchanged_data > 0 && !c.unchanged_offsets.empty());
    CHECK(c.unchanged_offsets[0] >= SZ - (1 << 20));

    // 6) one single 4 KiB block in the middle of a sample left over
    std::fill(m.d.begin(), m.d.end(), 0);
    uint64_t mid = b.samples[b.samples.size() / 2].off + 8192;
    memcpy(&m.d[mid], &keep[mid], 4096);
    a = take_snapshot_like(m, b, nullptr);
    c = compare(b, a);
    CHECK(!c.erased && c.unchanged_data >= 1);

    // 7) unreadable after -> not erased
    std::fill(m.d.begin(), m.d.end(), 0);
    m.bad.push_back({ 0, 4096 });
    a = take_snapshot_like(m, b, nullptr);
    c = compare(b, a);
    CHECK(!c.erased && c.unreadable_after > 0);
    m.bad.clear();

    // 8) empty drive before -> erased but not meaningful
    std::fill(m.d.begin(), m.d.end(), 0);
    Snapshot e = take_snapshot(m, lv, 42, nullptr);
    CHECK(all_empty(e));
    c = compare(e, take_snapshot_like(m, e, nullptr));
    CHECK(c.erased && !c.meaningful);

    printf("%-9s samples=%5zu subblocks=%7zu read=%6.1f MiB\n", level_name(lv), b.samples.size(), b.cls.size(), b.bytes / 1048576.0);
  }

  // Random positions are reproducible with the same seed, different otherwise
  auto r1 = plan_samples(1ull << 40, 512, Level::Random, 7), r2 = plan_samples(1ull << 40, 512, Level::Random, 7),
       r3 = plan_samples(1ull << 40, 512, Level::Random, 8);
  CHECK(r1.size() == r2.size());
  bool same = true, diff = false;
  for (size_t i = 0; i < r1.size(); i++) { if (r1[i].off != r2[i].off) same = false; if (i < r3.size() && r1[i].off != r3[i].off) diff = true; }
  CHECK(same && diff);

  // Size not a multiple of 4096 (512-byte sectors), tiny drive
  for (uint64_t sz : { (64ull << 20) + 512 * 3, 3ull << 20, 1ull << 20, 512ull * 9 }) {
    for (Level lv : { Level::Quick, Level::Random, Level::Extensive, Level::Full }) {
      MemDev m; m.d.assign(sz, 0); fill_random(m, 3);
      Snapshot b = take_snapshot(m, lv, 1, nullptr);
      CHECK(b.n_unreadable == 0 && b.n_data > 0);
      for (auto & x : b.samples) CHECK(x.off % 512 == 0 && x.len % 512 == 0 && x.off + x.len <= sz);
    }
  }

  // 4 TB plan sizes (memory use of the checksum lists)
  for (Level lv : { Level::Quick, Level::Random, Level::Extensive, Level::Full }) {
    auto s = plan_samples(4000ull * 1000 * 1000 * 1000, 512, lv, 1);
    uint64_t bytes = 0; for (auto & x : s) bytes += x.len;
    printf("4 TB %-9s samples=%8zu read=%10.1f GB subblocks=%llu\n", level_name(lv), s.size(), bytes / 1e9,
           (unsigned long long)(bytes / sub_size(lv)));
  }

  // Extra positions (volume starts): included, no overlaps, no double counting
  for (Level lv : { Level::Quick, Level::Random, Level::Extensive }) {
    std::vector<uint64_t> extra = { 0, 16ull << 20, (16ull << 20) + 4096, 150ull << 20, (300ull << 20) - 512 };
    auto s = plan_samples(300ull << 20, 512, lv, 5, extra);
    for (size_t i = 1; i < s.size(); i++) CHECK(s[i].off >= s[i - 1].off + s[i - 1].len);
    for (auto & x : s) CHECK(x.len > 0 && x.len <= (4u << 20) && x.off % 512 == 0 && x.len % 512 == 0 && x.off + x.len <= (300ull << 20));
    bool has16 = false;
    for (auto & x : s) if (x.off <= (16ull << 20) && x.off + x.len >= (17ull << 20)) has16 = true;
    CHECK(has16);
    MemDev m; m.d.assign(300ull << 20, 0); fill_random(m, 9);
    Snapshot b = take_snapshot(m, lv, 5, nullptr, extra);
    std::vector<uint8_t> old(m.d.begin() + (16ull << 20), m.d.begin() + (16ull << 20) + 4096);
    std::fill(m.d.begin(), m.d.end(), 0);
    memcpy(&m.d[16ull << 20], old.data(), 4096);   // old data left at a volume start
    CHECK(!compare(b, take_snapshot_like(m, b, nullptr)).erased);   // data at a volume start is found
  }

  // Classification and checksum
  uint8_t z[4096] = {}, f[4096], x[4096] = {};
  memset(f, 0xff, sizeof(f));
  x[4095] = 1;
  CHECK(classify(z, 4096) == CLS_ZERO && classify(f, 4096) == CLS_FF && classify(x, 4096) == CLS_DATA);
  CHECK(checksum64(z, 4096) != checksum64(x, 4096));
  uint8_t y[4096] = {}; y[0] = 1;
  CHECK(checksum64(x, 4096) != checksum64(y, 4096));

  // unreadable before, data afterwards: cannot be judged -> not erased
  {
    MemDev m; m.d.assign(64ull << 20, 0); fill_random(m, 9);
    m.bad.push_back({ 0, 1ull << 20 });                 // first MiB unreadable before
    Snapshot b = take_snapshot(m, Level::Quick, 1, nullptr);
    CHECK(b.n_unreadable > 0);
    m.bad.clear();
    for (size_t i = (1u << 20); i < m.d.size(); i++) m.d[i] = 0;   // rest erased, first MiB still data
    Snapshot a = take_snapshot_like(m, b, nullptr);
    Comparison c = compare(b, a);
    CHECK(c.unverifiable > 0 && !c.erased);
  }

  // size that is not a whole number of sectors: every sample must still be readable
  // (sector-aligned offset and length), so an erased drive can be recognised
  for (unsigned sec : { 512u, 4096u })
    for (Level lv : { Level::Quick, Level::Random, Level::Extensive, Level::Full }) {
      MemDev m; m.sec = sec;
      m.d.assign((64ull << 20) + 100, 0);
      for (auto & x : plan_samples(m.d.size(), sec, lv, 3)) CHECK(x.off % sec == 0 && x.len % sec == 0 && x.len > 0);
      Snapshot b = take_snapshot(m, lv, 3, nullptr);
      CHECK(b.n_unreadable == 0);
    }

  // Names of the levels
  {
    Level l;
    CHECK(parse_level("random", l) && l == Level(Level::Random, 1024) && !strcmp(level_name(l), "random"));
    CHECK(parse_level("random-1024", l) && !strcmp(level_name(l), "random"));
    CHECK(parse_level("random-4096", l) && l.is(Level::Random) && l.n == 4096 && !strcmp(level_name(l), "random-4096"));
    CHECK(parse_level("extensive-5", l) && l.is(Level::Extensive) && l.n == 5 && !strcmp(level_name(l), "extensive-5"));
    for (const char * bad : { "", "random-", "random-15", "random-65537", "random-1e3", "random--16", "extensive-0", "extensive-51", "quick-3", "full-1", "Random" })
      CHECK(!parse_level(bad, l));
    CHECK(plan_samples(1ull << 40, 512, Level(Level::Random, 4096), 7).size() > 4000);
    uint64_t one = 0, five = 0;
    for (auto & x : plan_samples(4000ull << 30, 512, Level::Extensive, 0)) one += x.len;
    for (auto & x : plan_samples(4000ull << 30, 512, Level(Level::Extensive, 5), 0)) five += x.len;
    CHECK(five > one * 49 / 10 && five < one * 51 / 10);
  }

  // Test data on an empty drive: from "proves nothing" to "proves something"
  for (unsigned sec : { 512u, 4096u })
    for (Level lv : { Level(Level::Quick), Level(Level::Random), Level(Level::Extensive, 5), Level(Level::Full) })
      for (uint64_t odd : { 0ull, 100ull }) {
        MemDev m; m.sec = sec;
        m.d.assign((200ull << 20) + odd, 0);
        Snapshot b = take_snapshot(m, lv, 5, nullptr);
        CHECK(b.n_data == 0);
        const uint64_t all = b.n_zero;
        TestData t = write_test_data(m, b, 5);
        CHECK(t.places > 0 && t.places <= 64 && t.intact == t.places && t.bytes <= 64ull << 20);
        CHECK(b.n_data > 0 && b.n_data + b.n_zero == all && b.n_unreadable == 0);
        CHECK(m.d[510] == 0 && m.d[511] == 0);
        // the entered checksums are what a fresh look would have found
        Snapshot again = take_snapshot_like(m, b, nullptr);
        CHECK(again.hash == b.hash && again.cls == b.cls && again.n_data == b.n_data);
        Comparison liar = compare(b, again);                    // the drive "erased" and did nothing
        CHECK(!liar.erased && liar.unchanged_data == b.n_data);
        // Taken away again: the drive is as empty as before, and the snapshot knows it
        {
          MemDev m2; m2.sec = sec; m2.d = m.d; Snapshot b2 = b; TestData t2 = t;
          CHECK(remove_test_data(m2, b2, t2) && t2.removed);
          CHECK(b2.n_data == 0 && b2.n_zero == all && all_empty(b2));
          CHECK(std::all_of(m2.d.begin(), m2.d.end(), [](uint8_t x) { return !x; }));
          Snapshot a2 = take_snapshot_like(m2, b2, nullptr);
          CHECK(a2.hash == b2.hash && a2.cls == b2.cls);
          m2.d = m.d; m2.writable = false; b2 = b; t2 = t;
          CHECK(!remove_test_data(m2, b2, t2) && !t2.removed && b2.n_data == b.n_data);
        }
        std::fill(m.d.begin(), m.d.end(), 0);
        Comparison c = compare(b, take_snapshot_like(m, b, nullptr));
        CHECK(c.erased && c.meaningful && c.data_before == b.n_data);
      }
  {
    // Data next to broken sectors, at the beginning and in the middle: nobody has seen it, so nobody writes there
    for (Level lv : { Level(Level::Quick), Level(Level::Random), Level(Level::Full) }) {
      MemDev m; m.d.assign(200ull << 20, 0);
      Snapshot p = take_snapshot(m, lv, 5, nullptr);
      std::vector<Sample> hit = { p.samples[0], p.samples[p.samples.size() / 2] };
      for (const auto & x : hit) { m.bad.push_back({ x.off + 4096, x.off + 4608 }); std::fill(m.d.begin() + (long)x.off + 8192, m.d.begin() + (long)x.off + 80000, 0x5a); }
      const std::vector<uint8_t> old = m.d;
      Snapshot b = take_snapshot(m, lv, 5, nullptr);
      CHECK(b.n_data == 0 && b.n_unreadable > 0);
      TestData t = write_test_data(m, b, 5);
      CHECK(t.places > 0 && t.intact == t.places);
      CHECK(remove_test_data(m, b, t) && m.d == old && b.n_unreadable > 0);
    }
  }
  {
    MemDev m; m.d.assign(200ull << 20, 0); m.writable = false;
    Snapshot b = take_snapshot(m, Level::Quick, 5, nullptr);
    TestData t = write_test_data(m, b, 5);
    CHECK(t.places == 0 && b.n_data == 0);
  }
  {
    MemDev m; m.d.assign(200ull << 20, 0); m.real = 50ull << 20;      // "200 MB", honest
    Snapshot b = take_snapshot(m, Level::Random, 5, nullptr);
    TestData t = write_test_data(m, b, 5);
    CHECK(t.places == 64 && t.intact < t.places);
  }

  printf(fails ? "%d FAILED\n" : "all tests passed\n", fails);
  return fails ? 1 : 0;
}
