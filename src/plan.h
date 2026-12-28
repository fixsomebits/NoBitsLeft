// SPDX-License-Identifier: GPL-3.0-or-later
// NoBitsLeft - which erase methods fit a drive (the strategy department)
// Copyright (c) 2026 Markus Debus
#pragma once
#include "hw.h"

namespace nbl {

enum class Method {
  ReinitCrypto,        // IOCTL_STORAGE_REINITIALIZE_MEDIA, crypto erase (NVMe Sanitize/Format via stornvme)
  ReinitBlock,         // same, block erase
  ReinitDefault,       // same, method chosen by Windows (Format NVM with crypto erase)
  ScsiSanitizeCrypto,  // SCSI SANITIZE, translated to NVMe Sanitize by stornvme
  ScsiSanitizeBlock,
  NvmeSanitizeCrypto,  // NVMe Sanitize directly (Linux, WinPE)
  NvmeSanitizeBlock,
  NvmeFormatCrypto,    // NVMe Format NVM directly (Linux, WinPE)
  NvmeFormatUser,
  AtaSanitizeCrypto,   // ATA SANITIZE (Linux, WinPE); does not care about "frozen"
  AtaSanitizeBlock,
  AtaSecureEraseEnh,   // ATA SECURITY ERASE UNIT enhanced (Linux, WinPE; not frozen)
  AtaSecureErase,
  SatSanitizeBlock,    // same ATA commands inside SCSI ATA PASS-THROUGH(16) - works in running Windows
  SatSecureEraseEnh,   //   (tested behind Intel RST), also for SATA drives in USB adapters
  SatSecureErase,
  SatSanitizeCrypto,
  Overwrite,           // write to the whole drive (zeros, or several passes): slow, boring, always there for you
  Count
};

const char * method_id(Method m);          // "reinit-crypto", ...
std::string method_text(Method m);         // readable, in the output language
bool parse_method(const std::string & s, Method & m);
bool crypto_scramble_unsafe(const Drive & d);  // models that report success for crypto scramble without erasing (and may stop answering)
bool method_available(Method m);           // on this operating system
bool method_is_crypto(Method m);           // leaves random-looking data instead of zeros
// false (with reason) if a method forced with --method must not be used on this drive
bool method_allowed(const Drive & d, Method m, std::string & why);

struct Plan {
  std::vector<Method> methods;             // in this order, the next one if a method is refused
  std::vector<Msg> notes;                  // why the drive's own erase function is (not) usable
  std::vector<Msg> alternatives;           // what the user can do instead
  bool frozen_matters = false;             // frozen by the BIOS, and unfreezing brings back a better method
  bool own_erase = false;                  // a drive erase function (not only overwrite) is in the plan
};

Plan make_plan(const Drive & d, bool winpe);
// Sure enough to believe it when it calls something empty? USB sticks like to pose as hard disks
bool surely_hard_disk(const Drive & d);
// Frozen by the BIOS, and ATA Secure Erase would be possible after unfreezing
bool freeze_blocks_secure_erase(const Drive & d);

// Short description of the drive's erase capabilities (for "info")
std::vector<std::string> capability_lines(const Drive & d);

} // namespace nbl
