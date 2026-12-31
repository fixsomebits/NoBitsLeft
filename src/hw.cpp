// SPDX-License-Identifier: GPL-3.0-or-later
// NoBitsLeft - drives and low-level commands, common part. If you like hex, welcome home
// Copyright (c) 2026 Markus Debus
#include "os.h"
#include "ataid.h"
#include <map>
#include <mutex>
#include <algorithm>

namespace nbl {

static std::string ascii(const uint8_t * p, size_t n)
{
  std::string s((const char *)p, n);
  for (auto & c : s) if ((unsigned char)c < ' ' || (unsigned char)c > 126) c = ' ';
  return trim(s);
}

static std::string ata_string(const uint16_t * w, int first, int count)
{
  std::string s;
  for (int i = 0; i < count; i++) { s += (char)(w[first + i] >> 8); s += (char)(w[first + i] & 0xff); }
  return ascii((const uint8_t *)s.data(), s.size());
}

std::string Drive::name() const
{
  if (!bridge_model.empty()) return bridge_model;
  if (nvme.ok && !nvme.model.empty()) return nvme.model;
  if (ata.ok && !ata.model.empty()) return ata.model;
  return model;
}

std::string Drive::label() const { return dev.empty() ? fmt("%s %d", L("Disk", "Datenträger"), num) : dev; }
std::string Drive::short_id() const { return dev.empty() ? std::to_string(num) : dev.substr(dev.rfind('/') + 1); }

bool Drive::holds_windows() const
{
  for (const auto & v : volumes) if (v.windows || v.boot) return true;
  return system_medium;
}

bool same_drive(const Drive & a, const Drive & b)
{
  return a.num == b.num && a.size == b.size && norm(a.winserial) == norm(b.winserial) &&
         norm(a.devserial) == norm(b.devserial) && a.name() == b.name() && a.bustype == b.bustype;
}

bool same_drive_confirmed(const Drive & a, const Drive & b)
{
  // The partition table as well: cheap USB adapters all have the same serial number (fingerprint() does the same)
  return same_drive(a, b) && a.layout_id == b.layout_id;
}

Msg shared_volume(const std::vector<Drive> & drives)
{
  for (size_t i = 0; i < drives.size(); i++)
    for (size_t j = i + 1; j < drives.size(); j++)
      for (const auto & a : drives[i].volumes)
        for (const auto & b : drives[j].volumes)
          if (a.id == b.id)
            return Msg("shared_volume", fmt("%s %s / %s - %s", L("A volume spans two of the drives:", "Ein Volume erstreckt sich über zwei der Laufwerke:"), drives[i].short_id().c_str(),
                                            drives[j].short_id().c_str(), L("erase them one at a time", "bitte einzeln löschen")), { drives[i].label(), drives[j].label() });
  return Msg();
}

// ---------------------------------------------------------------------------
// Identify data

void parse_ata_identify(const uint16_t * w, AtaInfo & a)
{
  a.ok = true;
  a.serial = ata_string(w, 10, 10);
  a.firmware = ata_string(w, 23, 4);
  a.model = ata_string(w, 27, 20);
  uint16_t s = w[128];
  a.sec_supported = s & 1;
  a.sec_enabled = (s >> 1) & 1;
  a.sec_locked = (s >> 2) & 1;
  a.sec_frozen = (s >> 3) & 1;
  a.sec_count_expired = (s >> 4) & 1;
  a.sec_enhanced = (s >> 5) & 1;
  // 0 = not given; 255 (or 32767 in the extended format) = more than the maximum: treated as unknown
  auto mins = [](uint16_t t) -> unsigned {
    if (t & 0x8000) return (t & 0x7fff) == 0x7fff ? 0 : (t & 0x7fff) * 2u;
    return (t & 0xff) == 0xff ? 0 : (t & 0xff) * 2u;
  };
  a.erase_min = mins(w[89]);
  a.erase_enh_min = mins(w[90]);
  a.san_feature = (w[59] >> 12) & 1;
  a.san_crypto = a.san_feature && ((w[59] >> 13) & 1);
  a.san_overwrite = a.san_feature && ((w[59] >> 14) & 1);
  a.san_block = a.san_feature && ((w[59] >> 15) & 1);
  a.rpm = w[217];
  a.trim = w[169] & 1;
  a.smart = (w[83] & 0xc000) == 0x4000 && (w[82] & 1);
  a.smart_on = a.smart && (w[85] & 1);
  a.logs = (w[84] & 0xc000) == 0x4000 && (w[84] & 0x20);
  a.sector = 512;
  if ((w[106] & 0xd000) == 0x5000) { const uint32_t n = w[117] | (uint32_t)w[118] << 16; if (n >= 256 && n <= 4096) a.sector = n * 2; }
}

// Reads the identify data from the drive itself (d.bustype, d.rst, d.size must be set)
bool identify_drive(Drive & d)
{
  // Identify data from the drive itself
  uint8_t id[4096];
  if ((d.bustype == BUS_NVME || d.rst) && nvme_identify(d, 1, 0, id) && id[4] > ' ') {
    d.nvme.ok = true;
    d.nvme.serial = ascii(id + 4, 20);
    d.nvme.model = ascii(id + 24, 40);
    d.nvme.firmware = ascii(id + 64, 8);
    d.nvme.oacs = le16(id + 256);
    d.nvme.sanicap = le32(id + 328);
    d.nvme.fna = id[524];
    d.nvme.warn_temp = le16(id + 266);
    d.nvme.nn = le32(id + 516);
    memcpy(&d.nvme.tnvmcap, id + 280, 8);   // low 8 bytes of the 16-byte fields are enough
    memcpy(&d.nvme.unvmcap, id + 296, 8);
    // Several possible namespaces (NN > 1) - Sanitize nukes the whole drive from orbit. It is only
    // used if the capacity allocated to namespaces is (nearly) the size of this disk, so no
    // other namespace (visible or not) can hold data. Less than this disk's size is not
    // accepted either: thin provisioning or wrong firmware data, nothing can be concluded.
    // list_drives() also rejects drives that show up as several disks.
    if (d.nvme.nn <= 1) d.nvme.single_ns = true;
    else if (d.nvme.tnvmcap && d.nvme.tnvmcap >= d.nvme.unvmcap) {
      uint64_t alloc = d.nvme.tnvmcap - d.nvme.unvmcap;
      uint64_t tol = std::max<uint64_t>(alloc / 1000, 64ull << 20);
      d.nvme.single_ns = alloc <= d.size + tol && alloc + tol >= d.size;
    }
    if (!ON_WINDOWS && d.nvme.nn > 1) {
      // Linux can ask the drive for its namespaces: active ones (CNS 02h) and, with namespace
      // management, also allocated but not attached ones (CNS 10h)
      d.nvme.nsid = os_nvme_nsid(d);
      auto only_this = [&](uint32_t cns) {
        std::vector<uint8_t> l(4096);
        return nvme_identify(d, cns, 0, l.data()) && le32(l.data()) == d.nvme.nsid && le32(l.data() + 4) == 0;
      };
      d.nvme.single_ns = d.nvme.nsid && only_this(0x02) && (!(d.nvme.oacs & 8) || only_this(0x10));
    }
    d.devserial = d.nvme.serial;
  }
  if (!d.nvme.ok && (d.bustype == BUS_SATA || d.bustype == BUS_ATA || d.rst)) {
    uint16_t w[256];
    if (ata_identify(d, w) && ata_identify_plausible(w)) {
      parse_ata_identify(w, d.ata);
      d.devserial = d.ata.serial;
    }
  }
  // NVMe drive in a Realtek USB bridge: identify through the vendor command. Ask this before
  // SAT, because these bridges also answer ATA PASS-THROUGH - with confidence and nonsense
  // (seen: "password set, locked" from a drive that never had an ATA password in its life).
  if (d.bustype == BUS_USB && (d.vendor.find("Realtek") != std::string::npos || d.product.find("RTL92") != std::string::npos)) {
    if (realtek_nvme_in(d, 0x06, 0x01, id, 4096) && id[4] > ' ') {
      d.devserial = ascii(id + 4, 20);
      d.bridge_model = ascii(id + 24, 40);
    }
  }
  // SATA drive in a USB adapter (or other SCSI-attached SATA): identify data through SAT
  if (!d.nvme.ok && !d.ata.ok && d.bridge_model.empty() &&
      (d.bustype == BUS_USB || d.bustype == BUS_SCSI || d.bustype == BUS_SAS)) {
    uint16_t w[256];
    if (ata_identify(d, w, true) && ata_identify_plausible(w)) {
      parse_ata_identify(w, d.ata);
      d.ata_sat = true;
      if (d.devserial.empty()) d.devserial = d.ata.serial;
    }
  }
  return true;
}

static std::mutex g_working_mx;
static std::map<int, Drive> g_working;
void set_working(const Drive & d, bool on)
{
  std::lock_guard<std::mutex> g(g_working_mx);
  if (on) g_working[d.num] = d;
  else g_working.erase(d.num);
}
void none_working() { std::lock_guard<std::mutex> g(g_working_mx); g_working.clear(); }
bool is_working(int num, Drive * known)
{
  std::lock_guard<std::mutex> g(g_working_mx);
  auto x = g_working.find(num);
  if (x == g_working.end()) return false;
  if (known) *known = x->second;
  return true;
}

static std::map<int, Drive> g_asked;
void set_asked(const Drive & d, bool on)
{
  std::lock_guard<std::mutex> g(g_working_mx);
  if (on) g_asked[d.num] = d;
  else g_asked.erase(d.num);
}
bool leave_alone(int num, Drive * known)
{
  if (is_working(num, known)) return true;
  std::lock_guard<std::mutex> g(g_working_mx);
  auto x = g_asked.find(num);
  if (x == g_asked.end()) return false;
  if (known) *known = x->second;
  return true;
}

std::vector<Drive> list_drives()
{
  std::vector<Drive> r = os_list_drives();
  // Several disks with the same NVMe serial number are namespaces of one drive
  for (auto & a : r)
    for (const auto & b : r)
      if (a.num != b.num && a.nvme.ok && b.nvme.ok && !norm(a.nvme.serial).empty() && norm(a.nvme.serial) == norm(b.nvme.serial))
        a.nvme.single_ns = false;
  return r;
}

bool reread_drive(const Drive & old, Drive & now)
{
  Drive d;
  if (!os_read_drive(old.num, d)) return false;
  // One drive alone cannot see its twins, so what the list has found out about them still counts
  d.nvme.single_ns = d.nvme.single_ns && old.nvme.single_ns;
  now = d;
  return true;
}

bool find_drive(const std::string & spec, Drive & d, std::string & why, bool * no_media)
{
  if (no_media) *no_media = false;
  std::string s = spec;
  for (const char * pre : { "\\\\.\\PhysicalDrive", "PhysicalDrive", "disk", "Disk" })
    if (s.rfind(pre, 0) == 0) { s = s.substr(strlen(pre)); break; }
  auto drives = list_drives();
  if (!ON_WINDOWS) {
    std::string name = os_device_name(spec);
    for (auto & x : drives) if (!name.empty() && x.short_id() == name) { d = x; return true; }
    for (const auto & m : disks_without_media())
      if (m == name) {
        why = fmt(L("%s: no medium (e.g. empty card reader slot)", "%s: kein Medium (z. B. leeres Kartenleser-Fach)"), spec.c_str());
        if (no_media) *no_media = true;
        return false;
      }
    for (auto & x : drives)
      for (auto & v : x.volumes)
        if (!name.empty() && v.id == "/dev/" + name) {
          why = fmt(L("%s is a partition - NoBitsLeft only works on whole drives (%s)", "%s ist eine Partition - NoBitsLeft arbeitet nur mit ganzen Laufwerken (%s)"), spec.c_str(), x.dev.c_str());
          return false;
        }
  }
  bool digits = !s.empty() && std::all_of(s.begin(), s.end(), [](char c) { return isdigit((unsigned char)c); });
  const bool prefixed = s.size() != spec.size();
  if (ON_WINDOWS && digits) {
    unsigned long n = s.size() <= 4 ? strtoul(s.c_str(), nullptr, 10) : 99999;
    if (!prefixed) {
      // a serial number made only of digits: select by serial, unless a disk with that
      // number exists as well (then ambiguous)
      std::vector<Drive> sh;
      for (auto & x : drives)
        if (norm(x.devserial) == norm(spec) || norm(x.winserial) == norm(spec)) sh.push_back(x);
      bool num_exists = std::any_of(drives.begin(), drives.end(), [&](const Drive & x) { return x.num == (int)n; });
      if (!sh.empty() && num_exists) {
        why = fmt(L("\"%s\" is both a disk number and a serial number - use \"disk%s\" for the disk number",
                    "\"%s\" ist Datenträgernummer und Seriennummer zugleich - für die Datenträgernummer \"disk%s\" angeben"),
                  spec.c_str(), s.c_str());
        return false;
      }
      if (sh.size() == 1) { d = sh[0]; return true; }
      if (sh.size() > 1) {
        why = fmt(L("%zu drives with serial number \"%s\"", "%zu Laufwerke mit Seriennummer \"%s\""), sh.size(), spec.c_str());
        return false;
      }
    }
    for (auto & x : drives) if (x.num == (int)n) { d = x; return true; }
    for (const auto & m : disks_without_media())
      if (m == std::to_string(n)) {
        why = fmt(L("Disk %lu: no medium (e.g. empty card reader slot)", "Datenträger %lu: kein Medium (z. B. leeres Kartenleser-Fach)"), n);
        if (no_media) *no_media = true;
        return false;
      }
    why = fmt(L("no drive %s", "kein Laufwerk %s"), s.c_str());
    return false;
  }
  std::vector<Drive> hits;
  for (auto & x : drives)
    if (!norm(spec).empty() && (norm(x.devserial) == norm(spec) || norm(x.winserial) == norm(spec))) hits.push_back(x);
  if (hits.size() == 1) { d = hits[0]; return true; }
  why = hits.empty() ? fmt(L("no drive with serial number \"%s\"", "kein Laufwerk mit Seriennummer \"%s\""), spec.c_str())
                     : fmt(L("%zu drives with serial number \"%s\"", "%zu Laufwerke mit Seriennummer \"%s\""), hits.size(), spec.c_str());
  return false;
}

// ---------------------------------------------------------------------------
// Commands

std::string nvme_status_str(uint32_t st) { return fmt("SCT=%u SC=0x%02x", (st >> 8) & 7, st & 0xff); }

static AtaResult sat_cmd(const Drive & d, uint8_t cmd, uint16_t feature, uint16_t count, uint64_t lba, bool ext,
                         int dir, uint8_t * data, unsigned size, unsigned timeout_s)
{
  AtaResult r;
  uint8_t c[16] = {}, sense[64] = {}, st = 0;
  if (size > 512) size = 512;
  int proto = dir == 1 ? 4 : dir == 2 ? 5 : 3;        // PIO data-in / PIO data-out / non-data
  c[0] = 0x85;                                         // ATA PASS-THROUGH(16)
  c[1] = (uint8_t)((proto << 1) | (ext ? 1 : 0));
  c[2] = 0x20 /*CK_COND: return registers*/ | (dir ? (0x04 /*BYTE_BLOCK*/ | 0x02 /*length in count*/ | (dir == 1 ? 0x08 : 0)) : 0);
  c[3] = (uint8_t)(feature >> 8); c[4] = (uint8_t)feature;
  c[5] = (uint8_t)(count >> 8);   c[6] = (uint8_t)count;
  c[7] = (uint8_t)(lba >> 24);    c[8] = (uint8_t)lba;
  c[9] = (uint8_t)(lba >> 32);    c[10] = (uint8_t)(lba >> 8);
  c[11] = (uint8_t)(lba >> 40);   c[12] = (uint8_t)(lba >> 16);
  c[13] = 0x40;                 c[14] = cmd;
  if (!scsi_cmd(d, c, 16, dir, data, size, timeout_s, st, sense, r.err)) return r;
  r.scsi = st;
  const bool desc = (sense[0] & 0x7f) >= 0x72;
  r.sense[0] = sense[desc ? 1 : 2] & 0xf; r.sense[1] = sense[desc ? 2 : 12]; r.sense[2] = sense[desc ? 3 : 13];
  // Registers from the ATA status return descriptor (descriptor format sense, type 0x09)
  const uint8_t * sd = nullptr;
  if ((sense[0] & 0x7f) == 0x72 || (sense[0] & 0x7f) == 0x73)
    for (unsigned o = 8; o + 14 <= 8u + sense[7] && o + 14 <= sizeof(sense); o += 2 + sense[o + 1])
      if (sense[o] == 0x09) { sd = sense + o; break; }
  const bool fixed = (sense[0] & 0x7f) == 0x70 || (sense[0] & 0x7f) == 0x71;
  if (sd) {
    r.sent = true;
    r.cur[0] = sd[3]; r.cur[1] = sd[5]; r.cur[2] = sd[7]; r.cur[3] = sd[9]; r.cur[4] = sd[11]; r.cur[5] = sd[12]; r.cur[6] = sd[13];
    r.prev[1] = sd[4]; r.prev[2] = sd[6]; r.prev[3] = sd[8]; r.prev[4] = sd[10];
    r.status = sd[13];
    r.error = sd[3];
    r.regs = true;
    // The descriptor always has fields for the upper bytes. The EXTEND bit is not used to
    // reject them: some drivers may not set it, and a missing completion flag then only
    // means "sanitize failed" (as before), never a hang.
    r.upper_regs = true;
  } else if (fixed && sense[7] >= 6 && ((sense[12] == 0x00 && sense[13] == 0x1d) ||
                                        (!ON_WINDOWS && d.bustype == BUS_SATA && (sense[0] & 0x80) && (sense[2] & 0xf) == 0xb))) {
    // The second form comes from the Linux SATA layer when the drive reports an error.
    // Fixed format sense with "ATA pass through information available" (SAT, D_SENSE=0):
    // INFORMATION = error, status, device, count(7:0); COMMAND-SPECIFIC = flags, LBA(7:0),
    // LBA(15:8), LBA(23:16). The upper bytes of 48-bit registers are not included.
    r.sent = true;
    r.error = sense[3]; r.status = sense[4];
    // Linux error form: the registers may be leftovers from an earlier command. An error that
    // claims "no error" is still an error, so it must not count as success
    if (sense[13] != 0x1d && !(r.status & 0x21)) r.status = 0x51;
    r.cur[0] = sense[3]; r.cur[1] = sense[6]; r.cur[2] = sense[9]; r.cur[3] = sense[10]; r.cur[4] = sense[11];
    r.cur[5] = sense[5]; r.cur[6] = sense[4];
    r.regs = true;
  } else if (st == 0) {
    r.sent = true;
    r.status = 0x50;                                   // completed, no registers returned
  } else {
    r.sent = true;
    r.guessed = true;
    r.status = 0x51;                                   // rejected (SCSI level), no ATA registers
    r.error = 0x04;
  }
  return r;
}

AtaResult ata_cmd(const Drive & d, uint8_t cmd, uint16_t feature, uint16_t count, uint64_t lba, bool ext,
                  int dir, uint8_t * data, unsigned size, unsigned timeout_s, bool sat)
{
  return sat ? sat_cmd(d, cmd, feature, count, lba, ext, dir, data, size, timeout_s)
             : os_ata_cmd(d, cmd, feature, count, lba, ext, dir, data, size, timeout_s);
}

bool ata_identify(const Drive & d, uint16_t * w, bool sat)
{
  memset(w, 0, 512);
  AtaResult r = ata_cmd(d, 0xEC, 0, 1, 0, false, 1, (uint8_t *)w, 512, 10, sat);
  return r.sent && !(r.status & 0x01) && w[0] != 0xffff && (w[10] || w[27]);
}

std::string ata_res_str(const AtaResult & r)
{
  if (!r.sent) return L("not sent: ", "nicht gesendet: ") + err_str(r.err);
  if (r.guessed)
    return fmt(L("rejected by the driver or adapter, no answer from the drive (SCSI status 0x%02x, sense %x/%02x/%02x)", "vom Treiber oder Adapter abgelehnt, keine Antwort des Laufwerks (SCSI-Status 0x%02x, Sense %x/%02x/%02x)"),
               r.scsi, r.sense[0], r.sense[1], r.sense[2]);
  return fmt("Status=0x%02x Error=0x%02x%s", r.status, r.error, (r.status & 0x01) ? L(" (rejected)", " (abgelehnt)") : "");
}

// Realtek RTL9210/9220 USB bridge: NVMe admin command with data-in (secret handshake 0xE4, follows
// lib/scsinvme.cpp of smartmontools, Copyright (C) 2018 Harry Mallon, 2020-26 Christian Franke, GPL-2.0-or-later,
// as in smartmontools "-d sntrealtek"); read-only use: Identify Controller, Get Log Page
bool realtek_nvme_in(const Drive & d, uint8_t opcode, uint8_t cdw10, uint8_t * outp, unsigned size)
{
  uint8_t cdb[16] = { 0xe4, (uint8_t)(size & 0xff), (uint8_t)(size >> 8), opcode, cdw10 };
  uint8_t st = 0xff, sense[64];
  uint32_t err;
  return scsi_cmd(d, cdb, 16, 1, outp, size, 30, st, sense, err) && st == 0;
}

bool scsi_sanitize(const Drive & d, int sa, unsigned timeout_s, std::string & msg)
{
  uint8_t cdb[10] = { 0x48, (uint8_t)sa };   // SANITIZE, IMMED=0, no parameter list
  uint8_t st = 0xff, sense[64] = {};
  uint32_t err;
  double t0 = now_s();
  if (!scsi_cmd(d, cdb, 10, 0, nullptr, 0, timeout_s, st, sense, err)) {
    msg = L("not sent: ", "nicht gesendet: ") + err_str(err);
    return false;
  }
  msg = fmt("SCSI status 0x%02x, sense %x/%02x/%02x, %s", st, sense[2] & 0xf, sense[12], sense[13],
            duration_str(now_s() - t0).c_str());
  return st == 0;
}

} // namespace nbl
