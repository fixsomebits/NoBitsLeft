// SPDX-License-Identifier: GPL-3.0-or-later
// NoBitsLeft - plausibility check of ATA IDENTIFY DEVICE data
// Copyright (c) 2026 Markus Debus
#pragma once
#include <cstdint>

// Turing test for ATA drives: do these 512 bytes look like real IDENTIFY DEVICE data?
// Some USB bridges with an NVMe drive behind them happily answer ATA PASS-THROUGH with
// "no error" and 512 bytes of something else. Read as ATA data, that something once said
// "password set, locked". Garbage in must never decide which erase commands go out.
inline bool ata_identify_plausible(const uint16_t * w)
{
  if ((w[0] & 0x8000) && w[0] != 0x848a) return false;   // bit 15 = 0 for ATA devices (0x848A: CompactFlash)
  if ((w[255] & 0xff) == 0xa5) {                         // integrity word present: all 512 bytes must add up to 0
    uint8_t sum = 0;
    for (int i = 0; i < 256; i++) sum = (uint8_t)(sum + (w[i] & 0xff) + (w[i] >> 8));
    if (sum) return false;
  }
  // model (words 27-46): printable ASCII with at least one non-space character;
  // serial (words 10-19): printable ASCII, may be empty (some cheap SSDs and cards)
  auto text_ok = [&](int first, int count, bool need_text) {
    bool any = false;
    for (int i = first; i < first + count; i++)
      for (int sh = 8; sh >= 0; sh -= 8) {
        unsigned c = (w[i] >> sh) & 0xff;
        if (c == 0) continue;                            // padding with zeros is tolerated
        if (c < 0x20 || c > 0x7e) return false;
        if (c != ' ') any = true;
      }
    return any || !need_text;
  };
  return text_ok(27, 20, true) && text_ok(10, 10, false);
}
