// SPDX-License-Identifier: GPL-3.0-or-later
// Health of drives: rating, drive database, signature, USB adapters. No real drive is asked, they are
// all played by this file.
#include "health.h"
#include "os.h"
#include "pgp.h"
#include <cstdarg>
#include <fstream>
#include <functional>
#include <regex>
#include <sstream>
using namespace nbl;

static int fails = 0;
#define CHECK(x) do { if (!(x)) { fails++; printf("FAIL line %d: %s\n", __LINE__, #x); } } while (0)

// ---------------------------------------------------------------------------
// The drives and the system

static std::vector<std::string> g_sent;                  // what was sent, in short
static std::function<bool(const uint8_t *, int, int, uint8_t *, unsigned)> g_scsi;
static std::function<bool(uint8_t, uint16_t, uint64_t, uint8_t *, AtaResult &)> g_ata;
static std::function<bool(uint8_t, uint8_t *)> g_nvme;
static std::string g_file, g_net_db, g_net_asc, g_net_error;
static bool g_write_ok = true;

namespace nbl {
std::string err_str(uint32_t e) { return std::to_string(e); }
bool scsi_cmd(const Drive &, const uint8_t * c, int n, int dir, uint8_t * p, unsigned size, unsigned, uint8_t & st, uint8_t *, uint32_t & err)
{
  g_sent.push_back(fmt("scsi %02x %02x %u", c[0], c[1], size));
  st = 0; err = 0;
  return g_scsi && g_scsi(c, n, dir, p, size);
}
bool realtek_nvme_in(const Drive & d, uint8_t opcode, uint8_t cdw10, uint8_t * p, unsigned size)
{ uint8_t c[16] = { 0xe4, 0, 0, opcode, cdw10 }, st, s[64]; uint32_t e; return scsi_cmd(d, c, 16, 1, p, size, 5, st, s, e); }
AtaResult ata_cmd(const Drive &, uint8_t cmd, uint16_t feature, uint16_t, uint64_t lba, bool, int, uint8_t * p, unsigned, unsigned, bool)
{
  g_sent.push_back(fmt("ata %02x %02x %llx", cmd, feature, (unsigned long long)lba));
  AtaResult r;
  r.sent = g_ata && g_ata(cmd, feature, lba, p, r);
  return r;
}
bool nvme_log(const Drive &, uint8_t page, uint8_t * p, unsigned size) { memset(p, 0, size); g_sent.push_back(fmt("nvme %02x", page)); return g_nvme && g_nvme(page, p); }
bool os_read_data(const char *, size_t, std::string & t) { t = g_file; return !t.empty(); }
bool os_write_data(const char *, const std::string & t, std::string & why) { if (!g_write_ok) { why = "full"; return false; } g_file = t; return true; }
std::string os_download(const std::string &, const std::string & path, size_t, std::string & t, std::string & why)
{
  if (!g_net_error.empty()) { why = "test"; return g_net_error; }
  t = path.size() > 4 && !path.compare(path.size() - 4, 4, ".asc") ? g_net_asc : g_net_db;
  return "";
}
}

static bool has(const Health & h, const char * code, Health::Level l)
{
  for (const auto & f : h.findings) if (f.text.code == code && f.level == l) return true;
  return false;
}
static bool has(const std::vector<Msg> & v, const char * code) { for (const auto & m : v) if (m.code == code) return true; return false; }
static std::string load(const std::string & f) { std::ifstream i(f, std::ios::binary); std::stringstream s; s << i.rdbuf(); return s.str(); }

struct Attr { int id, value, worst, limit; uint64_t raw; };
static void seal(uint8_t * p) { uint8_t s = 0; for (int i = 0; i < 511; i++) s = (uint8_t)(s + p[i]); p[511] = (uint8_t)-s; }
static AtaHealthData ata(const std::vector<Attr> & v, int status = 1)
{
  AtaHealthData x;
  x.values = x.limits = true;
  x.status = status;
  int i = 0;
  for (const auto & a : v) {
    uint8_t * p = x.data + 2 + 12 * i, * q = x.thresholds + 2 + 12 * i;
    p[0] = q[0] = (uint8_t)a.id; p[3] = (uint8_t)a.value; p[4] = (uint8_t)a.worst; q[1] = (uint8_t)a.limit;
    for (int b = 0; b < 6; b++) p[5 + b] = (uint8_t)(a.raw >> (8 * b));
    i++;
  }
  seal(x.data); seal(x.thresholds);
  return x;
}
static std::vector<uint8_t> page(int n, const std::vector<std::pair<int, std::vector<int>>> & v, int flags = 0xc0)
{
  std::vector<uint8_t> p(512);
  p[0] = 1; p[2] = (uint8_t)n;
  for (const auto & x : v) { for (size_t i = 0; i < x.second.size(); i++) p[(size_t)x.first + i] = (uint8_t)x.second[i]; p[(size_t)x.first + 7] = (uint8_t)flags; }
  return p;
}
static std::vector<uint8_t> nvme(int warning, int celsius, int spare, int limit, int used, int media = 0)
{
  std::vector<uint8_t> g(512);
  g[0] = (uint8_t)warning; g[1] = (uint8_t)(celsius + 273); g[2] = (uint8_t)((celsius + 273) >> 8); g[3] = (uint8_t)spare; g[4] = (uint8_t)limit; g[5] = (uint8_t)used;
  put32(&g[48], 2000000); put32(&g[128], 1234); put32(&g[160], (uint32_t)media);
  return g;
}

static void test_nvme()
{
  auto h = rate_nvme(nvme(0, 40, 100, 10, 3).data(), 273 + 80, false);
  CHECK(h.level == Health::Good && h.findings.empty() && h.temperature == 40 && h.wear == 3 && h.spare == 100 && h.hours == 1234 && h.written == 2000000ll * 512000);
  CHECK(rate_nvme(nvme(0, 40, 100, 10, 93).data(), 0, false).level == Health::Caution);
  h = rate_nvme(nvme(0, 40, 100, 10, 130).data(), 0, false);
  CHECK(h.level == Health::Caution && has(h, "h_worn_out", Health::Caution));
  CHECK(has(rate_nvme(nvme(0, 40, 5, 10, 3).data(), 0, false), "h_spare", Health::Bad));
  CHECK(has(rate_nvme(nvme(0, 40, 100, 10, 3, 7).data(), 0, false), "h_media", Health::Caution));
  CHECK(rate_nvme(nvme(4, 40, 100, 10, 3).data(), 0, false).level == Health::Bad);
  h = rate_nvme(nvme(2, 90, 100, 10, 3).data(), 273 + 80, false);
  CHECK(h.level == Health::Caution && h.findings.size() == 1);            // hot is no reason to throw it away, and it is said once
  CHECK(has(rate_nvme(nvme(0, 85, 100, 10, 3).data(), 273 + 80, false), "h_hot", Health::Caution));
  CHECK(rate_nvme(nvme(0, 40, 100, 10, 3).data(), 0, true).level == Health::Bad);
  CHECK(rate_nvme(nvme(0x40, 40, 100, 10, 3).data(), 0, false).level == Health::Bad);
  CHECK(rate_nvme(std::vector<uint8_t>(512).data(), 0, false).level == Health::Unknown);
  CHECK(rate_nvme(std::vector<uint8_t>(512, 0xff).data(), 0, false).level == Health::Unknown);
}

static void test_ata()
{
  const auto ssd = db_drive("KINGSTON SUV400S37240G", "0C3FD6SD", 1), hdd = db_drive("WDC WD40EFRX-68N32N0", "82.00A82", 5400), none = db_drive("NO SUCH DRIVE", "1", 1);
  CHECK(ssd->known && hdd->known && !none->known && hdd->family.find("Red") != std::string::npos);
  auto h = rate_ata(ata({ { 5, 200, 200, 140, 0 }, { 9, 60, 60, 0, 29500 }, { 194, 115, 100, 0, 35 }, { 197, 200, 200, 0, 0 }, { 198, 200, 200, 0, 0 }, { 199, 200, 200, 0, 0 } }), *hdd, 5400, 512);
  CHECK(h.level == Health::Good && h.findings.empty() && h.hours == 29500 && h.temperature == 35 && h.reallocated == 0 && h.pending == 0 && h.uncorrectable == 0 && h.spare < 0 && h.wear < 0);
  h = rate_ata(ata({ { 5, 199, 199, 140, 12 }, { 197, 200, 200, 0, 8 }, { 199, 200, 200, 0, 3 } }), *hdd, 5400, 512);
  CHECK(h.level == Health::Caution && has(h, "h_reallocated", Health::Caution) && has(h, "h_pending", Health::Caution) && has(h, "h_crc", Health::Good) && h.findings.back().text.code == "h_crc");
  CHECK(rate_ata(ata({ { 199, 200, 200, 0, 3 } }), *hdd, 5400, 512).level == Health::Good);
  h = rate_ata(ata({ { 5, 140, 140, 140, 2000 } }), *hdd, 5400, 512);
  CHECK(h.level == Health::Bad && h.findings[0].text.code == "h_attr_now");
  CHECK(has(rate_ata(ata({ { 3, 150, 20, 21, 0 } }), *hdd, 5400, 512), "h_attr_past", Health::Caution));
  CHECK(rate_ata(ata({ { 3, 1, 1, 0, 0 } }), *hdd, 5400, 512).level == Health::Good);         // limit 0: always fine
  CHECK(rate_ata(ata({}, 0), *hdd, 5400, 512).level == Health::Bad);
  // No answer to the main question: not "good", but what is bad stays bad
  h = rate_ata(ata({ { 5, 200, 200, 140, 0 } }, -1), *hdd, 5400, 512);
  CHECK(h.level == Health::Unknown && h.reallocated == 0 && has(h, "h_no_status", Health::Unknown));
  CHECK(rate_ata(ata({ { 197, 200, 200, 0, 1 } }, -1), *hdd, 5400, 512).level == Health::Caution);
  CHECK(has(rate_ata(ata({ { 194, 90, 80, 0, 56 } }), *hdd, 5400, 512), "h_hot", Health::Caution));
  CHECK(rate_ata(ata({ { 194, 90, 80, 0, 56 } }), *ssd, 1, 512).level == Health::Good);        // 55 degrees is a limit of hard disks
  h = rate_ata(ata({ { 194, 65, 45, 0, 0x003700120023ull } }), *hdd, 5400, 512);              // 35 (Min/Max 18/55)
  CHECK(h.temperature == 35);
  auto x = ata({}); x.data[363] = 0x70; seal(x.data);
  CHECK(has(rate_ata(x, *hdd, 5400, 512), "h_selftest", Health::Bad));
  x.data[363] = 0x10; seal(x.data);                                                             // stopped by somebody
  CHECK(rate_ata(x, *hdd, 5400, 512).level == Health::Good);
  // Wear: from the name in the database, unless the drive has the real thing
  h = rate_ata(ata({ { 177, 8, 8, 0, 900 } }), *db_drive("Samsung SSD 860 EVO 500GB", "RVT01B6Q", 1), 1, 512);
  CHECK(h.wear == 92 && h.level == Health::Caution);
  // Seen on a real SSD that nobody knows: 100 for everything after 22000 hours. That is not "0 % used up"
  h = rate_ata(ata({ { 5, 100, 100, 10, 0 }, { 9, 100, 100, 10, 22163 }, { 177, 100, 100, 10, 0 }, { 194, 100, 100, 10, 42 }, { 241, 100, 100, 10, 17204 } }), *none, 1, 512);
  CHECK(h.level == Health::Good && h.wear == -1 && h.spare == -1 && h.written == -1 && h.hours == 22163 && h.temperature == 42 && has(h, "h_unlisted", Health::Good));
  h = rate_ata(ata({ { 5, 99, 99, 10, 8 }, { 231, 90, 90, 0, 10 } }), *ssd, 1, 512);
  CHECK(h.wear == 10 && h.spare == 99 && health_facts(h).size() == 3 && health_facts(h, false).size() == 2);      // nothing twice
  x = ata({ { 177, 8, 8, 0, 900 }, { 9, 90, 90, 0, 5 } });
  x.pages = { page(7, { { 8, { 12 } } }), page(1, { { 0x10, { 0x10, 0x27 } }, { 0x18, { 0, 0, 0, 1 } } }), page(5, { { 0x08, { 41 } }, { 0x58, { 70 } } }) };
  h = rate_ata(x, *db_drive("Samsung SSD 860 EVO 500GB", "RVT01B6Q", 1), 1, 512);
  CHECK(h.wear == 12 && h.hours == 10000 && h.written == (1ll << 24) * 512 && h.temperature == 41 && h.level == Health::Good);
  x.pages = { page(7, { { 8, { 12 } } }, 0x80), page(5, { { 0x08, { 0x80 } } }) };                // supported, but not valid
  CHECK(rate_ata(x, *none, 1, 512).temperature == -1);
  CHECK(rate_ata(ata({ { 241, 100, 100, 0, 1000 } }), *none, 1, 512).written == -1);           // not in the database: no guessing
  CHECK(rate_ata(ata({ { 241, 100, 100, 0, 1000 } }), *db_drive("Samsung SSD 860 EVO 500GB", "RVT01B6Q", 1), 1, 512).written == 512000);
}

static void test_changes()
{
  Health b, a;
  b.level = Health::Caution; a.level = Health::Caution;
  b.reallocated = 0; a.reallocated = 5; b.pending = 8; a.pending = 0; b.uncorrectable = a.uncorrectable = 1;
  auto m = health_changes(b, a, true);
  CHECK(has(m, "hc_reallocated_more") && has(m, "hc_pending_less") && has(m, "hc_uncorrectable") && !has(m, "hc_worse"));
  m = health_changes(b, a, false);
  CHECK(!has(m, "hc_uncorrectable") && m.size() == 2);
  CHECK(health_changes(a, a, false).empty() && has(health_changes(a, a, true), "hc_pending"));
  b.level = Health::Good; a.findings.push_back({ Health::Caution, Msg("h_reallocated", "") });
  CHECK(has(health_changes(b, a, false), "hc_worse"));
  Health cold, warm;
  cold.level = Health::Good; warm.level = Health::Caution; warm.findings.push_back({ Health::Caution, Msg("h_hot", "") });
  CHECK(health_changes(cold, warm, false).empty());
  CHECK(health_changes(Health(), a, true).empty());                                              // nothing to compare with
}

static void test_asking()
{
  Drive d;
  d.num = 1; d.bustype = BUS_SATA; d.ata.ok = d.ata.smart = d.ata.smart_on = true; d.ata.model = "WDC WD40EFRX-68N32N0"; d.ata.rpm = 5400;
  AtaHealthData x = ata({ { 5, 200, 200, 140, 0 }, { 197, 200, 200, 0, 2 } });
  int mid = 0x4f, high = 0xc2;
  bool regs = true;
  g_ata = [&](uint8_t cmd, uint16_t f, uint64_t, uint8_t * p, AtaResult & r) {
    r.status = 0x50;
    if (cmd != 0xb0) return false;
    if (f == 0xd0) memcpy(p, x.data, 512);
    else if (f == 0xd1) memcpy(p, x.thresholds, 512);
    else if (f == 0xda) { r.regs = regs; r.cur[3] = (uint8_t)mid; r.cur[4] = (uint8_t)high; }
    else r.status = 0x51;
    return true;
  };
  g_sent.clear();
  CHECK(read_health(d).level == Health::Caution);
  for (const auto & s : g_sent) CHECK(s.rfind("ata b0 d0 ", 0) == 0 || s.rfind("ata b0 d1 ", 0) == 0 || s.rfind("ata b0 da ", 0) == 0 || s.rfind("ata b0 d5 ", 0) == 0);      // reading only
  mid = 0xf4; high = 0x2c;
  CHECK(read_health(d).level == Health::Bad);
  x = ata({ { 5, 200, 200, 140, 0 } });
  mid = 0; high = 0;
  CHECK(read_health(d).level == Health::Unknown);
  mid = 0x4f; high = 0xc2; regs = false;
  CHECK(read_health(d).level == Health::Unknown);
  regs = true;
  CHECK(read_health(d).level == Health::Good);
  x.data[100] ^= 1;                                                                              // checksum
  CHECK(has(read_health(d), "h_unreadable", Health::Unknown));
  mid = 0xf4; high = 0x2c;
  CHECK(read_health(d).level == Health::Bad);                                                    // it says so itself, that is enough
  mid = 0x4f; high = 0xc2;
  d.ata.smart_on = false;
  g_sent.clear();
  CHECK(has(read_health(d), "h_none", Health::Unknown) && g_sent.empty());

  Drive n;
  n.num = 2; n.bustype = BUS_NVME; n.nvme.ok = true; n.nvme.warn_temp = 350;
  g_nvme = [](uint8_t pg, uint8_t * p) { if (pg != 2) return false; auto g = nvme(0, 40, 100, 10, 3); memcpy(p, g.data(), 512); return true; };
  CHECK(read_health(n).level == Health::Good);
  g_nvme = nullptr;
  CHECK(read_health(n).level == Health::Unknown);
  Drive v; v.bustype = BUS_VIRTUAL;
  CHECK(read_health(v).level == Health::Unknown);
}

// A chip in a USB adapter. what: 'j' JMicron, 'a' ASMedia, 'r' Realtek, 0: does not know any of this
static void chip(char what, bool with_nvme)
{
  static uint8_t cmd[512];
  g_scsi = [=](const uint8_t * c, int, int dir, uint8_t * p, unsigned size) {
    if (!with_nvme) return false;
    int op = 0;
    if (what == 'j') {
      if (c[0] != 0xa1 || size != (unsigned)(c[3] << 16 | c[4] << 8 | c[5])) return false;
      const int s = c[1] & 0x7f;
      if (s == 0) { if (dir != 2 || le32(p) != 0x454d564e) return false; memcpy(cmd, p, 512); return true; }
      if (dir != 1) return false;
      memset(p, 0, size);
      if (s == 0xf) { put32(p, 0x454d564e); return true; }
      op = (int)le32(cmd + 8);
      if (op == 2 && (size != 512 || le32(cmd + 48) != 0x7f0002 || le32(cmd + 12) != 0xffffffff)) return false;
    } else {
      if (dir != 1 || c[0] != (what == 'a' ? 0xe6 : 0xe4)) return false;
      memset(p, 0, size);
      op = what == 'a' ? c[1] : c[3];
      if (what == 'a' && op == 2 && (c[3] != 2 || c[7] != 0x7f || c[6])) return false;
    }
    if (op == 6 && size == 4096) { memcpy(p + 4, "SN1", 3); memcpy(p + 24, "DEMO NVME", 9); p[266] = 0x61; p[267] = 1; return true; }
    if (op == 2) { auto g = nvme(0, 81, 100, 10, 3); memcpy(p, g.data(), 512); return true; }
    return false;
  };
}
static bool vendor_command() { for (const auto & s : g_sent) if (s.rfind("scsi a1", 0) == 0 || s.rfind("scsi e", 0) == 0) return true; return false; }

static void test_usb()
{
  CHECK(db_usb(0x152d, 0x0583, 0x0213).type == "sntjmicron" && db_usb(0x152d, 0x0583, 0x0213).sure && !db_usb(0x152d, 0x0583, 0x0214).sure && !db_usb(0x152d, 0xa583, 0x9999).sure);
  CHECK(db_usb(0x174c, 0x2362, 0x0100).type == "sntasmedia");
  CHECK(db_usb(0x0bda, 0x9210, 0x2000).type == "sntrealtek");
  CHECK(db_usb(0x04e8, 0x61fd, 0x0005).type.empty() && db_usb(0x04e8, 0x61fd, 0x0100).type == "sntasmedia");      // the same number for a card reader
  CHECK(!db_usb(0x04e8, 0x61fd, -1).sure);
  CHECK(!db_usb(0x0bda, 0x9211, 0x2001).sure);                                                    // for NVMe or SATA, the database cannot tell
  CHECK(db_usb(0x4321, 0x5678, 1).type.empty());
  Drive d;
  d.bustype = BUS_USB;
  int n = 100;
  auto usb = [&](int v, int p, int r, const char * serial) { d.num = n++; d.usb_vendor = v; d.usb_product = p; d.usb_version = r; d.winserial = serial; g_sent.clear(); };
  usb(0x152d, 0x0583, 0x0213, "A"); chip('j', true);
  Health h = read_health(d);
  CHECK(h.level == Health::Caution && h.temperature == 81 && has(h, "h_hot", Health::Caution));  // limit from Identify: 353 K
  usb(0x174c, 0x2362, 0x0100, "B"); chip('a', true);
  CHECK(read_health(d).temperature == 81);
  usb(0x0bda, 0x9210, 0x2000, "C"); chip('r', true); d.bridge_model = "X";
  CHECK(read_health(d).temperature == 81);
  d.bridge_model.clear();
  // Nobody we know, a card reader, or not sure: not a single command of a manufacturer
  chip('j', true);
  usb(0x4321, 0x5678, 1, "D"); CHECK(has(read_health(d), "h_usb", Health::Unknown) && g_sent.empty());
  usb(0x04e8, 0x61fd, 5, "E"); CHECK(read_health(d).level == Health::Unknown && g_sent.empty());
  usb(0x04e8, 0x61fd, -1, "F"); CHECK(read_health(d).level == Health::Unknown && g_sent.empty());
  usb(-1, -1, -1, "G"); CHECK(read_health(d).level == Health::Unknown && g_sent.empty());
  // Does not answer: asked once, and then never again
  usb(0x152d, 0x0583, 0x0213, "H"); chip('j', false);
  CHECK(has(read_health(d), "h_unreadable", Health::Unknown) && g_sent.size() == 1);
  g_sent.clear(); chip('j', true);
  CHECK(read_health(d).level == Health::Unknown && g_sent.empty());
  // For both kinds of drives, in both orders
  d.ata.ok = d.ata.smart = d.ata.smart_on = true; d.ata.model = "WDC WD40EFRX-68N32N0"; d.ata.rpm = 5400; d.ata_sat = true;
  const AtaHealthData x = ata({ { 5, 200, 200, 140, 0 } });
  g_ata = [&](uint8_t cmd, uint16_t f, uint64_t, uint8_t * p, AtaResult & r) {
    r.status = 0x50; r.regs = true; r.cur[3] = 0x4f; r.cur[4] = 0xc2;
    if (p) memcpy(p, f == 0xd0 ? x.data : x.thresholds, 512);
    return cmd == 0xb0 && f != 0xd5;
  };
  int first = 0, second = 0;
  for (const auto & e : db_builtin()) {
    if (e.presets != "-d sat/sntjmicron" && e.presets != "-d sntjmicron/sat") continue;
    unsigned v = 0, p = 0;
    std::string m = e.model;
    if (m.find("[ab]") != std::string::npos) m.replace(m.find("[ab]"), 4, "a");
    if (sscanf(m.c_str(), "0x%4x:0x%4x", &v, &p) != 2) continue;
    const bool sat_first = e.presets == "-d sat/sntjmicron";
    unsigned r = 1;
    sscanf(e.firmware.c_str(), "0x%4x", &r);
    usb((int)v, (int)p, (int)r, "I"); chip('j', false);
    CHECK(read_health(d).level == Health::Good && vendor_command() == !sat_first);
    g_sent.clear();
    CHECK(read_health(d).level == Health::Good && !vendor_command());                             // the second time without the detour
    (sat_first ? first : second)++;
  }
  CHECK(first + second > 0);
  // No such entry in the database any more? The same detour: a chip for NVMe drives that has a SATA drive behind it
  usb(0x174c, 0x2362, 0x0100, "J"); chip('a', false);
  CHECK(read_health(d).level == Health::Good && vendor_command());
  g_sent.clear();
  CHECK(read_health(d).level == Health::Good && !vendor_command());
}

static void test_database(const std::string & dir)
{
  const std::string text = load(dir + "/../../src/third_party/drivedb.h"), asc = load(dir + "/drivedb.h.asc");
  std::vector<DbEntry> v, b = db_builtin();
  CHECK(db_parse(text, v) && v.size() == b.size() && v.size() > 800);
  for (size_t i = 0; i < v.size() && i < b.size(); i++)
    CHECK(v[i].family == b[i].family && v[i].model == b[i].model && v[i].firmware == b[i].firmware && v[i].warning == b[i].warning && v[i].presets == b[i].presets);
  // Everything that is in there has to be understood
  int bad = 0;
  for (const auto & e : v) {
    if (e.family.rfind("VERSION", 0) == 0 || e.family == "DEFAULT") { if (e.family == "DEFAULT") CHECK(e.presets.size() > 1000); }
    else for (const std::string & r : { e.model, e.firmware }) try { if (!r.empty()) std::regex x(r, std::regex::extended); } catch (...) { bad++; printf("pattern: %s\n", r.c_str()); }
    std::istringstream s(e.presets);
    for (std::string o, a; s >> o >> a;) { int id; AttrDef d; char only; if (o == "-v" && !db_parse_attr(a, id, d, only)) { bad++; printf("preset: %s\n", a.c_str()); } }
  }
  CHECK(!bad);
  int id; AttrDef a; char only;
  CHECK(db_parse_attr("9,minutes", id, a, only) && id == 9 && a.format == "min2hour");
  CHECK(db_parse_attr("231,raw48:vwzzzz,X,SSD", id, a, only) && a.no_value && only == 'S');
  for (const char * x : { "", "9", "0,raw48", "256,raw48", "9,raw99", "9,raw48:q,X", "x,raw48", "9,raw48,A,B,C", "9,raw48,A,TAPE" }) CHECK(!db_parse_attr(x, id, a, only));
  for (const char * x : { "", "{", "{ \"a\", \"b\" }", "{ \"a\",\"b\",\"c\",\"d\",\"e }", "/* { \"a\",\"b\",\"c\",\"d\",\"e\" },", "rubbish" }) CHECK(!db_parse(x, v));
  CHECK(db_parse("{ \"a\" /*x*/ \"b\", // y\n\"c\\\"\",\"\",\"\",\"e\" }", v) && v.size() == 1 && v[0].family == "ab" && v[0].model == "c\"");
  for (size_t p = 0; p < text.size(); p += 997) db_parse(text.substr(0, p), v);                 // must not crash or hang

  // Signature
  CHECK(drivedb_signature_ok(text, asc));
  std::string crlf;
  for (char c : asc) { if (c == '\n') crlf += '\r'; crlf += c; }
  CHECK(drivedb_signature_ok(text, crlf));
  for (size_t p : { (size_t)0, text.size() / 2, text.size() - 1 }) { std::string x = text; x[p] ^= 1; CHECK(!drivedb_signature_ok(x, asc)); }
  CHECK(!drivedb_signature_ok(text + "\n", asc) && !drivedb_signature_ok("", asc) && !drivedb_signature_ok(text, ""));
  size_t survived = 0;
  const std::string little = text.substr(0, 1000);
  for (size_t p = asc.find("\n\n") + 2; p < asc.size(); p++) {
    std::string x = asc; x[p] = x[p] == 'A' ? 'B' : 'A';
    if (drivedb_signature_ok(text, x)) survived++;                                                // hints and checksum are not signed
    drivedb_signature_ok(little, asc.substr(0, p));
  }
  CHECK(survived < 60);

  // Update. The real server has the same version or a newer one; here it is the same, a changed one or none
  const std::string now = db_version();
  CHECK(now.rfind("8.0/", 0) == 0);
  g_net_db = text; g_net_asc = asc;
  CHECK(db_update().result == "current" && g_file.empty());
  std::string forged = text;
  forged.replace(forged.find("8.0/6"), 5, "8.0/9");
  g_net_db = forged;
  CHECK(db_update().result == "signature" && g_file.empty() && db_version() == now);
  g_net_db = text.substr(0, text.size() / 2);
  CHECK(db_update().result == "signature");
  // With an older database in the program, the real one is newer: installed and used, but only if the file is exactly right
  db_pretend_older();
  g_file = "old but good";
  g_net_db = text; g_net_asc = asc + "\nhello\n";
  CHECK(db_update().result == "signature" && g_file == "old but good");
  g_net_asc = asc; g_write_ok = false;
  CHECK(db_update().result == "write" && db_version() != now);
  g_write_ok = true;
  CHECK(db_update().result == "updated" && db_version() == now && g_file.size() > text.size());
  db_pretend_older();
  std::string damaged = g_file;
  damaged[damaged.size() / 2] ^= 1;
  CHECK(!db_use(damaged) && db_use(g_file) && db_version() == now);
  g_file.clear();
  g_net_error = "no_connection";
  CHECK(db_update().result == "no_connection");
  // The stored file is checked again when it is read: forged, damaged, or just not newer
  CHECK(!db_use(asc + forged) && !db_use(asc) && !db_use("") && !db_use(asc + text) && db_version() == now);
}

int main(int, char ** argv)
{
  const std::string me = argv[0];
  test_nvme();
  test_ata();
  test_changes();
  test_asking();
  test_usb();
  test_database(argv[1] ? argv[1] : "tests/unit");
  puts(fails ? "health_test: FAILED" : "health_test: all passed");
  return fails != 0;
}
