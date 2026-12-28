// SPDX-License-Identifier: GPL-3.0-or-later
// Unit tests for ata_identify_plausible()
#include "ataid.h"
#include <cstdio>
#include <cstring>

static int fails = 0;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)

static void put(uint16_t * w, int first, int count, const char * s)
{
  char buf[80]; memset(buf, ' ', sizeof(buf));
  memcpy(buf, s, strlen(s));
  for (int i = 0; i < count; i++) w[first + i] = (uint16_t)((uint8_t)buf[2 * i] << 8 | (uint8_t)buf[2 * i + 1]);
}
static void good(uint16_t * w, bool checksum)
{
  memset(w, 0, 512);
  w[0] = 0x0040;
  put(w, 10, 10, "50026BXXXXXXXXXX");
  put(w, 27, 20, "KINGSTON SUV400S37120G");
  w[128] = 0x0021;
  if (checksum) {
    w[255] = 0x00a5;
    uint8_t sum = 0;
    for (int i = 0; i < 255; i++) sum = (uint8_t)(sum + (w[i] & 0xff) + (w[i] >> 8));
    sum = (uint8_t)(sum + 0xa5);
    w[255] = (uint16_t)(((uint8_t)(0 - sum)) << 8 | 0xa5);
  }
}

int main()
{
  uint16_t w[256];
  good(w, false); CHECK(ata_identify_plausible(w));
  good(w, true);  CHECK(ata_identify_plausible(w));
  good(w, true); w[128] ^= 4;  CHECK(!ata_identify_plausible(w));   // checksum broken
  good(w, false); w[0] = 0x8000; CHECK(!ata_identify_plausible(w));  // not an ATA device
  memset(w, 0, 512); CHECK(!ata_identify_plausible(w));              // all zero
  memset(w, 0xff, 512); CHECK(!ata_identify_plausible(w));           // all FF
  good(w, false); put(w, 27, 20, ""); CHECK(!ata_identify_plausible(w));  // empty model
  good(w, false); w[30] = 0x01c3; CHECK(!ata_identify_plausible(w));      // binary in model
  good(w, false); put(w, 10, 10, ""); CHECK(ata_identify_plausible(w));   // empty serial is allowed
  good(w, false); w[12] = 0x0102; CHECK(!ata_identify_plausible(w));      // binary in serial
  good(w, false); w[0] = 0x848a; CHECK(ata_identify_plausible(w));        // CompactFlash
  // NVMe identify controller data misread as ATA data: word 0 = PCI vendor id 0x144d (Samsung)
  memset(w, 0, 512); w[0] = 0x144d; w[1] = 0x144d;
  { const char * sn = "S4XXNX0R123456      "; for (int i = 0; i < 10; i++) w[2 + i] = (uint16_t)((uint8_t)sn[2*i+1] << 8 | (uint8_t)sn[2*i]); }
  CHECK(!ata_identify_plausible(w));
  printf(fails ? "ataid_test: %d FAILED\n" : "ataid_test: all passed\n", fails);
  return fails ? 1 : 0;
}
