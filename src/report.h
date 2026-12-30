// SPDX-License-Identifier: GPL-3.0-or-later
// NoBitsLeft - erase report (HTML)
// Copyright (c) 2026 Markus Debus
#pragma once
#include "erase.h"

namespace nbl {

// Writes the erase report; returns false if the file cannot be written
bool write_report(const std::string & path, const EraseResult & r, const EraseOptions & o, uint32_t & err);

// Reports of the two tests that only read
struct ReadReport {
  Drive drive;
  bool scan = false;                     // error check, otherwise data check
  bool smart = true;                     // data check: read until the answer was known
  Level level = Level::None;             // data check, not smart
  uint64_t seed = 0;
  CheckResult check;
  SurfaceResult surface;
  std::string started, finished;
  Health health;
};
bool write_read_report(const std::string & path, const ReadReport & r, uint32_t & err);

// Default file name: NoBitsLeft-<serial>-<date>-<time>.html; kind: "Check", "Scan" or nothing, goes in front of the serial number
std::string default_report_name(const Drive & d, bool with_disk_number = false, const char * kind = "");

} // namespace nbl
