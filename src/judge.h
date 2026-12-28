// SPDX-License-Identifier: GPL-3.0-or-later
// NoBitsLeft - what is on this drive? CSI for sectors
// Copyright (c) 2026 Markus Debus
//
// Looks at blocks in pieces of 4 KiB and counts: empty, the same few bytes over and over (somebody
// has erased it), noise (random data, or well encrypted), or structure (somebody's life). Plus the
// signatures of file systems and well-known files. The result is an estimate, not a proof: good
// encryption and random data look exactly the same, because that is what good encryption is.
// Only counts and names are kept, never content.
//
// This file is platform independent (also built and tested on Linux).
#pragma once
#include <array>
#include <cstdint>
#include <map>
#include <string>

namespace nbl {

struct Evidence {
  uint64_t empty = 0, pattern = 0, noise = 0, data = 0;   // pieces of 4 KiB
  uint64_t tables = 0;                  // of data: partition tables and encryption headers
  uint64_t edge = 0;                    // of data: where a GPT keeps its entries (start and end of the drive)
  uint64_t size = 0;                    // of the drive, to be set by the caller; 0: not known
  uint64_t places = 0;                  // samples with something else than emptiness
  uint64_t first = UINT64_MAX;          // offset of the first piece that is not empty
  std::array<uint64_t, 256> bytes{};    // how often each byte occurs in the noise
  std::map<std::string, uint64_t> found;   // signatures: "ntfs", "ext", "jpeg", "gpt", "bitlocker" ...
  std::string pattern_hex;              // the repeated bytes, "*" if there are several patterns

  uint64_t used() const { return pattern + noise + data; }
  // Data without partition tables and headers
  uint64_t structure() const { return data - tables - (found.count("gpt") ? edge : 0); }
  bool only_tables() const { return used() && !pattern && !noise && !structure(); }
  // Nothing so far that anybody would miss: emptiness, tables, the pattern of an erase program. The erase may
  // have been stopped half-way, so there can still be anything behind it
  bool harmless() const { return !noise && !structure(); }
};

// One sample. Not thread-safe: give every thread its own and add() them
void look_at(Evidence & e, uint64_t off, const uint8_t * p, unsigned n);
void add(Evidence & to, const Evidence & from);

struct Judgement {
  // "empty", "data", "encrypted" (known kind), "mixed" (that, and unencrypted data as well), "random" (or
  // unknown encryption, or very good compression), "pattern", "table" (nothing but a partition table), "unknown" (nothing could be read)
  std::string kind = "unknown";
  std::string certainty = "unclear";    // "sure", "likely", "unclear"
};
// complete: everything was read, and everything could be read. "There is nothing else" needs that
Judgement judge(const Evidence & e, bool complete);
// More reading would not change the answer
bool enough(const Evidence & e);

std::string judgement_text(const Judgement & j, const Evidence & e);   // for humans, in the output language
std::string signature_name(const std::string & code);                  // "ntfs" -> "NTFS"

} // namespace nbl
