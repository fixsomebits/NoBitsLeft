// SPDX-License-Identifier: GPL-3.0-or-later
// NoBitsLeft - erase a drive. Here be dragons, and they eat partition tables
// Copyright (c) 2026 Markus Debus
#include "erase.h"
#include "os.h"
#include "ataid.h"
#include <deque>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <mutex>
#include <thread>

namespace nbl {

const char * const WINPE_ATA_PASSWORD = "AutoATAWindowsString12345678901";

// Progress output: in a console one line that is overwritten ("\r"); if the output is
// redirected (script, job, log file) a complete line every 30 seconds instead
static bool console_out() { return os_stdout_console(); }

// Parallel erase: each drive's thread writes its progress into its own slot instead of
// the console; the main thread shows all slots together
static thread_local ProgressInfo * t_progress = nullptr;
static std::mutex g_slots;
void progress_slot(ProgressInfo * slot) { t_progress = slot; }
// The clock runs here, for every phase and every method alike. Left to the methods, it stood still
// whenever a drive was too busy erasing to answer a status request
ProgressInfo progress_get(const ProgressInfo * slot)
{
  std::lock_guard<std::mutex> g(g_slots);
  ProgressInfo p = *slot;
  p.elapsed = p.since > 0 ? now_s() - p.since : 0;
  return p;
}
bool progress_cancel(ProgressInfo * slot)
{
  std::lock_guard<std::mutex> g(g_slots);
  if (!slot->cancellable) return false;
  return slot->cancel = true;
}
bool progress_phase(const char * phase, bool cancellable, const char * method)
{
  if (!t_progress) return true;
  // One lock for "was it cancelled?" and "too late now": there is no gap in between where a
  // cancel could be promised and then forgotten
  std::lock_guard<std::mutex> g(g_slots);
  ProgressInfo & p = *t_progress;
  if (p.cancel) return false;
  ProgressInfo n;
  n.phase = phase;
  n.method = method;
  n.cancellable = cancellable;
  n.since = now_s();
  p = n;
  return true;
}
void progress_step(const char * step, unsigned pass, unsigned passes)
{
  if (!t_progress) return;
  std::lock_guard<std::mutex> g(g_slots);
  t_progress->step = step;
  t_progress->pass = pass;
  t_progress->passes = passes;
}
bool progress_cancelled()
{
  if (!t_progress) return false;
  std::lock_guard<std::mutex> g(g_slots);
  return t_progress->cancel;
}
static void status_line(const std::string & text, bool final);
// Sanitize tells its progress as x/65536, because 16 bits were free. Some drives say 0 until they are
// done: that is "no idea", not "nothing happened yet"
static void sanitize_progress(unsigned prog, double elapsed)
{
  if (t_progress) { std::lock_guard<std::mutex> g(g_slots); if (prog) t_progress->percent = prog * 100.0 / 65536; }
  status_line(fmt("  Sanitize %5.1f%%  %s", prog * 100.0 / 65536, duration_str(elapsed).c_str()), false);
}

static void status_line(const std::string & text, bool final)
{
  static thread_local double last = 0;
  if (t_progress) { std::lock_guard<std::mutex> g(g_slots); t_progress->text = trim(text); return; }
  if (console_out()) {
    print_locked("\r" + text + "   " + (final ? "\n" : ""));
  } else {
    double t = now_s();
    if (!final && t - last < 30) return;
    last = t;
    print_locked(text + "\n");
  }
}

static void status_end()
{
  if (!t_progress && console_out()) print_locked("\n");
}

// Remaining time from the speed of the last minute, not the average since the start: SSDs
// sprint while their SLC cache lasts and then jog, so the average would promise far too little
// (the good old file copy dialog says hello). Until the minute is full, take what there is.
static const double REST_WINDOW_S = 60;
// Reading has no write cache to fall out of. It keeps its speed, and most checks are over within a minute

void progress_line(const char * what, uint64_t done, uint64_t total, double s, double warmup)
{
  static thread_local std::deque<std::pair<double, uint64_t>> hist;
  static thread_local double last_s = -1, last_warmup = 0, begin = 0;
  // A new operation started, or reading is over and writing begins: that one is slower
  if (s < last_s || hist.empty() || done < hist.back().second || warmup != last_warmup) { hist.clear(); begin = s; }
  if (s < warmup) begin = 0;
  last_warmup = warmup;
  last_s = s;
  hist.emplace_back(s, done);
  while (hist.size() > 2 && s - hist[1].first >= REST_WINDOW_S) hist.pop_front();

  double mbs = s > 0 ? done / 1e6 / s : 0;
  std::string rest;
  double rest_s = -1;
  // Speed right now: the last 10 seconds
  size_t i = hist.size() - 1;
  while (i > 0 && s - hist[i].first < 10) i--;
  const double speed = s - hist[i].first > 0.2 ? (done - hist[i].second) / 1e6 / (s - hist[i].first) : mbs;
  if (done >= total)
    rest = duration_str(rest_s = 0);
  else if (s - begin < warmup || s - hist.front().first <= 0 || done <= hist.front().second)
    rest = L("being determined", "wird ermittelt");
  else {
    double rate = (done - hist.front().second) / (s - hist.front().first);   // bytes per second
    rest = duration_str(rest_s = (total - done) / rate);
  }
  if (t_progress) {
    std::lock_guard<std::mutex> g(g_slots);
    ProgressInfo & p = *t_progress;
    p.done = done; p.total = total; p.mbs = mbs; p.speed = speed; p.remaining = rest_s;
    p.percent = total ? done * 100.0 / total : 100;
  }
  status_line(fmt("  %s %5.1f%%  %s / %s  %.0f MB/s  %s %s  %s %s", what, total ? done * 100.0 / total : 100.0,
                  size_str(done).c_str(), size_str(total).c_str(), speed, L("elapsed", "vergangen"), duration_str(s).c_str(),
                  L("remaining", "verbleibend"), rest.c_str()), done >= total && !console_out());
}

// Runs a blocking command and prints the elapsed time every 10 seconds
template <class F> static auto with_ticker(const char * what, F fn) -> decltype(fn())
{
  std::atomic<bool> done(false);
  double t0 = now_s();
  ProgressInfo * slot = t_progress;
  // Joins in every case, also when fn() throws. And if there is no thread to be had, we go on
  // without the ticker: at this point the drive may already have an ATA password, and a missing
  // clock is no reason to leave it there
  struct Ticker {
    std::atomic<bool> & done;
    std::thread t;
    ~Ticker() { done = true; if (t.joinable()) t.join(); }
  };
  auto tick = [&, slot] {
    t_progress = slot;
    for (int n = 1; !done; n++) {
      std::this_thread::sleep_for(std::chrono::milliseconds(200));
      if (n % 50 == 0 && !done) status_line(fmt("  %s ... %s", what, duration_str(now_s() - t0).c_str()), false);
    }
  };
  Ticker t{ done, {} };
  try { t.t = std::thread(tick); } catch (...) {}
  auto r = fn();
  done = true;
  if (t.t.joinable()) t.t.join();
  if (now_s() - t0 >= 10 && console_out() && !t_progress) print_locked(std::string("\r") + std::string(70, ' ') + "\r");
  return r;
}

static std::vector<Msg> refusal_reasons_windows(const Drive & d)
{
  std::vector<Msg> r;
  std::string wp = windows_location_problem();
  if (!wp.empty()) r.push_back(Msg("system_unknown", wp));
  if (d.holds_windows())
    r.push_back(Msg("system_windows", L("Windows is running from this drive (or booted from it). Erase it from a WinPE medium or another Windows.",
                  "Windows läuft von diesem Laufwerk (oder startet davon). Bitte von einem WinPE-Medium oder einem anderen Windows aus löschen.")));
  // Page file on another drive only: on the Windows drive itself moving it would not help
  if (!d.holds_windows()) for (const auto & v : d.volumes)
    if (v.pagefile) {
      r.push_back(Msg("pagefile", fmt(L("The page file of Windows is on %s. Move it to another drive first.",
                        "Auf %s liegt die Auslagerungsdatei von Windows. Bitte zuerst auf ein anderes Laufwerk verlegen."), v.letters.c_str()), { v.letters }));
      break;
    }
  if (d.pool_member && !is_winpe())
    r.push_back(Msg("storage_pool", L("The drive belongs to a storage pool (Storage Spaces); other drives' data may depend on it. Remove it from the pool first (leftover of an old pool: Reset-PhysicalDisk in PowerShell), or erase it from a WinPE medium.",
                  "Das Laufwerk gehört zu einem Speicherpool (Storage Spaces); davon können auch Daten auf anderen Laufwerken abhängen. Bitte zuerst aus dem Pool entfernen (Rest eines alten Pools: Reset-PhysicalDisk in der PowerShell) oder von einem WinPE-Medium aus löschen.")));
  if (d.readonly)
    r.push_back(Msg("readonly_windows", L("The drive is read-only (attribute in Windows, e.g. diskpart \"attributes disk clear readonly\").",
                  "Das Laufwerk ist schreibgeschützt (Attribut in Windows, z. B. diskpart \"attributes disk clear readonly\").")));
  return r;
}

static std::vector<Msg> refusal_reasons_linux(const Drive & d)
{
  std::vector<Msg> r;
  std::string wp = windows_location_problem();
  if (d.holds_windows())
    r.push_back(Msg("system_linux", L("The running Linux uses this drive (or was started from it). Erase it from a Linux live medium that does not need this drive. If it only holds data (e.g. mounted at /home or /srv), unmounting it is enough.",
                  "Das laufende Linux benutzt dieses Laufwerk (oder wurde davon gestartet). Bitte von einem Linux-Live-Medium aus löschen, das dieses Laufwerk nicht braucht. Liegen nur Daten darauf (z. B. unter /home oder /srv eingehängt), genügt es, sie auszuhängen.")));
  else {
    bool known = false;
    for (const auto & v : d.volumes) {
      if (v.mounted) known = true;
      if (v.pagefile) {
        known = true;
        r.push_back(Msg("swap", fmt(L("%s is used as swap. Switch it off first: swapoff %s", "%s wird als Swap benutzt. Bitte zuerst abschalten: swapoff %s"), v.id.c_str(), v.id.c_str()), { v.id }));
      }
      if (!v.used_by.empty()) {
        known = true;
        r.push_back(Msg("used_by", fmt(L("%s is in use by %s (e.g. LVM, RAID, encryption, btrfs). Stop it first, e.g. with umount, vgchange -an, mdadm --stop, cryptsetup close.",
                          "%s wird von %s benutzt (z. B. LVM, RAID, Verschlüsselung, btrfs). Bitte zuerst beenden, z. B. mit umount, vgchange -an, mdadm --stop, cryptsetup close."), v.id.c_str(), v.used_by.c_str()), { v.id, v.used_by }));
      }
    }
    if (d.busy && !known)
      r.push_back(Msg("busy", L("The kernel reports the drive as in use (e.g. ZFS or another program).", "Der Kernel meldet das Laufwerk als benutzt (z. B. ZFS oder ein anderes Programm).")));
  }
  if (d.readonly)
    r.push_back(Msg("readonly_linux", L("The drive is write-protected (switch on the drive or card, or blockdev --setrw).", "Das Laufwerk ist schreibgeschützt (Schalter am Laufwerk oder an der Karte, oder blockdev --setrw).")));
  if (!wp.empty()) r.push_back(Msg("system_unknown", wp));
  return r;
}

std::vector<Msg> refusal_reasons(const Drive & d) { return ON_WINDOWS ? refusal_reasons_windows(d) : refusal_reasons_linux(d); }

// ---------------------------------------------------------------------------
// Methods

struct Ctx { const Drive & d; const EraseOptions & o; Attempt & a; EraseResult & r; bool winpe; bool sat = false; };

std::vector<uint64_t> volume_positions(const Drive & d);

static std::string where(uint64_t off, uint64_t len);

static bool m_overwrite(Ctx & c)
{
  const Drive & d = c.d;
  const uint64_t end = d.size - d.size % d.sector;
  const double t0 = now_s();
  uint64_t from = 0;
  // Nobody has seen any data so far, and the user only wants to overwrite if there is some. So read from
  // the beginning, and start writing where the first data (or the first bad block) turns up. What was
  // read is not written, what is written was not read: at worst it takes as long as writing alone
  bool seen = c.r.before.n_data > 0;
  if (c.o.sparse() && !c.r.have_before) {          // no verification wanted, so nobody has looked at all: a quick glance first
    DiskDev dev(d);
    progress_step("samples");
    if (dev.ok()) seen = take_snapshot(dev, Level(Level::Random, 256), c.o.seed, [](uint64_t, uint64_t) { return !progress_cancelled(); }, volume_positions(d),
                                       [](uint64_t, const uint8_t * p, unsigned n) { return !p || classify(p, n) != CLS_DATA; }).n_data > 0;
  }
  // Cancelled while only reading: then nothing must be written any more, not even a little
  if (progress_cancelled()) { c.a.message = L("cancelled", "abgebrochen"); return false; }
  // An erase method that was accepted before, or test data that is gone: then the drive was not empty by itself
  bool untouched = c.r.test.samples.empty() || c.r.test.removed;
  for (const auto & x : c.r.attempts) if (&x != &c.a && x.command_ok) untouched = false;
  auto nothing_to_do = [&] {
    c.a.skipped = end;
    c.r.already_empty = untouched;
    c.a.message = L("the whole drive was read and is empty, nothing was written", "das ganze Laufwerk wurde gelesen und ist leer, es wurde nichts geschrieben");
    return true;
  };
  // Verification level full: all of it has just been read, and nobody else had a try since then
  if (c.r.attempts.size() <= 1 && c.o.sparse() && c.r.have_before && c.r.before.level.is(Level::Full) && !c.r.before.n_data && !c.r.before.n_unreadable && untouched) return nothing_to_do();
  if (c.o.sparse() && !seen) {
    progress_step("read");
    out("  %s\n", L("No data seen so far: the drive is searched from the beginning, only from the first data on it is overwritten", "Bisher keine Daten gesehen: Das Laufwerk wird von vorne durchsucht, überschrieben wird erst ab den ersten Daten"));
    DiskDev dev(d);
    if (!dev.ok()) c.a.log.push_back(std::string(L("could not be read, overwriting everything: ", "nicht lesbar, es wird alles überschrieben: ")) + err_str(dev.err));
    else {
      double last = 0;
      bool cancelled = false;
      auto prog = [&](uint64_t n, uint64_t) {
        const double t = now_s();
        if (t - last >= 1) { last = t; progress_line(L("reading", "lesen"), n, d.size, t - t0, READ_WARMUP_S); }
        cancelled = progress_cancelled();
        return !cancelled;
      };
      const Snapshot s = take_snapshot(dev, Level::Full, 0, prog, {}, [](uint64_t, const uint8_t * p, unsigned n) {
        for (unsigned o = 0; p && o < n; o += 4096) { const uint8_t x = classify(p + o, std::min(4096u, n - o)); if (x != CLS_ZERO && x != CLS_FF) return false; }
        return p != nullptr;
      });
      if (cancelled || progress_cancelled()) { status_end(); c.a.message = L("cancelled while searching for data, nothing was written", "beim Suchen nach Daten abgebrochen, es wurde nichts geschrieben"); return false; }
      from = first_not_empty(s, d.size);
      c.a.skipped = std::min(from, end);
      if (from >= end) {
        status_end();
        return nothing_to_do();
      }
      status_end();
      out("  %s\n", fmt(L("Data found after %s: overwriting starts here", "Daten nach %s gefunden: Ab hier wird überschrieben"), size_str(from).c_str()).c_str());
      // Compared afterwards like all the others: now there is something to prove
      if (c.r.have_before) add_place(dev, c.r.before, from, (unsigned)std::min<uint64_t>(4u << 20, end - from));
      c.a.log.push_back(fmt(L("the first %s are empty and were not overwritten, first data at byte %llu", "die ersten %s sind leer und wurden nicht überschrieben, erste Daten bei Byte %llu"),
                            size_str(from).c_str(), (unsigned long long)from));
    }
  }
  const unsigned np = (unsigned)c.o.passes.size();
  const uint64_t part = end - from, total = from + part * np;
  const double w0 = now_s();
  if (!from && np == 1) out("  %s\n", L("The whole drive is being overwritten", "Das ganze Laufwerk wird überschrieben"));
  for (unsigned i = 0; i < np; i++) {
    if (progress_cancelled()) { status_end(); c.a.message = L("cancelled", "abgebrochen"); return false; }
    const Pass & p = c.o.passes[i];
    uint64_t done = 0;
    std::string err;
    std::vector<BadRange> bad;
    const double tp = now_s();
    const std::string what = np == 1 ? std::string(L("overwrite", "überschreiben")) : fmt(L("pass %u/%u (%s)", "Durchgang %u/%u (%s)"), i + 1, np, pass_name(p).c_str());
    progress_step("write", i + 1, np);
    if (np > 1) out("  %s\n", fmt(L("Pass %u of %u (%s) is running", "Durchgang %u von %u (%s) läuft"), i + 1, np, pass_name(p).c_str()).c_str());
    const bool ok = os_write_pass(d, from, p, c.o.seed + i, [&](uint64_t n) {
      progress_line(what.c_str(), from + part * i + n, total, now_s() - t0);
      return !progress_cancelled();
    }, done, err, bad) && done + range_bytes(bad) >= part;
    c.a.written += done;
    if (ok && !bad.empty()) {              // if not: "the rest still holds the old data" says it all
      status_end();
      if (!err.empty() && c.a.bad.empty()) c.a.log.push_back(err);
      c.a.bad.insert(c.a.bad.end(), bad.begin(), bad.end());
      c.a.bad = join_ranges(c.a.bad);
    }
    const double s = now_s() - tp;
    if (np > 1)
      c.a.log.push_back(fmt(L("pass %u of %u (%s): %s, %s, %.0f MB/s", "Durchgang %u von %u (%s): %s, %s, %.0f MB/s"), i + 1, np, pass_name(p).c_str(),
                            ok ? L("completed", "abgeschlossen") : (err.empty() ? L("incomplete", "unvollständig") : err.c_str()), duration_str(s).c_str(), s > 0 ? done / 1e6 / s : 0.0));
    if (!ok) { status_end(); c.a.message = progress_cancelled() ? fmt(L("cancelled, %s written", "abgebrochen, %s geschrieben"), size_str(c.a.written).c_str()) : err.empty() ? L("incomplete", "unvollständig") : err; return false; }
    c.a.passes_done++;
  }
  status_end();
  const double s = now_s() - w0;
  c.a.message = fmt(L("%s written, %.0f MB/s", "%s geschrieben, %.0f MB/s"), size_str(c.a.written).c_str(), s > 0 ? c.a.written / 1e6 / s : 0.0);
  if (np > 1) c.a.message += fmt(L(", %u passes: %s", ", %u Durchgänge: %s"), np, passes_name(c.o.passes).c_str());
  if (!c.a.bad.empty()) {
    c.a.message += fmt(L("; not writable: %s", "; nicht beschreibbar: %s"), size_str(range_bytes(c.a.bad)).c_str());
    for (size_t i = 0; i < c.a.bad.size(); i++) {
      if (i == 100) { c.a.log.push_back(fmt(L("... and %zu more places", "... und %zu weitere Stellen"), c.a.bad.size() - i)); break; }
      c.a.log.push_back(L("not writable: ", "nicht beschreibbar: ") + where(c.a.bad[i].off, c.a.bad[i].len));
    }
  }
  return true;
}

static bool wait_nvme_sanitize(Ctx & c);

// "Accepted" is not "done": the IOCTL may return while the drive is still busy, so for NVMe
// wait until the sanitize status says so
static bool m_reinit(Ctx & c, int method)
{
  std::string msg;
  bool ok = with_ticker(L("drive is erasing", "Laufwerk löscht"), [&] { return reinit_media(c.d, method, 6 * 3600, msg); });
  c.a.message = msg;
  if (ok && c.d.is_nvme() && method != 0) ok = wait_nvme_sanitize(c);
  return ok;
}

static bool m_scsi_sanitize(Ctx & c, int sa)
{
  std::string msg;
  bool ok = with_ticker(L("drive is erasing", "Laufwerk löscht"), [&] { return scsi_sanitize(c.d, sa, 6 * 3600, msg); });
  c.a.message = msg;
  if (ok && c.d.is_nvme()) ok = wait_nvme_sanitize(c);
  return ok;
}

// Waits for an NVMe sanitize to finish (Sanitize Status log page 0x81).
// Returns false if it failed; sets status_unknown if the log cannot be read.
static bool wait_nvme_sanitize(Ctx & c)
{
  double t0 = now_s();
  bool shown = false;
  for (int bad = 0;;) {
    uint8_t log[512];
    if (!nvme_sanitize_log(c.d, log)) {
      if (++bad < 6) { sleep_ms(5000); continue; }
      c.a.status_unknown = true;
      c.a.stop_if_unverified = true;   // with --verify none: do not start another method on a busy drive
      c.a.log.push_back(L("sanitize status not readable - completion not confirmed by the drive",
                          "Sanitize-Status nicht lesbar - Abschluss vom Laufwerk nicht bestätigt"));
      return true;
    }
    bad = 0;                           // only counts failures in a row
    unsigned sprog = le16(log), sstat = le16(log + 2) & 7;
    if (sstat != 2) {
      if (shown) status_end();
      c.a.log.push_back(fmt("Sanitize Status SSTAT=%u (%s)", sstat,
                            sstat == 1 ? L("completed", "abgeschlossen") : sstat == 3 ? L("FAILED", "FEHLGESCHLAGEN") :
                            sstat == 4 ? L("completed without deallocation", "abgeschlossen ohne Freigabe") : L("never sanitized", "nie ausgeführt")));
      if (sstat == 0) {   // "never sanitized" after a sanitize was accepted: not confirmed by the drive
        c.a.status_unknown = true;
        c.a.log.push_back(L("the drive reports no sanitize - completion not confirmed, only the verification can show the result",
                            "das Laufwerk meldet kein Sanitize - Abschluss nicht bestätigt, nur die Prüfung kann das Ergebnis zeigen"));
      }
      return sstat != 3;
    }
    shown = true;
    sanitize_progress(sprog, now_s() - t0);
    if (now_s() - t0 > 24 * 3600) {
      c.a.stop = true;
      c.a.status_unknown = true;
      c.a.message = L("sanitize did not finish within 24 hours", "Sanitize nicht innerhalb von 24 Stunden beendet");
      return false;
    }
    sleep_ms(5000);
  }
}

// Schroedinger's erase: the kernel gave up waiting (Linux: EINTR), but the drive may have started
// anyway. Do not poke it with another command
static bool nvme_maybe_running(Ctx & c, const NvmeResult & r)
{
  if (!r.timed_out) return false;
  c.a.stop = true;
  c.a.status_unknown = true;
  c.a.message = L("no answer in time - the drive may still be erasing", "keine rechtzeitige Antwort - das Laufwerk löscht evtl. noch");
  return true;
}

static bool m_nvme_sanitize(Ctx & c, int sanact)
{
  NvmeResult r = nvme_admin(c.d, 0x84, 0, (uint32_t)sanact, 60);
  if (nvme_maybe_running(c, r)) return false;
  if (!r.sent) { c.a.message = L("not sent: ", "nicht gesendet: ") + err_str(r.err); return false; }
  if (r.status) { c.a.message = L("rejected by the drive: ", "vom Laufwerk abgelehnt: ") + nvme_status_str(r.status); return false; }
  bool ok = wait_nvme_sanitize(c);
  if (c.a.message.empty() || ok) c.a.message = ok ? L("completed", "abgeschlossen") : L("sanitize failed", "Sanitize fehlgeschlagen");
  return ok;
}

static bool m_nvme_format(Ctx & c, bool crypto)
{
  uint8_t idc[4096], idn[4096];
  const uint32_t own = c.d.nvme.nsid ? c.d.nvme.nsid : 1;
  if (!nvme_identify(c.d, 1, 0, idc) || !nvme_identify(c.d, 0, own, idn)) { c.a.message = L("NVMe Identify failed", "NVMe Identify fehlgeschlagen"); return false; }
  if (le32(idc + 516) > 1 && (!c.d.nvme.nsid || !c.d.nvme.single_ns)) { c.a.message = L("several namespaces - no command sent", "mehrere Namensbereiche - kein Befehl gesendet"); return false; }
  uint8_t fna = idc[524], flbas = idn[26], dps = idn[29];
  uint32_t cdw10 = (flbas & 0x0f) | (flbas & 0x10) | ((uint32_t)(dps & 7) << 5) | ((uint32_t)((dps >> 3) & 1) << 8) |
                   ((uint32_t)(crypto ? 2 : 1) << 9) | ((uint32_t)((flbas >> 5) & 3) << 12);   // 12-13: formats 16 and up
  uint32_t nsid = (fna & 1) ? 0xffffffff : own;
  c.a.log.push_back(fmt("Format NVM NSID=0x%08x CDW10=0x%08x", (unsigned)nsid, (unsigned)cdw10));
  NvmeResult r = with_ticker(L("drive is erasing", "Laufwerk löscht"), [&] { return nvme_admin(c.d, 0x80, nsid, cdw10, 3600); });
  if (nvme_maybe_running(c, r)) return false;
  if (!r.sent) { c.a.message = L("not sent: ", "nicht gesendet: ") + err_str(r.err); return false; }
  c.a.message = r.status ? L("rejected by the drive: ", "vom Laufwerk abgelehnt: ") + nvme_status_str(r.status) : L("completed", "abgeschlossen");
  return !r.status;
}

static bool m_ata_sanitize(Ctx & c, bool crypto)
{
  uint16_t feature = crypto ? 0x0011 : 0x0012;
  uint64_t lba = crypto ? 0x43727970ULL : 0x426B4572ULL;   // magic words the spec wants in the LBA field: ASCII "Cryp" / "BkEr"
  // First ask for the sanitize status: if the adapter cannot return it, completion could
  // never be seen - then the method is skipped before anything is started
  {
    AtaResult s0 = ata_cmd(c.d, 0xB4, 0x0000, 0, 0, true, 0, nullptr, 0, 10, c.sat);   // SANITIZE STATUS EXT
    if (!s0.sent) { c.a.message = L("sanitize status not readable - not started: ", "Sanitize-Status nicht lesbar - nicht gestartet: ") + err_str(s0.err); return false; }
    if (!s0.upper_regs) {   // also if the adapter rejects the status command
      c.a.message = L("the adapter returns no sanitize status (completion would not be visible) - not started",
                      "der Adapter liefert keinen Sanitize-Status (das Ende wäre nicht erkennbar) - nicht gestartet");
      return false;
    }
    if (s0.prev[1] & 0x40) {
      c.a.stop = true;
      c.a.message = L("a sanitize is already running on the drive - not started; let it finish (the drive continues after a power cycle)",
                      "auf dem Laufwerk läuft bereits ein Sanitize - nicht gestartet; abwarten, bis es fertig ist (läuft auch nach dem Aus- und Einschalten weiter)");
      return false;
    }
  }
  AtaResult r = with_ticker(L("drive is erasing", "Laufwerk löscht"), [&] { return ata_cmd(c.d, 0xB4, feature, 0, lba, true, 0, nullptr, 0, 60, c.sat); });
  c.a.message = ata_res_str(r);
  if (r.sent && (r.status & 1)) return false;
  if (!r.sent) {
    // e.g. a timeout: the drive may have started anyway - ask before trying another method
    AtaResult s1 = ata_cmd(c.d, 0xB4, 0x0000, 0, 0, true, 0, nullptr, 0, 10, c.sat);
    if (!s1.sent || !s1.upper_regs) { c.a.stop = true; c.a.status_unknown = true; return false; }
    if (!(s1.prev[1] & 0x40)) return false;
  }
  double t0 = now_s();
  int unsent = 0, noinfo = 0;
  for (int polls = 0;; polls++) {
    AtaResult s = ata_cmd(c.d, 0xB4, 0x0000, 0, 0, true, 0, nullptr, 0, 10, c.sat);   // SANITIZE STATUS EXT
    if (!s.sent) {
      // nobody home: do not keep knocking for 24 hours, and do not start the next method
      // while a sanitize may still be running
      if (++unsent >= 12) {
        status_end();
        c.a.status_unknown = true;
        c.a.stop = true;
        c.a.message = L("sanitize status repeatedly not readable - stopped; the drive may still be erasing (it continues after a power cycle)",
                        "Sanitize-Status wiederholt nicht lesbar - abgebrochen; das Laufwerk löscht evtl. noch (auch nach dem Aus- und Einschalten)");
        return false;
      }
    } else if (!s.upper_regs) {   // also a single rejected poll (e.g. after a bus reset)
      unsent = 0;
      // the adapter returns no (complete) ATA registers: progress and completion are not visible
      if (++noinfo >= 3) {
        status_end();
        c.a.status_unknown = true;
        c.a.stop = true;
        c.a.message = L("the adapter returns no sanitize status - completion not confirmed; stopped so that no further command interrupts a running sanitize",
                        "der Adapter liefert keinen Sanitize-Status - Abschluss nicht bestätigt; abgebrochen, damit kein weiterer Befehl ein laufendes Sanitize stört");
        return false;
      }
    } else {
      unsent = 0;
      noinfo = 0;
      unsigned cnt_hi = s.prev[1];
      unsigned prog = s.cur[2] | (s.cur[3] << 8);
      if (cnt_hi & 0x80) { status_end(); c.a.message = L("completed", "abgeschlossen"); return true; }
      if (!(cnt_hi & 0x40) && ((s.status & 1) || polls >= 3)) { status_end(); c.a.message = L("sanitize failed", "Sanitize fehlgeschlagen"); return false; }
      sanitize_progress(prog, now_s() - t0);
    }
    if (now_s() - t0 > 24 * 3600) {
      status_end();
      c.a.stop = true;
      c.a.status_unknown = true;
      c.a.message = L("sanitize did not finish within 24 hours", "Sanitize nicht innerhalb von 24 Stunden beendet");
      return false;
    }
    sleep_ms(5000);
  }
}

static bool m_ata_secure_erase(Ctx & c, bool enhanced)
{
  uint16_t w[256];
  if (!ata_identify(c.d, w, c.sat) || !ata_identify_plausible(w)) { c.a.message = L("ATA IDENTIFY failed or not plausible - no command sent", "ATA IDENTIFY fehlgeschlagen oder nicht plausibel - kein Befehl gesendet"); return false; }
  AtaInfo a;
  parse_ata_identify(w, a);
  if (!a.sec_supported) { c.a.message = L("security feature set not supported", "Security-Funktionen nicht unterstützt"); return false; }
  if (a.sec_frozen) { c.a.message = L("drive is frozen - no command sent", "Laufwerk ist eingefroren - kein Befehl gesendet"); return false; }
  if (a.sec_enabled || a.sec_locked) { c.a.message = L("a password is already set - no command sent", "es ist bereits ein Passwort gesetzt - kein Befehl gesendet"); return false; }
  if (a.sec_count_expired) { c.a.message = L("password attempt counter expired - power cycle the drive first", "Zähler für Passwortversuche abgelaufen - Laufwerk zuerst aus- und wieder einschalten"); return false; }

  // StorAHCI in WinPE insists on Microsoft's fixed password (see erase.h)
  std::string pw = c.o.password;
  if (c.winpe && !c.sat && !strcasecmp(c.d.driver.c_str(), "storahci")) {
    pw = WINPE_ATA_PASSWORD;
    c.a.log.push_back(L("WinPE with StorAHCI: Microsoft's fixed password is used", "WinPE mit StorAHCI: Das feste Microsoft-Passwort wird verwendet"));
  }
  c.a.password = pw;
  out("  %s \"%s\"\n", L("temporary user password (to unlock the drive if it stays locked):",
                         "vorübergehendes Benutzerpasswort (zum Entsperren, falls das Laufwerk gesperrt bleibt):"), pw.c_str());
  unsigned minutes = enhanced ? a.erase_enh_min : a.erase_min;
  if (!minutes) minutes = (unsigned)std::min<uint64_t>(10 * 24 * 60, c.d.size / 50000000ull / 60 + 1);   // unknown: estimate 50 MB/s
  // Twice the time the drive asks for, but not more than a day, unless the drive itself wants more: a big
  // hard disk needs more than 24 hours, and a timeout in the middle of it leaves a locked drive.
  // 20 days, because Linux counts the milliseconds in an int
  const unsigned timeout = std::min(20u * 24 * 60, std::max({ 30u, std::min(24u * 60, minutes * 2 + 15), minutes + minutes / 4 + 60 })) * 60;

  uint8_t pwb[512] = {};
  memcpy(pwb + 2, pw.data(), std::min<size_t>(32, pw.size()));   // word 0 = 0: user password, level high
  AtaResult r1 = ata_cmd(c.d, 0xF1, 0, 1, 0, false, 2, pwb, 512, 10, c.sat);
  c.a.log.push_back("SECURITY SET PASSWORD: " + ata_res_str(r1));
  // The password must be gone at the end; otherwise unlock and remove it. If the state cannot
  // be read, assume the worst: a drive locked with a forgotten password is a paperweight.
  // Returns false if it may still be there
  auto remove_password = [&](bool known, AtaInfo b) {
    if (!known || b.sec_locked) {
      AtaResult u = ata_cmd(c.d, 0xF2, 0, 1, 0, false, 2, pwb, 512, 10, c.sat);
      c.a.log.push_back("SECURITY UNLOCK: " + ata_res_str(u));
    }
    AtaResult r4 = ata_cmd(c.d, 0xF6, 0, 1, 0, false, 2, pwb, 512, 10, c.sat);
    c.a.log.push_back("SECURITY DISABLE PASSWORD: " + ata_res_str(r4));
    uint16_t w2[256];
    known = ata_identify(c.d, w2, c.sat);
    if (known) parse_ata_identify(w2, b);
    if (known && !b.sec_enabled && !b.sec_locked) return true;
    if (!known) { c.a.stop = true; c.a.status_unknown = true; }   // drive does not answer: may still be erasing
    c.a.password_left = true;
    out("  %s \"%s\"\n", known ? L("WARNING: the drive still has a password set:", "WARNUNG: Auf dem Laufwerk ist weiterhin ein Passwort gesetzt:")
                                : L("WARNING: security state unknown, a password may still be set:", "WARNUNG: Sicherheitszustand unbekannt, evtl. ist noch ein Passwort gesetzt:"),
        pw.c_str());
    return false;
  };
  if (!r1.sent || (r1.status & 1)) {
    c.a.message = "SECURITY SET PASSWORD: " + ata_res_str(r1);
    // "Failed" may also mean that only the answer got lost (timeout, USB bridge). Then the password is set, and
    // nobody would notice before the next power cycle
    uint16_t wp[256];
    AtaInfo now;
    const bool known = ata_identify(c.d, wp, c.sat);
    if (known) parse_ata_identify(wp, now);
    if (!known || now.sec_enabled || now.sec_locked) remove_password(known, now);
    return false;
  }
  uint8_t eu[512] = {};
  eu[0] = enhanced ? 0x02 : 0x00;
  memcpy(eu + 2, pw.data(), std::min<size_t>(32, pw.size()));
  // PREPARE has to be the very last command before the erase, or the drive says no. Windows and the driver talk
  // to it as well, and sometimes they get a word in between. So if it says no at once, ask again
  AtaResult r3;
  bool ok = false;
  for (int i = 1; i <= 3; i++) {
    AtaResult r2 = ata_cmd(c.d, 0xF3, 0, 0, 0, false, 0, nullptr, 0, 10, c.sat);
    c.a.log.push_back("SECURITY ERASE PREPARE: " + ata_res_str(r2));
    const double t = now_s();
    r3 = with_ticker(L("drive is erasing", "Laufwerk löscht"), [&] { return ata_cmd(c.d, 0xF4, 0, 1, 0, false, 2, eu, 512, timeout, c.sat); });
    const double took = now_s() - t;
    ok = r3.sent && !(r3.status & 0x21);             // ERR or DF (device fault)
    if (ok || !r3.sent || took > 10 || i == 3) break;
    c.a.log.push_back(fmt(L("SECURITY ERASE UNIT, attempt %d: %s, after %.1f s, time limit %u s", "SECURITY ERASE UNIT, Versuch %d: %s, nach %.1f s, Zeitlimit %u s"), i, ata_res_str(r3).c_str(), took, timeout));
    // Only if the password is not to blame: after five wrong ones the drive wants to be switched off and on
    uint16_t wi[256];
    AtaInfo now;
    if (!ata_identify(c.d, wi, c.sat)) break;
    parse_ata_identify(wi, now);
    if (!now.sec_enabled || now.sec_locked || now.sec_frozen || now.sec_count_expired) break;
    sleep_ms(1000);
  }
  c.a.message = "SECURITY ERASE UNIT: " + ata_res_str(r3);
  uint16_t w2[256];
  AtaInfo b;
  const bool known = ata_identify(c.d, w2, c.sat);
  if (known) parse_ata_identify(w2, b);
  if (!ok || !known || b.sec_enabled || b.sec_locked) {
    // A completed erase removes the password itself; if it is still set, the erase did not finish
    if (ok && known) {
      ok = false;
      c.a.message += L(" - password still set afterwards, erase not completed", " - Passwort danach noch gesetzt, Löschen nicht abgeschlossen");
    }
    if (!remove_password(known, b)) return false;
  }
  return ok;
}

static bool run_method(Ctx & c)
{
  switch (c.a.method) {
    case Method::ReinitCrypto: return m_reinit(c, 2);
    case Method::ReinitBlock: return m_reinit(c, 1);
    case Method::ReinitDefault: return m_reinit(c, 0);
    case Method::ScsiSanitizeCrypto: return m_scsi_sanitize(c, 0x03);
    case Method::ScsiSanitizeBlock: return m_scsi_sanitize(c, 0x02);
    case Method::NvmeSanitizeCrypto: return m_nvme_sanitize(c, 4);
    case Method::NvmeSanitizeBlock: return m_nvme_sanitize(c, 2);
    case Method::NvmeFormatCrypto: return m_nvme_format(c, true);
    case Method::NvmeFormatUser: return m_nvme_format(c, false);
    case Method::AtaSanitizeCrypto: return m_ata_sanitize(c, true);
    case Method::AtaSanitizeBlock: return m_ata_sanitize(c, false);
    case Method::AtaSecureEraseEnh: return m_ata_secure_erase(c, true);
    case Method::AtaSecureErase: return m_ata_secure_erase(c, false);
    case Method::SatSanitizeBlock: c.sat = true; return m_ata_sanitize(c, false);
    case Method::SatSecureEraseEnh: c.sat = true; return m_ata_secure_erase(c, true);
    case Method::SatSecureErase: c.sat = true; return m_ata_secure_erase(c, false);
    case Method::SatSanitizeCrypto: c.sat = true; return m_ata_sanitize(c, true);
    case Method::Overwrite: return m_overwrite(c);
    default: return false;
  }
}

// ---------------------------------------------------------------------------

// Start of every volume (file system structures, e.g. NTFS boot sector and MFT area)
std::vector<uint64_t> volume_positions(const Drive & d)
{
  std::vector<uint64_t> r;
  for (const auto & v : d.volumes) {
    r.push_back(v.offset);
    if (v.size > 8ull << 20) r.push_back(v.offset + (4ull << 20));
  }
  return r;
}

static Snapshot snapshot(const Drive & d, Level level, uint64_t seed, const Snapshot * like, const char * what)
{
  DiskDev dev(d);
  if (!dev.ok()) { out("  %s: %s\n", what, err_str(dev.err).c_str()); return Snapshot(); }
  double t0 = now_s(), last = 0;
  auto prog = [&](uint64_t done, uint64_t total) {
    double t = now_s();
    if (t - last >= 1 || done == total) { last = t; progress_line(what, done, total, t - t0, READ_WARMUP_S); }
    return !progress_cancelled();
  };
  Snapshot s = like ? take_snapshot_like(dev, *like, prog) : take_snapshot(dev, level, seed, prog, volume_positions(d));
  status_end();
  return s;
}

CheckResult check_drive(const Drive & d, bool smart, Level level, uint64_t seed)
{
  CheckResult r;
  DiskDev dev(d);
  if (!dev.ok()) { out("  %s\n", err_str(dev.err).c_str()); return r; }
  const double t0 = now_s();
  std::mutex mx;
  bool known = false;
  uint64_t extra = 0;                    // read after the first data was found
  double last = 0;
  auto prog = [&](uint64_t done, uint64_t total) {
    const double t = now_s();
    if (t - last >= 1 || done == total) { last = t; progress_line(L("reading", "lesen"), done, total, t - t0, READ_WARMUP_S); }
    if (progress_cancelled()) r.cancelled = true;
    return !r.cancelled;
  };
  bool stop_early = smart, whole = false;
  auto look = [&](uint64_t off, const uint8_t * p, unsigned n) {
    if (!p) return true;
    Evidence e;
    e.size = d.size;
    look_at(e, off, p, n);
    std::lock_guard<std::mutex> g(mx);
    add(r.e, e);
    if (whole && !r.e.harmless()) extra += n;
    if (stop_early && (enough(r.e) || extra >= 256ull << 20)) known = true;
    return !known;
  };
  progress_step("samples");
  r.s = take_snapshot(dev, smart ? Level(Level::Random, 1024) : level, seed, prog, volume_positions(d), look);
  r.bytes = r.s.bytes;
  r.complete = !smart && level.is(Level::Full) && !r.cancelled && !r.s.n_unreadable;
  // Nothing found, only a partition table, or only the pattern of an erase program: only now it is worth reading
  // everything. Old data likes to sit behind those. Not if nothing at all could be read
  if (smart && !r.cancelled && r.e.harmless() && r.s.n_unreadable < r.s.cls.size()) {
    out("  %s\n", r.e.used() ? L("No real data so far: reading the whole drive", "Bisher keine echten Daten: Das ganze Laufwerk wird gelesen") : L("Nothing found so far: reading the whole drive", "Bisher nichts gefunden: Das ganze Laufwerk wird gelesen"));
    progress_step("all");
    whole = true;
    r.e = Evidence();
    r.s = take_snapshot(dev, Level::Full, seed, prog, {}, look);
    r.bytes += r.s.bytes;
    r.complete = !r.cancelled && !known && !r.s.n_unreadable;
  }
  status_end();
  r.j = judge(r.e, r.complete);
  r.seconds = now_s() - t0;
  return r;
}

const char * check_verdict(const CheckResult & r)
{
  // Data is data, also if somebody has cancelled afterwards
  return r.e.used() ? "data" : r.cancelled ? "cancelled" : all_empty(r.s) ? "empty" : "unreadable";
}

static std::string where(uint64_t off, uint64_t len)
{
  return fmt(L("%s at %s (byte %llu)", "%s bei %s (Byte %llu)"), size_str(len).c_str(), size_str(off).c_str(), (unsigned long long)off);
}

const char * scan_content(const SurfaceResult & r, const CheckResult & c)
{
  return c.e.used() ? "data" : r.complete() && r.bad.empty() && c.e.empty ? "empty" : "unknown";
}

std::string content_text(const SurfaceResult & r, const CheckResult & c)
{
  const std::string v = scan_content(r, c);
  return v == "data" ? judgement_text(c.j, c.e) : v == "empty" ? L("the drive is empty", "das Laufwerk ist leer") : L("no data found so far, but not everything was read", "bis dahin keine Daten gefunden, aber es wurde nicht alles gelesen");
}

SurfaceResult scan_drive(const Drive & d, CheckResult & content)
{
  DiskDev dev(d);
  if (!dev.ok()) { out("  %s\n", err_str(dev.err).c_str()); return SurfaceResult(); }
  const double t0 = now_s();
  double last = 0;
  unsigned told = 0;
  progress_step("scan");
  auto prog = [&](uint64_t done, uint64_t total) {
    const double t = now_s();
    if (t - last >= 1 || done == total) { last = t; progress_line(L("reading", "lesen"), done, total, t - t0, READ_WARMUP_S); }
    return !progress_cancelled();
  };
  auto found = [&](const BadRange & x) {
    if (told++ >= 20) return;
    status_end();
    out("  %s: %s\n", L("not readable", "nicht lesbar"), told == 20 ? "..." : where(x.off, x.len).c_str());
  };
  ScanLimits lim;
  // Everything is read anyway, so have a look at what is there
  std::mutex mx;
  content = CheckResult();
  content.e.size = d.size;
  lim.look = [&](uint64_t off, const uint8_t * p, unsigned n) {
    Evidence e;
    e.size = d.size;
    look_at(e, off, p, n);
    std::lock_guard<std::mutex> g(mx);
    add(content.e, e);
  };
  lim.rechecking = [] { status_end(); out("  %s\n", L("Reading suspicious places again", "Auffällige Stellen erneut lesen")); progress_step("recheck"); };
  SurfaceResult r = scan_surface(dev, prog, found, lim);
  status_end();
  content.bytes = r.good;
  content.complete = r.complete() && r.bad.empty();
  content.cancelled = r.cancelled;
  content.seconds = r.seconds;
  content.j = judge(content.e, content.complete);
  return r;
}

std::string surface_text(const SurfaceResult & r)
{
  const std::string v = surface_verdict(r);
  if (v == "no_errors") return L("NO ERRORS: every sector could be read", "KEINE FEHLER: Alle Sektoren konnten gelesen werden");
  if (v == "weak_places") return L("READABLE, but with suspicious places", "LESBAR, aber mit auffälligen Stellen");
  if (v == "read_errors") return L("READ ERRORS: not every sector could be read", "LESEFEHLER: Nicht alle Sektoren konnten gelesen werden");
  if (v == "cancelled") return L("CANCELLED, no errors so far", "ABGEBROCHEN, bis dahin keine Fehler");
  return L("NOT READABLE: the drive does not answer (any more)", "NICHT LESBAR: Das Laufwerk antwortet nicht (mehr)");
}

std::vector<std::string> surface_lines(const SurfaceResult & r, const Drive & d)
{
  std::vector<std::string> v;
  v.push_back(fmt(L("%s of %s could be read", "%s von %s konnten gelesen werden"), size_str(r.good).c_str(), size_str(r.size).c_str()));
  if (r.size && !r.complete()) v.push_back(L("The rest was not tested.", "Der Rest wurde nicht geprüft."));
  if (!r.bad.empty()) v.push_back(fmt(L("Not readable: %s, places: %zu", "Nicht lesbar: %s, Stellen: %zu"), size_str(r.bad_bytes).c_str(), r.bad.size()));
  for (size_t i = 0; i < r.bad.size() && i < 20; i++)
    v.push_back("- " + where(r.bad[i].off, r.bad[i].len) + (r.bad[i].exact ? "" : L(", not narrowed down any further", ", nicht weiter eingegrenzt")));
  if (r.bad.size() > 20) v.push_back("- ...");
  auto places = [&](const std::vector<uint64_t> & p) {
    std::string s;
    for (size_t i = 0; i < p.size() && i < 10; i++) s += (i ? "; " : "") + size_str(p[i]);
    return s + (p.size() > 10 ? "; ..." : "");
  };
  if (!r.recovered.empty()) v.push_back(fmt(L("Only readable when tried again: %zu places (%s)", "Erst beim Wiederholen lesbar: %zu Stellen (%s)"), r.recovered.size(), places(r.recovered).c_str()));
  if (!r.slow.empty()) v.push_back(fmt(L("Suspiciously slow: %zu places (%s)", "Auffallend langsam: %zu Stellen (%s)"), r.slow.size(), places(r.slow).c_str()));
  if (!r.bad.empty()) v.push_back(L("Save what is still needed, and do not trust this drive any more.", "Alles sichern, was noch gebraucht wird, und dem Laufwerk nicht mehr vertrauen."));
  else if (!r.recovered.empty() || !r.slow.empty()) v.push_back(L("This can be a beginning defect, but also the cable or the USB adapter. Test again with another one.", "Das kann ein beginnender Defekt sein, aber auch am Kabel oder USB-Adapter liegen. Mit einem anderen noch einmal prüfen."));
  if (r.size && !surely_hard_disk(d)) v.push_back(L("SSDs and USB sticks do not look into their memory chips for deleted areas. Only areas in use are really tested.", "SSDs und USB-Sticks sehen für gelöschte Bereiche nicht in den Speicherchips nach. Wirklich geprüft sind nur die belegten Bereiche."));
  return v;
}

static void print_comparison(const Comparison & c)
{
  out("  %s: %llu, %s %llu, %s %llu, %s %llu%s\n", L("checked blocks", "geprüfte Blöcke"), (unsigned long long)c.subblocks,
      L("with data before", "vorher mit Daten"), (unsigned long long)c.data_before,
      L("empty now", "jetzt leer"), (unsigned long long)c.empty_after,
      L("changed", "verändert"), (unsigned long long)c.changed_after,
      c.unchanged_data ? fmt(L(", UNCHANGED %llu", ", UNVERÄNDERT %llu"), (unsigned long long)c.unchanged_data).c_str() : "");
  if (c.unreadable_after) out("  %s: %llu\n", L("UNREADABLE afterwards", "danach NICHT LESBAR"), (unsigned long long)c.unreadable_after);
  if (c.unverifiable) out("  %s: %llu\n", L("unreadable before, data afterwards (cannot be judged)", "vorher nicht lesbar, danach Daten (nicht beurteilbar)"), (unsigned long long)c.unverifiable);
}

Msg forced_method_problem(const Drive & d, const EraseOptions & o)
{
  for (Method m : o.methods) {
    std::string why;
    if (!method_allowed(d, m, why))
      return Msg("method_not_allowed", fmt(L("Method %s is not allowed for this drive: %s", "Verfahren %s ist für dieses Laufwerk nicht zulässig: %s"), method_id(m), why.c_str()), { method_id(m) });
  }
  return Msg();
}

bool hold_before(Method m, const EraseOptions & o, EraseResult & r)
{
  if (m != Method::Overwrite || !o.hold_frozen || r.attempts.empty() || !freeze_blocks_secure_erase(r.drive)) return false;
  r.held = true;
  r.warnings.push_back(Msg("held_frozen", L("Stopped before overwriting: the BIOS has frozen the drive. After unfreezing, ATA Secure Erase can be tried. The drive is not erased yet.",
                                            "Vor dem Überschreiben angehalten: Das BIOS hat das Laufwerk eingefroren. Nach dem Auftauen kann ATA Secure Erase versucht werden. Das Laufwerk ist noch nicht gelöscht.")));
  return true;
}

void warn_forced(const EraseOptions & o, EraseResult & r)
{
  if (!o.forced || r.used < 0 || r.attempts[(size_t)r.used].method != Method::Overwrite || r.already_empty || !(r.plan.own_erase || r.plan.frozen_matters) || r.drive.ata.rpm > 1) return;
  r.warnings.push_back(Msg("overwrite_forced", L("The drive was overwritten as chosen, although it has an erase function of its own. Overwriting does not reach the spare areas of SSDs.",
                                                 "Das Laufwerk wurde wie gewählt überschrieben, obwohl es eine eigene Löschfunktion hat. Überschreiben erreicht die Reservebereiche von SSDs nicht.")));
}

const char * erase_verdict(const EraseResult & r, Level verify)
{
  if (r.success)
    return r.already_empty ? "already_empty" : verify.is(Level::None) ? "erased_unverified" : r.used >= 0 && r.attempts[(size_t)r.used].cmp.meaningful ? "erased" : "erased_unproven";
  // Completed, but the verification never came to an end. If it did, it has found data, or there would
  // be no next method to cancel
  if (r.cancelled) return !r.attempts.empty() && r.attempts.back().command_ok && !r.attempts.back().bad.empty() ? "not_erased" :
                             !r.attempts.empty() && r.attempts.back().command_ok && !r.attempts.back().verified ? "erased_unchecked" : "cancelled";
  return r.refused.empty() ? "not_erased" : "refused";
}

std::string verdict_text(const std::string & v)
{
  if (v == "erased") return L("ERASED and verified", "GELÖSCHT und geprüft");
  if (v == "cancelled") return L("CANCELLED, not erased", "ABGEBROCHEN, nicht gelöscht");
  if (v == "already_empty") return L("ALREADY EMPTY: the whole drive was read, nothing had to be overwritten", "SCHON LEER: Das ganze Laufwerk wurde gelesen, es musste nichts überschrieben werden");
  if (v == "erased_unverified") return L("ERASED (not verified)", "GELÖSCHT (nicht geprüft)");
  if (v == "erased_unproven") return L("ERASE COMPLETED, but not proven: no data was found before erasing", "LÖSCHEN AUSGEFÜHRT, aber nicht nachweisbar: Vorher wurden keine Daten gefunden");
  if (v == "erased_unchecked") return L("ERASE COMPLETED, but not proven: verification cancelled", "LÖSCHEN AUSGEFÜHRT, aber nicht nachgewiesen: Prüfung abgebrochen");
  return L("NOT ERASED", "NICHT GELÖSCHT");
}

bool erase_drive(const Drive & d, const EraseOptions & o, EraseResult & r, VolumeLocks * pre_locks)
{
  r.drive = d;
  r.winpe = is_winpe();
  r.plan = make_plan(d, r.winpe);
  r.started = now_str();
  double t0 = now_s();
  auto finish = [&](bool ok) {
    r.success = ok;
    if (r.already_empty && !surely_hard_disk(d))
      r.warnings.push_back(Msg("empty_trim", L("SSDs, USB sticks and some hard disks can report deleted areas as empty although the data is still there. To be sure, overwrite everything.",
                             "SSDs, USB-Sticks und manche Festplatten können gelöschte Bereiche als leer melden, obwohl die Daten noch da sind. Um sicherzugehen, alles überschreiben.")));
    // Sanitize ignores the freeze, but if it was refused or did not work, Secure Erase would have been the next one
    warn_forced(o, r);
    // The drive offers it, has just accepted the password, and then says no? Behind Intel RST nobody knows what
    // the driver has put in between. The same drive may well do it elsewhere
    if (ON_WINDOWS && d.rst) {
      bool no = false;
      for (const auto & a : r.attempts)
        no |= !a.command_ok && !a.stop && (a.method == Method::SatSecureErase || a.method == Method::SatSecureEraseEnh || a.method == Method::AtaSecureErase || a.method == Method::AtaSecureEraseEnh);
      if (no)
        r.warnings.push_back(Msg("rst_secure_erase", fmt(L("ATA Secure Erase was rejected. The reason may be the Intel RST driver (%s) through which the drive is connected. It may work on Linux, or after switching the storage mode in the BIOS to AHCI (Windows may then no longer start).",
                               "ATA Secure Erase wurde abgelehnt. Der Grund könnte der Intel-RST-Treiber (%s) sein, über den das Laufwerk angebunden ist. Unter Linux funktioniert es möglicherweise, oder nach Umstellen des Speichermodus im BIOS auf AHCI (Windows startet dann evtl. nicht mehr)."), d.driver.c_str()), { d.driver }));
    }
    if (freeze_blocks_secure_erase(d) && !r.cancelled && !r.held) {
      bool failed = false;
      for (size_t i = 0; i < r.attempts.size(); i++) failed |= r.attempts[i].method != Method::Overwrite && (int)i != r.used;
      if (failed)
        r.warnings.push_back(Msg("frozen_secure_erase", L("ATA Secure Erase could not be tried, because the BIOS has frozen the drive. It is possible after unfreezing and also reaches areas that overwriting does not reach.",
                               "ATA Secure Erase konnte nicht versucht werden, weil das BIOS das Laufwerk eingefroren hat. Nach dem Auftauen ist es möglich und erreicht auch Bereiche, die das Überschreiben nicht erreicht.")));
    }
    if (r.test.places && !r.test.removed && ok && o.verify != Level::None && r.used >= 0 && r.attempts[(size_t)r.used].cmp.meaningful)
      r.warnings.push_back(Msg("test_data_gone", fmt(L("The drive was already empty. NoBitsLeft wrote random test data to %u places before erasing; afterwards they were gone.",
                             "Das Laufwerk war schon leer. NoBitsLeft hat vor dem Löschen an %u Stellen zufällige Testdaten geschrieben; danach waren sie weg."), r.test.places), { std::to_string(r.test.places) }));
    if (r.test.removed)
      r.warnings.push_back(Msg("test_data_removed", L("No data was found before erasing. The random test data that NoBitsLeft wrote for the verification has been removed again.",
                             "Vor dem Löschen wurden keine Daten gefunden. Die zufälligen Testdaten, die NoBitsLeft für die Prüfung geschrieben hat, wurden wieder entfernt.")));
    else if (!r.test.samples.empty() && !ok)
      r.warnings.push_back(Msg("test_data_left", L("The random test data that NoBitsLeft wrote before erasing may still be on the drive.",
                             "Die zufälligen Testdaten, die NoBitsLeft vor dem Löschen geschrieben hat, sind evtl. noch auf dem Laufwerk.")));
    r.finished = now_str();
    r.seconds = now_s() - t0;
    return ok;
  };

  // Ends after everything else here. Explorer needs a moment to notice that the file system is gone
  struct Quiet {
    bool on = false;
    void start() { on = true; os_autoplay_pause(); }
    ~Quiet() { if (!on) return; if (ON_WINDOWS) sleep_ms(3000); os_autoplay_resume(); }
  } quiet;
  VolumeLocks locks;
  struct Unlock { VolumeLocks & l; ~Unlock() { unlock_volumes(l); } } unlock{ locks };   // the safety net for exceptions
  if (pre_locks) { locks = *pre_locks; pre_locks->h.clear(); }
  auto reasons = refusal_reasons(d);
  if (!reasons.empty()) { unlock_volumes(locks); r.refused = reasons[0]; return finish(false); }

  std::vector<Method> methods = o.methods.empty() ? r.plan.methods : o.methods;
  if (!o.fallback && methods.size() > 1) methods.resize(1);
  {
    Msg why = forced_method_problem(d, o);
    if (!why.empty()) { unlock_volumes(locks); r.refused = why; return finish(false); }
  }

  r.health_before = read_health(d);

  // Cancelled before the first erase command. The old data is untouched, but an empty drive may now
  // hold our test data (finish() says so)
  // Test data on a drive that is not erased would make an empty drive look like a full one, next time and forever
  auto drop_test_data = [&] {
    if (r.test.samples.empty() || r.test.removed) return;
    Drive chk;
    if (!get_drive(d.num, chk) || !same_drive(chk, d)) return;
    DiskDev dev(chk, true);
    if (dev.ok()) remove_test_data(dev, r.before, r.test);
    out("  %s\n", r.test.removed ? L("test data removed again", "Testdaten wieder entfernt") : L("the test data could not be removed", "die Testdaten ließen sich nicht entfernen"));
  };
  auto cancel_before = [&] {
    drop_test_data();
    unlock_volumes(locks);
    r.cancelled = true;
    r.refused = Msg("cancelled", L("cancelled before anything was erased", "abgebrochen, bevor etwas gelöscht wurde"));
    out("  %s\n", r.refused.c_str());
    return finish(false);
  };
  quiet.start();
  // Volumes: lock and dismount (no manual "clean" needed)
  if ((!d.volumes.empty() || !ON_WINDOWS) && !pre_locks) {   // Linux: also reserves drives without volumes
    out("%s\n", L("Locking volumes:", "Volumes sperren:"));
    std::string why;
    if (!lock_volumes(d, locks, why)) {
      unlock_volumes(locks);
      r.refused = Msg("in_use", why, { why });
      return finish(false);
    }
  }

  // Verification before
  if (o.verify != Level::None) {
    out("%s (%s)\n", L("Reading sample blocks before erasing", "Stichproben vor dem Löschen lesen"), level_name(o.verify));
    if (!progress_phase("before", true)) return cancel_before();
    r.before = snapshot(d, o.verify, o.seed, nullptr, L("before", "vorher"));
    if (r.before.cancelled) return cancel_before();
    // all blocks unreadable before: nothing could be compared afterwards
    r.have_before = !r.before.cls.empty() && r.before.n_unreadable < r.before.cls.size();
    out("  %s %llu, %s %llu, %s %llu\n", L("blocks with data:", "Blöcke mit Daten:"), (unsigned long long)r.before.n_data,
        L("empty:", "leer:"), (unsigned long long)(r.before.n_zero + r.before.n_ff),
        L("unreadable:", "nicht lesbar:"), (unsigned long long)r.before.n_unreadable);
    if (!r.have_before) {
      unlock_volumes(locks);
      r.refused = Msg("unreadable", L("The drive could not be read before erasing (no verification possible).",
                                      "Das Laufwerk konnte vor dem Löschen nicht gelesen werden (keine Prüfung möglich)."));
      return finish(false);
    }
    // An empty drive that would only be overwritten, and only if there is something: then there is nothing to
    // prove by erasing, reading it completely proves more. Test data would only wear it out
    const bool leave = o.sparse() && !methods.empty() && methods[0] == Method::Overwrite;
    if (!r.before.n_data && o.test_data && !leave) {
      out("%s\n", L("No data found: writing random test data, so that erasing can be verified", "Keine Daten gefunden: Testdaten (Zufall) schreiben, damit sich das Löschen prüfen lässt"));
      DiskDev dev(d, true);
      double t1 = now_s(), last = 0;
      if (dev.ok() && progress_phase("before", true))
        r.test = write_test_data(dev, r.before, o.seed, [&](uint64_t done, uint64_t total) {
          const double t = now_s();
          if (t - last >= 0.5) { last = t; progress_line(L("test data", "Testdaten"), done, total, t - t1); }
          return !progress_cancelled();
        });
      status_end();
      if (r.test.places)
        out("  %s\n", fmt(L("%u places, %s; read back correctly: %u places", "%u Stellen, %s; richtig zurückgelesen: %u Stellen"), r.test.places, size_str(r.test.bytes).c_str(), r.test.intact).c_str());
      if (progress_cancelled()) return cancel_before();
      if (!r.test.places || dev.err) {
        const std::string e = err_str(dev.err);
        out("  %s: %s\n", L("could not be written", "nicht schreibbar"), e.c_str());
        r.warnings.push_back(Msg("test_data_failed", fmt(L("Test data could not be written to the empty drive: %s", "Auf das leere Laufwerk ließen sich keine Testdaten schreiben: %s"), e.c_str()), { e }));
      } else if (r.test.intact < r.test.places)
        r.warnings.push_back(Msg("test_data_bad", fmt(L("The drive returned other data than was written at %u of %u places. It may be defective, or have less capacity than it claims.",
                               "Das Laufwerk lieferte an %u von %u Stellen andere Daten zurück als geschrieben. Es ist evtl. defekt oder hat weniger Speicherplatz, als es angibt."),
                               r.test.places - r.test.intact, r.test.places), { std::to_string(r.test.places - r.test.intact), std::to_string(r.test.places) }));
    }
    if (r.have_before && !r.before.n_data && !leave)
      r.warnings.push_back(Msg("no_data_before", L("No data was found before erasing, so the verification cannot show that data was removed.",
                             "Vor dem Löschen wurden keine Daten gefunden; die Prüfung kann daher nicht zeigen, dass Daten entfernt wurden.")));
  }

  if (o.offline) {
    std::string m;
    locks.num = d.num;   // not set yet if the drive has no volumes
    if (set_offline(d.num, true, m)) locks.offline = !d.offline;   // was offline before: leave it so
    out("  %s: %s\n", L("take drive offline", "Laufwerk offline nehmen"), m.c_str());
  }

  for (Method m : methods) {
    Drive chk;
    if (!get_drive(d.num, chk) || !same_drive(chk, d)) {
      r.warnings.push_back(Msg("drive_replaced", L("The drive is no longer the one that was confirmed - stopped.", "Das Laufwerk ist nicht mehr das bestätigte - abgebrochen.")));
      break;
    }
    if (!progress_phase("erase", m == Method::Overwrite, method_id(m))) {
      if (r.attempts.empty()) {
        if (o.offline && locks.offline) { std::string x; set_offline(d.num, false, x); locks.offline = false; }
        return cancel_before();
      }
      r.cancelled = true;
      break;
    }
    if (hold_before(m, o, r)) { out("%s\n", r.warnings.back().c_str()); break; }
    // Its own erase function was refused, so the drive is as empty as before, except for our test data. Without
    // that, overwriting can find out by itself that there is nothing to do
    if (m == Method::Overwrite && o.sparse() && std::none_of(r.attempts.begin(), r.attempts.end(), [](const Attempt & x) { return x.command_ok; })) drop_test_data();
    r.attempts.emplace_back();
    Attempt & a = r.attempts.back();
    a.method = m;
    out("%s: %s\n", L("Method", "Verfahren"), method_text(m).c_str());
    if (t_progress) { std::lock_guard<std::mutex> g(g_slots); t_progress->text = method_text(m); }
    out_mark();
    Ctx c{ d, o, a, r, r.winpe };
    double ts = now_s();
    a.command_ok = run_method(c);
    a.seconds = now_s() - ts;
    if (m == Method::Overwrite && !a.command_ok && !a.written && progress_cancelled() && r.attempts.size() == 1) {      // only read so far
      r.attempts.clear();
      if (o.offline && locks.offline) { std::string x; set_offline(d.num, false, x); locks.offline = false; }
      return cancel_before();
    }
    for (auto & l : a.log) out("  %s\n", l.c_str());
    if (!a.bad.empty() && !a.stop)
      r.warnings.push_back(Msg("bad_sectors", fmt(L("%zu place(s) (%s) could not be overwritten because of write errors and may still hold old data.",
                                                    "%zu Stelle(n) (%s) ließen sich wegen Schreibfehlern nicht überschreiben und enthalten evtl. noch alte Daten."),
                                                    a.bad.size(), size_str(range_bytes(a.bad)).c_str()), { std::to_string(a.bad.size()), size_str(range_bytes(a.bad)) }));
    if (a.password_left)
      r.warnings.push_back(Msg("password_left", fmt(L("The ATA password \"%s\" may still be set on the drive; unlock it with this password.",
                                 "Auf dem Laufwerk ist evtl. noch das ATA-Passwort \"%s\" gesetzt; damit entsperren."), a.password.c_str()), { a.password }));
    if (m == Method::Overwrite && !a.command_ok && progress_cancelled()) out("  %s (%s)\n", a.message.c_str(), duration_str(a.seconds).c_str());
    else out("  %s: %s (%s)\n", a.command_ok ? L("done", "ausgeführt") : a.stop ? L("stopped", "angehalten") : L("not possible", "nicht möglich"), a.message.c_str(), duration_str(a.seconds).c_str());
    auto stop_busy = [&] {
      r.warnings.push_back(Msg("stopped_busy", L("Stopped after this method, because the drive may still be busy with it; check the drive later (NoBitsLeft check) or erase it again after a power cycle.",
                             "Nach diesem Verfahren abgebrochen, weil das Laufwerk evtl. noch damit beschäftigt ist; das Laufwerk später prüfen (NoBitsLeft check) oder nach dem Aus- und Einschalten erneut löschen.")));
    };
    if (a.stop) { stop_busy(); break; }
    if (!a.command_ok && progress_cancelled()) {
      r.cancelled = true;
      if (a.passes_done)
        r.warnings.push_back(Msg("cancelled_passes", fmt(L("Cancelled in pass %u of %u: all old data has been overwritten at least once, but the drive is not empty.",
                                                            "In Durchgang %u von %u abgebrochen: Alle alten Daten sind mindestens einmal überschrieben, aber das Laufwerk ist nicht leer."),
                                                            a.passes_done + 1, (unsigned)o.passes.size()), { std::to_string(a.passes_done + 1), std::to_string(o.passes.size()) }));
      else if (a.written) r.warnings.push_back(Msg("cancelled_overwrite", L("Cancelled while overwriting: part of the drive is overwritten, the rest still holds the old data.",
                                                         "Beim Überschreiben abgebrochen: Ein Teil des Laufwerks ist überschrieben, der Rest enthält noch die alten Daten.")));
      refresh_drive(d.num);
      break;
    }
    if (!a.command_ok) {
      if (m == Method::Overwrite && a.written && !a.passes_done)
        r.warnings.push_back(Msg("incomplete_overwrite", L("Overwriting stopped because of an error: part of the drive is overwritten, the rest still holds the old data.",
                                                            "Das Überschreiben ist an einem Fehler gescheitert: Ein Teil des Laufwerks ist überschrieben, der Rest enthält noch die alten Daten.")));
      continue;
    }
    if (r.already_empty) { r.used = (int)r.attempts.size() - 1; break; }      // nothing has changed, and all of it has just been read
    sleep_ms(2000);
    refresh_drive(d.num);
    if (o.verify == Level::None) {
      if (a.status_unknown) {
        r.warnings.push_back(Msg("unconfirmed", L("The drive did not confirm the end of the erase and no verification was selected.",
                               "Das Laufwerk hat das Ende des Löschens nicht bestätigt, und es wurde keine Prüfung gewählt.")));
        if (a.stop_if_unverified) break;
        continue;
      }
      if (!a.bad.empty()) continue;      // completed, but not everywhere
      r.used = (int)r.attempts.size() - 1;
      break;
    }
    // Before reading again: is it still the same drive, and is it still alive?
    Drive now;
    if (!get_drive(d.num, now)) {
      a.stop = true;
      r.warnings.push_back(Msg("no_answer", L("The drive no longer answers after this method - stopped. Switch the computer off completely (also a USB adapter), wait a moment, switch it on again and check the drive (NoBitsLeft check).",
                             "Das Laufwerk antwortet nach diesem Verfahren nicht mehr - abgebrochen. Rechner ganz ausschalten (auch einen USB-Adapter), kurz warten, wieder einschalten und das Laufwerk prüfen (NoBitsLeft check).")));
      break;
    }
    if (now.size != d.size || norm(now.winserial) != norm(d.winserial) || norm(now.devserial) != norm(d.devserial)) {
      r.warnings.push_back(Msg("drive_changed", L("The drive changed during the erase (removed or replaced) - stopped.", "Das Laufwerk hat sich während des Löschens geändert (entfernt oder getauscht) - abgebrochen.")));
      break;
    }

    out("%s\n", L("Reading the same blocks again", "Dieselben Blöcke erneut lesen"));
    progress_phase("after", true);
    r.after = snapshot(d, o.verify, o.seed, &r.before, L("after", "nachher"));
    if (r.after.cancelled) {
      r.cancelled = true;
      r.warnings.push_back(Msg("cancelled_verify", L("The method was completed, but the verification was cancelled: not proven that the data is gone.",
                                                      "Das Verfahren wurde ausgeführt, aber die Prüfung abgebrochen: Es ist nicht nachgewiesen, dass die Daten weg sind.")));
      break;
    }
    r.have_after = !r.after.cls.empty();
    a.verified = true;
    a.cmp = compare(r.before, r.after);
    // Overwriting writes zeros: anything else than empty blocks means it did not work
    if (m == Method::Overwrite && (a.cmp.changed_after || a.cmp.new_data)) a.cmp.erased = false;
    print_comparison(a.cmp);
    if (!a.bad.empty()) {
      // Never "erased", even if none of the samples has met a broken place. But was the rest all right?
      Snapshot b = r.before, n = r.after;
      size_t i = 0;
      for (const auto & x : b.samples)
        for (unsigned o = 0; o < x.len; o += b.sub, i++)
          if (i < b.cls.size() && i < n.cls.size() && in_ranges(a.bad, x.off + o, std::min(b.sub, x.len - o))) b.cls[i] = n.cls[i] = CLS_ZERO;
      const Comparison rest = compare(b, n);
      if (r.have_after && rest.erased && !rest.changed_after && !rest.new_data) {
        a.rest_empty = true;
        out("  %s\n", L("Everything else that was checked is empty.", "Alles andere, was geprüft wurde, ist leer."));
        continue;
      }
      a.cmp.erased = false;
    }
    if (a.cmp.erased) {
      if (!method_is_crypto(m) && a.cmp.changed_after)
        r.warnings.push_back(Msg("other_data", L("After a non-cryptographic method some blocks contain other data instead of zeros (allowed, but unusual).",
                               "Nach einem nicht-kryptografischen Verfahren enthalten manche Blöcke andere Daten statt Nullen (zulässig, aber ungewöhnlich).")));
      r.used = (int)r.attempts.size() - 1;
      break;
    }
    if (!r.have_after || (!a.cmp.unchanged_data && !a.cmp.new_data && !a.cmp.unverifiable && !(m == Method::Overwrite && a.cmp.changed_after) && a.cmp.unreadable_after))
      r.warnings.push_back(Msg("unreadable_after", fmt(L("%s reported success, but some places could not be read afterwards. It is not proven that they are erased.",
                                                         "%s meldete Erfolg, danach waren aber einige Stellen nicht lesbar. Es ist nicht nachgewiesen, dass sie gelöscht sind."),
                                                       method_text(m).c_str()), { method_id(m) }));
    else r.warnings.push_back(Msg("not_erased", fmt(L("%s reported success, but data was found afterwards.", "%s meldete Erfolg, danach wurden aber Daten gefunden."),
                             method_text(m).c_str()), { method_id(m) }));
    // Nobody has seen the end of the erase, and nothing can be read: it is probably still at it. Leave it alone
    if (a.status_unknown && (!r.have_after || r.after.n_unreadable == r.after.cls.size())) { a.stop = true; stop_busy(); break; }
    out("  %s\n", L("NOT ERASED - trying the next method", "NICHT GELÖSCHT - nächstes Verfahren"));
  }

  // Not if the drive may still be busy with itself
  if (r.used < 0 && (r.attempts.empty() || (!r.attempts.back().stop && !r.attempts.back().password_left))) drop_test_data();
  unlock_volumes(locks);
  refresh_drive(d.num);
  // Has it survived? Not a question for a drive that may still be busy, or that is another one now
  if (!r.attempts.empty() && !r.attempts.back().stop && !r.attempts.back().password_left) {
    Drive now;
    if (get_drive(d.num, now) && same_drive(now, d)) {
      r.health_after = read_health(now);
      r.have_health_after = true;
      bool bad = false;
      for (const auto & a : r.attempts) bad |= !a.bad.empty();
      try { for (const auto & m : health_changes(r.health_before, r.health_after, bad)) r.warnings.push_back(m); } catch (...) {}
    }
  }
  return finish(r.used >= 0);
}

} // namespace nbl
