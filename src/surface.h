// SPDX-License-Identifier: GPL-3.0-or-later
// NoBitsLeft - can every sector still be read? The dentist among the checks
// Copyright (c) 2026 Markus Debus
//
// Reads the whole drive and throws the content away. Where a read fails, the place is read again in
// smaller and smaller pieces, until it is known what exactly is broken. Places that can only be read
// at the second attempt, or that take suspiciously long, are not errors yet, but they want to become some.
//
// This file is platform independent (also built and tested on Linux).
#pragma once
#include "verify.h"
#include <functional>
#include <string>
#include <vector>

namespace nbl {

struct BadRange {
  uint64_t off = 0, len = 0;
  bool exact = true;                     // false: there was no time to narrow it down, some of it may be readable
};

struct SurfaceResult {
  uint64_t size = 0;                     // of the drive
  uint64_t good = 0;                     // bytes that could be read
  uint64_t bad_bytes = 0;
  std::vector<BadRange> bad;             // sorted, neighbours are joined
  std::vector<uint64_t> recovered;       // places that could only be read when tried again
  std::vector<uint64_t> slow;            // places that were very slow, twice or extremely
  bool cancelled = false;                // by the user
  bool gone = false;                     // the drive does not answer any more
  double seconds = 0;
  bool complete() const { return !cancelled && !gone && size && good + bad_bytes >= size; }
};

struct ScanLimits {
  double slow = 1;                       // seconds for one MiB that make a place suspicious
  double very_slow = 3;                  // seconds that make it suspicious even if it is fast the next time
  double recheck = 300;                  // seconds for reading the slow places again
  std::function<void(uint64_t off, const uint8_t * p, unsigned n)> look;      // gets everything that could be read, once, from several threads
  std::function<void()> rechecking;      // called once, from the calling thread, when only the slow places are left
  double narrow = 600;                   // seconds for narrowing down; after that broken places are only roughly known
};

// found: called for every broken piece, from the calling thread (so it may write to the log)
SurfaceResult scan_surface(BlockDev & dev, const Progress & progress, const std::function<void(const BadRange &)> & found = nullptr,
                           const ScanLimits & limits = ScanLimits());

// "no_errors", "weak_places", "read_errors", "unreadable", "cancelled"
const char * surface_verdict(const SurfaceResult & r);

} // namespace nbl
