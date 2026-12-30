// SPDX-License-Identifier: GPL-3.0-or-later
// NoBitsLeft - erase report (HTML): hand-rolled, no framework, no JavaScript, 0 npm packages
// Copyright (c) 2026 Markus Debus
#include "report.h"
#include "os.h"
#include <algorithm>

namespace nbl {

static std::string esc(const std::string & s)
{
  std::string r;
  for (char c : s) {
    switch (c) {
      case '&': r += "&amp;"; break;
      case '<': r += "&lt;"; break;
      case '>': r += "&gt;"; break;
      case '"': r += "&quot;"; break;
      default: r += c;
    }
  }
  return r;
}

std::string default_report_name(const Drive & d, bool with_disk_number, const char * kind)
{
  std::string s = norm(d.serial());
  if (s.empty()) s = d.dev.empty() ? "disk" + d.short_id() : d.short_id();
  else if (with_disk_number) s += (d.dev.empty() ? "-disk" : "-") + d.short_id();
  return "NoBitsLeft-" + (*kind ? kind + std::string("-") : std::string()) + s + "-" + time_str("%Y%m%d-%H%M%S") + ".html";
}

static void row(std::string & h, const std::string & k, const std::string & v, bool raw = false)
{
  h += "<tr><th>" + esc(k) + "</th><td>" + (raw ? v : esc(v)) + "</td></tr>\n";
}

static std::string page(const std::string & title, const Drive & d)
{
  std::string h;
  h += "<!DOCTYPE html>\n<html lang=\"" + std::string(L("en", "de")) + "\"><head><meta charset=\"utf-8\">\n";
  h += "<title>" + esc(title) + " " + esc(d.name()) + " " + esc(d.serial()) + "</title>\n";
  h += "<style>body{font-family:Segoe UI,Arial,sans-serif;max-width:900px;margin:2em auto;color:#222;padding:0 1em}"
       "h1{font-size:1.6em;margin-bottom:.2em}h2{font-size:1.15em;margin-top:1.6em;border-bottom:1px solid #ccc;padding-bottom:.2em}"
       "table{border-collapse:collapse;width:100%}th,td{text-align:left;vertical-align:top;padding:.3em .6em;border-bottom:1px solid #eee}"
       "th{width:32%;font-weight:600;color:#444}.res{font-size:1.3em;font-weight:700;padding:.6em 1em;border-radius:6px;margin:1em 0}"
       ".ok{background:#e3f4e6;color:#14632b}.bad{background:#fbe5e3;color:#8a1c12}.warn{background:#fff6dd}"
       "pre{background:#f6f6f6;padding:.6em;overflow-x:auto;font-size:.85em}small{color:#666}td.n{text-align:right}"
       "@media print{pre{white-space:pre-wrap}}</style></head><body>\n";
  h += "<h1>" + esc(title) + "</h1>\n";
  h += "<small>FixSomeBits NoBitsLeft " NBL_VERSION " &middot; <a href=\"" NBL_URL "\">" NBL_URL "</a></small>\n";

  return h;
}

static void drive_table(std::string & h, const Drive & d, const char * volumes)
{
  h += "<h2>" + esc(L("Drive", "Laufwerk")) + "</h2><table>\n";
  row(h, L("Model", "Modell"), d.name());
  row(h, L("Serial number (drive)", "Seriennummer (Laufwerk)"), d.devserial.empty() ? "-" : d.devserial);
  row(h, ON_WINDOWS ? L("Serial number (Windows)", "Seriennummer (Windows)") : L("Serial number (Linux)", "Seriennummer (Linux)"), d.winserial.empty() ? "-" : d.winserial);
  row(h, L("Capacity", "Kapazität"), fmt("%s (%llu %s, %lu %s)", size_str(d.size).c_str(), (unsigned long long)d.size, L("bytes", "Bytes"),
                                          (unsigned long)d.sector, L("bytes per sector", "Bytes pro Sektor")));
  row(h, L("Connection", "Anschluss"), d.bus + (d.driver.empty() ? "" : ", " + std::string(L("driver ", "Treiber ")) + d.driver) +
                                       (d.bridge_model.empty() ? "" : ", " + std::string(L("USB bridge ", "USB-Adapter ")) + d.model));
  row(h, "Firmware", d.nvme.ok ? d.nvme.firmware : d.ata.ok ? d.ata.firmware : d.firmware);
  row(h, ON_WINDOWS ? L("Windows disk number", "Windows-Datenträgernummer") : L("Device", "Gerät"), ON_WINDOWS ? d.short_id() : d.dev);
  h += "</table>\n";

  if (!d.volumes.empty()) {
    h += "<h2>" + esc(volumes) + "</h2><table>\n";
    for (const auto & v : d.volumes)
      row(h, v.letters.empty() ? L("(no drive letter)", "(kein Laufwerksbuchstabe)") : v.letters,
          fmt("%s, %s%s%s", v.label.empty() ? "-" : v.label.c_str(), v.fs.empty() ? "?" : v.fs.c_str(),
              (", " + size_str(v.size)).c_str(), v.bitlocker ? ", BitLocker" : ""));
    h += "</table>\n";
  }

}

// One column, or two: before and after the erase
static void health_table(std::string & h, const Health & b, const Health * a)
{
  auto cell = [](const Health & x) {
    std::string s = "<b>" + esc(health_text(x.level)) + "</b>";
    for (const auto & f : x.findings) s += "<br>" + esc(f.text);
    return s;
  };
  h += "<h2>" + esc(L("Health of the drive", "Zustand des Laufwerks")) + "</h2><table>\n";
  auto line = [&](const std::string & k, const std::string & x, const std::string & y) { h += "<tr><th>" + k + "</th><td>" + x + "</td>" + (a ? "<td>" + y + "</td>" : "") + "</tr>\n"; };
  if (a) line("", std::string("<b>") + L("before", "vorher") + "</b>", std::string("<b>") + L("afterwards", "nachher") + "</b>");
  line(esc(L("Rating", "Bewertung")), cell(b), a ? cell(*a) : "");
  auto split = [](const std::string & s) { const size_t p = s.find(": "); return std::make_pair(s.substr(0, p), p == std::string::npos ? std::string() : s.substr(p + 2)); };
  std::vector<std::string> names;
  std::vector<std::pair<std::string, std::string>> fb, fa;
  for (const auto & s : health_facts(b)) { fb.push_back(split(s)); names.push_back(fb.back().first); }
  if (a) for (const auto & s : health_facts(*a)) { fa.push_back(split(s)); if (std::find(names.begin(), names.end(), fa.back().first) == names.end()) names.push_back(fa.back().first); }
  auto get = [](const std::vector<std::pair<std::string, std::string>> & v, const std::string & k) { for (const auto & x : v) if (x.first == k) return x.second; return std::string("-"); };
  for (const auto & n : names) line(esc(n), esc(get(fb, n)), esc(get(fa, n)));
  h += "</table>\n<p><small>" + esc(L("Values that the drive itself reports (S.M.A.R.T.). They do not affect the result above.", "Werte, die das Laufwerk selbst meldet (SMART). Auf das Ergebnis oben haben sie keinen Einfluss.")) + "</small></p>\n";
}

static void log_and_end(std::string & h, const std::string & last = "")
{
  if (!out_lines().empty()) {
    h += "<h2>" + esc(L("Log", "Protokoll")) + "</h2><pre>";
    for (const auto & l : out_lines()) h += esc(l) + "\n";
    h += "</pre>\n";
  }
  h += last + "</body></html>\n";
}

bool write_report(const std::string & path, const EraseResult & r, const EraseOptions & o, uint32_t & err)
{
  const Drive & d = r.drive;
  std::string h = page(L("Erase report", "Löschprotokoll"), d);

  std::string verdict;
  if (!r.refused.empty() && !r.cancelled) verdict = L("NOT ERASED - refused", "NICHT GELÖSCHT - abgelehnt");
  else verdict = verdict_text(erase_verdict(r, o.verify));
  const std::string code = erase_verdict(r, o.verify);
  h += "<div class=\"res " + std::string(code == "erased" || (code == "already_empty" && surely_hard_disk(d)) ? "ok" : code == "already_empty" || code == "erased_unverified" || code == "erased_unproven" || code == "erased_unchecked" ? "warn" : "bad") + "\">" + esc(verdict) + "</div>\n";

  drive_table(h, d, L("Volumes before erasing", "Volumes vor dem Löschen"));

  h += "<h2>" + esc(L("Erase", "Löschen")) + "</h2><table>\n";
  row(h, L("Computer", "Computer"), os_computer_name());
  row(h, L("System", "System"), os_version() + (r.winpe ? " - WinPE" : ""));
  row(h, L("Started", "Beginn"), r.started);
  row(h, L("Finished", "Ende"), r.finished);
  row(h, L("Duration", "Dauer"), duration_str(r.seconds));
  if (!r.refused.empty() && !r.cancelled) row(h, L("Refused because", "Abgelehnt, weil"), r.refused);
  if (r.used >= 0) row(h, L("Method used", "Verwendetes Verfahren"), method_text(r.attempts[r.used].method));
  bool overwritten = false;
  for (const auto & a : r.attempts) if (a.method == Method::Overwrite) overwritten = true;
  if (overwritten) {
    std::string p = o.passes.size() == 1 ? std::string(L("zeros, one pass", "Nullen, ein Durchgang")) : fmt(L("%zu passes: %s", "%zu Durchgänge: %s"), o.passes.size(), passes_name(o.passes).c_str());
    uint64_t skipped = 0;
    bool nothing = false;
    for (const auto & a : r.attempts) if (a.method == Method::Overwrite) { skipped = a.skipped; nothing = a.command_ok && !a.written; }
    if (r.already_empty) p = L("not necessary, the drive was already empty", "nicht nötig, das Laufwerk war schon leer");
    else if (nothing) p = L("nothing written, the drive was empty after the previous step", "nichts geschrieben, das Laufwerk war nach dem vorigen Schritt leer");
    else if (skipped) p += fmt(L(", from the first data on (the first %s were empty)", ", ab den ersten Daten (die ersten %s waren leer)"), size_str(skipped).c_str());
    row(h, L("Overwriting", "Überschreiben"), p);
  }
  h += "</table>\n";

  if (!r.attempts.empty()) {
    h += "<h2>" + esc(L("Methods tried", "Versuchte Verfahren")) + "</h2><table>\n";
    h += "<tr><th>" + esc(L("Method", "Verfahren")) + "</th><td><b>" + esc(L("Result", "Ergebnis")) + "</b></td></tr>\n";
    for (const auto & a : r.attempts) {
      const bool given_up = r.cancelled && !a.command_ok && a.method == Method::Overwrite && &a == &r.attempts.back();      // the message says it all
      std::string v = (given_up ? std::string() : std::string(a.command_ok ? L("executed", "ausgeführt") : a.stop ? L("stopped", "angehalten") : L("not possible", "nicht möglich")) + " - ") + a.message +
                      " (" + duration_str(a.seconds) + ")";
      if (a.verified) v += std::string("; ") + (a.rest_empty ? L("verification: the rest is erased", "Prüfung: Der Rest ist gelöscht") : a.cmp.erased ? L("verification: erased", "Prüfung: gelöscht") : L("verification: DATA REMAINS", "Prüfung: DATEN VORHANDEN"));
      std::string cell = esc(v);
      for (const auto & l : a.log) cell += "<br><small>" + esc(l) + "</small>";
      if (!a.password.empty())
        cell += "<br><b>" + esc(L("ATA password set temporarily: ", "Vorübergehend gesetztes ATA-Passwort: ")) + "\"" + esc(a.password) + "\"</b>";
      row(h, method_text(a.method), cell, true);
    }
    h += "</table>\n";
  }

  h += "<h2>" + esc(L("Verification", "Prüfung")) + "</h2><table>\n";
  static const char * lvl_en[] = { "none", "quick (first/last MiB and 16 positions)", "random positions (%u, stored)", "extensive (about %u % of the drive)", "full (whole drive)" };
  static const char * lvl_de[] = { "keine", "wenig (erstes/letztes MiB und 16 Stellen)", "zufällige Stellen (%u, gemerkt)", "viel (etwa %u % des Laufwerks)", "alles (ganzes Laufwerk)" };
  std::string lvl = L(lvl_en[o.verify.kind], lvl_de[o.verify.kind]);
  const size_t at = lvl.find("%u");
  if (at != std::string::npos) lvl.replace(at, 2, std::to_string(o.verify.n));
  row(h, L("Level", "Stufe"), lvl);
  if (o.verify.is(Level::Random)) row(h, L("Random positions (seed)", "Zufällige Stellen (Startwert)"), fmt("%llu", (unsigned long long)o.seed));
  if (r.have_before && !o.verify.is(Level::None) && !o.verify.is(Level::Full)) {
    size_t n = volume_positions(d).size();
    if (n)
      row(h, L("Also checked", "Zusätzlich geprüft"),
          fmt(L("start of every volume (%zu positions of 1 MiB)", "Anfang jedes Volumes (%zu Stellen zu 1 MiB)"), n));
  }
  if (r.test.places)
    row(h, L("Test data", "Testdaten"), fmt(L("The drive was empty, so random data was written to %u places (%s) before erasing; read back correctly: %u places",
                                              "Das Laufwerk war leer, daher wurden vor dem Löschen an %u Stellen Zufallsdaten geschrieben (%s); richtig zurückgelesen: %u Stellen"),
                                            r.test.places, size_str(r.test.bytes).c_str(), r.test.intact));
  if (r.already_empty)
    row(h, L("Empty drive", "Leeres Laufwerk"), L("The whole drive was read and no data was found. Nothing was overwritten.", "Das ganze Laufwerk wurde gelesen, es wurden keine Daten gefunden. Es wurde nichts überschrieben."));
  if (r.have_before) {
    row(h, L("Before: blocks with data / empty", "Vorher: Blöcke mit Daten / leer"),
        fmt("%llu / %llu (%s %s)", (unsigned long long)r.before.n_data, (unsigned long long)(r.before.n_zero + r.before.n_ff),
            size_str(r.before.bytes).c_str(), L("read", "gelesen")));
  }
  if (r.used >= 0 && r.attempts[r.used].verified) {
    const Comparison & c = r.attempts[r.used].cmp;
    row(h, L("Afterwards: empty", "Nachher: leer"), fmt("%llu", (unsigned long long)c.empty_after));
    row(h, L("Afterwards: other data (normal after crypto erase)", "Nachher: andere Daten (normal nach Crypto Erase)"), fmt("%llu", (unsigned long long)c.changed_after));
    row(h, L("Afterwards: unchanged data", "Nachher: unveränderte Daten"), fmt("%llu", (unsigned long long)c.unchanged_data));
    row(h, L("Afterwards: unreadable", "Nachher: nicht lesbar"), fmt("%llu", (unsigned long long)c.unreadable_after));
    if (c.unverifiable)
      row(h, L("Unreadable before, data afterwards (cannot be judged)", "Vorher nicht lesbar, danach Daten (nicht beurteilbar)"), fmt("%llu", (unsigned long long)c.unverifiable));
  }
  h += "</table>\n<p><small>" +
       esc(L("Only checksums and the classes empty/data are compared, never content. A block counts as erased if it is empty or "
             "contains completely different data than before (crypto erase).",
             "Verglichen werden nur Prüfsummen und die Einstufung leer/Daten, nie Inhalte. Ein Block gilt als gelöscht, wenn er leer ist "
             "oder völlig andere Daten als vorher enthält (Crypto Erase).")) + "</small></p>\n";

  if (!r.warnings.empty()) {
    h += "<h2>" + esc(L("Notes", "Hinweise")) + "</h2><div class=\"res warn\" style=\"font-size:1em;font-weight:400\"><ul>\n";
    for (const auto & w : r.warnings) h += "<li>" + esc(w) + "</li>\n";
    h += "</ul></div>\n";
  }
  if (r.refused.empty() || r.cancelled) health_table(h, r.health_before, r.have_health_after ? &r.health_after : nullptr);
  if (!r.plan.notes.empty() || !r.plan.alternatives.empty()) {
    h += "<h2>" + esc(L("Erase functions of the drive", "Löschfunktionen des Laufwerks")) + "</h2><ul>\n";
    for (const auto & n : r.plan.notes) h += "<li>" + esc(n) + "</li>\n";
    for (const auto & n : capability_lines(d)) h += "<li>" + esc(n) + "</li>\n";
    h += "</ul>\n";
    if (!r.success && !r.plan.alternatives.empty()) {
      h += "<p><b>" + esc(L("Alternatives:", "Alternativen:")) + "</b></p><ul>\n";
      for (const auto & n : r.plan.alternatives) h += "<li>" + esc(n) + "</li>\n";
      h += "</ul>\n";
    }
  }
  std::string last;
  // Only where it matters: with this password a drive that stayed locked can be unlocked
  bool fixed = false;
  for (const auto & a : r.attempts) if (a.password == WINPE_ATA_PASSWORD) fixed = true;
  if (fixed) last = "<p><small>" + esc(L("In WinPE, Windows only accepts Microsoft's fixed password for ATA Secure Erase: ", "Unter WinPE akzeptiert Windows für ATA Secure Erase nur das feste Microsoft-Passwort: ")) +
       "<code>" + WINPE_ATA_PASSWORD + "</code></small></p>\n";
  log_and_end(h, last);

  return os_write_file(path, h, err);
}

bool write_read_report(const std::string & path, const ReadReport & r, uint32_t & err)
{
  const Drive & d = r.drive;
  std::string h = page(r.scan ? L("Error check report", "Protokoll der Fehlerprüfung") : L("Data check report", "Protokoll der Datenprüfung"), d);
  const std::string v = r.scan ? surface_verdict(r.surface) : check_verdict(r.check);
  std::string text = surface_text(r.surface), css;
  if (r.scan) css = v == "no_errors" ? "ok" : v == "weak_places" || v == "cancelled" ? "warn" : "bad";
  else {
    text = v == "data" ? L("NOT EMPTY", "NICHT LEER") : v == "cancelled" ? L("CANCELLED, nothing found so far", "ABGEBROCHEN, bis dahin nichts gefunden")
         : v != "empty" ? L("NOT READABLE", "NICHT LESBAR") : r.check.complete ? L("EMPTY: the whole drive was read", "LEER: Das ganze Laufwerk wurde gelesen") : L("NO DATA in the samples", "KEINE DATEN in den Stichproben");
    css = v == "empty" && r.check.complete ? "ok" : v == "unreadable" ? "bad" : "warn";
  }
  h += "<div class=\"res " + css + "\">" + esc(text) + "</div>\n";
  drive_table(h, d, "Volumes");

  h += "<h2>" + esc(L("Test", "Prüfung")) + "</h2><table>\n";
  row(h, "Computer", os_computer_name());
  row(h, "System", os_version() + (is_winpe() ? " - WinPE" : ""));
  row(h, L("Started", "Beginn"), r.started);
  row(h, L("Finished", "Ende"), r.finished);
  row(h, L("Duration", "Dauer"), duration_str(r.scan ? r.surface.seconds : r.check.seconds));
  if (r.scan) {
    row(h, L("What was done", "Vorgehen"), L("Every sector was read; places with errors were read again and narrowed down. Nothing was written.", "Jeder Sektor wurde gelesen; Stellen mit Fehlern wurden erneut gelesen und eingegrenzt. Es wurde nichts geschrieben."));
    std::string x;
    for (const auto & l : surface_lines(r.surface, d)) x += (x.empty() ? "" : "<br>") + esc(l);
    row(h, L("Result", "Ergebnis"), x, true);
    row(h, L("Content", "Inhalt"), content_text(r.surface, r.check));
    if (r.check.e.used()) row(h, L("First data found at", "Erste gefundene Daten bei"), fmt("%s (%s %llu)", size_str(r.check.e.first).c_str(), "Byte", (unsigned long long)r.check.e.first));
  } else {
    const CheckResult & c = r.check;
    row(h, L("What was done", "Vorgehen"), std::string(r.smart ? L("Read until the answer was known", "Gelesen, bis die Antwort feststand") : L("Samples were read: ", "Stichproben gelesen: ")) + (r.smart ? "" : level_name(r.level)) +
           L(". Nothing was written.", ". Es wurde nichts geschrieben."));
    if (!r.smart && r.level.is(Level::Random)) row(h, L("Random positions (seed)", "Zufällige Stellen (Startwert)"), fmt("%llu", (unsigned long long)r.seed));
    row(h, L("Read", "Gelesen"), size_str(c.bytes) + (c.complete ? L(" (the whole drive)", " (das ganze Laufwerk)") : ""));
    row(h, L("Blocks with data / empty / not readable", "Blöcke mit Daten / leer / nicht lesbar"), fmt("%llu / %llu / %llu", (unsigned long long)c.s.n_data, (unsigned long long)(c.s.n_zero + c.s.n_ff), (unsigned long long)c.s.n_unreadable));
    if (v == "data") {
      row(h, L("Looks like", "Sieht aus wie"), judgement_text(c.j, c.e));
      row(h, L("First data found at", "Erste gefundene Daten bei"), fmt("%s (%s %llu)", size_str(c.e.first).c_str(), "Byte", (unsigned long long)c.e.first));
    }
    if (v == "empty" && !surely_hard_disk(d)) row(h, L("Note", "Hinweis"), L("SSDs and USB sticks can report deleted areas as empty although remains are still in the flash memory.", "SSDs und USB-Sticks können gelöschte Bereiche als leer melden, obwohl im Flash-Speicher noch Reste liegen."));
  }
  h += "</table>\n";
  h += "<p><small>" + esc(L("The kind of data is an estimate, not a proof. Contents are never stored.", "Die Art der Daten ist eine Einschätzung, kein Beweis. Inhalte werden nie gespeichert.")) + "</small></p>\n";
  health_table(h, r.health, nullptr);
  log_and_end(h);
  return os_write_file(path, h, err);
}

} // namespace nbl
