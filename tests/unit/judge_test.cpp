// SPDX-License-Identifier: GPL-3.0-or-later
// Unit tests: judging data, overwrite passes, finding the first data (Linux, in memory)
#include "judge.h"
#include "verify.h"
#include <cstdio>
#include <cstring>
#include <random>
#include <string>

using namespace nbl;

static int fails = 0;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

typedef std::vector<uint8_t> Buf;
static const unsigned MB = 1u << 20;

static Judgement look(const Buf & b, uint64_t off = 1ull << 30, Evidence * keep = nullptr, bool complete = true)
{
  Evidence e;
  for (size_t o = 0; o < b.size(); o += 4 * MB) { Evidence x; x.size = off + b.size(); look_at(x, off + o, b.data() + o, (unsigned)std::min<size_t>(4 * MB, b.size() - o)); add(e, x); }
  if (keep) *keep = e;
  return judge(e, complete);
}
static Buf noise(size_t n, uint64_t seed) { Buf b(n); std::mt19937_64 r(seed); for (size_t i = 0; i + 8 <= n; i += 8) { uint64_t v = r(); memcpy(&b[i], &v, 8); } return b; }

struct MemDev : BlockDev {
  Buf d;
  uint64_t bad = UINT64_MAX;
  uint64_t size() const override { return d.size(); }
  unsigned sector() const override { return 512; }
  bool read(uint64_t off, uint8_t * buf, unsigned n) override { if (bad >= off && bad < off + n) return false; memcpy(buf, &d[off], n); return true; }
};

int main()
{
  Evidence e;
  CHECK(look(Buf(8 * MB, 0)).kind == "empty");
  CHECK(look(Buf(8 * MB, 0xff)).kind == "empty");
  CHECK(look(Buf(8 * MB, 0xaa), 0, &e).kind == "pattern" && e.pattern_hex == "AA" && e.first == 0);
  { Buf b(8 * MB); for (size_t i = 0; i < b.size(); i++) b[i] = "\x92\x49\x24"[i % 3]; CHECK(look(b, 0, &e).kind == "pattern"); }
  { Buf b(8 * MB, 0xaa); memset(&b[4 * MB], 0x55, 4 * MB); CHECK(look(b, 0, &e).kind == "pattern" && e.pattern_hex == "*"); }

  // Noise from two generators: 1 GiB in which nothing may look like data
  for (int k = 0; k < 2; k++) {
    Evidence s;
    Buf b(4 * MB);
    for (int i = 0; i < 256; i++) {
      if (k) fill_pass({ true, 0 }, 77, (uint64_t)i * 4 * MB, b.data(), b.size()); else b = noise(4 * MB, 1000 + i);
      Evidence x; look_at(x, (uint64_t)i * 4 * MB + (1ull << 40), b.data(), (unsigned)b.size()); add(s, x);
    }
    const Judgement j = judge(s, true);
    CHECK(j.kind == "random" && j.certainty == "likely");
    CHECK(!enough(s));
    CHECK(s.data < 20);
    printf("noise %d: %llu pieces, %llu not recognised\n", k, (unsigned long long)s.noise, (unsigned long long)s.data);
  }
  // A new partition table on a crypto-erased drive is still noise
  { Buf b = noise(16 * MB, 5); memset(b.data(), 0, 34 * 512); memcpy(&b[512], "EFI PART", 8); b[510] = 0x55; b[511] = 0xaa; CHECK(look(b, 0, &e).kind == "random" && e.found.count("gpt")); }
  // A real GPT: entries at both ends, away from the headers
  { Buf b(64 * MB, 0); const size_t z = b.size(); b[510] = 0x55; b[511] = 0xaa; memcpy(&b[512], "EFI PART", 8); memcpy(&b[z - 512], "EFI PART", 8);
    for (int i = 0; i < 100; i++) { b[1024 + i] = b[z - 33 * 512 + i] = (uint8_t)(i * 7 + 1); }
    CHECK(look(b, 0, &e).kind == "table" && e.only_tables()); CHECK(look(b, 0, nullptr, false).certainty == "unclear");
    b[40 * MB] = 1; CHECK(look(b, 0, &e).kind == "data" && !e.only_tables()); }
  // Real data between a lot of noise must not get lost
  { Buf b = noise(256 * MB, 11); for (int k = 0; k < 14; k++) for (int i = 0; i < 4096; i++) b[(size_t)k * 9 * MB + i] = (uint8_t)(i % 97 + k); CHECK(look(b).kind == "data"); }
  { Buf b = noise(64 * MB, 12); memcpy(&b[8 * MB], "7z\xbc\xaf\x27\x1c", 6); CHECK(look(b).kind == "data"); }
  { Buf b = noise(64 * MB, 13); memcpy(&b[8 * MB], "\xff\xd8\xff\xe1", 4); CHECK(look(b).kind == "random"); for (int k = 1; k < 5; k++) memcpy(&b[(8 + k) * (size_t)MB], "\xff\xd8\xff\xe1", 4); CHECK(look(b).kind == "data"); }
  // Encrypted, with an unencrypted neighbour
  { Buf b = noise(128 * MB, 14); memset(b.data(), 0, 4096); memcpy(&b[3], "-FVE-FS-", 8); CHECK(look(b, 1ull << 30, &e).kind == "encrypted" && !enough(e));

    for (size_t i = 0; i < 4 * MB; i++) b[100 * MB + i] = (uint8_t)(i % 90 + 32);
    CHECK(look(b).kind == "mixed"); }
  // A partition table and nothing else
  { Buf b(16 * MB, 0); memcpy(&b[512], "EFI PART", 8); b[600] = 3; CHECK(look(b, 0).kind == "table"); }
  // BitLocker
  { Buf b = noise(64 * MB, 6); memset(b.data(), 0, 4096); memcpy(&b[3], "-FVE-FS-", 8); CHECK(look(b).kind == "encrypted"); }
  { Buf b = noise(64 * MB, 7); memset(b.data(), 0, 4096); memcpy(&b[0], "LUKS\xba\xbe\0\2", 8); CHECK(look(b).kind == "encrypted"); }
  // Text, a little and a lot
  { Buf b(16 * MB, 0); const std::string t = "The quick brown fox jumps over the lazy dog, again. "; for (size_t i = 0; i < 2 * MB; i++) b[4 * MB + i] = (uint8_t)(t[i % t.size()] + (i / 5000) % 3); CHECK(look(b, 0, &e).kind == "data" && e.found.count("text") && e.first == 4 * MB); }
  { Buf b(16 * MB, 0); std::mt19937 r(1); for (size_t i = 0; i < 4096; i++) b[4 * MB + i] = (uint8_t)(r() % 90 + 1); CHECK(look(b, 0).kind == "data"); }
  // Compressed data that passes the test piece by piece: every byte slightly favoured or not
  { Buf b(64 * MB); std::mt19937_64 r(9); for (auto & x : b) { const uint64_t v = r(); x = (uint8_t)v; if ((x & 0xe0) == 0x40 && !(v & 0x700)) x ^= 0x40; } const Judgement j = look(b, 1ull << 30, &e); CHECK(e.noise > e.data * 20); CHECK(j.kind == "data"); }
  // NTFS
  { Buf b(16 * MB, 0); for (int i = 0; i < 64; i++) { uint8_t * p = &b[MB + (size_t)i * 1024]; memcpy(p, "FILE0\0\3\0", 8); for (int k = 8; k < 300; k++) p[k] = (uint8_t)(k * i); } CHECK(look(b).kind == "data"); }

  // Passes
  std::vector<Pass> p;
  CHECK(parse_passes("00", p) && p.size() == 1);
  CHECK(parse_passes("00,FF,random", p) && p.size() == 4 && p[2].random && passes_name(p) == "00,FF,random,00");
  CHECK(parse_passes("0xAa,zeros", p) && p.size() == 2 && p[0].byte == 0xaa);
  CHECK(parse_passes("ones", p) && passes_name(p) == "FF,00");
  for (const char * x : { "", ",", "0", "000", "xx", "00,", "random,,00", "-1", " 0" }) CHECK(!parse_passes(x, p));
  { std::string s = "FF"; for (unsigned i = 0; i < MAX_PASSES - 2; i++) s += ",FF"; CHECK(parse_passes(s, p) && p.size() == MAX_PASSES); CHECK(!parse_passes(s + ",FF", p)); }
  { Buf a(MB), b(MB); fill_pass({ true, 0 }, 1, 0, a.data(), MB); fill_pass({ true, 0 }, 1, MB, b.data(), MB); CHECK(a != b); CHECK(!a[510] && !a[511]); fill_pass({ true, 0 }, 1, 0, b.data(), MB); CHECK(a == b); fill_pass({ false, 0x5a }, 1, 0, b.data(), MB); CHECK(b == Buf(MB, 0x5a)); }

  // Where does the data begin?
  auto stop = [](uint64_t, const uint8_t * q, unsigned m) { return q && classify(q, m) != CLS_DATA; };
  for (uint64_t at : { 0ull, 4095ull, 37ull * MB + 5, 99ull * MB + 1023, 100ull * MB - 1 }) {
    MemDev m; m.d.assign(100 * MB, 0); m.d[at] = 1; m.d[99 * MB] = 1;
    Snapshot s = take_snapshot(m, Level::Full, 0, nullptr, {}, stop);
    CHECK(first_not_empty(s, m.size()) == at / (4 * MB) * (4 * MB));
  }
  { MemDev m; m.d.assign(100 * MB, 0); m.bad = 50 * MB; CHECK(first_not_empty(take_snapshot(m, Level::Full, 0, nullptr, {}, stop), m.size()) == 48 * MB); }
  { MemDev m; m.d.assign(100 * MB + 512, 0); CHECK(first_not_empty(take_snapshot(m, Level::Full, 0, nullptr, {}, stop), m.size()) == m.size()); }
  { MemDev m; m.d.assign(100 * MB, 0); Snapshot s = take_snapshot(m, Level::Quick, 1, nullptr); m.d[60 * MB + 7] = 9; add_place(m, s, 60 * MB, 4 * MB); CHECK(s.n_data == 1); m.d[60 * MB + 7] = 0; Comparison c = compare(s, take_snapshot_like(m, s, nullptr)); CHECK(c.erased && c.meaningful && c.data_before == 1); }

  printf(fails ? "%d FAILED\n" : "judge_test: all passed\n", fails);
  return fails != 0;
}
