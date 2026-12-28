// SPDX-License-Identifier: GPL-3.0-or-later
// NoBitsLeft - verification before and after erasing, a.k.a. "pics or it didn't happen"
// Copyright (c) 2026 Markus Debus
//
// Drives lie. So we read sample blocks, split them into sub-blocks and store for
// each sub-block only a 64-bit checksum and a class (zero, 0xFF, data,
// unreadable) - never content. After the erase the same positions are read
// again and compared. A sub-block counts as erased if it is now empty, or if
// it held data before and now holds different data (crypto erase leaves
// random-looking data). It does not count as erased if it held data before
// and is unchanged.
//
// This file is platform independent (also built and tested on Linux).
#pragma once
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace nbl {

// Access to a drive (or an image file in the tests). Writing is only used for the test data
struct BlockDev {
  virtual ~BlockDev() {}
  virtual uint64_t size() const = 0;
  virtual unsigned sector() const = 0;
  // Reads n bytes at off (off and n are multiples of sector()); buf is aligned.
  // Must be thread-safe: the verification reads several samples at once.
  virtual bool read(uint64_t off, uint8_t * buf, unsigned n) = 0;
  // Only for the test data, one call at a time. A device that is not opened for writing says no
  virtual bool write(uint64_t, const uint8_t *, unsigned) { return false; }
  virtual bool flush() { return true; }
};

// How hard to look. n: positions for Random, percent of the drive for Extensive, otherwise 0
struct Level {
  enum Kind { None, Quick, Random, Extensive, Full } kind;
  uint32_t n;
  constexpr Level(Kind k = None, uint32_t x = 0) : kind(k), n(x ? x : k == Random ? 1024 : k == Extensive ? 1 : 0) {}
  bool operator==(const Level & o) const { return kind == o.kind && n == o.n; }
  bool operator!=(const Level & o) const { return !(*this == o); }
  bool is(Kind k) const { return kind == k; }
};

// 8192 places of 256 KiB are about 2 GB: seconds on an SSD, a few minutes on a hard disk
constexpr Level DEFAULT_LEVEL(Level::Random, 8192);

// "none", "quick", "random" (1024 positions), "random-4096", "extensive" (1 %), "extensive-5", "full"
const char * level_name(Level l);
bool parse_level(const std::string & s, Level & l);
extern const char * const LEVELS;                  // for help texts and error messages

// CLS_MIXED: a large sub-block with some empty and some data 4 KiB pieces
enum : uint8_t { CLS_ZERO = 0, CLS_FF = 1, CLS_DATA = 2, CLS_UNREADABLE = 3, CLS_MIXED = 4 };

struct Sample {
  uint64_t off = 0;
  unsigned len = 0;
};

struct Snapshot {
  Level level = Level::None;
  unsigned sub = 4096;                 // sub-block size in bytes
  uint64_t seed = 0;                   // random positions (Level::Random)
  std::vector<Sample> samples;
  std::vector<uint64_t> hash;          // per sub-block, all samples in order
  std::vector<uint8_t> cls;            // per sub-block
  uint64_t bytes = 0;                  // bytes read
  uint64_t n_zero = 0, n_ff = 0, n_data = 0, n_unreadable = 0;
  double seconds = 0;
  bool cancelled = false;              // stopped by the progress callback: the rest was not read
};

// Sees every sample while it is in memory; called from several threads. p is nullptr if the sample
// could not be read. false: stop reading, the answer is known. A snapshot with an observer has no
// checksums: it is not meant to be compared, and for a big drive they would take a lot of memory
using Observer = std::function<bool(uint64_t off, const uint8_t * p, unsigned n)>;

// Progress callback: done and total bytes; false: stop reading
using Progress = std::function<bool(uint64_t done, uint64_t total)>;

// Positions for a level. Every level includes the first and the last MiB
// (partition tables). seed is used for Level::Random only.
// extra: additional positions to check (e.g. the start of every partition, where file
// system data is), each read with 1 MiB; used for every level except None and Full
std::vector<Sample> plan_samples(uint64_t size, unsigned sector, Level level, uint64_t seed,
                                 const std::vector<uint64_t> & extra = {});

// Sub-block size for a level that reads this many bytes
unsigned sub_size(Level level, uint64_t bytes = 0);

// Reads the samples. With "before" given, the same positions are read.
Snapshot take_snapshot(BlockDev & dev, Level level, uint64_t seed, const Progress & progress,
                       const std::vector<uint64_t> & extra = {}, const Observer & observer = nullptr);
// Offset of the first sample that is not completely empty, or was not read; size of the drive: none
uint64_t first_not_empty(const Snapshot & s, uint64_t size);
// Reads one more place and adds it to s, so that it is compared afterwards as well
void add_place(BlockDev & dev, Snapshot & s, uint64_t off, unsigned len);
Snapshot take_snapshot_like(BlockDev & dev, const Snapshot & before, const Progress & progress);

// One pass of overwriting: the same byte everywhere, or noise
struct Pass {
  bool random = false;
  uint8_t byte = 0;
  bool operator==(const Pass & o) const { return random == o.random && byte == o.byte; }
};
const unsigned MAX_PASSES = 35;                    // Peter Gutmann says hello
// "00,FF,random": hexadecimal bytes, "random", "zeros", "ones". The last pass is always zeros (added if missing)
bool parse_passes(const std::string & s, std::vector<Pass> & p);
std::string pass_name(const Pass & p);             // "00", "FF", "random"
std::string passes_name(const std::vector<Pass> & p);
// Fills buf with the content of a pass for this place. n is a multiple of 8, or the rest is left alone
void fill_pass(const Pass & p, uint64_t seed, uint64_t off, uint8_t * buf, size_t n);

// Test data. An empty drive proves nothing: "nothing there before, nothing there afterwards" also
// describes a drive that has ignored us. So write something first, and see it disappear.
struct TestData {
  unsigned places = 0;                 // places that were written to
  unsigned intact = 0;                 // of these: read back exactly as written
  uint64_t bytes = 0;
  std::vector<size_t> samples;         // which ones, also those where writing failed
  bool removed = false;                // taken away again by remove_test_data()
};
// Writes random data to up to 64 of the places that s has read completely and found empty, reads them back and enters what is
// there now into s, as if it had always been there. Places are up to 1 MiB in size.
// If progress says stop, s is not complete any more: the caller has to give up
TestData write_test_data(BlockDev & dev, Snapshot & s, uint64_t seed, const Progress & progress = nullptr);
// The drive is not erased after all, or it has to be found out whether it is empty: then our own data must
// not be mistaken for somebody else's. Zeros again, read back; s is told as well. False: something is still there
bool remove_test_data(BlockDev & dev, Snapshot & s, TestData & t);

struct Comparison {
  uint64_t subblocks = 0;
  uint64_t data_before = 0;            // sub-blocks with data before the erase
  uint64_t empty_after = 0;            // zero or 0xFF afterwards
  uint64_t changed_after = 0;          // data before, different data afterwards
  uint64_t unchanged_data = 0;         // data before, identical or partly erased afterwards -> NOT erased
  uint64_t partial_after = 0;          // of these: partly erased (empty and data pieces mixed)
  uint64_t new_data = 0;               // empty before, data afterwards (unusual)
  uint64_t unreadable_after = 0;
  uint64_t unverifiable = 0;           // unreadable before, data afterwards (cannot be judged)
  bool erased = false;                 // no unchanged data, nothing unreadable, nothing unverifiable
  bool meaningful = false;             // there was data before (otherwise nothing is proven)
  std::vector<uint64_t> unchanged_offsets;   // first few offsets of unchanged data (for the report)
};

Comparison compare(const Snapshot & before, const Snapshot & after);

// Check of a single snapshot (check mode, or after an erase without "before"):
// all sub-blocks empty?
bool all_empty(const Snapshot & s);

// 64-bit checksum of a block. Not cryptographic, and it does not have to be: nobody attacks us
// here, we only ask "same as before?". The content itself is never stored
uint64_t checksum64(const uint8_t * p, size_t n);
uint8_t classify(const uint8_t * p, size_t n);

} // namespace nbl
