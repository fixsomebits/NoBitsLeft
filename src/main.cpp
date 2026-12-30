// SPDX-License-Identifier: GPL-3.0-or-later
// NoBitsLeft - securely erase drives. All your bits are belong to /dev/null
// Copyright (c) 2026 Markus Debus
//
// Commands and options: see usage() below, or run it without arguments
#include "report.h"
#include "os.h"
#include "api.h"
#include <cstring>
#include <algorithm>
#include <atomic>
#include <memory>
#include <random>
#include <set>
#include <thread>

using namespace nbl;

enum Exit { EXIT_OK = 0, EXIT_NOT_ERASED = 1, EXIT_USAGE = 2, EXIT_NO_DRIVE = 3, EXIT_REFUSED = 4, EXIT_NO_ADMIN = 5 };

// Label padded to a fixed width in characters, not bytes: in UTF-8 an umlaut is two bytes wearing one hat
static std::string pad(const char * s, size_t w)
{
  std::string r = s;
  size_t n = 0;
  for (unsigned char c : r) if ((c & 0xc0) != 0x80) n++;
  while (n++ < w) r += ' ';
  return r;
}

static void usage()
{
  out("FixSomeBits NoBitsLeft %s - %s\n%s\n\n", NBL_VERSION, L("securely erase drives", "Laufwerke sicher löschen"), NBL_URL);
  out("%s\n", L("Usage:", "Aufruf:"));
  out("  NoBitsLeft list                      %s\n", L("list drives and their erase options", "Laufwerke und ihre Löschmöglichkeiten anzeigen"));
  out("  NoBitsLeft info  <drive>             %s\n", L("details, erase functions, plan", "Details, Löschfunktionen, Plan"));
  out("  NoBitsLeft check <drive> [options]   %s\n", L("read-only: is the drive empty, and if not, what is on it?", "nur lesen: Ist das Laufwerk leer, und wenn nicht, was ist darauf?"));
  out("  NoBitsLeft scan  <drive> [options]   %s\n", L("read-only: can every sector be read? Shows defects", "nur lesen: Lassen sich alle Sektoren lesen? Zeigt Defekte"));
  out("  NoBitsLeft erase <drive> [options]   %s\n", L("erase the drive (ALL DATA IS LOST)", "Laufwerk löschen (ALLE DATEN GEHEN VERLOREN)"));
  out("  NoBitsLeft erase <drive> <drive> ...  %s\n\n", L("erase several drives at the same time", "mehrere Laufwerke gleichzeitig löschen"));
  out("  NoBitsLeft unfreeze [options]        %s\n\n", L("sleep briefly to unfreeze SATA drives (ATA Secure Erase)", "kurz schlafen, um SATA-Laufwerke aufzutauen (ATA Secure Erase)"));
  out("  NoBitsLeft update-database           %s\n\n", L("get the latest drive database of smartmontools (Internet)", "neueste Laufwerksdatenbank von smartmontools holen (Internet)"));
  out("  <drive>                       %s\n\n", ON_WINDOWS ? L("disk number (Disk Management), disk<N> or serial number", "Datenträgernummer (Datenträgerverwaltung), disk<N> oder Seriennummer")
                                                    : L("device (/dev/sda or sda) or serial number", "Gerät (/dev/sda oder sda) oder Seriennummer"));
  out("%s\n", L("Options:", "Optionen:"));
  out("  --verify %s\n", LEVELS);
  out("                                %s\n", L("check before and after erasing (default: random-8192)", "vor und nach dem Löschen prüfen (Standard: random-8192)"));
  out("                                %s\n", L("check without --verify: reads until the answer is known (completely, if no real data turns up)", "check ohne --verify: liest, bis die Antwort feststeht (ganz, wenn keine echten Daten auftauchen)"));
  out("                                %s\n", L("random-N: N random positions (16-65536, default 1024)", "random-N: N zufällige Stellen (16-65536, Standard 1024)"));
  out("                                %s\n", L("extensive-N: N % of the drive (1-50, default 1)", "extensive-N: N % des Laufwerks (1-50, Standard 1)"));
  out("  --no-test-data                %s\n", L("do not write test data to an empty drive before erasing", "auf ein leeres Laufwerk vor dem Löschen keine Testdaten schreiben"));
  out("  --passes P[,P...]             %s\n", L("overwriting: what to write, e.g. 00,FF,random (default: 00; the last pass is always 00)", "beim Überschreiben: was geschrieben wird, z. B. 00,FF,random (Standard: 00; der letzte Durchgang ist immer 00)"));
  out("  --only-if-data                %s\n", L("overwriting: read first, start writing where data turns up; leave an empty drive alone", "beim Überschreiben: erst lesen und ab den ersten Daten schreiben; ein leeres Laufwerk nicht überschreiben"));
  out("  --method M[,M...]             %s\n", L("use these methods instead of the automatic choice", "diese Verfahren statt der automatischen Auswahl"));
  out("  --no-fallback                 %s\n", L("do not try further methods", "keine weiteren Verfahren versuchen"));
  out("  --password P                  %s\n", L("temporary ATA Secure Erase password (default: password)", "vorübergehendes ATA-Secure-Erase-Passwort (Standard: password)"));
  out("  --sleep N                     %s\n", L("unfreeze: seconds to sleep, 5-600 (default 15; 5 is tight, the computer may not wake up by itself)",
                                                  "unfreeze: Schlafdauer in Sekunden, 5-600 (Standard 15; 5 ist knapp, evtl. wacht der Rechner nicht von selbst auf)"));
  if (ON_WINDOWS) out("  --offline                     %s\n", L("also take the drive offline while erasing", "Laufwerk beim Löschen zusätzlich offline nehmen"));
  out("  --confirm SERIAL[,SERIAL...]   %s\n", L("confirm without prompt (serial number of each drive)", "ohne Rückfrage bestätigen (Seriennummer jedes Laufwerks)"));
  out("  --report FILE | --no-report   %s\n", L("erase report (default: NoBitsLeft-<serial>-<time>.html)", "Löschprotokoll (Standard: NoBitsLeft-<Seriennr>-<Zeit>.html)"));
  out("                                %s\n", L("check and scan only write one with --report FILE", "check und scan schreiben nur mit --report DATEI eines"));
  out("  --seed N                      %s\n", L("start value for the random verification level (default: random)", "Startwert für die Prüfstufe random (Standard: zufällig)"));
  out("  --json                        %s\n", L("output as JSON, one object per line (list, info, check, scan, erase)", "Ausgabe als JSON, ein Objekt pro Zeile (list, info, check, scan, erase)"));
  out("  --lang en|de                  %s\n\n", L("language of output and report (default: system language, otherwise en)", "Sprache der Ausgabe und des Protokolls (Standard: Systemsprache, sonst en)"));
  out("%s ", L("Methods:", "Verfahren:"));
  bool first = true;
  for (int i = 0; i < (int)Method::Count; i++)
    if (method_available((Method)i)) { out("%s%s", first ? "" : ", ", method_id((Method)i)); first = false; }
  out("\n");
}

static std::string volumes_str(const Drive & d)
{
  std::string s;
  for (const auto & v : d.volumes) {
    if (!s.empty()) s += " ";
    s += v.letters.empty() ? (v.label.empty() ? L("(no letter)", "(ohne Buchstaben)") : v.label) : v.letters;
  }
  return s;
}

static std::string flags_str(const Drive & d)
{
  std::vector<std::string> f;
  if (d.holds_windows()) f.push_back(ON_WINDOWS ? "WINDOWS" : L("RUNNING SYSTEM", "LAUFENDES SYSTEM"));
  for (auto & v : d.volumes) if (v.pagefile) { f.push_back(ON_WINDOWS ? L("page file", "Auslagerung") : "Swap"); break; }
  for (auto & v : d.volumes) if (v.bitlocker) { f.push_back("BitLocker"); break; }
  if (d.ata.ok && d.ata.sec_frozen) f.push_back(L("frozen", "eingefroren"));
  if (d.ata.ok && (d.ata.sec_enabled || d.ata.sec_locked)) f.push_back(L("password set", "Passwort gesetzt"));
  if (d.offline) f.push_back("offline");
  if (d.readonly) f.push_back(L("read-only", "schreibgeschützt"));
  std::string s;
  for (auto & x : f) s += (s.empty() ? "" : ", ") + x;
  return s;
}

static int cmd_list()
{
  bool pe = is_winpe();
  auto drives = list_drives();
  if (drives.empty()) {
    out("%s\n", L("No drives found.", "Keine Laufwerke gefunden."));
    if (!os_list_note().empty()) out("%s\n", os_list_note().c_str());
    return EXIT_NO_DRIVE;
  }
  const std::vector<Health> hs = list_health(drives);
  for (const auto & d : drives) {
    Plan p = make_plan(d, pe);
    out("%s: %s, %s, %s%s\n", d.label().c_str(), d.name().c_str(), size_str(d.size).c_str(), d.bus.c_str(),
        d.driver.empty() ? "" : (" (" + d.driver + ")").c_str());
    out("   %s %s", L("serial", "Seriennr."), d.serial().empty() ? "-" : d.serial().c_str());
    std::string v = volumes_str(d), f = flags_str(d);
    if (!v.empty()) out(", %s %s", L("volumes", "Volumes"), v.c_str());
    if (!f.empty()) out(", %s", f.c_str());
    if (!refusal_reasons(d).empty())
      out("\n   %s %s\n", L("erase:", "löschen:"), L("not possible (see NoBitsLeft info)", "nicht möglich (siehe NoBitsLeft info)"));
    else
      out("\n   %s %s\n", L("erase:", "löschen:"), p.methods.empty() ? "-" : method_text(p.methods.front()).c_str());
    const Health & h = hs[(size_t)(&d - &drives[0])];
    out("   %s %s%s\n", L("health:", "Zustand:"), health_text(h.level).c_str(), h.level > Health::Good ? (" - " + h.findings[0].text).c_str() : "");
  }
  if (!windows_location_problem().empty()) out("\n%s\n", windows_location_problem().c_str());
  auto empty = disks_without_media();
  if (!empty.empty()) {
    out("%s", L("Without medium (e.g. empty card reader slots):", "Ohne Medium (z. B. leere Kartenleser-Fächer):"));
    for (const auto & n : empty) out(" %s", n.c_str());
    out("\n");
  }
  if (!os_list_note().empty()) out("\n%s\n", os_list_note().c_str());
  if (pe) out("\n%s\n", L("Running in WinPE.", "Läuft unter WinPE."));
  return EXIT_OK;
}

static int cmd_info(const Drive & d)
{
  bool pe = is_winpe();
  Plan p = make_plan(d, pe);
  out("%s\n", d.label().c_str());
  out("  %s %s\n", pad(L("Model:", "Modell:"), 22).c_str(), d.name().c_str());
  if (!d.bridge_model.empty()) out("  %s %s\n", pad(L("USB bridge:", "USB-Adapter:"), 22).c_str(), d.model.c_str());
  out("  %s %s\n", pad(L("Serial (drive):", "Seriennr. (Laufwerk):"), 22).c_str(), d.devserial.empty() ? "-" : d.devserial.c_str());
  out("  %s %s\n", pad(ON_WINDOWS ? L("Serial (Windows):", "Seriennr. (Windows):") : L("Serial (Linux):", "Seriennr. (Linux):"), 22).c_str(), d.winserial.empty() ? "-" : d.winserial.c_str());
  out("  %s %s (%llu %s, %lu %s)\n", pad(L("Capacity:", "Kapazität:"), 22).c_str(), size_str(d.size).c_str(), (unsigned long long)d.size,
      L("bytes", "Bytes"), (unsigned long)d.sector, L("bytes/sector", "Bytes/Sektor"));
  out("  %s %s%s\n", pad(L("Connection:", "Anschluss:"), 22).c_str(), d.bus.c_str(), d.driver.empty() ? "" : (", " + std::string(L("driver ", "Treiber ")) + d.driver).c_str());
  out("  %s %s\n", pad(L("Type:", "Art:"), 22).c_str(), d.seek_known ? (d.seek_penalty ? L("hard disk", "Festplatte") : "SSD/Flash") : "?");
  std::string f = flags_str(d);
  if (!f.empty()) out("  %s %s\n", pad(L("Flags:", "Merkmale:"), 22).c_str(), f.c_str());
  if (!d.volumes.empty()) {
    out("  %s\n", L("Volumes:", "Volumes:"));
    for (const auto & v : d.volumes)
      out(ON_WINDOWS ? "    %-10s %-16s %-6s %10s%s%s%s%s\n" : "    %-28s %-12s %-8s %8s%s%s%s%s\n", v.letters.empty() ? "-" : v.letters.c_str(), v.label.c_str(), v.fs.c_str(),
          size_str(v.size).c_str(), v.bitlocker ? "  BitLocker" : "", v.windows ? (ON_WINDOWS ? "  Windows" : L("  running system", "  laufendes System")) : "",
          v.pagefile ? (ON_WINDOWS ? L("  page file", "  Auslagerungsdatei") : L("  swap in use", "  Swap aktiv")) : "",
          v.used_by.empty() ? "" : (L("  used by ", "  benutzt von ") + v.used_by).c_str());
  }
  const Health h = read_health(d);
  out("  %s %s\n", pad(L("Health:", "Zustand:"), 22).c_str(), health_text(h.level).c_str());
  for (const auto & f : h.findings) out("    - %s\n", f.text.c_str());
  for (const auto & l : health_facts(h, false)) out("    %s\n", l.c_str());
  out("  %s\n", L("Erase functions of the drive:", "Löschfunktionen des Laufwerks:"));
  for (const auto & l : capability_lines(d)) out("    %s\n", l.c_str());
  out("  %s%s\n", L("Plan (in this order):", "Plan (in dieser Reihenfolge):"), pe ? " [WinPE]" : "");
  int i = 1;
  for (Method m : p.methods) out("    %d. %s (%s)\n", i++, method_text(m).c_str(), method_id(m));
  for (const auto & n : p.notes) out("  %s %s\n", L("Note:", "Hinweis:"), n.c_str());
  if (!p.alternatives.empty()) {
    out("  %s\n", L("Alternatives:", "Alternativen:"));
    for (const auto & a : p.alternatives) out("    - %s\n", a.c_str());
  }
  for (const auto & r : refusal_reasons(d)) out("  %s %s\n", L("CANNOT BE ERASED:", "NICHT LÖSCHBAR:"), r.c_str());
  return EXIT_OK;
}

// "Have you tried turning it off and on again?" as a feature: suspend to RAM for a few
// seconds: many computers cut the power of SATA drives, and the BIOS forgets to freeze them
// again after waking up
int nbl::run_unfreeze(unsigned seconds, SleepResult & sr, int & still_frozen)
{
  still_frozen = 0;
  std::set<std::string> before, after;
  auto frozen = [](std::set<std::string> & seen) {
    int n = 0;
    for (const auto & d : list_drives())
      if (d.ata.ok && d.ata.sec_supported) {
        seen.insert(norm(d.serial()));
        out("  %s %s: %s\n", d.label().c_str(), d.name().c_str(), d.ata.sec_frozen ? L("frozen", "eingefroren") : L("not frozen", "nicht eingefroren"));
        if (d.ata.sec_frozen) n++;
      }
    return n;
  };
  if (!frozen(before)) { out("%s\n", L("No frozen drives.", "Keine eingefrorenen Laufwerke.")); return EXIT_OK; }
  out(L("The computer sleeps for about %u seconds and wakes up by itself. If it does not, press the power button briefly.\n",
        "Der Rechner schläft etwa %u Sekunden und wacht von selbst wieder auf. Falls nicht, kurz den Einschaltknopf drücken.\n"), seconds);
  if (seconds < 10)
    out("%s\n", L("Note: less than 10 seconds is tight - if the timer runs out before the computer is asleep, it does not wake up by itself.",
                  "Hinweis: Weniger als 10 Sekunden sind knapp - läuft der Wecker ab, bevor der Rechner schläft, wacht er nicht von selbst auf."));
  if (!os_sleep_wake(seconds, sr)) { out("%s %s\n", L("Not possible:", "Nicht möglich:"), sr.err.c_str()); return EXIT_NOT_ERASED; }
  out("%s\n", fmt(L("The computer slept for %.0f seconds.", "Der Rechner hat %.0f Sekunden geschlafen."), sr.slept).c_str());
  if (sr.early)
    out("%s\n", L("It was woken up before the timer, e.g. by mouse, keyboard or network.", "Er wurde vor dem Wecker geweckt, z. B. durch Maus, Tastatur oder Netzwerk."));
  else if (sr.slept > seconds + 15.0)
    out("%s\n", L("That is longer than planned: the timer did not wake it up, somebody else did.", "Das ist länger als geplant: Nicht der Wecker hat ihn geweckt, sondern jemand anderes."));
  sleep_ms(8000);                       // drives and USB need a moment
  if (os_rescan_sata()) sleep_ms(8000); // a drive that did not answer before may be back
  out("%s\n", L("After waking up:", "Nach dem Aufwachen:"));
  auto all_back = [&] { return std::includes(after.begin(), after.end(), before.begin(), before.end()); };
  int n = frozen(after);
  for (int i = 0; i < 6 && !all_back(); i++) { sleep_ms(5000); after.clear(); out("%s\n", L("Waiting for drives:", "Warten auf Laufwerke:")); n = frozen(after); }
  still_frozen = n;
  if (!all_back()) { out("%s\n", L("Not all drives answered after waking up.", "Nach dem Aufwachen haben nicht alle Laufwerke geantwortet.")); return EXIT_NOT_ERASED; }
  out("%s\n", n ? L("At least one drive is still frozen.", "Mindestens ein Laufwerk ist weiterhin eingefroren.") : L("No drive is frozen any more.", "Kein Laufwerk ist mehr eingefroren."));
  return n ? EXIT_NOT_ERASED : EXIT_OK;
}

static int cmd_unfreeze(unsigned seconds)
{
  SleepResult sr;
  int n;
  os_catch_interrupt([] {});             // Ctrl+C would leave some power options changed
  const int r = run_unfreeze(seconds, sr, n);
  os_catch_interrupt(nullptr);
  return r;
}

// Only if somebody asks for it: --report FILE
static void read_report(ReadReport & r, const std::string & path)
{
  if (path.empty()) return;
  uint32_t e = 0;
  r.finished = now_str();
  r.health = read_health(r.drive);
  if (write_read_report(path, r, e)) out("%s %s\n", L("Report:", "Protokoll:"), path.c_str());
  else out("%s %s: %s\n", L("Report could not be written:", "Protokoll konnte nicht geschrieben werden:"), path.c_str(), err_str(e).c_str());
}

static int cmd_scan(const Drive & d, const std::string & report)
{
  ReadReport rr;
  rr.drive = d;
  rr.scan = true;
  rr.started = now_str();
  out("%s: %s, %s %s\n", d.label().c_str(), d.name().c_str(), L("serial", "Seriennr."), d.serial().c_str());
  out("%s\n", L("Reading every sector, nothing is written", "Jeder Sektor wird gelesen, nichts wird geschrieben"));
  rr.surface = scan_drive(d, rr.check);
  for (const auto & l : surface_lines(rr.surface, d)) out("  %s\n", l.c_str());
  out("%s %s\n", L("RESULT:", "ERGEBNIS:"), surface_text(rr.surface).c_str());
  out("%s %s\n", L("CONTENT:", "INHALT:"), content_text(rr.surface, rr.check).c_str());
  read_report(rr, report);
  return !strcmp(surface_verdict(rr.surface), "no_errors") ? EXIT_OK : EXIT_NOT_ERASED;
}

static int cmd_check(const Drive & d, bool smart, Level lv, uint64_t seed, const std::string & report)
{
  ReadReport rr;
  rr.drive = d;
  rr.smart = smart;
  rr.seed = seed;
  rr.started = now_str();
  if (lv == Level::None) lv = Level::Quick;
  out("%s: %s, %s %s\n", d.label().c_str(), d.name().c_str(), L("serial", "Seriennr."), d.serial().c_str());
  if (smart) out("%s\n", L("Reading until the answer is known", "Lesen, bis die Antwort feststeht"));
  else out("%s (%s)\n", L("Reading sample blocks", "Stichproben lesen"), level_name(lv));
  rr.level = lv;
  const CheckResult & r = rr.check = check_drive(d, smart, lv, seed);
  const Snapshot & s = r.s;
  out("  %s %llu, %s %llu, %s %llu (%s %s)\n", L("blocks with data:", "Blöcke mit Daten:"), (unsigned long long)s.n_data,
      L("empty:", "leer:"), (unsigned long long)(s.n_zero + s.n_ff), L("unreadable:", "nicht lesbar:"), (unsigned long long)s.n_unreadable,
      size_str(r.bytes).c_str(), L("read", "gelesen"));
  const std::string v = check_verdict(r);
  if (v == "empty") {
    out("%s\n", r.complete ? L("RESULT: the drive is empty (completely read).", "ERGEBNIS: Das Laufwerk ist leer (vollständig gelesen).")
                           : L("RESULT: no data found in the checked blocks.", "ERGEBNIS: In den geprüften Blöcken wurden keine Daten gefunden."));
    read_report(rr, report);
    return EXIT_OK;
  }
  if (v == "data") {
    out("  %s %s\n", L("first data found at:", "erste gefundene Daten bei:"), fmt("%s (%s %llu)", size_str(r.e.first).c_str(), L("byte", "Byte"), (unsigned long long)r.e.first).c_str());
    out("  %s %s\n", L("looks like:", "sieht aus wie:"), judgement_text(r.j, r.e).c_str());
  }
  out("%s\n", v == "data" ? L("RESULT: the drive is NOT empty.", "ERGEBNIS: Das Laufwerk ist NICHT leer.")
                          : L("RESULT: blocks could not be read.", "ERGEBNIS: Blöcke konnten nicht gelesen werden."));
  read_report(rr, report);
  return EXIT_NOT_ERASED;
}

static bool confirm(const Drive & d, const std::string & given)
{
  std::string serial = d.serial();
  if (!given.empty()) {
    if (!norm(serial).empty() && norm(given) == norm(serial)) return true;
    out("%s \"%s\" (%s \"%s\")\n", L("--confirm does not match the serial number", "--confirm passt nicht zur Seriennummer"), given.c_str(),
        L("drive:", "Laufwerk:"), serial.c_str());
    return false;
  }
  if (!os_stdin_console()) {
    out("%s\n", L("No console for the confirmation: use --confirm SERIAL.", "Keine Konsole für die Bestätigung: --confirm SERIENNUMMER verwenden."));
    return false;
  }
  if (norm(serial).empty()) {
    out("%s\n", ON_WINDOWS ? L("The drive has no serial number; type the disk number to confirm.", "Das Laufwerk hat keine Seriennummer; zur Bestätigung die Datenträgernummer eingeben.")
                             : L("The drive has no serial number; type the device name to confirm.", "Das Laufwerk hat keine Seriennummer; zur Bestätigung den Gerätenamen eingeben."));
    serial = d.short_id();
  }
  out("\n%s\n%s ", L("ALL DATA ON THIS DRIVE WILL BE DESTROYED.", "ALLE DATEN AUF DIESEM LAUFWERK WERDEN VERNICHTET."),
      fmt(L("To confirm, type the serial number (%s):", "Zur Bestätigung die Seriennummer eingeben (%s):"), serial.c_str()).c_str());
  char line[256] = "";
  if (!fgets(line, sizeof(line), stdin)) return false;
  return norm(line) == norm(serial);
}

// While erasing: Ctrl+C / Ctrl+Break would end the program in the middle of a sanitize or
// secure erase (possibly leaving an ATA password set). I'm sorry Dave, I'm afraid I can't do that
static void on_interrupt()
{
  print_locked(std::string("\n") + L("Erasing is running and cannot be cancelled safely - please wait.",
                                       "Das Löschen läuft und kann nicht sicher abgebrochen werden - bitte warten.") + "\n");
}

// Default report path; in WinPE next to NoBitsLeft.exe (on the boot stick) instead of the
// current directory, which is usually the RAM disk X: and lost after a restart
static std::string report_path(const Drive & d, bool with_disk_number = false)
{
  return os_report_dir() + default_report_name(d, with_disk_number);
}

static int cmd_erase(const Drive & d, EraseOptions & o, const std::string & confirm_serial, std::string report, bool no_report)
{
  cmd_info(d);
  auto reasons = refusal_reasons(d);
  if (!reasons.empty()) return EXIT_REFUSED;
  {
    std::string why = forced_method_problem(d, o);
    if (!why.empty()) { out("%s %s\n", L("CANNOT BE ERASED:", "NICHT LÖSCHBAR:"), why.c_str()); return EXIT_REFUSED; }
  }
  if (!confirm(d, confirm_serial)) { out("%s\n", L("Cancelled.", "Abgebrochen.")); return EXIT_REFUSED; }
  out("\n");
  // The confirmation may have taken a while: read the drive again and make sure it is still
  // the same one (not removed or replaced), with fresh volume and Windows information
  Drive cur;
  if (!reread_drive(d, cur) || !same_drive_confirmed(cur, d)) {
    out("%s\n", L("The drive changed after the confirmation (removed or replaced) - cancelled.",
                   "Das Laufwerk hat sich nach der Bestätigung geändert (entfernt oder getauscht) - abgebrochen."));
    return EXIT_REFUSED;
  }
  for (const auto & x : refusal_reasons(cur)) { out("%s %s\n", L("CANNOT BE ERASED:", "NICHT LÖSCHBAR:"), x.c_str()); return EXIT_REFUSED; }
  EraseResult r;
  os_catch_interrupt(on_interrupt);
  erase_drive(cur, o, r);
  os_catch_interrupt(nullptr);
  out("\n");
  if (!r.refused.empty()) out("%s %s\n", L("NOT STARTED:", "NICHT GESTARTET:"), r.refused.c_str());
  for (const auto & w : r.warnings) out("%s %s\n", L("Note:", "Hinweis:"), w.c_str());
  const std::string verdict = L("RESULT: ", "ERGEBNIS: ") + verdict_text(erase_verdict(r, o.verify));
  if (r.already_empty) out("%s (%s)\n", verdict.c_str(), duration_str(r.seconds).c_str());
  else if (r.success)
    out("%s - %s (%s)\n", verdict.c_str(), method_text(r.attempts[r.used].method).c_str(), duration_str(r.seconds).c_str());
  else {
    out("%s\n", verdict.c_str());
    if (r.refused.empty() && !r.plan.alternatives.empty()) {
      out("%s\n", L("Alternatives:", "Alternativen:"));
      for (const auto & a : r.plan.alternatives) out("  - %s\n", a.c_str());
    }
  }
  if (!no_report) {
    if (report.empty()) report = report_path(d);
    uint32_t e = 0;
    if (write_report(report, r, o, e)) out("%s %s\n", L("Report:", "Protokoll:"), report.c_str());
    else {
      out("%s %s: %s\n", L("Report could not be written:", "Protokoll konnte nicht geschrieben werden:"), report.c_str(), err_str(e).c_str());
    }
  }
  return r.success ? EXIT_OK : (r.refused.empty() ? EXIT_NOT_ERASED : EXIT_REFUSED);
}


// ---------------------------------------------------------------------------
// Several drives at once: every drive is checked and confirmed first, then each one is
// erased in its own thread; a status block shows all of them

struct Job {
  Drive d;
  std::vector<std::string> earlier;   // info and confirmation lines for the report
  EraseResult r;
  ProgressInfo progress;
  std::string report;
  bool report_ok = false;
  VolumeLocks locks;                  // locked before the threads start
  std::atomic<bool> done{false};
};

static bool serial_in_list(const Drive & d, const std::vector<std::string> & list)
{
  for (auto & x : list) if (!norm(d.serial()).empty() && norm(x) == norm(d.serial())) return true;
  return false;
}

static int cmd_erase_multi(std::vector<Drive> drives, const EraseOptions & o, const std::vector<std::string> & confirms, bool no_report)
{
  // 1. Show all drives, refuse everything if one of them must not be erased
  std::vector<std::vector<std::string>> earlier(drives.size());
  auto grab = [&](size_t i, size_t from) {
    const auto & l = out_lines();
    for (size_t k = from; k < l.size(); k++) earlier[i].push_back(l[k]);
  };
  bool refused = false;
  for (size_t i = 0; i < drives.size(); i++) {
    size_t from = out_lines().size();
    cmd_info(drives[i]);
    out("\n");
    grab(i, from);
    if (!refusal_reasons(drives[i]).empty()) refused = true;
    std::string why = forced_method_problem(drives[i], o);
    if (!why.empty()) { out("%s %s: %s\n", L("CANNOT BE ERASED:", "NICHT LÖSCHBAR:"), drives[i].label().c_str(), why.c_str()); refused = true; }
  }
  for (size_t i = 0; i < drives.size(); i++)
    for (size_t j = i + 1; j < drives.size(); j++) {
      if (drives[i].num == drives[j].num) { out("%s %s\n", L("Drive given twice:", "Laufwerk doppelt angegeben:"), drives[i].short_id().c_str()); return EXIT_USAGE; }
      if (!norm(drives[i].serial()).empty() && norm(drives[i].serial()) == norm(drives[j].serial())) {
        out("%s %s / %s (%s) - %s\n", L("Two drives with the same serial number:", "Zwei Laufwerke mit derselben Seriennummer:"), drives[i].short_id().c_str(), drives[j].short_id().c_str(),
            drives[i].serial().c_str(), L("erase them one at a time", "bitte einzeln löschen"));
        return EXIT_REFUSED;
      }
    }
  if (Msg sv = shared_volume(drives); !sv.empty()) { out("%s\n", sv.c_str()); return EXIT_REFUSED; }
  if (refused) {
    out("%s\n", L("At least one drive cannot be erased - nothing was erased.", "Mindestens ein Laufwerk ist nicht löschbar - es wurde nichts gelöscht."));
    return EXIT_REFUSED;
  }
  // 2. Confirm every drive; every --confirm entry must belong to exactly one drive
  out("%s\n", fmt(L("%zu drives will be erased at the same time.", "%zu Laufwerke werden gleichzeitig gelöscht."), drives.size()).c_str());
  if (!confirms.empty()) {
    for (const auto & c : confirms) {
      int used = 0;
      for (auto & d : drives) if (!norm(d.serial()).empty() && norm(c) == norm(d.serial())) used++;
      if (used != 1) {
        out("%s \"%s\" %s\n", L("--confirm entry", "--confirm-Eintrag"), c.c_str(),
            L("does not belong to any of the drives - cancelled, nothing was erased.", "gehört zu keinem der Laufwerke - abgebrochen, es wurde nichts gelöscht."));
        return EXIT_REFUSED;
      }
    }
  }
  for (size_t i = 0; i < drives.size(); i++) {
    Drive & d = drives[i];
    size_t from = out_lines().size();
    if (!confirms.empty()) {
      if (!serial_in_list(d, confirms)) {
        out("%s %s (%s)\n", L("--confirm does not contain the serial number of", "--confirm enthält nicht die Seriennummer von"), d.label().c_str(), d.serial().c_str());
        out("%s\n", L("Cancelled - nothing was erased.", "Abgebrochen - es wurde nichts gelöscht."));
        return EXIT_REFUSED;
      }
      out("%s: %s %s\n", d.label().c_str(), L("confirmed with --confirm, serial number", "bestätigt mit --confirm, Seriennummer"), d.serial().c_str());
    } else {
      out("\n%s: %s\n", d.label().c_str(), d.name().c_str());
      if (!confirm(d, "")) { out("%s\n", L("Cancelled - nothing was erased.", "Abgebrochen - es wurde nichts gelöscht.")); return EXIT_REFUSED; }
      out("%s: %s %s\n", d.label().c_str(), L("confirmed by typing the serial number", "bestätigt durch Eingabe der Seriennummer"), d.serial().c_str());
    }
    grab(i, from);
  }
  // 3. Read every drive again: still the same, still allowed?
  std::vector<std::unique_ptr<Job>> jobs;
  for (auto & d : drives) {
    Drive cur;
    if (!reread_drive(d, cur) || !same_drive_confirmed(cur, d)) {
      out("%s %s - %s\n", L("Disk changed after the confirmation:", "Datenträger hat sich nach der Bestätigung geändert:"), d.short_id().c_str(),
          L("nothing was erased", "es wurde nichts gelöscht"));
      return EXIT_REFUSED;
    }
    auto rs = refusal_reasons(cur);
    Msg fm = forced_method_problem(cur, o);
    if (!fm.empty()) rs.push_back(fm);
    if (!rs.empty()) {
      out("%s %s: %s\n%s\n", L("CANNOT BE ERASED:", "NICHT LÖSCHBAR:"), d.label().c_str(), rs[0].c_str(), L("Nothing was erased.", "Es wurde nichts gelöscht."));
      return EXIT_REFUSED;
    }
    jobs.emplace_back(new Job);
    jobs.back()->d = cur;
    jobs.back()->earlier = earlier[&d - &drives[0]];
  }
  // Lock the volumes of all drives before any erase starts: if one is in use, none is erased
  for (auto & j : jobs) {
    if (ON_WINDOWS && j->d.volumes.empty()) continue;
    out("%s: %s\n", j->d.label().c_str(), L("locking volumes", "Volumes sperren"));
    std::string why;
    if (!lock_volumes(j->d, j->locks, why)) {
      for (auto & k : jobs) unlock_volumes(k->locks);
      out("%s %s: %s\n", L("CANNOT BE ERASED:", "NICHT LÖSCHBAR:"), j->d.label().c_str(), why.c_str());
      out("%s\n", L("Nothing was erased.", "Es wurde nichts gelöscht."));
      return EXIT_REFUSED;
    }
  }
  // 4. One thread per drive. All threads line up at the start and wait for "go": if one
  //    cannot be created, none of them starts erasing.
  out("\n");
  std::atomic<int> go(0);   // 0 wait, 1 start, -1 cancel
  std::vector<std::thread> th;
  bool spawn_failed = false;
  try {
    for (auto & jp : jobs) {
      Job * j = jp.get();
      th.emplace_back([j, &o, no_report, &go] {
        while (go == 0) sleep_ms(10);
        if (go < 0) { j->r.refused = Msg("cancelled", L("cancelled", "abgebrochen")); j->done = true; return; }
        out_thread_begin(fmt("[%s] ", j->d.label().c_str()), j->earlier);
        progress_slot(&j->progress);
        EraseOptions oo = o;
        oo.seed = o.seed ^ ((uint64_t)(j->d.num + 1) * 0x9e3779b97f4a7c15ull);
        erase_drive(j->d, oo, j->r, &j->locks);
        if (!no_report) {
          j->report = report_path(j->d, true);
          uint32_t e;
          j->report_ok = write_report(j->report, j->r, oo, e);
        }
        progress_slot(nullptr);
        out_thread_end();
        j->done = true;
      });
    }
  } catch (...) {
    spawn_failed = true;
  }
  if (spawn_failed) {
    go = -1;
    for (auto & t : th) t.join();
    for (auto & j : jobs) unlock_volumes(j->locks);
    out("%s\n", L("Could not start the erase threads - nothing was erased.", "Die Löschabläufe konnten nicht gestartet werden - es wurde nichts gelöscht."));
    return EXIT_REFUSED;
  }
  os_catch_interrupt(on_interrupt);
  go = 1;
  // 5. Status block: console every 10 s, redirected output every 30 s
  bool console = os_stdout_console();
  for (int tick = 0;; tick++) {
    bool all = true;
    for (auto & j : jobs) if (!j->done) all = false;
    if (all) break;
    sleep_ms(1000);
    if (tick % (console ? 10 : 30) != 9 % (console ? 10 : 30)) continue;
    std::string b = fmt("--- %s %s\n", L("Status", "Stand"), now_str().c_str());
    for (auto & j : jobs) {
      const ProgressInfo p = progress_get(&j->progress);
      const std::string now = j->done ? verdict_text(erase_verdict(j->r, o.verify)) : !p.text.empty() ? p.text : fmt(L("working ... %s", "in Arbeit ... %s"), duration_str(p.elapsed).c_str());
      b += fmt("  %-15s %-28.28s %s\n", pad(j->d.label().c_str(), 15).c_str(), j->d.name().c_str(),
               now.c_str());
    }
    print_locked(b);
  }
  for (auto & t : th) t.join();
  os_catch_interrupt(nullptr);
  // 6. Summary
  out("\n%s\n", L("Result:", "Ergebnis:"));
  bool ok = true, any_erase_failed = false, proven = true, left_alone = false;
  for (auto & j : jobs) {
    const EraseResult & r = j->r;
    if (!r.success && r.refused.empty()) any_erase_failed = true;
    std::string res = !r.refused.empty() ? std::string(L("NOT STARTED: ", "NICHT GESTARTET: ")) + r.refused
                    : r.success ? fmt("%s - %s (%s)", verdict_text(erase_verdict(r, o.verify)).c_str(),
                                      method_text(r.attempts[r.used].method).c_str(), duration_str(r.seconds).c_str())
                    : verdict_text(erase_verdict(r, o.verify));
    if (!r.success) ok = false;
    if (strcmp(erase_verdict(r, o.verify), "erased") && !r.already_empty) proven = false;
    if (r.already_empty) left_alone = true;
    out("  %s %s, %s %s: %s\n", j->d.label().c_str(), j->d.name().c_str(), L("serial", "Seriennr."), j->d.serial().c_str(), res.c_str());
    if (!j->report.empty()) out("    %s %s%s\n", L("Report:", "Protokoll:"), j->report.c_str(), j->report_ok ? "" : L(" (could not be written)", " (konnte nicht geschrieben werden)"));
  }
  out("%s\n", ok && !proven ? L("RESULT: ALL DRIVES ERASED, but not all of them proven (see above)", "ERGEBNIS: ALLE LAUFWERKE GELÖSCHT, aber nicht alle nachgewiesen (siehe oben)") :
             ok && left_alone ? L("RESULT: ALL DRIVES ERASED OR ALREADY EMPTY", "ERGEBNIS: ALLE LAUFWERKE GELÖSCHT ODER SCHON LEER") :
             ok ? L("RESULT: ALL DRIVES ERASED", "ERGEBNIS: ALLE LAUFWERKE GELÖSCHT") : L("RESULT: NOT ALL DRIVES ERASED", "ERGEBNIS: NICHT ALLE LAUFWERKE GELÖSCHT"));
  // like a single drive: only refusals -> EXIT_REFUSED, an erase that did not work -> EXIT_NOT_ERASED
  return ok ? EXIT_OK : any_erase_failed ? EXIT_NOT_ERASED : EXIT_REFUSED;
}

int nbl::program_main(const std::vector<std::string> & args)
{
  // Language first, so that even the complaints about the other arguments are in the right one
  set_language(os_ui_language());   // not one of ours: stays English
  for (size_t i = 0; i + 1 < args.size(); i++)
    if (args[i] == "--lang" && !set_language(args[i + 1])) { out("--lang: en|de\n"); return EXIT_USAGE; }

  if (args.empty() || args[0] == "--help" || args[0] == "-h" || args[0] == "/?" || args[0] == "help") { usage(); return args.empty() ? EXIT_USAGE : EXIT_OK; }
  if (std::find(args.begin(), args.end(), "--json") != args.end()) api_redirect();
  if (args[0] == "serve") {
    bool demo = false;
    for (size_t i = 1; i < args.size(); i++) {
      if (args[i] == "--demo") demo = true;
      else if (args[i] == "--lang") i++;
      else { api_error("bad_request", args[i]); return EXIT_USAGE; }
    }
    return api_serve(demo);
  }
  if (args[0] == "--version") { out("NoBitsLeft %s\n", NBL_VERSION); return EXIT_OK; }

  std::string cmd = args[0], confirm_serial, report;
  std::vector<std::string> specs;
  bool no_report = false, as_json = false;
  bool smart = true;                    // check without --verify: read until the answer is known
  EraseOptions o;
  unsigned sleep_s = DEFAULT_SLEEP;
  std::random_device rd;
  o.seed = ((uint64_t)rd() << 32) ^ rd();
  for (size_t i = 1; i < args.size(); i++) {
    const std::string & a = args[i];
    auto val = [&](std::string & dst) {
      if (i + 1 >= args.size()) { out("%s %s\n", L("missing value for", "fehlender Wert für"), a.c_str()); exit(EXIT_USAGE); }
      dst = args[++i];
    };
    std::string v;
    if (a == "--verify") { val(v); if (!parse_level(v, o.verify)) { out("--verify: %s\n", LEVELS); return EXIT_USAGE; } smart = false; }
    else if (a == "--method") {
      val(v);
      size_t p = 0;
      while (p <= v.size()) {
        size_t q = v.find(',', p);
        std::string m = v.substr(p, q == std::string::npos ? std::string::npos : q - p);
        Method x;
        if (!parse_method(m, x)) { out("%s \"%s\"\n", L("unknown method", "unbekanntes Verfahren"), m.c_str()); return EXIT_USAGE; }
        o.methods.push_back(x);
        if (q == std::string::npos) break;
        p = q + 1;
      }
    }
    else if (a == "--no-fallback") o.fallback = false;
    else if (a == "--password") { val(o.password); o.password_given = true; if (o.password.empty() || o.password.size() > 32) { out("--password: 1-32\n"); return EXIT_USAGE; } }
    else if (a == "--offline") o.offline = true;
    else if (a == "--no-test-data") o.test_data = false;
    else if (a == "--only-if-data") o.only_if_data = true;
    else if (a == "--passes") { val(v); if (!parse_passes(v, o.passes)) { out(L("--passes: hexadecimal bytes, \"random\", \"zeros\" or \"ones\", separated by commas; at most %u passes\n", "--passes: Hexadezimalzahlen, \"random\", \"zeros\" oder \"ones\", durch Kommas getrennt; höchstens %u Durchgänge\n"), MAX_PASSES); return EXIT_USAGE; } }
    else if (a == "--confirm") val(confirm_serial);
    else if (a == "--report") val(report);
    else if (a == "--no-report") no_report = true;
    else if (a == "--json") as_json = true;
    else if (a == "--sleep") {
      val(v);
      unsigned long n = v.empty() || v.size() > 3 || v.find_first_not_of("0123456789") != std::string::npos ? 0 : strtoul(v.c_str(), nullptr, 10);
      if (n < 5 || n > 600) { out("%s\n", L("--sleep: 5-600 seconds", "--sleep: 5-600 Sekunden")); return EXIT_USAGE; }
      sleep_s = (unsigned)n;
    }
    else if (a == "--seed") { val(v); o.seed = strtoull(v.c_str(), nullptr, 10); }
    else if (a == "--lang") { val(v); }
    else if (a[0] != '-') specs.push_back(a);
    else { out("%s \"%s\"\n", L("unknown option", "unbekannte Option"), a.c_str()); return EXIT_USAGE; }
  }

  if (cmd != "list" && cmd != "info" && cmd != "check" && cmd != "scan" && cmd != "erase" && cmd != "unfreeze" && cmd != "update-database") { usage(); return EXIT_USAGE; }
  if (!os_is_admin()) { out("%s\n", ON_WINDOWS ? L("NoBitsLeft must be run as administrator.", "NoBitsLeft muss als Administrator ausgeführt werden.")
                                         : L("NoBitsLeft must be run as root (sudo).", "NoBitsLeft muss als root ausgeführt werden (sudo).")); return EXIT_NO_ADMIN; }
  if (cmd == "update-database") {
    out("%s\n", L("Asking smartmontools for the latest drive database ...", "Die neueste Laufwerksdatenbank wird bei smartmontools abgefragt ..."));
    const DbUpdate u = db_update();
    out("%s\n", database_text(u).c_str());
    return u.result == "updated" || u.result == "current" ? EXIT_OK : EXIT_NOT_ERASED;
  }
  os_autoplay_repair();                 // whatever a run that died has left behind
  os_power_repair();
  // Keep the PC awake while NoBitsLeft runs (long overwrites and checks)
  if (ON_WINDOWS || cmd == "erase" || cmd == "check" || cmd == "scan") os_keep_awake();

  // Skipping the empty parts, but writing the others several times: nobody can want both
  o.forced = !o.methods.empty() && o.methods[0] == Method::Overwrite;
  if (o.only_if_data && o.passes.size() > 1) { out("%s\n", L("--only-if-data only works with a single pass: several passes are meant for the whole drive.", "--only-if-data gibt es nur mit einem Durchgang: Mehrere Durchgänge sind für das ganze Laufwerk gedacht.")); return EXIT_USAGE; }
  if (as_json && cmd == "unfreeze") { out("%s\n", L("--json: only list, info, check, scan and erase", "--json: nur list, info, check, scan und erase")); return EXIT_USAGE; }
  if (as_json && !report.empty()) { out("%s\n", L("--report is not available with --json (the report gets its default name)", "--report ist mit --json nicht möglich (das Protokoll bekommt seinen Standardnamen)")); return EXIT_USAGE; }
  if (as_json && cmd == "list") return api_once(cmd, {}, o, {}, no_report, smart);
  if (cmd == "list") return cmd_list();
  if (cmd == "unfreeze") return cmd_unfreeze(sleep_s);
  if (cmd != "info" && cmd != "check" && cmd != "scan" && cmd != "erase") { usage(); return EXIT_USAGE; }
  if (specs.empty()) { out("%s\n", ON_WINDOWS ? L("Which drive? (disk number or serial number)", "Welches Laufwerk? (Datenträgernummer oder Seriennummer)")
                                          : L("Which drive? (/dev/... or serial number)", "Welches Laufwerk? (/dev/... oder Seriennummer)")); return EXIT_USAGE; }
  if (specs.size() > 1 && cmd != "erase" && !(as_json && (cmd == "check" || cmd == "scan"))) { out("%s\n", L("Only erase accepts several drives.", "Nur erase nimmt mehrere Laufwerke.")); return EXIT_USAGE; }
  std::vector<Drive> ds;
  for (const auto & spec : specs) {
    Drive d;
    std::string why;
    bool no_media = false;
    if (!find_drive(spec, d, why, &no_media)) {
      out("%s\n", why.c_str());
      // "info" on a disk number without medium is a valid answer, not an error
      return (cmd == "info" && no_media) ? EXIT_OK : EXIT_NO_DRIVE;
    }
    ds.push_back(d);
  }
  std::vector<std::string> confirms;
  for (size_t p = 0; !confirm_serial.empty() && p <= confirm_serial.size();) {
    size_t q = confirm_serial.find(',', p);
    confirms.push_back(confirm_serial.substr(p, q == std::string::npos ? std::string::npos : q - p));
    if (q == std::string::npos) break;
    p = q + 1;
  }
  if (as_json) return api_once(cmd, ds, o, confirms, no_report, smart);
  if (ds.size() > 1) {
    if (!report.empty()) { out("%s\n", L("--report only with one drive (each drive gets its own report).", "--report nur bei einem Laufwerk (jedes Laufwerk bekommt sein eigenes Protokoll).")); return EXIT_USAGE; }
    return cmd_erase_multi(ds, o, confirms, no_report);
  }
  Drive d = ds[0];
  if (cmd == "info") return cmd_info(d);
  if (cmd == "check") return cmd_check(d, smart, o.verify, o.seed, report);
  if (cmd == "scan") return cmd_scan(d, report);
  return cmd_erase(d, o, confirm_serial, report, no_report);
}
