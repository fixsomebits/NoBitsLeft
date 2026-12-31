// SPDX-License-Identifier: GPL-3.0-or-later
// NoBitsLeft - health of a drive
// Copyright (c) 2026 Markus Debus
//
// Parts of this file follow smartmontools (https://www.smartmontools.org, GPL-2.0-or-later):
// lib/atacmds.cpp and src/ataprint.cpp, Copyright (C) 1999-2000 Michael Cornwell, 2000 Andre Hedrick,
// 2002-11 Bruce Allen, 2008-26 Christian Franke; lib/scsinvme.cpp, Copyright (C) 2018 Harry Mallon,
// 2020-26 Christian Franke.
//
// Bad:     S.M.A.R.T. status "failed", an attribute at its limit, a critical warning of an NVMe drive
//          (except: too hot), spare blocks used up, last self-test failed
// Caution: reallocated, pending or uncorrectable sectors, an attribute that was at its limit in the past,
//          media errors, 90 % of the life time used up, too hot
// Unknown: the drive does not say, or something in between does not let it
// Good:    everything else
// DriveToolbox has the same rules, so both should say the same.
#include "health.h"
#include "os.h"
#include <algorithm>
#include <map>
#include <mutex>
#include <regex>

namespace nbl {

const char * health_name(Health::Level l) { return l == Health::Good ? "good" : l == Health::Caution ? "caution" : l == Health::Bad ? "bad" : "unknown"; }
std::string health_text(Health::Level l)
{
  return l == Health::Good ? L("good", "gut") : l == Health::Caution ? L("caution", "Vorsicht") : l == Health::Bad ? L("bad", "schlecht") : L("unknown", "unbekannt");
}

std::vector<std::string> health_facts(const Health & x, bool all)
{
  std::vector<std::string> r;
  Health h = x;
  for (const auto & f : x.findings) {
    if (all) break;
    const std::string & c = f.text.code;
    if (c == "h_reallocated") h.reallocated = -1;
    else if (c == "h_pending") h.pending = -1;
    else if (c == "h_uncorrectable") h.uncorrectable = -1;
    else if (c == "h_media") h.media_errors = -1;
    else if (c == "h_worn" || c == "h_worn_out") h.wear = -1;
    else if (c == "h_hot") h.temperature = -1;
    else if (c == "h_spare") h.spare = -1;
  }
  if (h.hours >= 0) r.push_back(fmt(L("Power-on hours: %lld", "Betriebsstunden: %lld"), (long long)h.hours));
  if (h.written >= 0) r.push_back(fmt(L("Data written: %s", "Geschriebene Daten: %s"), size_str((uint64_t)h.written).c_str()));
  if (h.wear >= 0) r.push_back(fmt(L("Life time used up: %d %%", "Abnutzung: %d %%"), h.wear));
  if (h.spare >= 0) r.push_back(fmt(L("Spare blocks left: %d %%", "Reserve: %d %%"), h.spare));
  if (h.temperature >= 0) r.push_back(fmt(L("Temperature: %d °C", "Temperatur: %d °C"), h.temperature));
  if (h.reallocated >= 0) r.push_back(fmt(L("Reallocated sectors: %lld", "Ersetzte Sektoren: %lld"), (long long)h.reallocated));
  if (h.pending >= 0) r.push_back(fmt(L("Pending sectors: %lld", "Wartende Sektoren: %lld"), (long long)h.pending));
  if (h.uncorrectable >= 0) r.push_back(fmt(L("Uncorrectable sectors: %lld", "Nicht korrigierbare Sektoren: %lld"), (long long)h.uncorrectable));
  if (h.media_errors >= 0) r.push_back(fmt(L("Media errors: %lld", "Medienfehler: %lld"), (long long)h.media_errors));
  return r;
}

static void add(Health & h, Health::Level l, const Msg & m)
{
  h.findings.push_back({ l, m });
  if (l > Health::Good && l > h.level) h.level = l;
}
static void add_n(Health & h, Health::Level l, const char * code, const char * text, int64_t n) { add(h, l, Msg(code, fmt("%s: %lld", text, (long long)n), { std::to_string(n) })); }

static Health finish(Health h)
{
  auto rank = [](Health::Level l) { return l == Health::Bad ? 0 : l == Health::Caution ? 1 : l == Health::Unknown ? 2 : 3; };
  std::stable_sort(h.findings.begin(), h.findings.end(), [&](const Health::Finding & a, const Health::Finding & b) { return rank(a.level) < rank(b.level); });
  return h;
}

static Health unknown(const Msg & why)
{
  Health h;
  h.findings.push_back({ Health::Unknown, why });
  return h;
}
static Msg not_offered() { return Msg("h_none", L("The drive does not offer health data.", "Das Laufwerk bietet keine Zustandsdaten an.")); }
static Msg not_readable() { return Msg("h_unreadable", L("The health data of the drive could not be read.", "Die Zustandsdaten des Laufwerks ließen sich nicht lesen.")); }

static void wear_and_heat(Health & h, int limit)
{
  if (h.wear >= 100) add(h, Health::Caution, Msg("h_worn_out", fmt(L("The life time given by the manufacturer is used up: %d %%", "Die vom Hersteller angegebene Lebensdauer ist verbraucht: %d %%"), h.wear), { std::to_string(h.wear) }));
  else if (h.wear >= 90) add(h, Health::Caution, Msg("h_worn", fmt(L("The life time given by the manufacturer is almost used up: %d %%", "Die vom Hersteller angegebene Lebensdauer ist fast verbraucht: %d %%"), h.wear), { std::to_string(h.wear) }));
  if (h.temperature > 0 && limit > 0 && h.temperature >= limit)
    add(h, Health::Caution, Msg("h_hot", fmt(L("The drive is too hot: %d °C (limit %d °C)", "Das Laufwerk ist zu heiß: %d °C (Grenze %d °C)"), h.temperature, limit), { std::to_string(h.temperature), std::to_string(limit) }));
}
static void selftest(Health & h) { add(h, Health::Bad, Msg("h_selftest", L("The last self-test of the drive found a defect.", "Der letzte Selbsttest des Laufwerks hat einen Defekt gefunden."))); }

// ---------------------------------------------------------------------------
// NVMe: everything has a place and a meaning. How nice

static uint64_t le64(const uint8_t * p) { return le32(p) | (uint64_t)le32(p + 4) << 32; }
static int64_t count128(const uint8_t * p) { const uint64_t v = le64(p); return le64(p + 8) || v > INT64_MAX ? INT64_MAX : (int64_t)v; }

Health rate_nvme(const uint8_t * g, unsigned warn_temp, bool selftest_failed)
{
  const unsigned kelvin = le16(g + 1);
  // A log full of zeros or ones comes from an adapter that has not understood the question
  if ((!kelvin && !g[3] && !g[4]) || (kelvin == 0xffff && g[3] == 0xff) || g[3] > 100 || g[4] > 100) return unknown(not_readable());
  Health h;
  h.level = Health::Good;
  h.temperature = kelvin >= 273 && kelvin < 273 + 200 ? (int)kelvin - 273 : -1;
  h.spare = g[3];
  h.wear = g[5];
  const int64_t units = count128(g + 48);
  h.written = units > INT64_MAX / 512000 ? -1 : units * 512000;
  h.hours = count128(g + 128);
  if (h.hours > 0xffffff) h.hours = -1;
  h.media_errors = count128(g + 160);
  const unsigned w = g[0];
  if (w & 0x01) add(h, Health::Bad, Msg("h_cw_spare", L("Critical warning: hardly any spare blocks left", "Kritische Warnung: kaum noch Reserveblöcke")));
  if (w & 0x04) add(h, Health::Bad, Msg("h_cw_reliability", L("Critical warning: the drive is no longer reliable", "Kritische Warnung: Das Laufwerk ist nicht mehr zuverlässig")));
  if (w & 0x08) add(h, Health::Bad, Msg("h_cw_readonly", L("Critical warning: the drive can only be read now", "Kritische Warnung: Das Laufwerk lässt sich nur noch lesen")));
  if (w & 0x10) add(h, Health::Bad, Msg("h_cw_backup", L("Critical warning: the protection against power failure is defective", "Kritische Warnung: Der Schutz bei Stromausfall ist defekt")));
  if (w & 0xe0) add(h, Health::Bad, Msg("h_cw_other", fmt(L("Critical warning: 0x%02x", "Kritische Warnung: 0x%02x"), w), { fmt("0x%02x", w) }));
  if (w & 0x02) add(h, Health::Caution, Msg("h_cw_hot", L("Critical warning: the temperature is out of range", "Kritische Warnung: Die Temperatur ist außerhalb des zulässigen Bereichs")));
  if (!(w & 0x01) && g[4] && g[3] < g[4])
    add(h, Health::Bad, Msg("h_spare", fmt(L("Spare blocks left: %u %%, less than the limit of %u %%", "Reserve: %u %%, weniger als die Grenze von %u %%"), g[3], g[4]), { std::to_string(g[3]), std::to_string(g[4]) }));
  if (h.media_errors > 0) add_n(h, Health::Caution, "h_media", L("Media errors", "Medienfehler"), h.media_errors);
  if (selftest_failed) selftest(h);
  wear_and_heat(h, w & 0x02 || warn_temp < 273 ? 0 : (int)warn_temp - 273);
  if (const int64_t n = count128(g + 176)) add_n(h, Health::Good, "h_errlog", L("Entries in the error log (often harmless)", "Einträge im Fehlerprotokoll (oft harmlos)"), n);
  return finish(h);
}

// ---------------------------------------------------------------------------
// ATA: 30 numbers, and a database of rumours about what they mean

static uint64_t raw_value(const uint8_t * a, const AttrDef & f)
{
  // id, flags (2), current, worst, raw (6), reserved
  std::string o = f.order;
  if (o.empty()) o = f.format == "raw64" || f.format == "hex64" ? "543210wv" : f.format == "raw56" || f.format == "hex56" || f.format == "raw24/raw32" || f.format == "msec24hour32" ? "r543210" : "543210";
  uint64_t v = 0;
  for (char c : o) v = v << 8 | (c >= '0' && c <= '5' ? a[5 + c - '0'] : c == 'r' ? a[11] : c == 'v' ? a[3] : c == 'w' ? a[4] : 0);
  return v;
}

// Manufacturers put more than one number into the raw value. This is the one that counts something
static int64_t raw_count(const uint8_t * a, const AttrDef & f)
{
  for (const char * x : { "Host_", "Not_In_Use", "Sectors_Tot", "Unknown" }) if (f.name.find(x) != std::string::npos) return -1;
  const uint64_t v = raw_value(a, f);
  const std::string & t = f.format;
  uint64_t n = v;
  if (t == "raw16(raw16)" || t == "raw16(avg16)") n = v & 0xffff;
  else if (t == "raw24(raw8)") n = v & 0xffffff;
  else if (t == "raw24/raw24") n = v >> 24;
  else if (t == "raw24/raw32") n = v >> 32;
  else if (t == "raw16") n = v >> 32 & 0xffff;
  else if (t == "raw8") n = v >> 40 & 0xff;
  return n > INT64_MAX ? -1 : (int64_t)n;
}

static int64_t raw_hours(uint64_t v, const std::string & t)
{
  if (t == "sec2hour") v /= 3600;
  else if (t == "min2hour") v = (v & 0xffffffff) / 60;
  else if (t == "halfmin2hour") v /= 120;
  else if (t == "raw24(raw8)" || t == "msec24hour32") v &= 0xffffffff;
  else if (t == "raw16(raw16)") v &= 0xffff;
  else if (t != "raw48" && t != "raw64") return -1;
  return v > 0xffffff ? -1 : (int64_t)v;          // 1900 years: rather not
}

Health rate_ata(const AtaHealthData & x, const DriveInfo & db, unsigned rpm, unsigned sector)
{
  Health h;
  h.level = Health::Good;
  h.family = db.family;
  int heat_limit = rpm > 1 ? 55 : 0;              // what most manufacturers of hard disks say
  int spare = -1, spare_limit = 0;
  if (x.status == 0) add(h, Health::Bad, Msg("h_failed", L("The drive itself reports that it is failing (S.M.A.R.T. status).", "Das Laufwerk meldet selbst, dass es ausfällt (SMART-Status).")));
  const uint8_t * by_id[256] = {};
  if (x.values)
    for (int i = 0; i < 30; i++) {
      const uint8_t * a = x.data + 2 + 12 * i;
      const int id = a[0];
      if (!id || by_id[id]) continue;
      by_id[id] = a;
      const AttrDef & f = db.attr[id];
      int limit = 0;
      for (int j = 0; x.limits && j < 30; j++) if (x.thresholds[2 + 12 * j] == id) { limit = x.thresholds[3 + 12 * j]; break; }
      const std::string name = f.name.empty() ? "Unknown_Attribute" : f.name;
      const std::string title = fmt("%d %s", id, name.c_str());
      if (limit && !f.no_value) {
        if (a[3] <= limit) add(h, Health::Bad, Msg("h_attr_now", fmt(L("The value %s has reached its limit.", "Der Wert %s hat seine Grenze erreicht."), title.c_str()), { title }));
        else if (!f.no_worst && a[4] <= limit) add(h, Health::Caution, Msg("h_attr_past", fmt(L("The value %s was at its limit in the past.", "Der Wert %s hatte seine Grenze früher schon erreicht."), title.c_str()), { title }));
      }
      if (f.no_value) continue;
      // The same guesses as smartctl, but only for models that somebody has had a look at. There are SSDs that say
      // 100 for everything, forever, and "0 % used up" after 22000 hours is not information
      if (!db.known) continue;
      static const std::regex SPARE("Reallocated_Sector_C.*|Retired_Block_C.*|(Remain.*_)?Spare_Blocks(_(Avail|Remain).*)?"), WEAR("SSD_Life_Left.*|Wear_Leveling.*");
      if ((id == 5 || id == 17 || id >= 100) && std::regex_match(name, SPARE)) { spare = std::min<int>(a[3], 100); spare_limit = limit > 0 && limit < 50 ? limit : 0; }
      else if (id >= 100 && std::regex_match(name, WEAR)) h.wear = a[3] <= 100 ? 100 - a[3] : 0;
    }
  auto count = [&](int id) { return by_id[id] ? raw_count(by_id[id], db.attr[id]) : -1; };
  h.reallocated = count(5);
  h.pending = count(197);
  h.uncorrectable = count(198);
  if (by_id[9] && !db.attr[9].name.rfind("Power_On_", 0)) h.hours = raw_hours(raw_value(by_id[9], db.attr[9]), db.attr[9].format);
  for (int id : { 194, 190, 9, 220 }) {
    const std::string & t = db.attr[id].format;
    if (!by_id[id] || (t != "tempminmax" && t != "temp10x")) continue;
    const uint64_t v = raw_value(by_id[id], db.attr[id]);
    const int c = t == "temp10x" ? (int)((v & 0xffff) + 5) / 10 : (int)(v & 0xff);
    if (c > 0 && c < 128) { h.temperature = c; break; }
  }
  // Without an entry in the database, 241 may be anything
  if (db.known && by_id[241]) {
    static const std::map<std::string, uint64_t> UNIT = { { "Total_LBAs_Written", 0 }, { "Host_Writes_32MiB", 32 << 20 }, { "Host_Writes_MiB", 1 << 20 }, { "Host_Writes_GiB", 1 << 30 }, { "Lifetime_Writes_GiB", 1 << 30 }, { "Total_Writes_GiB", 1 << 30 } };
    const auto u = UNIT.find(db.attr[241].name);
    const uint64_t v = raw_value(by_id[241], db.attr[241]), size = u == UNIT.end() ? 0 : u->second ? u->second : sector;
    if (size && db.attr[241].format == "raw48" && v < (1ull << 60) / size) h.written = (int64_t)(v * size);
  }
  // The device statistics have the same meaning for every drive, so they win
  for (const auto & p : x.pages) {
    if (p.size() != 512) continue;
    auto value = [&](unsigned at, unsigned size, int64_t & v) {
      if ((p[at + 7] & 0xc0) != 0xc0) return false;        // supported and valid
      v = 0;
      for (unsigned i = 0; i < size; i++) v |= (int64_t)p[at + i] << (8 * i);
      return true;
    };
    int64_t v;
    if (p[2] == 1) {
      if (value(0x10, 4, v) && v <= 0xffffff) h.hours = v;
      if (value(0x18, 6, v) && v < (int64_t)((1ull << 60) / sector)) h.written = v * sector;
    } else if (p[2] == 5) {
      if (value(0x08, 1, v) && (int8_t)v > 0) h.temperature = (int8_t)v;
      if (value(0x58, 1, v) && (int8_t)v > 0) heat_limit = (int8_t)v;
    } else if (p[2] == 7 && value(0x08, 1, v)) h.wear = (int)v;
  }
  if (h.reallocated > 0) add_n(h, Health::Caution, "h_reallocated", L("Defective sectors that were replaced by spare ones", "Defekte Sektoren, die durch Reserve ersetzt wurden"), h.reallocated);
  if (h.pending > 0) add_n(h, Health::Caution, "h_pending", L("Sectors that could not be read and wait to be written again", "Sektoren, die nicht lesbar waren und auf erneutes Beschreiben warten"), h.pending);
  if (h.uncorrectable > 0) add_n(h, Health::Caution, "h_uncorrectable", L("Sectors with errors that could not be corrected", "Sektoren mit nicht korrigierbaren Fehlern"), h.uncorrectable);
  if (spare >= 0 && spare_limit && spare < spare_limit)
    add(h, Health::Bad, Msg("h_spare", fmt(L("Spare blocks left: %d %%, less than the limit of %d %%", "Reserve: %d %%, weniger als die Grenze von %d %%"), spare, spare_limit), { std::to_string(spare), std::to_string(spare_limit) }));
  if (rpm == 1 && !db.known && h.wear < 0)
    add(h, Health::Good, Msg("h_unlisted", L("This model is not in the drive database. So its wear and some other values are not known.", "Dieses Modell steht nicht in der Laufwerksdatenbank. Abnutzung und manche anderen Werte sind daher nicht bekannt.")));
  if (rpm == 1) h.spare = spare;                  // of a hard disk this number says nothing to anybody
  if (x.values && (x.data[363] >> 4) >= 3 && (x.data[363] >> 4) <= 8) selftest(h);
  wear_and_heat(h, heat_limit);
  if (const int64_t n = count(199); n > 0) add_n(h, Health::Good, "h_crc", L("Transfer errors, usually because of the cable", "Übertragungsfehler, meist durch das Kabel"), n);
  if (x.errors > 0) add_n(h, Health::Good, "h_errlog", L("Entries in the error log (often harmless)", "Einträge im Fehlerprotokoll (oft harmlos)"), x.errors);
  if (!db.warning.empty()) {
    std::string t;
    for (char c : db.warning) if (c != '\n') t += c; else if (!t.empty() && t.back() != ' ') t += ' ';
    t = trim(t);
    add(h, Health::Good, Msg("h_firmware", L("Note about this model from smartmontools: ", "Hinweis von smartmontools zu diesem Modell: ") + t, { t }));
  }
  // "Nothing bad seen" is not "good" if the most important question got no answer
  if (x.status < 0 && h.level == Health::Good) {
    h.level = Health::Unknown;
    h.findings.push_back({ Health::Unknown, Msg("h_no_status", L("The drive or the adapter does not answer whether the drive is all right. Its other values show nothing unusual.",
      "Das Laufwerk oder der Adapter beantwortet nicht, ob das Laufwerk in Ordnung ist. Die anderen Werte sind unauffällig.")) });
  }
  return finish(h);
}

// ---------------------------------------------------------------------------
// Asking

static const unsigned T = 10;                     // seconds. A drive that needs longer has other problems

static bool sums_up(const uint8_t * p) { uint8_t s = 0; bool any = false; for (int i = 0; i < 512; i++) { s = (uint8_t)(s + p[i]); any |= p[i] != 0; } return any && !s; }

static bool ata_read(const Drive & d, uint8_t cmd, uint16_t feature, uint64_t lba, bool ext, uint8_t * p)
{
  memset(p, 0, 512);
  const AtaResult r = ata_cmd(d, cmd, feature, 1, lba, ext, 1, p, 512, T, d.ata_sat);
  return r.sent && !(r.status & 0x21) && !r.guessed;
}

static Health ask_ata(const Drive & d)
{
  const AtaInfo & i = d.ata;
  if (!i.smart || !i.smart_on) return unknown(not_offered());
  AtaHealthData x;
  const uint64_t KEY = 0xc24f00;                  // the magic word of S.M.A.R.T. in the address
  x.values = ata_read(d, 0xb0, 0xd0, KEY, false, x.data) && sums_up(x.data);
  x.limits = ata_read(d, 0xb0, 0xd1, KEY, false, x.thresholds) && sums_up(x.thresholds);
  const AtaResult s = ata_cmd(d, 0xb0, 0xda, 0, KEY, false, 0, nullptr, 0, T, d.ata_sat);
  if (s.sent && s.regs && !(s.status & 0x21)) x.status = s.cur[3] == 0x4f && s.cur[4] == 0xc2 ? 1 : s.cur[3] == 0xf4 && s.cur[4] == 0x2c ? 0 : -1;
  // "I am dying" counts even if nothing else can be read
  if (!x.values && x.status) return unknown(not_readable());
  uint8_t p[512];
  if (ata_read(d, 0xb0, 0xd5, KEY | 0x01, false, p) && sums_up(p)) x.errors = le16(p + 452);
  // READ LOG EXT, log 04h. The first page says which ones there are
  if (i.logs && ata_read(d, 0x2f, 0, 0x04, true, p) && !p[2] && p[8] && p[8] < 200) {
    std::vector<uint8_t> have(p + 9, p + 9 + p[8]);
    for (int page : { 1, 5, 7 })
      if (std::find(have.begin(), have.end(), page) != have.end() && ata_read(d, 0x2f, 0, 0x04 | (uint64_t)page << 8, true, p) && p[2] == page) x.pages.emplace_back(p, p + 512);
  }
  return rate_ata(x, *db_drive(i.model, i.firmware, i.rpm), i.rpm, i.sector);
}

static Health ask_nvme(const Drive & d)
{
  uint8_t g[512], t[564];
  if (!nvme_log(d, 0x02, g, sizeof(g))) return unknown(not_readable());
  // Results 5 to 7 of the newest self-test: it has found something
  const bool failed = (d.nvme.oacs & 0x10) && nvme_log(d, 0x06, t, sizeof(t)) && (t[4] & 0x0f) >= 5 && (t[4] & 0x0f) <= 7;
  return rate_nvme(g, d.nvme.warn_temp, failed);
}

// NVMe drives in USB adapters. Every chip has its own secret handshake; these are known from smartmontools
// (lib/scsinvme.cpp).
// Only Identify Controller and Get Log Page
static bool scsi_ok(const Drive & d, const uint8_t * cdb, int n, int dir, uint8_t * p, unsigned size)
{
  uint8_t st = 0xff, sense[64] = {};
  uint32_t err;
  return scsi_cmd(d, cdb, n, dir, p, size, 5, st, sense, err) && st == 0;
}

static bool asmedia_in(const Drive & d, uint8_t opcode, uint32_t cdw10, uint8_t * p, unsigned size)
{
  const uint8_t cdb[16] = { 0xe6, opcode, 0, (uint8_t)cdw10, 0, 0, (uint8_t)(cdw10 >> 24), (uint8_t)(cdw10 >> 16) };
  return scsi_ok(d, cdb, 16, 1, p, size);
}

// Three steps: the command (a letter to the chip, not to the drive), the data, the answer. Never ask for more
// than 512 bytes of a log, or the chip hangs
static bool jmicron_in(const Drive & d, uint8_t opcode, uint32_t nsid, uint32_t cdw10, uint8_t * p, unsigned size)
{
  static const uint32_t NVME = 0x454d564e;
  uint8_t c[512] = {}, a[512] = {};
  put32(c, NVME);
  put32(c + 8, opcode);
  put32(c + 12, nsid);
  put32(c + 48, cdw10);
  auto step = [&](uint8_t what, int dir, uint8_t * q, unsigned n) { const uint8_t cdb[12] = { 0xa1, (uint8_t)(0x80 | what), 0, 0, (uint8_t)(n >> 8), (uint8_t)n }; return scsi_ok(d, cdb, 12, dir, q, n); };
  return step(0x0, 2, c, 512) && step(0x2, 1, p, size) && step(0xf, 1, a, 512) && le32(a) == NVME && !(le32(a + 20) >> 17);
}

static Health ask_usb_nvme(const Drive & d, const std::string & chip, bool & fits)
{
  fits = true;
  // Not everything that has the right number understands the handshake, and some of them sulk for a long time
  // or leave the bus. One failure is enough
  static std::mutex mx;
  static std::map<std::string, bool> sulking;      // was there at least an NVMe drive?
  const std::string who = fmt("%d %04x:%04x ", d.num, d.usb_vendor, d.usb_product) + chip + " " + d.winserial;      // an update of the database may know a better one
  { std::lock_guard<std::mutex> g(mx); const auto x = sulking.find(who); if (x != sulking.end()) { fits = x->second; return unknown(not_readable()); } }
  uint8_t id[4096] = {}, g[512] = {};
  auto ask = [&](uint8_t opcode, uint32_t nsid, uint32_t cdw10, uint8_t * p) {
    const unsigned size = opcode == 0x06 ? 4096 : 512;
    if (chip == "realtek") return realtek_nvme_in(d, opcode, (uint8_t)cdw10, p, size);
    return chip == "jmicron" ? jmicron_in(d, opcode, nsid, cdw10, p, size) : asmedia_in(d, opcode, cdw10, p, size);
  };
  // Is there an NVMe drive with a name? Its description also has the limit for the temperature
  if (!ask(0x06, 0, 1, id) || id[24] <= ' ' || id[24] > '~') fits = false;
  else if (ask(0x02, 0xffffffff, (512 / 4 - 1) << 16 | 0x02, g)) return rate_nvme(g, le16(id + 266), false);
  std::lock_guard<std::mutex> l(mx);
  sulking[who] = fits;
  return unknown(not_readable());
}

static Health ask(const Drive & d)
{
  if (d.nvme.ok) return ask_nvme(d);
  if (d.bustype != BUS_USB) return d.ata.ok ? ask_ata(d) : unknown(not_offered());
  bool fits = true;
  if (!d.bridge_model.empty()) return ask_usb_nvme(d, "realtek", fits);        // has answered already
  const UsbInfo u = d.usb_vendor >= 0 && d.usb_product >= 0 ? db_usb(d.usb_vendor, d.usb_product, d.usb_version) : UsbInfo();
  // "sat/sntjmicron": for both kinds of drives, SATA has to be tried first
  const size_t snt = u.type.find("snt");
  const std::string chip = snt == std::string::npos || !u.sure ? "" : u.type.compare(snt, 10, "sntjmicron") == 0 ? "jmicron" :
                           u.type.compare(snt, 10, "sntasmedia") == 0 ? "asmedia" : u.type.compare(snt, 10, "sntrealtek") == 0 ? "realtek" : "";
  if (!chip.empty() && !(d.ata.ok && !u.type.rfind("sat", 0))) {
    const Health h = ask_usb_nvme(d, chip, fits);
    if (fits || !d.ata.ok) return h;
  }
  if (d.ata.ok) return ask_ata(d);
  return unknown(Msg("h_usb", L("The USB device does not pass on health data, or NoBitsLeft does not know how to ask it.", "Das USB-Gerät gibt keine Zustandsdaten weiter, oder NoBitsLeft weiß nicht, wie sie abzufragen sind.")));
}

// Whatever goes wrong here must not spoil an erase that has worked
Health read_health(const Drive & d)
{
  try { return ask(d); }
  catch (...) { return Health(); }
}

// ---------------------------------------------------------------------------
// Before and after

std::vector<Msg> health_changes(const Health & b, const Health & a, bool bad)
{
  std::vector<Msg> r;
  auto both = [](int64_t x, int64_t y) { return x >= 0 && y >= 0; };
  auto pair = [](int64_t x, int64_t y) { return std::vector<std::string>{ std::to_string(x), std::to_string(y) }; };
  auto say = [&](const char * code, const char * text, int64_t x, int64_t y) { r.push_back(Msg(code, fmt(text, (long long)x, (long long)y), pair(x, y))); };
  // Warm from work is not worse
  auto cool = [](const Health & h) { auto l = h.level == Health::Unknown ? h.level : Health::Good; for (const auto & f : h.findings) if (f.level > l && f.text.code != "h_hot" && f.text.code != "h_cw_hot") l = f.level; return l; };
  if (b.level != Health::Unknown && cool(a) > cool(b))
    r.push_back(Msg("hc_worse", L("The health of the drive has become worse during the erase.", "Der Zustand des Laufwerks hat sich während des Löschens verschlechtert.")));
  if (both(b.reallocated, a.reallocated) && (a.reallocated > b.reallocated || bad))
    say(a.reallocated > b.reallocated ? "hc_reallocated_more" : "hc_reallocated", a.reallocated > b.reallocated ?
        L("Sectors replaced by spare ones: %lld before, %lld afterwards. The drive has found more defects, it is getting old.", "Durch Reserve ersetzte Sektoren: vorher %lld, nachher %lld. Das Laufwerk hat weitere Defekte gefunden, es altert.") :
        L("Sectors replaced by spare ones: %lld before, %lld afterwards.", "Durch Reserve ersetzte Sektoren: vorher %lld, nachher %lld."), b.reallocated, a.reallocated);
  if (both(b.pending, a.pending) && (a.pending != b.pending || bad))
    say(a.pending < b.pending ? "hc_pending_less" : a.pending > b.pending ? "hc_pending_more" : "hc_pending", a.pending < b.pending ?
        L("Pending sectors: %lld before, %lld afterwards. That is normal after writing: the drive has written them again or replaced them.", "Wartende Sektoren: vorher %lld, nachher %lld. Das ist nach dem Schreiben normal: Das Laufwerk hat sie neu beschrieben oder ersetzt.") :
        a.pending > b.pending ? L("Pending sectors: %lld before, %lld afterwards. More places can no longer be read.", "Wartende Sektoren: vorher %lld, nachher %lld. Weitere Stellen sind nicht mehr lesbar.") :
        L("Pending sectors: %lld before, %lld afterwards.", "Wartende Sektoren: vorher %lld, nachher %lld."), b.pending, a.pending);
  if (both(b.uncorrectable, a.uncorrectable) && (a.uncorrectable > b.uncorrectable || bad))
    say("hc_uncorrectable", L("Uncorrectable sectors: %lld before, %lld afterwards.", "Nicht korrigierbare Sektoren: vorher %lld, nachher %lld."), b.uncorrectable, a.uncorrectable);
  if (both(b.media_errors, a.media_errors) && (a.media_errors > b.media_errors || bad))
    say("hc_media", L("Media errors: %lld before, %lld afterwards.", "Medienfehler: vorher %lld, nachher %lld."), b.media_errors, a.media_errors);
  return r;
}

} // namespace nbl
