// SPDX-License-Identifier: GPL-3.0-or-later
// NoBitsLeft - demo mode ("serve --demo"): drives that do not exist, erased by code that does nothing
// Copyright (c) 2026 Markus Debus
//
// For playing with the GUI without tears. Nothing in this file opens a device; the worst it can
// do is waste your time, and it does that on purpose (sleep_ms).
#include "api.h"
#include <algorithm>
#include <cstring>
#include <mutex>
#include <set>

namespace nbl {

static std::mutex g_mx;
static std::set<std::string> g_erased;     // serial numbers "erased" in this session
static bool g_unfrozen = false;

void demo_unfreeze() { std::lock_guard<std::mutex> g(g_mx); g_unfrozen = true; }

enum Kind { NVME, SATA_SSD, SATA_FROZEN, SATA_HDD, USB_NVME, USB_STICK };
struct Fake { const char * model, * serial; Kind kind; unsigned gb; const char * label, * fs; int special; };
// special: 1 running system, 2 page file/swap, 3 BitLocker, 4 lies about being erased, 5 in use, 6 behind VMD
static const Fake FAKES[] = {
  { "Demo NVMe 990 1TB", "DEMO-SYS-0001", NVME, 1000, "System", "NTFS", 1 },
  { "Demo NVMe 980 512GB", "DEMO-NV-0002", NVME, 512, "", "", 0 },
  { "Demo NVMe 980 512GB", "DEMO-NV-0003", NVME, 512, "Backup", "NTFS", 0 },
  { "Demo NVMe Office 256GB", "DEMO-NV-0004", NVME, 256, "Laptop", "NTFS", 3 },
  { "Demo NVMe VMD 512GB", "DEMO-NV-0005", NVME, 512, "", "", 6 },
  { "Demo SATA SSD 850 250GB", "DEMO-SA-0006", SATA_SSD, 250, "Data", "NTFS", 0 },
  { "Demo SATA SSD 850 250GB", "DEMO-SA-0007", SATA_SSD, 250, "Photos", "ext4", 0 },
  { "Demo SATA SSD 870 500GB", "DEMO-SA-0008", SATA_FROZEN, 500, "Games", "NTFS", 0 },
  { "Demo SATA SSD 870 500GB", "DEMO-SA-0009", SATA_FROZEN, 500, "", "", 0 },
  { "Demo SATA SSD Fibber 120GB", "DEMO-SA-0010", SATA_SSD, 120, "Secrets", "NTFS", 4 },
  { "Demo SATA SSD 120GB", "DEMO-SA-0011", SATA_SSD, 120, "Swap", "", 2 },
  { "Demo HDD Red 4TB", "DEMO-HD-0012", SATA_HDD, 4000, "Archive", "ext4", 0 },
  { "Demo HDD Red 4TB", "DEMO-HD-0013", SATA_HDD, 4000, "Archive2", "ext4", 0 },
  { "Demo HDD Blue 1TB", "DEMO-HD-0014", SATA_HDD, 1000, "Music", "NTFS", 0 },
  { "Demo HDD Blue 1TB", "DEMO-HD-0015", SATA_HDD, 1000, "", "", 0 },
  { "Demo HDD Barra 500GB", "DEMO-HD-0016", SATA_HDD, 500, "Old PC", "NTFS", 5 },
  { "Demo HDD Barra 500GB", "DEMO-HD-0017", SATA_HDD, 500, "Old PC 2", "NTFS", 0 },
  { "Demo HDD Barra 500GB", "DEMO-HD-0018", SATA_HDD, 500, "Old PC 3", "NTFS", 0 },
  { "Demo HDD Barra 500GB", "DEMO-HD-0019", SATA_HDD, 500, "Old PC 4", "NTFS", 0 },
  { "Demo HDD Travel 320GB", "DEMO-HD-0020", SATA_HDD, 320, "Notebook", "NTFS", 0 },
  { "Demo NVMe in USB case 1TB", "DEMO-UN-0021", USB_NVME, 1000, "Portable", "exFAT", 0 },
  { "Demo USB Stick 64GB", "DEMO-US-0022", USB_STICK, 64, "STICK", "FAT32", 0 },
  { "Demo USB Stick 32GB", "DEMO-US-0023", USB_STICK, 32, "TOOLS", "FAT32", 0 },
  { "Demo USB Stick 16GB", "", USB_STICK, 16, "NO NAME", "FAT32", 0 },
};

std::vector<Drive> demo_drives()
{
  std::lock_guard<std::mutex> g(g_mx);
  std::vector<Drive> r;
  int n = 0, nv = 0, sd = 0;
  for (const Fake & f : FAKES) {
    Drive d;
    d.num = n;
    const bool nvme = f.kind == NVME;
    if (!ON_WINDOWS) d.dev = nvme ? fmt("/dev/nvme%dn1", nv++) : fmt("/dev/sd%c", 'a' + sd++);
    d.model = f.model;
    d.winserial = f.serial;
    d.layout_id = g_erased.count(f.serial) ? "" : fmt("demo-%d", n);
    d.size = f.gb * 1000000000ull;
    d.seek_known = f.kind != USB_STICK;
    d.seek_penalty = f.kind == SATA_HDD;
    d.firmware = "DEMO1.0";
    if (nvme) {
      d.bus = "NVMe"; d.bustype = BUS_NVME; d.driver = ON_WINDOWS ? "stornvme" : "nvme";
      d.nvme.ok = d.nvme.single_ns = true;
      d.nvme.model = f.model; d.nvme.serial = f.serial; d.nvme.nn = d.nvme.nsid = 1;
      d.nvme.sanicap = 3; d.nvme.oacs = 2; d.nvme.fna = 4;
      if (f.special == 6 && ON_WINDOWS) { d.rst = true; d.driver = "iaStorVD"; }
      if (f.special == 6) d.bus = "NVMe (VMD)";
    } else if (f.kind == USB_NVME || f.kind == USB_STICK) {
      d.bus = "USB"; d.bustype = BUS_USB; d.driver = ON_WINDOWS ? "USBSTOR" : "usb-storage";
      d.removable = f.kind == USB_STICK;
      if (f.kind == USB_NVME) { d.bridge_model = f.model; d.model = "Demo USB bridge"; d.nvme.ok = d.nvme.single_ns = true; d.nvme.nn = 1; }
    } else {
      d.bus = "SATA"; d.bustype = BUS_SATA; d.driver = ON_WINDOWS ? "storahci" : "ahci";
      AtaInfo & a = d.ata;
      a.ok = true; a.model = f.model; a.serial = f.serial;
      a.sec_supported = true; a.sec_enhanced = f.kind != SATA_HDD; a.sec_frozen = (f.kind == SATA_FROZEN || !strcmp(f.serial, "DEMO-SA-0007") || f.special == 4) && !g_unfrozen;
      a.erase_min = a.erase_enh_min = f.kind == SATA_HDD ? f.gb / 8 : 2;
      a.san_feature = a.san_block = a.san_crypto = f.kind == SATA_SSD;
      a.rpm = f.kind == SATA_HDD ? 7200 : 1;
    }
    if (*f.label && !g_erased.count(f.serial)) {
      Volume v;
      v.id = ON_WINDOWS ? fmt("demo%d", n) : d.dev + (nvme ? "p1" : "1");
      v.letters = ON_WINDOWS ? (n < 20 ? fmt("%c:", f.special == 1 ? 'C' : 'D' + n) : "") : v.id;
      v.label = f.label; v.fs = f.fs; v.offset = 1 << 20; v.size = d.size - (2 << 20);
      v.windows = v.boot = f.special == 1;
      v.pagefile = f.special == 2;
      v.bitlocker = f.special == 3;
      d.volumes.push_back(v);
      d.partitions = 1;
    }
    r.push_back(d);
    n++;
  }
  return r;
}

static const Fake & fake(const Drive & d) { return FAKES[d.num]; }

// Pretends to read or write; false: cancelled
static bool pretend(const char * phase, bool cancellable, const char * method, uint64_t bytes, double seconds, const char * step = "")
{
  if (!progress_phase(phase, cancellable, method)) return false;
  progress_step(step);
  double t0 = now_s(), last = 0;
  // Like the real thing: a sprint until the write cache is full, then a jog
  auto way = [&](double x) { return strcmp(phase, "erase") ? x : x < 0.3 ? x * 2 : 0.6 + (x - 0.3) * 4 / 7; };
  for (;;) {
    double t = now_s() - t0;
    if (t >= seconds) break;
    if (bytes && t - last >= 0.5) { last = t; progress_line(phase, (uint64_t)(bytes * way(t / seconds)), bytes, t, READ_WARMUP_S); }
    if (progress_cancelled()) return false;
    sleep_ms(100);
  }
  if (bytes) progress_line(phase, bytes, bytes, seconds);
  return !progress_cancelled();
}

static uint64_t demo_bytes(const Drive & d, Level level)
{
  return level.is(Level::Full) ? d.size : level.is(Level::Extensive) ? d.size / 100 * level.n : level.is(Level::Random) ? 262144ull * level.n : 18000000ull;
}

// Something for everybody: fine, worn out, sick and silent
Health demo_health(const Drive & d)
{
  const Fake & f = fake(d);
  const std::string s = f.serial;
  bool erased;
  { std::lock_guard<std::mutex> g(g_mx); erased = g_erased.count(s) > 0; }
  if (f.kind == NVME || f.kind == USB_NVME) {
    std::vector<uint8_t> g(512);
    const int kelvin = 273 + 34 + d.num % 9;
    g[1] = (uint8_t)kelvin; g[2] = (uint8_t)(kelvin >> 8); g[3] = 100; g[4] = 10;
    g[5] = (uint8_t)(s == "DEMO-NV-0005" ? 93 : 2 + d.num * 3 % 17);
    put32(&g[48], (uint32_t)(4000000 + d.num * 1700000)); put32(&g[128], (uint32_t)(900 + d.num * 811));
    return rate_nvme(g.data(), 273 + 82, false);
  }
  if (f.kind == USB_STICK) { Drive x; x.bustype = BUS_USB; return read_health(x); }      // knows nobody, asks nobody
  AtaHealthData x;
  x.values = x.limits = true;
  x.status = s == "DEMO-HD-0019" ? 0 : 1;
  int n = 0;
  auto attr = [&](int id, int value, int limit, uint64_t raw) {
    uint8_t * p = x.data + 2 + 12 * n;
    p[0] = (uint8_t)id; p[3] = p[4] = (uint8_t)value;
    for (int i = 0; i < 6; i++) p[5 + i] = (uint8_t)(raw >> (8 * i));
    x.thresholds[2 + 12 * n] = (uint8_t)id; x.thresholds[3 + 12 * n] = (uint8_t)limit;
    n++;
  };
  const bool weak = s == "DEMO-HD-0018", dying = s == "DEMO-HD-0019";
  attr(5, dying ? 8 : 100, 10, dying ? 3968 : weak && erased ? 5 : 0);
  attr(9, 80, 0, 1200 + (uint64_t)d.num * 1571);
  attr(194, 70, 0, 29 + (uint64_t)(d.num % 8));
  attr(197, 100, 0, dying ? 112 : weak && !erased ? 8 : 0);
  attr(198, 100, 0, dying ? 112 : 0);
  if (f.kind != SATA_HDD) attr(177, 100 - d.num % 7, 0, 40);
  // One of the SSDs is a stranger, the others pretend to be somebody
  const bool known = f.kind != SATA_HDD && f.special != 4;
  return rate_ata(x, *db_drive(known ? "Samsung SSD 860 EVO 250GB" : f.model, "DEMO1.0", d.ata.rpm), d.ata.rpm, 512);
}

// What the demo drives have on them. Without volumes most are empty, one was crypto erased once upon a time
static const char * demo_kind(const Drive & d)
{
  const Fake & f = fake(d);
  { std::lock_guard<std::mutex> g(g_mx); if (g_erased.count(f.serial)) return "empty"; }
  if (f.special == 3) return "encrypted";
  if (!d.volumes.empty()) return "data";
  return !strcmp(f.serial, "DEMO-NV-0005") ? "random" : !strcmp(f.serial, "DEMO-SA-0009") ? "pattern" : "empty";
}

// What would be found in that many blocks
static void demo_content(const Drive & d, CheckResult & r, uint64_t blocks)
{
  const std::string kind = demo_kind(d);
  if (kind == "empty" || r.cancelled) r.s.n_zero = blocks;
  else {
    r.s.n_data = kind == "data" ? blocks / 3 : blocks; r.s.n_zero = blocks - r.s.n_data;
    r.e.first = 0;
    if (kind == "data") { r.e.data = r.s.n_data; r.e.found["gpt"] = 1; r.e.found[!strcmp(fake(d).fs, "ext4") ? "ext" : !strcmp(fake(d).fs, "NTFS") ? "ntfs" : "fat"] = 3; r.e.found["jpeg"] = 40; }
    else if (kind == "pattern") { r.e.pattern = r.s.n_data; r.e.pattern_hex = "AA"; }
    else { r.e.noise = r.s.n_data; if (kind == "encrypted") { r.e.data = r.e.tables = 4; r.e.found["gpt"] = 1; r.e.found["bitlocker"] = 3; } for (auto & x : r.e.bytes) x = r.s.n_data * 16; }
  }
}

CheckResult demo_check(const Drive & d, bool smart, Level level)
{
  CheckResult r;
  const std::string kind = demo_kind(d);
  const bool empty = kind == "empty";
  if (smart) level = empty ? Level(Level::Full) : Level(Level::Random, 1024);
  r.s.level = level;
  uint64_t bytes = demo_bytes(d, level);
  const double t0 = now_s();
  if (smart && empty) {
    r.cancelled = !pretend("check", true, "", demo_bytes(d, Level(Level::Random, 1024)), 1, "samples");
  }
  r.cancelled = r.cancelled || !pretend("check", true, "", bytes, level == Level::Full ? 20 : 2, smart && empty ? "all" : "samples");
  if (r.cancelled) bytes = 0;
  r.bytes = r.s.bytes = bytes;
  r.seconds = now_s() - t0;
  r.complete = level.is(Level::Full) && !r.cancelled;
  demo_content(d, r, bytes / 4096);
  r.e.empty = r.s.n_zero;
  r.j = judge(r.e, r.complete);
  r.s.cls.push_back(CLS_ZERO);
  return r;
}

SurfaceResult demo_scan(const Drive & d, CheckResult & content)
{
  SurfaceResult r;
  r.size = d.size;
  const double t0 = now_s();
  const std::string s = fake(d).serial;
  r.cancelled = !pretend("check", true, "", d.size, 12, "scan");
  r.good = r.cancelled ? d.size / 3 : d.size;
  // Every zoo needs a sick animal
  if (s == "DEMO-HD-0019") r.bad = { { 87654400000ull, 4096, true }, { 87654600704ull, 65536, true }, { 301234176000ull, 4096, true } };
  if (s == "DEMO-HD-0018") { r.recovered = { 120259084288ull }; r.slow = { 120260132864ull, 240518168576ull }; }
  if (r.cancelled) { r.bad.clear(); r.recovered.clear(); r.slow.clear(); }
  for (const auto & x : r.bad) { r.bad_bytes += x.len; r.good -= x.len; out("  %s: %s\n", L("not readable", "nicht lesbar"), size_str(x.off).c_str()); }
  r.seconds = now_s() - t0;
  content = CheckResult();
  content.bytes = r.good;
  content.complete = r.complete() && r.bad.empty();
  content.cancelled = false;
  demo_content(d, content, r.good / 4096);
  content.e.empty = content.s.n_zero;
  content.j = judge(content.e, content.complete);
  return r;
}

void demo_erase(const Drive & d, const EraseOptions & o, EraseResult & r)
{
  const Fake & f = fake(d);
  r.drive = d;
  r.plan = make_plan(d, false);
  r.started = now_str();
  double t0 = now_s();
  r.health_before = demo_health(d);
  auto finish = [&](bool ok) {
    if (!r.attempts.empty()) {
      r.health_after = demo_health(d);
      r.have_health_after = true;
      for (const auto & m : health_changes(r.health_before, r.health_after, false)) r.warnings.push_back(m);
    }
    r.success = ok; r.finished = now_str(); r.seconds = now_s() - t0; };
  std::vector<Msg> why = refusal_reasons(d);
  Msg fm = forced_method_problem(d, o);
  if (!fm.empty()) why.push_back(fm);
  if (f.special == 5) why.push_back(Msg("in_use", L("the volume is in use (demo)", "das Volume wird verwendet (Demo)"), { d.volumes.empty() ? d.label() : d.volumes[0].letters }));
  if (!why.empty()) { r.refused = why[0]; finish(false); return; }
  auto cancel_before = [&] { r.cancelled = true; r.refused = Msg("cancelled", L("cancelled before anything was erased", "abgebrochen, bevor etwas gelöscht wurde")); finish(false); };
  const bool verify = o.verify != Level::None;
  const double vt = o.verify == Level::Full ? 15 : 2;
  const uint64_t vb = demo_bytes(d, o.verify);
  if (verify && !pretend("before", true, "", vb, vt)) { cancel_before(); return; }
  std::vector<Method> ms = o.methods.empty() ? r.plan.methods : o.methods;
  if (!o.fallback && ms.size() > 1) ms.resize(1);
  const bool empty = !strcmp(demo_kind(d), "empty"), leave = o.sparse() && empty && ms[0] == Method::Overwrite;
  if (verify && empty && o.test_data && !leave) {
    r.test.places = r.test.intact = 18;
    r.test.bytes = 18ull << 20;
    out("%s (demo)\n", L("No data found: writing random test data, so that erasing can be verified", "Keine Daten gefunden: Testdaten (Zufall) schreiben, damit sich das Löschen prüfen lässt"));
  } else if (verify && empty && !leave)
    r.warnings.push_back(Msg("no_data_before", L("No data was found before erasing, so the verification cannot show that data was removed.",
                                                  "Vor dem Löschen wurden keine Daten gefunden; die Prüfung kann daher nicht zeigen, dass Daten entfernt wurden.")));
  for (Method m : ms) {
    if (hold_before(m, o, r)) break;
    const bool ow = m == Method::Overwrite;
    r.attempts.emplace_back();
    Attempt & a = r.attempts.back();
    a.method = m;
    out("%s: %s (demo)\n", L("Method", "Verfahren"), method_text(m).c_str());
    double ts = now_s();
    if (ow && leave) {
      out("  %s\n", L("No data seen so far: the drive is searched from the beginning, only from the first data on it is overwritten", "Bisher keine Daten gesehen: Das Laufwerk wird von vorne durchsucht, überschrieben wird erst ab den ersten Daten"));
      if (!pretend("erase", true, method_id(m), d.size, 8, "read")) { r.attempts.clear(); cancel_before(); return; }
      a.skipped = d.size;
      r.already_empty = a.command_ok = true;
      a.message = L("the whole drive was read and is empty, nothing was written", "das ganze Laufwerk wurde gelesen und ist leer, es wurde nichts geschrieben");
      r.used = (int)r.attempts.size() - 1;
      break;
    }
    if (ow) {
      const unsigned np = (unsigned)o.passes.size();
      a.command_ok = progress_phase("erase", true, method_id(m));
      const double t1 = now_s(), dur = 20 + d.num * 2;       // seconds per pass, more or less
      for (unsigned i = 0; a.command_ok && i < np; i++) {
        progress_step("write", i + 1, np);
        const double span = std::max(6.0, dur / np);
        for (double t2 = now_s(), x; a.command_ok && (x = (now_s() - t2) / span) < 1;) {
          const uint64_t n = (uint64_t)(d.size * (i + std::min(1.0, x)));
          progress_line("erase", n, d.size * np, now_s() - t1);
          a.command_ok = !progress_cancelled();
          sleep_ms(250);
        }
        if (!a.command_ok) a.written += d.size / 10;
        if (a.command_ok) { a.passes_done++; a.written += d.size; if (np > 1) out("  %s\n", fmt(L("pass %u of %u (%s): completed", "Durchgang %u von %u (%s): abgeschlossen"), i + 1, np, pass_name(o.passes[i]).c_str()).c_str()); }
      }
    }
    else a.command_ok = pretend("erase", false, method_id(m), 0, 8 + d.num % 5);
    a.seconds = now_s() - ts;
    if (!a.command_ok) {
      r.cancelled = true;
      if (a.passes_done)
        r.warnings.push_back(Msg("cancelled_passes", fmt(L("Cancelled in pass %u of %u: all old data has been overwritten at least once, but the drive is not empty.",
                                                            "In Durchgang %u von %u abgebrochen: Alle alten Daten sind mindestens einmal überschrieben, aber das Laufwerk ist nicht leer."),
                                                            a.passes_done + 1, (unsigned)o.passes.size()), { std::to_string(a.passes_done + 1), std::to_string(o.passes.size()) }));
      else r.warnings.push_back(Msg("cancelled_overwrite", L("Cancelled while overwriting: part of the drive is overwritten, the rest still holds the old data.",
                                                         "Beim Überschreiben abgebrochen: Ein Teil des Laufwerks ist überschrieben, der Rest enthält noch die alten Daten.")));
      break;
    }
    a.message = L("completed", "abgeschlossen");
    if (verify && !pretend("after", true, "", vb, vt)) {
      r.cancelled = true;
      r.warnings.push_back(Msg("cancelled_verify", L("The method was completed, but the verification was cancelled: not proven that the data is gone.",
                                                      "Das Verfahren wurde ausgeführt, aber die Prüfung abgebrochen: Es ist nicht nachgewiesen, dass die Daten weg sind.")));
      break;
    }
    a.verified = verify;
    a.cmp.meaningful = r.test.places || !empty;
    a.cmp.subblocks = vb / 4096;
    a.cmp.data_before = r.test.places ? r.test.bytes / 4096 : empty ? 0 : a.cmp.subblocks / 3;
    a.cmp.erased = true;
    // The fibber: "yes, all gone!" - until somebody looks. Seen on a real SSD
    if (verify && f.special == 4 && !ow) {
      a.cmp.erased = false;
      a.cmp.unchanged_data = a.cmp.data_before;
      r.warnings.push_back(Msg("not_erased", fmt(L("%s reported success, but data was found afterwards.", "%s meldete Erfolg, danach wurden aber Daten gefunden."), method_text(m).c_str()), { method_id(m) }));
      continue;
    }
    a.cmp.empty_after = a.cmp.subblocks;
    r.used = (int)r.attempts.size() - 1;
    if (r.test.places)
      r.warnings.push_back(Msg("test_data_gone", fmt(L("The drive was already empty. NoBitsLeft wrote random test data to %u places before erasing; afterwards they were gone.",
                             "Das Laufwerk war schon leer. NoBitsLeft hat vor dem Löschen an %u Stellen zufällige Testdaten geschrieben; danach waren sie weg."), r.test.places), { std::to_string(r.test.places) }));
    { std::lock_guard<std::mutex> g(g_mx); if (*f.serial) g_erased.insert(f.serial); }
    break;
  }
  warn_forced(o, r);
  finish(r.used >= 0);
}

} // namespace nbl
