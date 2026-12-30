// SPDX-License-Identifier: GPL-3.0-or-later
// NoBitsLeft - how is the drive doing? What it says itself, and what we make of it
// Copyright (c) 2026 Markus Debus
//
// Only reads, and only what the drive has written down anyway: no self-tests, nothing is switched on or
// off. The answer is a hint for people. Nothing that NoBitsLeft does with a drive depends on it.
#pragma once
#include "hw.h"
#include "drivedb.h"

namespace nbl {

struct Health {
  enum Level { Unknown = -1, Good = 0, Caution = 1, Bad = 2 } level = Unknown;
  struct Finding { Level level; Msg text; };        // Good: just a note
  std::vector<Finding> findings;                    // the worst first
  // What the drive has counted. -1: it does not say, or we do not know how to read it
  int64_t hours = -1, written = -1;                 // power-on hours; bytes
  int wear = -1, spare = -1, temperature = -1;      // % used up (may be more than 100), % left, degrees Celsius
  int64_t reallocated = -1, pending = -1, uncorrectable = -1, media_errors = -1;
  std::string family;                               // name of the entry in the drive database
};
const char * health_name(Health::Level l);          // "good", "caution", "bad", "unknown"
std::string health_text(Health::Level l);           // for people
// "Power-on hours: 1234" ...; all: also what the findings have said already
std::vector<std::string> health_facts(const Health & h, bool all = true);

// Never while the drive is being erased, overwritten or checked: the caller sees to that
Health read_health(const Drive & d);

// What has changed during an erase. bad: there were places that could not be overwritten
std::vector<Msg> health_changes(const Health & before, const Health & after, bool bad);

// The parts of read_health() that only calculate, for the tests
struct AtaHealthData {
  bool values = false, limits = false;              // which of these could be read
  uint8_t data[512] = {}, thresholds[512] = {};
  int status = -1;                                  // 1 passed, 0 failed, -1 no answer that could be trusted
  int errors = -1;                                  // number of entries in the error log
  std::vector<std::vector<uint8_t>> pages;          // of the device statistics
};
Health rate_ata(const AtaHealthData & x, const DriveInfo & db, unsigned rpm, unsigned sector);
Health rate_nvme(const uint8_t * log, unsigned warn_temp /* Kelvin, 0: not given */, bool selftest_failed);

} // namespace nbl
