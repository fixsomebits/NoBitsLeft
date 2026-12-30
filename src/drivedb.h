// SPDX-License-Identifier: GPL-3.0-or-later
// NoBitsLeft - the drive database of smartmontools: what the numbers of a drive mean
// Copyright (c) 2026 Markus Debus
//
// S.M.A.R.T. attributes of SATA drives have numbers, but hardly any agreed meaning: every manufacturer
// uses them as he likes. The people of smartmontools have collected for 20 years who means what, and also
// how to talk to the chips in USB adapters. One version is part of this program (third_party/drivedb.h),
// a newer one can be downloaded.
//
// It is only used for showing and rating the health of a drive. How a drive is erased never depends on it.
#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace nbl {

struct DbEntry { std::string family, model, firmware, warning, presets; };

// "-v id,format:order,name": how the raw value of an attribute has to be read
struct AttrDef {
  std::string format;                    // "raw48", "raw16(raw16)" ...; empty: nobody knows
  std::string order;                     // which bytes, the highest first; empty: as usual for the format
  std::string name;
  bool no_value = false, no_worst = false;   // the normalized value (or the worst one) is part of the raw value
};
struct DriveInfo {
  bool known = false;                    // the model is in the database
  std::string family, warning;
  AttrDef attr[256];
};
struct UsbInfo {
  std::string type;                      // "sat", "sntjmicron", "sat/sntjmicron" ...; empty: unknown or not supported
  bool sure = false;                     // false: other devices with the same number need something else
};

// rpm: as in the identify data (1: SSD, 0: unknown)
std::shared_ptr<const DriveInfo> db_drive(const std::string & model, const std::string & firmware, unsigned rpm);
// bcd: device version, -1: unknown
UsbInfo db_usb(int vendor, int product, int bcd);
std::string db_version();                // of the one in use: "8.0/6366 2026-11-29"

// Update. result: "updated", "current", "no_connection", "no_curl" (Linux), "signature" (not what smartmontools has
// signed), "rejected" (not understood), "write" (could not be saved)
struct DbUpdate { std::string result, before, version, detail; };
DbUpdate db_update();

// For db_update() and the tests
bool db_parse(const std::string & text, std::vector<DbEntry> & r);       // false: at least one entry is broken
bool db_parse_attr(const std::string & def, int & id, AttrDef & a, char & only);   // only: 'H' hard disks, 'S' SSDs, 0 all
DbUpdate db_install(const std::string & db, const std::string & asc);
bool db_use(const std::string & signed_file);                            // signature and database in one; false: the built-in one stays
std::vector<DbEntry> db_builtin();
void db_pretend_older();                                                 // the built-in one with version 0

} // namespace nbl
