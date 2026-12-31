// SPDX-License-Identifier: GPL-3.0-or-later
// NoBitsLeft GUI - a window full of drives, and one button you should think about twice
// Copyright (c) 2026 Markus Debus
//
// This program erases nothing. It shows what NoBitsLeft reports, collects what the user wants
// and passes it on (client.cpp). All safety checks live in NoBitsLeft, so a bug in here can
// annoy you, but it cannot erase your system drive.
#include "client.h"
#include "lang.h"
#include "look.h"
#include "single.h"
#include "../common.h"
#include "icon.h"
#include <algorithm>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <wx/activityindicator.h>
#include <wx/modalhook.h>
#include <wx/wx.h>
#include <wx/aboutdlg.h>
#include <wx/choice.h>
#include <wx/config.h>
#include <wx/dataview.h>
#include <wx/dirdlg.h>
#include <wx/fileconf.h>
#ifdef _WIN32
#include <wx/msw/regconf.h>
#endif
#include <wx/filename.h>
#include <wx/hyperlink.h>
#include <wx/listctrl.h>
#include <wx/log.h>
#include <wx/radiobut.h>
#include <wx/mstream.h>
#include <wx/richmsgdlg.h>
#include <wx/spinbutt.h>
#include <wx/spinctrl.h>
#include <wx/splitter.h>
#include <wx/srchctrl.h>
#include <wx/statline.h>
#include <wx/stdpaths.h>
#ifdef _WIN32
#include <windows.h>
#include <shellapi.h>
#else
#include <unistd.h>
#include <fcntl.h>
#include <sys/stat.h>
#endif

using namespace gui;

static wxString U(const std::string & s) { return wxString::FromUTF8(s.data(), s.size()); }
static std::string S(const wxString & s) { return std::string(s.utf8_str()); }

// ---------------------------------------------------------------------------
// Settings. This is a tool for the stick in the pocket, so they travel with it: NoBitsLeft.ini, next to
// the program. If that folder cannot be written (a write-protected stick, /usr/bin), changes go to the
// user's own folder, and a NoBitsLeft.ini next to the program supplies the defaults
static wxString program_dir() { return wxFileName(wxStandardPaths::Get().GetExecutablePath()).GetPath(); }

static bool can_write(const wxString & dir)
{
  // Asking for permissions is a science of its own, especially on Windows. Trying is not
  if (dir.empty()) return false;
#ifndef _WIN32
  if (!geteuid() && dir.StartsWith("/usr/")) return false;       // root may, but should not
#endif
  wxLogNull quiet;
  const wxString t = wxFileName::CreateTempFileName(dir + wxFileName::GetPathSeparator() + "nbl");
  return !t.empty() && wxRemoveFile(t);
}

static bool flush_settings()
{
  wxLogNull quiet;                       // the stick is gone? Then the settings are the smaller problem
  return wxConfigBase::Get()->Flush();
}

static void open_settings()
{
  const wxString here = program_dir() + wxFileName::GetPathSeparator() + "NoBitsLeft.ini";
#ifdef _WIN32
  const wxString user = wxStandardPaths::Get().GetUserConfigDir() + "\\NoBitsLeft.ini";
#else
  wxString x;
  const wxString user = (wxGetEnv("XDG_CONFIG_HOME", &x) && !x.empty() ? x : wxGetHomeDir() + "/.config") + "/NoBitsLeft.conf";
#endif
  if (can_write(program_dir()))
    wxConfigBase::Set(new wxFileConfig("NoBitsLeft", "fixsomebits", here, "", wxCONFIG_USE_LOCAL_FILE));
  else if (wxFileExists(here))
    wxConfigBase::Set(new wxFileConfig("NoBitsLeft", "fixsomebits", user, here, wxCONFIG_USE_LOCAL_FILE | wxCONFIG_USE_GLOBAL_FILE));
  else
    wxConfigBase::Set(new wxFileConfig("NoBitsLeft", "fixsomebits", user, "", wxCONFIG_USE_LOCAL_FILE));
  wxConfigBase::Get()->SetExpandEnvVars(false);      // a folder may be called "100%" or "$$$"
}

// Up to 1.8.6 the settings were in the registry or in ~/.config. Take them along once. The registry is
// swept afterwards; the file in ~/.config stays, a copy in /usr/bin may still be using it
static void import_settings()
{
  wxConfigBase * c = wxConfigBase::Get();
  if (c->GetNumberOfEntries()) return;
#ifdef _WIN32
  wxRegConfig old("NoBitsLeft", "fixsomebits");
#else
  wxFileConfig old("NoBitsLeft", "fixsomebits", "", "", wxCONFIG_USE_LOCAL_FILE | wxCONFIG_USE_XDG);
#endif
  wxString name;
  long i;
  size_t n = 0;
  for (bool more = old.GetFirstEntry(name, i); more; more = old.GetNextEntry(name, i), n++) {
    // Was always stored, chosen or not
    if (name == "ReportFolder" && old.Read(name, "") == wxStandardPaths::Get().GetDocumentsDir()) continue;
    if (old.GetEntryType(name) == wxConfigBase::Type_Integer) c->Write(name, old.ReadLong(name, 0));
    else c->Write(name, old.Read(name, ""));
  }
  if (!n || !flush_settings()) return;
#ifdef _WIN32
  wxLogNull quiet;
  old.DeleteAll();
#endif
}

static wxString str(const json & j, const char * key)
{
  auto i = j.find(key);
  return i != j.end() && i->is_string() ? U(i->get<std::string>()) : wxString();
}
static uint64_t num(const json & j, const char * key)
{
  auto i = j.find(key);
  return i != j.end() && i->is_number() ? i->get<uint64_t>() : 0;
}
static bool yes(const json & j, const char * key)
{
  auto i = j.find(key);
  return i != j.end() && i->is_boolean() && i->get<bool>();
}

static wxString size_text(uint64_t b)
{
  // Same rounding as on the label of the drive: 10^12, not 2^40. The marketing department won
  if (b >= 1000000000000ull) return wxString::Format("%.*f TB", b % 1000000000000ull < 5000000000ull ? 0 : 2, b / 1e12);
  if (b >= 1000000000ull) return wxString::Format("%.0f GB", b / 1e9);
  return wxString::Format("%.0f MB", b / 1e6);
}

// For the progress "2 GB of 2 GB (87 %)" would be a bit coarse as well
static wxString part_text(uint64_t b, uint64_t total)
{
  if (total >= 10000000000ull && total < 1000000000000ull) return size_text(b);
  wxString t = b >= 1000000000000ull ? wxString::Format("%.2f TB", b / 1e12) : b >= 1000000000ull && total < 1000000000000ull ? wxString::Format("%.2f GB", b / 1e9) : size_text(b);
  if (current_language() != "en") t.Replace(".", ",");
  return t;
}

// For broken places "0 MB at 88 GB" would be a bit coarse
static wxString fine_text(uint64_t b)
{
  wxString t = b >= 1000000000ull ? wxString::Format("%.3f GB", b / 1e9) : b >= 1000000ull ? wxString::Format("%.1f MB", b / 1e6) : wxString();
  if (current_language() != "en") t.Replace(".", ",");      // 87.654 GB would be quite a lot in German
  if (!t.empty()) return t;
  return b % 1024 ? wxString::Format("%llu bytes", (unsigned long long)b) : wxString::Format("%llu KiB", (unsigned long long)b / 1024);
}

static wxString time_text(uint64_t s)
{
  if (s >= 3600) return wxString::Format("%u:%02u:%02u", (unsigned)(s / 3600), (unsigned)(s / 60 % 60), (unsigned)(s % 60));
  return wxString::Format("%u:%02u", (unsigned)(s / 60), (unsigned)(s % 60));
}

static wxColour warning_colour() { return dark() ? wxColour(255, 170, 70) : wxColour(170, 75, 0); }

static wxString method_name(const std::string & id) { return has_text("m." + id) ? tr_args("m." + id, {}) : U(id); }

// A message of NoBitsLeft in the language of the user: by its code. If this GUI is older than
// NoBitsLeft and does not know the code, the text that came along is still better than silence
static wxString msg_text(const json & m)
{
  const std::string key = "msg." + S(str(m, "code"));
  if (!has_text(key)) return str(m, "text");
  std::vector<wxString> args;
  auto a = m.find("args");
  if (a != m.end() && a->is_array())
    for (const auto & x : *a) if (x.is_string()) { std::string v = x.get<std::string>(); args.push_back(has_text("m." + v) ? method_name(v) : U(v)); }
  return tr_args(key, args);
}

struct Settings {
  // Overwriting. Which method comes first is no question for the user: NoBitsLeft tries them from best to
  // worst. He only decides how far overwriting goes, if it comes to that
  enum Scope { Auto, SkipEmpty, All, Force } scope = Auto;
  std::string verify = "random-8192";
  std::string passes = "00";             // overwriting: see PASSES
  bool offline = false;
  bool operator==(const Settings & o) const
  { return scope == o.scope && verify == o.verify && offline == o.offline && passes == o.passes; }
};
static const char * const SCOPE[] = { "auto", "skip", "all", "force" };
static const int N_SCOPE = (int)WXSIZEOF(SCOPE);
// What can be chosen for overwriting. The last pass is always zeros
static const char * const PASSES[] = { "00", "random,00", "00,FF,00", "00,FF,random,00", "00,FF,00,FF,00,FF,AA,00" };
static const int N_PASSES = (int)WXSIZEOF(PASSES);
static unsigned pass_count(const std::string & p) { return 1 + (unsigned)std::count(p.begin(), p.end(), ','); }
static wxString passes_text(const std::string & p)
{
  if (p == "00") return tr("passes.once");
  wxString t = U(p);
  t.Replace("random", tr("passes.random"));
  t.Replace(",", L" \u2192 ");
  return tr("passes.many", { wxString::Format("%u", pass_count(p)), t });
}
static const char * const VERIFY[] = { "none", "quick", "random", "random-2048", "random-4096", "random-8192", "random-16384", "extensive", "extensive-5", "extensive-10", "full" };
static const int N_VERIFY = (int)WXSIZEOF(VERIFY);

// "random-4096" is one text with a number in it, not a text of its own. prefix: "verify." or "help.v_"
static wxString verify_text(const char * prefix, const std::string & id)
{
  const size_t dash = id.find('-');
  const std::string kind = id.substr(0, dash);
  const std::string n = dash != std::string::npos ? id.substr(dash + 1) : kind == "random" ? "1024" : "1";
  return tr_args(prefix + kind, { U(n) });
}

enum Job { NoJob, Erase, Check, Scan };

struct Row {
  json d;                                // as reported by "list"
  std::string id, fp;
  bool locked = false, checked = false, own = false;   // own: settings differ from the default
  Settings set;
  Settings confirmed;                    // as they were when the last erase was confirmed
  enum State { Idle, Queued, Running, Done } state = Idle;
  bool active() const { return state == Queued || state == Running; }
  Job job = NoJob;                       // what is being done, or was done last
  bool in_run = false;                   // belongs to what is counted in the header and in the summary
  bool changed = false;                  // erased, and nobody has told us what it looks like now
  bool cancelling = false;
  json progress, result;
  uint64_t peak = 0;                     // fastest speed so far (MB/s)
  bool slow = false;                     // an SSD out of breath
  json rest;                             // methods for the next run, if some have failed already; null: all of them
  bool held() const { return state == Done && yes(result, "held"); }
  wxString log, when;                    // log of the running or last run, and when that one ended

  wxString model() const { return str(d, "model"); }
  wxString serial() const { return str(d, "serial"); }
  // What the drive says about itself, and what NoBitsLeft makes of it. Only a hint
  std::string health() const { const std::string l = d.contains("health") ? S(str(d["health"], "level")) : ""; return has_text("health." + l) ? l : "unknown"; }
  bool in_database() const { return d.contains("health") && !str(d["health"], "family").empty(); }
  wxString health_text() const { return tr_args("health." + health(), {}); }
  int health_rank() const { const std::string h = health(); return h == "bad" ? 0 : h == "caution" ? 1 : h == "good" ? 3 : 2; }
  wxString health_reasons(const wxString & bullet) const
  {
    wxString t;
    if (d.contains("health")) for (const auto & m : d["health"].value("findings", json::array())) t += (t.empty() ? "" : "\n") + bullet + msg_text(m);
    return t;
  }
  wxString health_facts(const wxString & bullet) const      // one line each
  {
    wxString t;
    if (!d.contains("health")) return t;
    const json & h = d["health"];
    // The reasons above have already told some of the numbers
    auto said = [&](const std::string & k) {
      static const std::pair<const char *, const char *> SAME[] = { { "h_reallocated", "reallocated" }, { "h_pending", "pending" }, { "h_uncorrectable", "uncorrectable" }, { "h_media", "media_errors" },
        { "h_worn", "wear" }, { "h_worn_out", "wear" }, { "h_hot", "temperature" }, { "h_spare", "spare" } };
      for (const auto & m : h.value("findings", json::array())) for (const auto & x : SAME) if (k == x.second && str(m, "code") == x.first) return true;
      return false;
    };
    for (const char * k : { "hours", "written", "wear", "spare", "temperature", "reallocated", "pending", "uncorrectable", "media_errors" })
      if (h.contains(k) && !said(k)) {
        const wxString x = tr_args(std::string("fact.") + k, { !strcmp(k, "written") ? size_text(num(h, k)) : wxString::Format("%llu", (unsigned long long)num(h, k)) });
        t += (t.empty() ? "" : "\n") + bullet + x.Left(1).Upper() + x.Mid(1);
      }
    return t;
  }
  bool has_flag(const char * f) const { for (const auto & x : d["flags"]) if (x == f) return true; return false; }
  wxString content() const
  {
    wxString r;
    if (has_flag("system")) r = tr("content.system");
    if (has_flag("pagefile")) r += (r.empty() ? "" : ", ") + tr("content.pagefile");
    for (const auto & v : d["volumes"]) {
      wxString n = str(v, "name"), l = str(v, "label");
      n.Replace("/dev/", "");
      if (!l.empty()) n += (n.empty() ? "" : " ") + l;
      if (!n.empty()) r += (r.empty() ? "" : ", ") + n;
    }
    return r.empty() ? tr("content.empty") : r;
  }
  wxString method_text() const
  {
    if (locked) return "-";
    const json m = methods();
    wxString r = m.empty() ? wxString("-") : method_name(m[0].get<std::string>());
    if (set.scope == Settings::Force) r = tr("method.forced", { r });
    if (!m.empty() && m[0] == "overwrite" && pass_count(set.passes) > 1) r += wxString::Format(L" (%u\u00d7)", pass_count(set.passes));
    return own ? r + " *" : r;
  }
  wxString result_text() const
  {
    std::string r = S(str(result, "result"));
    if (r == "cancelled" && yes(result, "erase_started")) r = "cancelled_part";
    if (r == "empty" && !yes(result, "complete")) r = "empty_samples";
    if (r == "data" && !kind().empty()) return tr_args("kind." + kind(), {});
    if (yes(result, "held")) r = "held";
    if (str(result, "job") == "scan" && !str(result, "content").empty() && r != "unreadable" && r != "cancelled") {
      const std::string c = S(str(result, "content"));
      if (c == "empty") return tr_args("result." + r, {}) + ", " + tr("result.empty");
      if (c == "data") return tr_args("result." + r, {}) + ", " + (kind().empty() ? tr("result.data") : tr_args("kind." + kind(), {}));
    }
    return tr_args("result." + r, {});
  }
  // After a check: what the data looks like ("data", "random", "encrypted", "pattern", "table")
  std::string kind() const
  {
    if (!result.contains("judgement")) return "";
    const std::string k = S(str(result["judgement"], "kind"));
    return has_text("kind." + k) ? k : "";
  }
  bool overwrites() const { for (const auto & x : methods()) if (x == "overwrite") return true; return false; }
  bool has_better() const { return !d["methods"].empty() && d["methods"][0] != "overwrite"; }
  // An SSD calls deleted areas empty while the data may still be in its chips (TRIM). So unless the user
  // has decided, "empty" is only believed from hard disks
  bool hard_disk() const { return yes(d, "hard_disk"); }
  // Several passes are meant for the whole drive, so there is nothing to skip
  bool skip_empty() const { return set.passes == "00" && (set.scope == Settings::SkipEmpty || (set.scope == Settings::Auto && hard_disk())); }
  // What would be tried, in this order
  json methods() const { return set.scope == Settings::Force ? json::array({ "overwrite" }) : d["methods"]; }
  // Frozen by the BIOS: unfreezing would bring back its own erase function
  // (unless it has one that does not care, like Sanitize on some SSDs)
  bool frozen_matters() const { return yes(d, "frozen_matters"); }
  bool wants_unfreeze() const { return !locked && frozen_matters() && set.scope != Settings::Force; }
  int result_class() const               // 1 good, -1 bad, 0 neither
  {
    if (state != Done) return 0;
    std::string r = S(str(result, "result"));
    if (r == "empty" && !yes(result, "complete")) return 0;      // samples prove nothing
    if (r == "already_empty" && !hard_disk()) return 0;          // TRIM
    if (r == "erased" || r == "empty" || r == "already_empty" || r == "no_errors") return 1;
    if (r == "weak_places") return 0;
    if (r == "data" && (kind() == "random" || kind() == "pattern" || kind() == "table")) return 0;      // not empty, but nothing to be scared of
    if (r == "erased_unverified" || r == "erased_unproven" || r == "erased_unchecked" || (r == "cancelled" && !yes(result, "erase_started"))) return 0;
    return -1;
  }
  wxString status_text() const
  {
    switch (state) {
      case Queued: return tr("status.queued");
      case Done: return result_text();
      case Running: {
        if (cancelling) return tr("status.cancelling");
        std::string p = S(str(progress, "phase"));
        wxString t = p == "erase" ? tr("status.erasing") : p == "before" ? tr("status.before") : p == "after" ? tr("status.after") : p == "check" ? tr("status.checking") : tr("status.preparing");
        const std::string step = S(str(progress, "step"));
        if (p == "erase" && step == "read") t = tr("status.searching");
        else if (p == "check" && step == "all") t = tr("status.checking_all");
        else if (p == "check" && step == "scan") t = tr("status.checking_all");
        else if (p == "check" && step == "recheck") t = tr("status.rechecking");
        else if (p == "erase" && num(progress, "passes") > 1) t += " " + wxString::Format("%llu/%llu", (unsigned long long)num(progress, "pass"), (unsigned long long)num(progress, "passes"));
        if (progress.contains("remaining") && progress["remaining"].is_number()) t += ", " + tr("time.remaining", { time_text(num(progress, "remaining")) });
        else if (progress.contains("elapsed")) t += ", " + tr("time.elapsed", { time_text(num(progress, "elapsed")) });
        if (num(progress, "speed")) t += L"  \u00b7  " + wxString::Format("%llu MB/s", (unsigned long long)num(progress, "speed"));
        return t;
      }
      default: return locked ? tr("status.locked") : frozen_matters() ? tr("status.frozen") : tr("status.ready");
    }
  }
  char status_kind() const               // see StatusRenderer
  {
    switch (state) {
      case Queued: return 'q';
      case Running: return 'w';
      case Done: return result_class() > 0 ? 'g' : result_class() < 0 ? 'b' : 'n';
      default: return locked ? 'l' : frozen_matters() ? 'f' : 'r';
    }
  }
  const char * type_icon() const
  {
    const wxString b = str(d, "bus").BeforeFirst(' '), t = str(d, "type");
    return b == "USB" ? "usb" : b == "NVMe" ? "nvme" : t == "hdd" ? "hdd" : "ssd";
  }
  bool unknown_progress() const { return state == Running && !(progress.contains("percent") && progress["percent"].is_number()); }
  int percent() const
  {
    if (state == Done) return result_class() >= 0 && S(str(result, "result")) != "cancelled" ? 100 : -1;
    if (state != Running) return -1;
    return progress.contains("percent") && progress["percent"].is_number() ? (int)progress["percent"].get<double>() : 0;
  }
};

enum Col { C_CHECK, C_DEVICE, C_DRIVE, C_SERIAL, C_SIZE, C_BUS, C_CONTENT, C_HEALTH, C_METHOD, C_STATUS, C_PROGRESS, C_COUNT };
static const char * const COL_ID[C_COUNT] = { "check", "device", "drive", "serial", "size", "bus", "content", "health", "method", "status", "progress" };   // for the configuration

// The table. It holds nothing but row numbers; the truth lives in Frame::rows_
class Model : public wxDataViewIndexListModel {
public:
  std::vector<Row *> view;
  std::function<void()> changed;
  mutable std::map<std::string, wxBitmapBundle> icons;

  void show(std::vector<Row *> v) { view = std::move(v); Reset((unsigned)view.size()); }
  void GetValueByRow(wxVariant & v, unsigned r, unsigned c) const override
  {
    if (r >= view.size()) return;
    const Row & x = *view[r];
    switch (c) {
      case C_CHECK: v = x.checked; break;
      case C_DRIVE: v << wxDataViewIconText(x.model(), icons[x.type_icon()]); break;
      case C_DEVICE: v = str(x.d, "label"); break;
      case C_SERIAL: v = x.serial(); break;
      case C_SIZE: v = size_text(num(x.d, "size")); break;
      case C_BUS: v = str(x.d, "bus"); break;
      case C_CONTENT: v = x.content(); break;
      case C_HEALTH: { const std::string h = x.health(); v = wxString(h == "good" ? 'g' : h == "caution" ? 'n' : h == "bad" ? 'b' : 'r') + x.health_text(); break; }
      case C_METHOD: v = x.method_text(); break;
      case C_STATUS: v = wxString(x.status_kind()) + x.status_text(); break;
      case C_PROGRESS: v = x.unknown_progress() ? -1L : (long)std::max(0, x.percent()); break;
    }
  }
  bool SetValueByRow(const wxVariant & v, unsigned r, unsigned c) override
  {
    if (c != C_CHECK || r >= view.size()) return false;
    view[r]->checked = v.GetBool();
    if (changed) changed();
    return true;
  }
  bool HasValue(const wxDataViewItem & i, unsigned c) const override
  {
    const unsigned r = GetRow(i);
    if (r >= view.size()) return false;
    if (c == C_PROGRESS) return view[r]->percent() >= 0;
    return true;
  }
  bool IsEnabledByRow(unsigned r, unsigned c) const override { return c != C_CHECK || r < view.size(); }
  bool GetAttrByRow(unsigned r, unsigned c, wxDataViewItemAttr & a) const override
  {
    if (r >= view.size()) return false;
    const Row & x = *view[r];
    if (x.locked) { a.SetColour(wxSystemSettings::GetColour(wxSYS_COLOUR_GRAYTEXT)); return true; }
    if (c == C_METHOD && x.own) { a.SetColour(accent()); a.SetBold(true); return true; }
    return false;
  }
  int Compare(const wxDataViewItem & a, const wxDataViewItem & b, unsigned c, bool asc) const override
  {
    const unsigned i = GetRow(a), j = GetRow(b);
    if (i >= view.size() || j >= view.size()) return 0;
    const Row & x = *view[i], & y = *view[j];
    int r = 0;
    if (c == C_SIZE) { uint64_t p = num(x.d, "size"), q = num(y.d, "size"); r = p < q ? -1 : p > q; }
    else if (c == C_CHECK) r = (int)y.checked - (int)x.checked;
    else if (c == C_HEALTH) r = x.health_rank() - y.health_rank();      // trouble first
    else if (c == C_PROGRESS) r = x.percent() - y.percent();
    else if (c == C_DRIVE) r = wxCmpNatural(x.model(), y.model());
    else if (c == C_STATUS) r = wxCmpNatural(x.status_text(), y.status_text());
    else {
      wxVariant p, q;
      GetValueByRow(p, i, c);
      GetValueByRow(q, j, c);
      r = wxCmpNatural(p.GetString(), q.GetString());         // sda, sdb ... disk 9 before disk 10
    }
    if (!r) r = (int)i - (int)j;
    return asc ? r : -r;
  }
};

// What a method does, in one paragraph and without the word "namespace"
static const char * method_help(const std::string & id)
{
  auto has = [&](const char * x) { return id.find(x) != std::string::npos; };
  if (id.empty()) return "help.auto";
  if (has("format-crypto") || has("reinit-default")) return "help.format_crypto";
  if (has("format")) return "help.format";
  if (has("secure-erase-enhanced")) return "help.secure_enhanced";
  if (has("secure-erase")) return "help.secure";
  if (has("ata-sanitize-crypto") || has("sat-sanitize-crypto")) return "help.scramble";
  if (has("block")) return "help.sanitize_block";
  if (has("crypto")) return "help.sanitize_crypto";
  return "help.overwrite";
}

// Taking a drive offline: nobody has needed it so far, so it is hidden. NoBitsLeft itself still knows it
static const bool OFFLINE_OPTION = false;

// All options side by side. Entries of a drop-down list cannot have tooltips, so here they are
class HelpDialog : public wxDialog {
public:
  HelpDialog(wxWindow * p, bool windows) : wxDialog(p, wxID_ANY, tr("help.title"), wxDefaultPosition, wxDefaultSize, wxDEFAULT_DIALOG_STYLE | wxRESIZE_BORDER)
  {
    auto * top = new wxBoxSizer(wxVERTICAL);
    auto * sw = new wxScrolledWindow(this, wxID_ANY, wxDefaultPosition, FromDIP(wxSize(860, 560)), wxVSCROLL);
    sw->SetScrollRate(0, FromDIP(12));
    auto * s = new wxBoxSizer(wxVERTICAL);
    const int B = FromDIP(8);
    auto head = [&](wxString t) {
      if (t.EndsWith(":")) t.RemoveLast();
      auto * h = new wxStaticText(sw, wxID_ANY, t.Trim());
      h->SetFont(h->GetFont().Bold().Larger());
      h->SetForegroundColour(accent());
      s->Add(h, 0, wxLEFT | wxTOP, B * 2);
      auto * g = new wxFlexGridSizer(2, B, B * 2);
      s->Add(g, 0, wxALL, B * 2);
      return g;
    };
    auto line = [&](wxFlexGridSizer * g, wxString name, const wxString & help) {
      if (name.EndsWith(":")) name.RemoveLast();
      auto * n = new wxStaticText(sw, wxID_ANY, name.Trim(), wxDefaultPosition, FromDIP(wxSize(220, -1)));
      n->SetFont(n->GetFont().Bold());
      n->Wrap(FromDIP(215));
      auto * t = new wxStaticText(sw, wxID_ANY, help);
      t->Wrap(FromDIP(565));
      g->Add(n);
      g->Add(t);
    };
    auto plain = [](const char * k) { return wxMenuItem::GetLabelText(tr(k)); };
    auto * g = head(tr("help.use"));
    line(g, tr("help.ticks_title"), tr("help.ticks"));
    line(g, plain("btn.check"), tr("tip.check") + L"\n\u2022 " + tr("check.smart") + L"\n\u2022 " + tr("check.samples") + L"\n\u2022 " + tr("check.all"));
    line(g, plain("btn.erase"), tr("tip.erase"));
    line(g, plain("btn.cancel"), tr("tip.cancel"));
    g = head(tr("col.method"));
    line(g, tr("help.order_title"), tr("help.auto"));
    line(g, "Sanitize Block Erase", tr("help.sanitize_block"));
    line(g, "Sanitize Crypto Erase", tr("help.sanitize_crypto"));
    line(g, "ATA Enhanced Secure Erase", tr("help.secure_enhanced"));
    line(g, "ATA Secure Erase", tr("help.secure"));
    line(g, "NVMe Format", tr("help.format"));
    line(g, method_name("reinit-default"), tr("help.format_crypto"));
    line(g, "ATA Sanitize Crypto Scramble", tr("help.scramble"));
    line(g, method_name("overwrite"), tr("help.overwrite"));
    g = head(tr("set.passes"));
    line(g, tr("set.scope"), tr("help.onlydata"));
    for (const char * x : SCOPE) line(g, tr_args(std::string("scope.") + x, {}), !strcmp(x, "auto") ? tr("help.s_auto") : tr_args(std::string("scope_hint.") + x, {}));
    line(g, tr("help.trim_title"), tr("help.trim"));
    line(g, tr("set.pattern"), tr("help.passes"));
    g = head(tr("set.verify_title"));
    line(g, tr("set.scope"), tr("set.verify_hint"));
    for (const char * v : { "none", "quick", "random-8192", "extensive", "full" }) line(g, verify_text("verify.", v), verify_text("help.v_", v));
    line(g, tr("help.testdata_title"), tr("help.testdata"));
    g = head(tr("col.status"));
    line(g, tr("status.frozen"), tr("help.frozen") + "\n" + tr("tip.frozen", { plain("menu.drives") + " - " + plain("menu.unfreeze").BeforeFirst('(').Trim() }));
    line(g, tr("status.locked"), tr("bar.locked_tip"));
    g = head(tr("col.health"));
    line(g, tr("health.good") + ", " + tr("health.caution") + ", " + tr("health.bad"), tr("help.health"));
    line(g, tr("health.unknown"), tr("help.health_unknown"));
    g = head(plain("menu.options"));
    line(g, plain("menu.parallel"), tr("help.parallel"));
    line(g, plain("menu.offer"), tr("help.offer"));
    line(g, plain("menu.auto_database"), tr("help.database"));
    if (windows && OFFLINE_OPTION) line(g, tr("set.offline"), tr("help.offline"));
    sw->SetSizer(s);
    s->FitInside(sw);
    top->Add(sw, 1, wxEXPAND);
    auto * ok = new wxButton(this, wxID_OK, tr("btn.close"));
    ok->SetDefault();
    top->Add(ok, 0, wxALIGN_RIGHT | wxALL, B * 2);
    SetSizerAndFit(top);
    CentreOnParent();
  }
};

// "Are you sure?" gets clicked away before it is read. So the user has to do something that only works
// with open eyes. The last character of the serial number is the default: the first one is the same for
// a whole box of drives of one brand, and nobody learns anything by typing SSSSSS
static const char * const CONFIRM[] = { "serial_last", "serial_first", "name", "count", "tick", "off" };

static wxString proof_character(const Row & r, const std::string & how)
{
  wxString t = how == "name" ? r.model() : r.serial(), x;
  for (const wxUniChar c : t) if (wxIsalnum(c)) x += c;
  if (x.empty()) for (const wxUniChar c : r.model()) if (wxIsalnum(c)) x += c;      // no serial number: the name
  if (x.empty()) return "?";
  return (how == "serial_last" && !r.serial().empty() ? x.Last() : x[0]);
}

// How long to nap: "[ 30 ] seconds". The text around the number is told about every change
static wxSizer * nap_row(wxWindow * p, unsigned & nap, std::function<void()> changed)
{
  auto * s = new wxBoxSizer(wxHORIZONTAL);
  auto * t = new wxStaticText(p, wxID_ANY, tr("unfreeze.seconds"));
  auto * n = new wxSpinCtrl(p, wxID_ANY, "", wxDefaultPosition, wxDefaultSize, wxSP_ARROW_KEYS, 5, 600, (int)nap);
  for (wxWindow * w : { (wxWindow *)t, (wxWindow *)n }) w->SetToolTip(tr("unfreeze.seconds_tip"));
  auto set = [&nap, n, changed] { nap = (unsigned)std::min(600, std::max(5, n->GetValue())); changed(); };
  n->Bind(wxEVT_SPINCTRL, [set](wxSpinEvent &) { set(); });
  n->Bind(wxEVT_TEXT, [set](wxCommandEvent & e) { set(); e.Skip(); });       // typed, without leaving the field
  s->Add(t, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, p->FromDIP(8));
  s->Add(n, 0, wxALIGN_CENTER_VERTICAL);
  return s;
}

// Menu "Unfreeze": the same nap, but nothing is erased afterwards
class NapDialog : public wxDialog {
public:
  // offer: at the start of the program, with the names of the drives and the way to get rid of the question
  NapDialog(wxWindow * p, unsigned & nap, const wxString & offer = wxString()) : wxDialog(p, wxID_ANY, tr("err.title"))
  {
    const int B = FromDIP(12);
    auto * top = new wxBoxSizer(wxVERTICAL);
    if (!offer.empty()) {
      auto line = [&](const wxString & s, bool bold = false) {
        auto * x = new wxStaticText(this, wxID_ANY, wxControl::EscapeMnemonics(s));
        if (bold) x->SetFont(x->GetFont().Bold());
        x->Wrap(FromDIP(560));
        top->Add(x, 0, wxLEFT | wxRIGHT | wxTOP, B);
      };
      line(tr("offer.title"), true);
      line(offer);
      line(tr("offer.text"));
      line(tr("confirm.save_work") + " " + tr("offer.remote"));
      top->Add(nap_row(this, nap, [] {}), 0, wxLEFT | wxRIGHT | wxTOP, B);
      line(tr("offer.menu", { wxMenuItem::GetLabelText(tr("menu.options")) + " - " + wxMenuItem::GetLabelText(tr("menu.offer")) }));
      auto * row = new wxBoxSizer(wxHORIZONTAL);
      row->AddStretchSpacer();
      row->Add(new wxButton(this, wxID_OK, tr("offer.now")));
      auto * later = new wxButton(this, wxID_CANCEL, tr("offer.later"));
      row->Add(later, 0, wxLEFT, FromDIP(8));
      top->Add(row, 0, wxEXPAND | wxALL, B);
      SetSizerAndFit(top);
      later->SetDefault();
      later->SetFocus();
      CentreOnParent();
      return;
    }
    auto text = [&nap] { return tr("unfreeze.ask", { wxString::Format("%u", nap) }); };
    auto * t = new wxStaticText(this, wxID_ANY, text(), wxDefaultPosition, FromDIP(wxSize(470, 90)), wxST_NO_AUTORESIZE);
    top->Add(t, 0, wxEXPAND | wxALL, B);
    top->Add(nap_row(this, nap, [t, text] { t->SetLabel(text()); }), 0, wxLEFT | wxRIGHT, B);
    auto * row = new wxBoxSizer(wxHORIZONTAL);
    row->AddStretchSpacer();
    row->Add(new wxButton(this, wxID_OK, tr("unfreeze.start")));
    auto * back = new wxButton(this, wxID_CANCEL, tr("btn.back"));
    row->Add(back, 0, wxLEFT, FromDIP(8));
    top->Add(row, 0, wxEXPAND | wxALL, B);
    SetSizerAndFit(top);
    back->SetDefault();
    CentreOnParent();
  }
};

// The better methods have failed, and only overwriting is left. Or a nap, and then ATA Secure Erase
class HeldDialog : public wxDialog {
public:
  enum { UNFREEZE = wxID_HIGHEST + 901, OVERWRITE };
  HeldDialog(wxWindow * p, unsigned & nap, const wxString & names) : wxDialog(p, wxID_ANY, tr("err.title"))
  {
    const int B = FromDIP(12);
    auto * top = new wxBoxSizer(wxVERTICAL);
    auto line = [&](const wxString & s, bool bold = false) {
      auto * x = new wxStaticText(this, wxID_ANY, wxControl::EscapeMnemonics(s));
      if (bold) x->SetFont(x->GetFont().Bold());
      x->Wrap(FromDIP(600));
      top->Add(x, 0, wxLEFT | wxRIGHT | wxTOP, B);
    };
    line(tr("held.title"), true);
    if (names.Freq('\n') < 8) line(names, true);
    else top->Add(new wxTextCtrl(this, wxID_ANY, names, wxDefaultPosition, wxSize(FromDIP(600), GetCharHeight() * 9), wxTE_MULTILINE | wxTE_READONLY | wxTE_DONTWRAP), 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, B);
    line(tr("held.text"));
    line(tr("confirm.save_work") + " " + tr("offer.remote"));
    top->Add(nap_row(this, nap, [] {}), 0, wxLEFT | wxRIGHT | wxTOP, B);
    auto * row = new wxBoxSizer(wxHORIZONTAL);
    auto * a = new wxButton(this, UNFREEZE, tr("held.unfreeze")), * b = new wxButton(this, OVERWRITE, tr("held.overwrite"));
    auto * c = new wxButton(this, wxID_CANCEL, tr("held.stop"));
    row->Add(a);
    row->Add(b, 0, wxLEFT, FromDIP(8));
    row->AddStretchSpacer();
    row->Add(c, 0, wxLEFT, B);
    top->Add(row, 0, wxEXPAND | wxALL, B);
    for (wxButton * x : { a, b }) x->Bind(wxEVT_BUTTON, [this](wxCommandEvent & e) { EndModal(e.GetId()); });
    SetSizerAndFit(top);
    c->SetDefault();
    c->SetFocus();
    CentreOnParent();
  }
};

// Small pictures in the lists of the dialogs. The first one is empty: Windows puts it into the first column
static const char * const DRIVE_ICON[] = { "", "nvme", "ssd", "hdd", "usb" };
static void drive_icons(wxListCtrl * l)
{
  wxVector<wxBitmapBundle> v;
  wxImage none(16, 16);
  none.InitAlpha();
  std::fill_n(none.GetAlpha(), 16 * 16, (unsigned char)0);
  for (const char * k : DRIVE_ICON) v.push_back(*k ? icon(k, 16, accent()) : wxBitmapBundle(none));
  l->SetSmallImages(v);
}
// Every second line a little darker (or lighter), that is easier to read than rules
static void stripe(wxListCtrl * l, long i)
{
  if (i % 2) l->SetItemBackgroundColour(i, dark() ? wxColour(48, 54, 60) : wxColour(240, 246, 247));
}
static int drive_icon(const Row & r)
{
  for (int i = 1; i < (int)WXSIZEOF(DRIVE_ICON); i++) if (!strcmp(r.type_icon(), DRIVE_ICON[i])) return i;
  return 0;
}
static void red_button(wxButton * b, const char * ic)
{
  static const wxColour RED(198, 40, 40);
  auto look = [b, ic] {
    const bool on = b->IsEnabled();
    b->SetBackgroundColour(on ? RED : wxNullColour);
    b->SetForegroundColour(on ? *wxWHITE : wxNullColour);
    b->SetBitmap(icon(ic, 16, on ? *wxWHITE : wxSystemSettings::GetColour(wxSYS_COLOUR_GRAYTEXT)));
  };
  b->SetFont(b->GetFont().Bold());
  look();
  // Enable() tells nobody, so look from time to time. Colour is a signal: only if it can be pressed
  b->Bind(wxEVT_UPDATE_UI, [b, look, was = b->IsEnabled()](wxUpdateUIEvent & e) mutable { if (b->IsEnabled() != was) { was = b->IsEnabled(); look(); } e.Skip(); });
}

struct Sort { int column = 1; bool ascending = true; };      // by device

// Checking: until the answer is known, only samples, or every sector, which also shows errors
enum CheckMode { READ_SMART, READ_SAMPLES, READ_ALL };

// Only reads, so there is nothing to confirm drive by drive: which ones, and how thoroughly
class CheckDialog : public wxDialog {
public:
  CheckDialog(wxWindow * p, const std::vector<Row *> & rows, const wxString & names, int & how_much) : wxDialog(p, wxID_ANY, tr("check.title"))
  {
    const int B = FromDIP(12);
    auto * top = new wxBoxSizer(wxVERTICAL);
    uint64_t bytes = 0;
    for (const Row * r : rows) bytes += num(r->d, "size");
    top->Add(new Banner(this, Banner::Check, GetTitle(), tr("check.text"), size_text(bytes), FromDIP(760)), 0, wxEXPAND);
    auto * n = new wxStaticText(this, wxID_ANY, wxControl::EscapeMnemonics(names));
    n->SetFont(n->GetFont().Bold());
    top->Add(n, 0, wxLEFT | wxRIGHT | wxTOP, B);
    static const char * const K[] = { "check.smart", "check.samples", "check.all" };      // see CheckMode
    for (int i = 0; i < 3; i++) {
      auto * a = new wxRadioButton(this, wxID_ANY, tr(K[i]), wxDefaultPosition, wxDefaultSize, i ? 0 : wxRB_GROUP);
      a->SetValue(how_much == i);
      a->Bind(wxEVT_RADIOBUTTON, [&how_much, i](wxCommandEvent &) { how_much = i; });
      top->Add(a, 0, wxLEFT | wxRIGHT | wxTOP, B);
    }
    auto * row = new wxBoxSizer(wxHORIZONTAL);
    auto * ok = new wxButton(this, wxID_OK, tr("check.start"));
    ok->SetBitmap(icon("check", 16, accent()));
    ok->SetFont(ok->GetFont().Bold());
    row->AddStretchSpacer();
    row->Add(ok);
    row->Add(new wxButton(this, wxID_CANCEL, tr("btn.back")), 0, wxLEFT, FromDIP(8));
    top->Add(row, 0, wxEXPAND | wxALL, B);
    SetSizerAndFit(top);
    ok->SetDefault();
    ok->SetFocus();
    CentreOnParent();
  }
};

class ConfirmDialog : public wxDialog {
public:
  bool unfreeze() const { return unfreeze_ && unfreeze_->GetValue(); }

private:
  enum { NUMBER, DEVICE, DRIVE, SERIAL, SIZE, CONTENT, METHOD, VERIFY_COL };
  wxRadioButton * unfreeze_ = nullptr;
  wxListCtrl * l_ = nullptr;
  std::vector<Row *> rows_;
  std::vector<bool> fits_;               // is the typed character right? shorter than rows_: not typed yet
  bool by_serial_;
  Sort & sort_;

  wxString cell(const Row & r, int c) const
  {
    switch (c) {
      case DEVICE: return str(r.d, "label");
      case DRIVE: return r.model();
      case SERIAL:                       // cheap sticks have none: then the first letter of the name counts, and we say so
        return r.serial().empty() && by_serial_ ? wxString(L"\u2013  [") + proof_character(r, "name").Upper() + "]" : r.serial();
      case SIZE: return size_text(num(r.d, "size"));
      case CONTENT: return r.content();
      case METHOD: return unfreeze() && r.wants_unfreeze() ? tr("unfreeze.then") : r.method_text();
      default: return verify_text("verify.", r.set.verify);
    }
  }
  void fill()
  {
    for (size_t i = 0; i < rows_.size(); i++) {
      const wxString mark = i >= fits_.size() ? wxString::Format("%zu", i + 1) : fits_[i] ? wxString(L"\u2713") : wxString(L"\u2717");
      for (int c = 0; c < l_->GetColumnCount(); c++) {
        const wxString t = c ? cell(*rows_[i], c) : mark;
        if (l_->GetItemText((long)i, c) != t) l_->SetItem((long)i, c, t);
      }
      l_->SetItemColumnImage((long)i, DRIVE, drive_icon(*rows_[i]));
    }
  }
  void sort()
  {
    if (sort_.column < DEVICE || sort_.column >= l_->GetColumnCount()) sort_ = Sort();
    auto by = [&](int c, const Row * a, const Row * b) {
      if (c == SIZE) { const uint64_t x = num(a->d, "size"), y = num(b->d, "size"); return x < y ? -1 : x > y ? 1 : 0; }
      return wxCmpNatural(cell(*a, c), cell(*b, c));
    };
    std::sort(rows_.begin(), rows_.end(), [&](const Row * a, const Row * b) {
      const int x = by(sort_.column, a, b);
      return x ? (sort_.ascending ? x < 0 : x > 0) : by(DEVICE, a, b) < 0;
    });
    l_->ShowSortIndicator(sort_.column, sort_.ascending);
  }

public:
  ConfirmDialog(wxWindow * p, const std::vector<Row *> & rows, Sort & remember, bool linux_, unsigned & nap, const std::string & how, const wxString & left_out, bool others)
    : wxDialog(p, wxID_ANY, tr("confirm.title"), wxDefaultPosition, wxDefaultSize, wxDEFAULT_DIALOG_STYLE | wxRESIZE_BORDER),
      rows_(rows), by_serial_(how == "serial_last" || how == "serial_first"), sort_(remember)
  {
    auto * top = new wxBoxSizer(wxVERTICAL);
    uint64_t bytes = 0;
    for (const Row * r : rows) bytes += num(r->d, "size");
    top->Add(new Banner(this, Banner::Erase, GetTitle(), tr("confirm.warning"), size_text(bytes), FromDIP(1064)),
             0, wxEXPAND | wxBOTTOM, FromDIP(12));
    if (!left_out.empty()) {
      auto * x = new wxStaticText(this, wxID_ANY, tr("confirm.locked", { left_out }));
      x->Wrap(FromDIP(1040));
      top->Add(x, 0, wxLEFT | wxRIGHT | wxBOTTOM, FromDIP(12));
    }
    wxString forced;
    for (Row * r : rows) if (r->set.scope == Settings::Force && (r->has_better() || r->frozen_matters()) && str(r->d, "type") != "hdd") forced += (forced.empty() ? "" : ", ") + r->model() + " (" + str(r->d, "label") + ")";
    if (!forced.empty()) {
      auto * x = new wxStaticText(this, wxID_ANY, wxControl::EscapeMnemonics(tr("confirm.forced", { forced })));
      x->SetForegroundColour(warning_colour());
      x->Wrap(FromDIP(1040));
      top->Add(x, 0, wxLEFT | wxRIGHT | wxBOTTOM, FromDIP(12));
    }
    wxString sick;
    for (Row * r : rows) if (r->health() == "bad") sick += (sick.empty() ? "" : ", ") + r->model() + " (" + str(r->d, "label") + ")";
    if (!sick.empty()) {
      auto * x = new wxStaticText(this, wxID_ANY, wxControl::EscapeMnemonics(tr("confirm.sick", { sick })));
      x->SetForegroundColour(warning_colour());
      x->Wrap(FromDIP(1040));
      top->Add(x, 0, wxLEFT | wxRIGHT | wxBOTTOM, FromDIP(12));
    }
    wxString asked;
    for (Row * r : rows) if (r->health() == "reading") asked += (asked.empty() ? "" : ", ") + r->model() + " (" + str(r->d, "label") + ")";
    if (!asked.empty()) {
      auto * x = new wxStaticText(this, wxID_ANY, wxControl::EscapeMnemonics(tr("confirm.asked", { asked })));
      x->Wrap(FromDIP(1040));
      top->Add(x, 0, wxLEFT | wxRIGHT | wxBOTTOM, FromDIP(12));
    }
    auto * l = l_ = new wxListCtrl(this, wxID_ANY, wxDefaultPosition, FromDIP(wxSize(1040, 260)), wxLC_REPORT);
    l->AppendColumn("#", wxLIST_FORMAT_LEFT, FromDIP(48));      // line number, later a tick
    int c = 0;
    for (const char * k : { "col.device", "col.drive", "col.serial", "col.size", "col.content", "col.method", "set.verify" }) {
      wxString h = tr(k);
      if (h.EndsWith(":")) h.RemoveLast();
      static const int W[] = { 115, 185, 145, 70, 140, 205, 125 };
      l->AppendColumn(h, wxLIST_FORMAT_LEFT, FromDIP(W[c])); c++;
    }
    drive_icons(l);
    for (size_t i = 0; i < rows.size(); i++) { l->InsertItem((long)i, "", 0); stripe(l, (long)i); }
    sort();
    fill();
    top->Add(l, 1, wxEXPAND | wxLEFT | wxRIGHT, FromDIP(12));
    size_t frozen = 0;
    for (Row * r : rows) if (r->wants_unfreeze()) frozen++;
    if (frozen) {
      auto * box = new wxStaticBoxSizer(wxVERTICAL, this);
      wxWindow * b = box->GetStaticBox();
      auto * h = new wxStaticText(b, wxID_ANY, frozen == 1 ? tr("confirm.frozen_one") : tr("confirm.frozen", { wxString::Format("%zu", frozen) }));
      h->SetFont(h->GetFont().Bold());
      h->Wrap(FromDIP(960));
      unfreeze_ = new wxRadioButton(b, wxID_ANY, tr("confirm.unfreeze", { wxString::Format("%u", nap) }), wxDefaultPosition, wxDefaultSize, wxRB_GROUP);
      wxSizer * secs = nap_row(b, nap, [this, &nap] { unfreeze_->SetLabel(tr("confirm.unfreeze", { wxString::Format("%u", nap) })); });
      auto * no = new wxRadioButton(b, wxID_ANY, tr("confirm.no_unfreeze"));
      auto * hint = new wxStaticText(b, wxID_ANY, others ? tr("confirm.unfreeze_busy") : tr("confirm.save_work") + (linux_ ? wxString() : " " + tr("confirm.sign_in")));
      hint->Wrap(FromDIP(960));
      box->Add(h, 0, wxALL, FromDIP(6));
      box->Add(unfreeze_, 0, wxLEFT | wxRIGHT, FromDIP(6));
      box->Add(hint, 0, wxLEFT | wxBOTTOM, FromDIP(26));
      box->Add(secs, 0, wxLEFT | wxBOTTOM, FromDIP(26));
      box->Add(no, 0, wxLEFT | wxRIGHT | wxBOTTOM, FromDIP(6));
      top->Add(box, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, FromDIP(12));
      unfreeze_->Bind(wxEVT_RADIOBUTTON, [this](wxCommandEvent &) { fill(); });
      no->Bind(wxEVT_RADIOBUTTON, [this](wxCommandEvent &) { fill(); });
      if (others) {                      // the computer cannot sleep now
        no->SetValue(true);
        unfreeze_->Disable();
        secs->ShowItems(false);
      }
      fill();
    }
    auto * row = new wxBoxSizer(wxHORIZONTAL);
    wxTextCtrl * e = new wxTextCtrl(this, wxID_ANY, "", wxDefaultPosition, FromDIP(wxSize(60, -1)));   // first in the tab order
    auto * ok = new wxButton(this, wxID_OK, tr("confirm.erase"));
    if (how == "tick") {
      e->Hide();
      l->EnableCheckBoxes();
      ok->Disable();
      auto count = [=](wxListEvent &) {
        bool all = true;
        for (int n = 0; n < l->GetItemCount(); n++) all &= l->IsItemChecked(n);
        ok->Enable(all);
      };
      l->Bind(wxEVT_LIST_ITEM_CHECKED, count);
      l->Bind(wxEVT_LIST_ITEM_UNCHECKED, count);
      row->Add(new wxStaticText(this, wxID_ANY, tr("confirm.tick_all")), 0, wxALIGN_CENTER_VERTICAL);
    } else if (how == "off") {
      e->Hide();
    } else {
      const bool per_line = how != "count";
      row->Add(new wxStaticText(this, wxID_ANY, per_line ? tr_args("confirm.type_" + how, {}) : tr("confirm.type")), 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(8));
      e->SetMinSize(FromDIP(wxSize(per_line ? std::min<int>(280, 70 + 12 * (int)rows.size()) : 60, -1)));
      e->SetFont(wxFont(wxFontInfo(e->GetFont().GetPointSize() + 1).Family(wxFONTFAMILY_TELETYPE).Bold()));
      auto * wrong = new wxStaticText(this, wxID_ANY, "", wxDefaultPosition, FromDIP(wxSize(170, -1)), wxST_NO_AUTORESIZE);
      wrong->SetForegroundColour(dark() ? wxColour(255, 120, 110) : wxColour(190, 30, 20));
      ok->Disable();
      e->Bind(wxEVT_TEXT, [=](wxCommandEvent &) {
        wxString t = e->GetValue().Upper(), bad;
        t.Replace(" ", "");
        bool all = t.size() == rows_.size();
        if (!per_line) all = t == wxString::Format("%zu", rows_.size());
        else {                           // every line answers at once: a tick, a cross, or still its number
          fits_.clear();
          for (size_t i = 0; i < rows_.size() && i < t.size(); i++) {
            fits_.push_back(t[i] == wxUniChar(wxToupper(proof_character(*rows_[i], how)[0])));
            if (!fits_.back()) { all = false; if (bad.empty()) bad = tr("confirm.wrong", { wxString::Format("%zu", i + 1) }); }
          }
          fill();
        }
        wrong->SetLabel(bad);
        ok->Enable(all);
        Layout();
      });
      row->Add(e, 0, wxALIGN_CENTER_VERTICAL);
      row->Add(wrong, 0, wxALIGN_CENTER_VERTICAL | wxLEFT, FromDIP(8));
      CallAfter([e] { e->SetFocus(); });
    }
    // Click a header to sort. The lines move, so what was typed no longer fits; ticks travel with their drive
    l->Bind(wxEVT_LIST_COL_CLICK, [=](wxListEvent & ev) {
      const int c = ev.GetColumn();
      if (c < DEVICE) return;
      std::set<Row *> ticked;
      const bool ticks = l->HasCheckBoxes();
      for (size_t i = 0; ticks && i < rows_.size(); i++) if (l->IsItemChecked((long)i)) ticked.insert(rows_[i]);
      sort_.ascending = c == sort_.column ? !sort_.ascending : true;
      sort_.column = c;
      sort();
      fits_.clear();
      if (e->IsShown()) { e->Clear(); e->SetFocus(); }
      fill();
      for (size_t i = 0; ticks && i < rows_.size(); i++) l->CheckItem((long)i, ticked.count(rows_[i]) > 0);
    });
    red_button(ok, "erase");
    row->AddStretchSpacer();
    row->Add(ok, 0, wxLEFT, FromDIP(12));
    row->Add(new wxButton(this, wxID_CANCEL, tr("btn.back")), 0, wxLEFT, FromDIP(8));
    top->Add(row, 0, wxEXPAND | wxALL, FromDIP(12));
    SetSizerAndFit(top);
    if (how == "off") FindWindow(wxID_CANCEL)->SetFocus();
    CentreOnParent();
  }
};

static bool ask(wxWindow * p, const wxString & text, const wxString & yes_label, long icon = wxICON_QUESTION)
{
  wxMessageDialog d(p, text, tr("err.title"), wxYES_NO | wxNO_DEFAULT | icon);
  d.SetYesNoLabels(yes_label, tr("btn.back"));
  return d.ShowModal() == wxID_YES;
}
static void tell(wxWindow * p, const wxString & text, long icon = wxICON_INFORMATION)
{
  wxMessageDialog d(p, text, tr("err.title"), wxOK | icon);
  d.SetOKLabel(tr("btn.ok"));
  d.ShowModal();
}

static wxIcon app_icon()
{
  wxMemoryInputStream m(ICON_PNG, sizeof(ICON_PNG));
  wxImage i(m, wxBITMAP_TYPE_PNG);
  wxIcon ic;
  if (i.IsOk()) ic.CopyFromBitmap(wxBitmap(i));
  return ic;
}

static wxWindow * drama_picture(wxWindow * p)
{
  auto * left = new wxPanel(p);
  left->SetBackgroundColour(wxColour(176, 20, 20));
  auto * ls = new wxBoxSizer(wxVERTICAL);
  ls->AddStretchSpacer();
  ls->Add(new wxStaticBitmap(left, wxID_ANY, smash_picture(wxSize(220, 300))), 0, wxALL, p->FromDIP(18));
  ls->AddStretchSpacer();
  left->SetSizer(ls);
  return left;
}

// Once in a lifetime (of the configuration): what this thing does, and who pays for it. Whoever does
// not agree gets no window at all, so there is nothing to click on by accident
class RiskDialog : public wxDialog {
public:
  RiskDialog() : wxDialog(nullptr, wxID_ANY, "FixSomeBits NoBitsLeft " NBL_VERSION)
  {
    SetIcon(app_icon());
    const int B = FromDIP(18), W = FromDIP(700);
    auto * all = new wxBoxSizer(wxHORIZONTAL);
    all->Add(drama_picture(this), 0, wxEXPAND);
    auto * rs = new wxBoxSizer(wxVERTICAL);
    auto * title = new wxStaticText(this, wxID_ANY, tr("risk.title"));
    title->SetFont(title->GetFont().Scaled(1.8f).Bold());
    title->SetForegroundColour(dark() ? wxColour(255, 105, 95) : wxColour(176, 20, 20));
    title->Wrap(W);
    rs->Add(title, 0, wxLEFT | wxRIGHT | wxTOP, B);
    auto * text = new wxStaticText(this, wxID_ANY, tr("risk.text"));
    text->Wrap(W);
    rs->Add(text, 0, wxLEFT | wxRIGHT | wxTOP, B);
    rs->AddStretchSpacer();
    // The box stays small, its text may need two lines
    auto * line = new wxBoxSizer(wxHORIZONTAL);
    auto * box = new wxCheckBox(this, wxID_ANY, "");
    auto * got = new wxStaticText(this, wxID_ANY, tr("risk.understood"));
    got->SetFont(got->GetFont().Bold());
    got->Wrap(W - FromDIP(30));
    line->Add(box, 0, wxRIGHT, B / 3);
    line->Add(got);
    rs->Add(line, 0, wxLEFT | wxRIGHT | wxTOP, B);
    auto * row = new wxBoxSizer(wxHORIZONTAL);
    auto * yes = new wxButton(this, wxID_OK, tr("risk.accept"));
    yes->SetFont(yes->GetFont().Bold());
    yes->Disable();
    auto * no = new wxButton(this, wxID_CANCEL, tr("risk.quit"));
    row->Add(yes);
    row->AddStretchSpacer();
    row->Add(no, 0, wxLEFT, B);
    rs->Add(row, 0, wxEXPAND | wxALL, B);
    all->Add(rs, 1, wxEXPAND);
    box->Bind(wxEVT_CHECKBOX, [=](wxCommandEvent &) { yes->Enable(box->GetValue()); });
    got->Bind(wxEVT_LEFT_UP, [=](wxMouseEvent &) { box->SetValue(!box->GetValue()); yes->Enable(box->GetValue()); });
    SetSizerAndFit(all);
    no->SetDefault();
    no->SetFocus();
    CentreOnScreen();
    wxBell();
  }
  // true: accepted, now or earlier. A new text gets a new number and is shown again
  static bool accepted()
  {
    static const long TEXT = 1;
    wxConfigBase * c = wxConfigBase::Get();
    if (c->ReadLong("RiskAccepted", 0) >= TEXT) return true;
    if (RiskDialog().ShowModal() != wxID_OK) return false;
    c->Write("RiskAccepted", TEXT);
    flush_settings();
    return true;
  }
};

// The last warning if the confirmation is switched off. Nobody has to prove anything any more, so at
// least it should be hard to overlook. Enter and Escape both mean "back"
class SureDialog : public wxDialog {
public:
  SureDialog(wxWindow * p, const std::vector<Row *> & rows) : wxDialog(p, wxID_ANY, tr("sure.title"))
  {
    static const wxColour RED(176, 20, 20);
    const int B = FromDIP(18);
    uint64_t bytes = 0;
    wxString names;
    const size_t SHOWN = 8;
    for (size_t i = 0; i < rows.size(); i++) {
      bytes += num(rows[i]->d, "size");
      if (i < SHOWN) names += str(rows[i]->d, "label") + "   " + rows[i]->model() + "   " + rows[i]->serial() + "   " + size_text(num(rows[i]->d, "size")) + "\n";
    }
    if (rows.size() > SHOWN) names += wxString::Format("... + %zu\n", rows.size() - SHOWN);

    auto * all = new wxBoxSizer(wxHORIZONTAL);
    all->Add(drama_picture(this), 0, wxEXPAND);

    auto * rs = new wxBoxSizer(wxVERTICAL);
    auto * title = new wxStaticText(this, wxID_ANY, tr("sure.title"));
    title->SetFont(title->GetFont().Scaled(2.2f).Bold());
    title->SetForegroundColour(dark() ? wxColour(255, 105, 95) : RED);
    rs->Add(title, 0, wxLEFT | wxRIGHT | wxTOP, B);
    auto * list = new wxStaticText(this, wxID_ANY, names.Trim());
    list->SetFont(list->GetFont().Bold());
    rs->Add(list, 0, wxLEFT | wxRIGHT | wxTOP, B);
    auto * text = new wxStaticText(this, wxID_ANY, (rows.size() == 1 ? tr("sure.first_one", { size_text(bytes) }) : tr("sure.first", { wxString::Format("%zu", rows.size()), size_text(bytes) })) + "\n" + tr("sure.text"));
    text->Wrap(FromDIP(560));
    rs->Add(text, 0, wxLEFT | wxRIGHT | wxTOP, B);
    rs->AddStretchSpacer();
    auto * row = new wxBoxSizer(wxHORIZONTAL);
    auto * yes = new wxButton(this, wxID_OK, tr("sure.yes"));
    yes->SetFont(yes->GetFont().Bold());
    yes->SetBackgroundColour(RED);
    yes->SetForegroundColour(*wxWHITE);
    auto * back = new wxButton(this, wxID_CANCEL, tr("btn.back"));
    row->Add(yes);
    row->AddStretchSpacer();
    row->Add(back, 0, wxLEFT, B);
    rs->Add(row, 0, wxEXPAND | wxALL, B);
    all->Add(rs, 1, wxEXPAND);
    SetSizerAndFit(all);
    back->SetDefault();
    back->SetFocus();
    CentreOnParent();
    wxBell();
  }
};

// Stop, but what? All of it or only some drives. The others go on while the user is thinking, so the list
// lives: it asks every half second what each drive is doing
class CancelDialog : public wxDialog {
public:
  struct Item { std::string id; wxString device, drive, serial, size, status, percent; int icon = 0; char kind = 'x'; };      // kind: q waiting, o overwriting, a verifying, c checking, s erases itself, x finished
  using Source = std::function<std::vector<Item>()>;
  CancelDialog(wxWindow * p, Source source, const std::function<void(wxListCtrl *)> & images)
    : wxDialog(p, wxID_ANY, tr("cancel.title"), wxDefaultPosition, wxDefaultSize, wxDEFAULT_DIALOG_STYLE | wxRESIZE_BORDER), source_(source), items_(source())
  {
    const int B = FromDIP(12);
    auto * top = new wxBoxSizer(wxVERTICAL);
    top->Add(new Banner(this, Banner::Cancel, GetTitle(), tr("cancel.text"), "", FromDIP(960)), 0, wxEXPAND | wxBOTTOM, B);
    l_ = new wxListCtrl(this, wxID_ANY, wxDefaultPosition, FromDIP(wxSize(936, std::min(230, 60 + 24 * (int)items_.size()))), wxLC_REPORT);
    images(l_);
    static const int W[] = { 140, 210, 150, 80, 260, 70 };
    int c = 0;
    for (const char * k : { "col.device", "col.drive", "col.serial", "col.size", "col.status", "col.progress" }) l_->AppendColumn(tr(k), wxLIST_FORMAT_LEFT, FromDIP(W[c++]));
    for (size_t i = 0; i < items_.size(); i++) {
      l_->InsertItem((long)i, "", items_[i].icon);
      stripe(l_, (long)i);
    }
    top->Add(l_, 1, wxEXPAND | wxLEFT | wxRIGHT, B);
    note_ = new wxStaticText(this, wxID_ANY, "", wxDefaultPosition, wxSize(FromDIP(936), GetCharHeight() * 6), wxST_NO_AUTORESIZE);
    top->Add(note_, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, B);
    auto * row = new wxBoxSizer(wxHORIZONTAL);
    ok_ = new wxButton(this, wxID_OK, tr("cancel.selected", { wxString::Format("%zu", items_.size()) }));
    auto * keep = new wxButton(this, wxID_CANCEL, tr("cancel.keep"));
    row->AddStretchSpacer();
    row->Add(ok_, 0, wxLEFT, B);
    row->Add(keep, 0, wxLEFT, FromDIP(8));
    top->Add(row, 0, wxEXPAND | wxALL, B);
    red_button(ok_, "stop");
    show();
    SetSizerAndFit(top);
    keep->SetDefault();
    keep->SetFocus();
    CentreOnParent();
    timer_.Bind(wxEVT_TIMER, [this](wxTimerEvent &) { items_ = source_(); show(); });
    timer_.Start(500);
  }
  std::set<std::string> chosen() const
  {
    std::set<std::string> r;
    for (const Item & x : items_) if (can(x)) r.insert(x.id);
    return r;
  }
  static bool can(const Item & i) { return i.kind != 's' && i.kind != 'x'; }

private:
  Source source_;
  std::vector<Item> items_;              // always the same drives in the same order
  wxListCtrl * l_;
  wxStaticText * note_;
  wxButton * ok_;
  wxTimer timer_;

  void show()
  {
    std::set<char> kinds;
    size_t n = 0;
    wxString self;
    for (size_t i = 0; i < items_.size(); i++) {
      const Item & x = items_[i];
      int c = 0;
      for (const wxString * t : { &x.device, &x.drive, &x.serial, &x.size, &x.status, &x.percent }) {
        if (l_->GetItemText((long)i, c) != *t) l_->SetItem((long)i, c, *t);
        c++;
      }
      const wxColour col = can(x) ? l_->GetForegroundColour() : wxSystemSettings::GetColour(wxSYS_COLOUR_GRAYTEXT);
      if (l_->GetItemTextColour((long)i) != col) l_->SetItemTextColour((long)i, col);
      if (x.kind == 's') self += (self.empty() ? "" : ", ") + x.drive + " (" + x.device + ")";
      if (can(x)) { n++; kinds.insert(x.kind); }
    }
    // What stopping means depends on what each drive is doing at the moment, so say exactly that
    wxString t;
    auto add = [&](const wxString & s) { t += (t.empty() ? "" : "\n") + s; };
    if (kinds.count('o')) add(tr("cancel.overwrite"));
    if (kinds.count('a')) add(tr("cancel.after"));
    if (kinds.count('q')) add(tr("cancel.waiting"));
    if (!self.empty()) add(tr("cancel.self", { self }));
    if (t != text_) { text_ = t; note_->SetLabelText(t); note_->Wrap(FromDIP(930)); }
    const wxString b = tr("cancel.selected", { wxString::Format("%zu", n) });
    if (ok_->GetLabel() != b) ok_->SetLabel(b);
    if (ok_->IsEnabled() != (n > 0)) ok_->Enable(n > 0);
  }
  wxString text_;
};

// The end of an erase run. What went well may be celebrated, what did not comes first in the list
class DoneDialog : public wxDialog {
public:
  struct Line { wxString drive, serial, size, result; char kind; };      // kind: g good, u unproven, b bad
  enum { SHOW_REPORT = wxID_HIGHEST + 900 };
  DoneDialog(wxWindow * p, std::vector<Line> lines, uint64_t bytes, const wxString & summary, const wxString & report_button)
    : wxDialog(p, wxID_ANY, "NoBitsLeft")
  {
    char kind = 'g';
    for (const auto & l : lines) if (l.kind == 'b' || (l.kind == 'u' && kind == 'g')) kind = l.kind;
    auto order = [](char k) { return k == 'b' ? 0 : k == 'u' ? 1 : 2; };
    std::stable_sort(lines.begin(), lines.end(), [&](const Line & a, const Line & b) { return order(a.kind) < order(b.kind); });
    auto colour = [](char k) {
      return k == 'g' ? (dark() ? wxColour(90, 215, 130) : wxColour(20, 125, 55)) : k == 'u' ? (dark() ? wxColour(255, 200, 80) : wxColour(150, 95, 0))
                      : (dark() ? wxColour(255, 105, 95) : wxColour(176, 20, 20)); };
    const int B = FromDIP(18);

    auto * all = new wxBoxSizer(wxHORIZONTAL);
    auto * left = new wxPanel(this);
    left->SetBackgroundColour(kind == 'g' ? wxColour(18, 44, 56) : kind == 'u' ? wxColour(140, 92, 10) : wxColour(150, 24, 24));
    auto * ls = new wxBoxSizer(wxVERTICAL);
    ls->AddStretchSpacer();
    ls->Add(new wxStaticBitmap(left, wxID_ANY, done_picture(kind, FromDIP(wxSize(150, 183)))), 0, wxALL, B);
    ls->AddStretchSpacer();
    left->SetSizer(ls);
    all->Add(left, 0, wxEXPAND);

    auto * rs = new wxBoxSizer(wxVERTICAL);
    auto * title = new wxStaticText(this, wxID_ANY, tr(kind == 'g' ? "done.good" : kind == 'u' ? "done.unproven" : "done.bad"));
    title->SetFont(title->GetFont().Scaled(1.9f).Bold());
    title->SetForegroundColour(colour(kind));
    rs->Add(title, 0, wxLEFT | wxRIGHT | wxTOP, B);
    auto * sum = new wxStaticText(this, wxID_ANY, summary);
    sum->SetFont(sum->GetFont().Bold());
    rs->Add(sum, 0, wxLEFT | wxRIGHT | wxTOP, B);

    const size_t SHOWN = 10;
    auto * grid = new wxFlexGridSizer(5, FromDIP(6), FromDIP(14));
    for (size_t i = 0; i < lines.size() && i < SHOWN; i++) {
      const Line & l = lines[i];
      auto cell = [&](const wxString & t, bool strong = false) {
        auto * s = new wxStaticText(this, wxID_ANY, wxControl::EscapeMnemonics(t));
        if (strong) { s->SetFont(s->GetFont().Bold()); s->SetForegroundColour(colour(l.kind)); }
        grid->Add(s, 0, wxALIGN_CENTRE_VERTICAL);
      };
      grid->Add(new wxStaticBitmap(this, wxID_ANY, icon(l.kind == 'g' ? "good" : l.kind == 'u' ? "unproven" : "bad", 14, colour(l.kind))), 0, wxALIGN_CENTRE_VERTICAL);
      cell(l.drive);
      cell(l.serial);
      cell(l.size);
      cell(l.result, true);
    }
    rs->Add(grid, 0, wxLEFT | wxRIGHT | wxTOP, B);
    if (lines.size() > SHOWN) rs->Add(new wxStaticText(this, wxID_ANY, wxString::Format("... + %zu", lines.size() - SHOWN)), 0, wxLEFT | wxRIGHT | wxTOP, B);
    auto * text = new wxStaticText(this, wxID_ANY, tr(kind == 'g' ? "done.good_text" : kind == 'u' ? "done.unproven_text" : "done.bad_text", { size_text(bytes) }));
    text->Show(bytes || kind != 'g');          // only empty drives that were left alone: nothing to be proud of
    text->Wrap(FromDIP(500));
    rs->Add(text, 0, wxLEFT | wxRIGHT | wxTOP, B);
    rs->AddStretchSpacer();

    auto * row = new wxBoxSizer(wxHORIZONTAL);
    if (!report_button.empty()) {
      auto * rep = new wxButton(this, SHOW_REPORT, report_button);
      rep->SetBitmap(icon("report", 16, accent()));
      rep->Bind(wxEVT_BUTTON, [this](wxCommandEvent &) { EndModal(SHOW_REPORT); });
      row->Add(rep);
    }
    row->AddStretchSpacer(1);
    auto * ok = new wxButton(this, wxID_OK, tr("btn.ok"));
    row->Add(ok, 0, wxLEFT, B);
    rs->Add(row, 0, wxEXPAND | wxALL, B);
    all->Add(rs, 1, wxEXPAND);
    SetSizerAndFit(all);
    SetEscapeId(wxID_OK);
    ok->SetDefault();
    ok->SetFocus();
    CentreOnParent();
  }
};

enum { ID_REFRESH = wxID_HIGHEST + 1, ID_UNFREEZE, ID_ALL, ID_NONE, ID_INVERT, ID_DIR, ID_OPENDIR, ID_REPORTS, ID_WEB, ID_CANCELWORK, ID_OPENREPORT, ID_ANIM, ID_WOKE, ID_DATABASE, ID_AUTODB, ID_ROWCHECK, ID_ROWERASE, ID_ROWCANCEL, ID_OFFER, ID_LOCKED, ID_EXPLAIN, ID_MANUAL, ID_THEME, ID_CONFIRM = ID_THEME + 3, ID_PARALLEL = ID_CONFIRM + 6, ID_LANG = ID_PARALLEL + 65 };

static void apply_theme();

static const char * const FILTER[] = { "all", "nvme", "sata", "usb", "ssd", "hdd", "good", "caution", "bad", "unknown" };
static const size_t FILTER_HEALTH = 6;            // from here on

static const wxColour RED_BUTTON(196, 43, 40);

// Counts the open dialogs, message boxes included. While one is open, the rows stay where they are
class Modals : public wxModalDialogHook {
public:
  int open = 0;
  std::function<void()> closed;
protected:
  int Enter(wxDialog *) override { open++; return wxID_NONE; }
  void Exit(wxDialog *) override { if (!--open && closed) closed(); }
};

class Frame : public wxFrame {
public:
  explicit Frame(bool demo) : wxFrame(nullptr, wxID_ANY, "NoBitsLeft"), demo_(demo)
  {
    SetIcon(app_icon());
    load_config();
    build();
    client_.on_event = [this](const json & j) { on_event(j); };
    client_.on_end = [this](const wxString & why) { on_end(why); };
    // Drives that do not tell their progress get a moving light, everything else is quiet
    anim_timer_.SetOwner(this);
    Bind(wxEVT_TIMER, [this](wxTimerEvent &) {
      if (!anim_ || !working()) return;
      for (unsigned i = 0; i < model_->view.size(); i++) if (model_->view[i]->unknown_progress()) {
#ifdef _WIN32
        // RowValueChanged() would draw the whole row, and the badges in it are not cheap
        wxWindow * w = list_->GetMainWindow();
        wxRect c = list_->GetItemRect(model_->GetItem(i), progress_col_);
        if (c.IsEmpty()) continue;
        c.SetPosition(w->ScreenToClient(list_->ClientToScreen(c.GetPosition())));
        w->RefreshRect(c.Inflate(0, FromDIP(2)), false);
#else
        model_->RowValueChanged(i, C_PROGRESS);
#endif
      }
    });
    anim_timer_.Start(150);
    Bind(wxEVT_CLOSE_WINDOW, &Frame::on_close, this);
    Bind(wxEVT_MENU, &Frame::on_menu, this);
    modals_.closed = [this] { CallAfter([this] { catch_up(); }); };
    modals_.Register();
    CallAfter([this] { connect(); });
  }

private:
  bool demo_, admin_ = true, connected_ = false, on_linux_ = false;
  Modals modals_;
  bool modal_open() const { return modals_.open > 0; }
  // What has come in while a dialog was open
  void catch_up()
  {
    if (modal_open()) return;            // the next one is open already
    if (!late_list_.is_null()) { const json j = std::move(late_list_); late_list_ = json(); on_event(j); }
    if (late_idle_) { late_idle_ = false; finished(); }
    if (late_refresh_ && !modal_open()) { late_refresh_ = false; refresh(); }
  }
  std::vector<std::unique_ptr<Row>> rows_;
  json list_notes_ = json::array();
  Settings def_;
  Client client_;
  bool reading_ = false, napping_ = false;      // the list is on its way; the computer is asleep
  bool run_ = false;                     // from the first order until nothing is left to do: then comes the summary
  bool working() const { for (const auto & r : rows_) if (r->active()) return true; return false; }
  bool ready() const { return connected_ && !reading_ && !napping_; }
  // Orders that NoBitsLeft has not accepted yet, with what the rows looked like before
  struct Before { std::string id; Row::State state; Job job; bool in_run; json result; wxString log, when; bool ordered; };
  std::map<int, std::vector<Before>> orders_;
  int order_ = 0;
  // What became of the drives that were erased in this run. A drive may be checked afterwards, and that
  // must not wipe out that erasing it has failed
  struct Erased { DoneDialog::Line line; json result; bool hard_disk; uint64_t size; };
  std::map<wxString, Erased> erased_;
  bool broken_off_ = false;              // a drive was cancelled in the middle of it: no big words then
  bool complete_ = false;                // the next list has to wait for the health of all drives
  bool outdated_ = false;                // a drive has changed since the list was ordered
  bool late_idle_ = false;               // finished while a dialog was open
  json late_list_;
  bool late_refresh_ = false;
  // Something to say after the next list, one after the other
  void after_list(std::function<void()> f) { after_list_ = [first = std::move(after_list_), f = std::move(f)] { if (first) first(); f(); }; }
  // Confirmed for erasing, but the computer takes a nap first. The names of the drives may be others
  // afterwards (sdb goes to bed, sdc gets up), the fingerprints are not
  struct Pending { std::string fp; Settings set; std::set<std::string> failed; };      // failed: methods that need no second try
  std::vector<Pending> pending_;
  wxString nap_error_;                   // what went wrong while napping; empty: nothing
  unsigned nap_ = 0;                     // seconds, 0: nobody has chosen yet
  unsigned nap() const { return nap_ ? nap_ : 15; }
  std::string lang_;                     // empty: automatic
  std::string confirm_ = CONFIRM[0];
  Sort confirm_sort_;                    // order in the dialog before erasing
  wxString report_dir_;
  bool report_chosen_ = false;           // not just the default
  bool reports_ = true;
  int parallel_ = 0;
  int sort_col_ = C_DEVICE;
  bool sort_asc_ = true, anim_ = true;
  int check_mode_ = READ_SMART;
  bool locked_ = true;                   // show locked drives as well
  bool offer_ = true, offered_ = false;  // offer to unfreeze at the start; already done
  bool ask_held_ = false;                // some drives were not overwritten yet, ask as soon as the list is there
  std::function<void()> after_list_;     // something to say, but first the table has to be up to date
  std::function<void()> done_;           // shows the result, if that has to wait for the answer
  wxString database_;                    // version of the drive database
  bool auto_db_ = false;                 // ask smartmontools for a new drive database once a week
  int updating_ = 0;                     // 1: the user has asked for it, 2: nobody has noticed
  bool woke_ = true;                     // tell when the drives are unfrozen
  wxString last_result_;                 // shown in the header until something new happens
  bool all_good_ = false;                // and nothing failed
  Hero * hero_ = nullptr;
  wxDataViewColumn * progress_col_ = nullptr;
  wxTimer anim_timer_;
  std::set<std::string> keep_;           // rows to highlight again after the list was rebuilt
  bool filling_ = false;                 // the settings are being filled by the program, not by the user

  wxPanel * panel_ = nullptr;
  wxDataViewCtrl * list_ = nullptr;
  wxPanel * wait_ = nullptr;             // covers it until the drives are known
  wxActivityIndicator * wait_busy_ = nullptr;
  wxStaticText * wait_text_ = nullptr;
  wxObjectDataPtr<Model> model_;
  wxChoice * filter_ = nullptr, * scope_ = nullptr, * verify_ = nullptr, * passes_ = nullptr;
  wxSearchCtrl * search_ = nullptr;
  wxCheckBox * offline_ = nullptr;
  wxString hint_full_;                   // before it was wrapped
  int hint_width_ = 0;
  wxStaticText * hint_ = nullptr;        // what the chosen scope means
  bool winpe_ = false;
  wxStaticText * set_title_ = nullptr;
  wxTextCtrl * detail_ = nullptr;
  wxString detail_text_;                 // what it shows, and for which drives
  std::set<std::string> detail_of_;
  wxButton * refresh_ = nullptr, * all_ = nullptr, * none_ = nullptr;
  wxButton * reset_ = nullptr, * check_ = nullptr, * erase_ = nullptr, * cancel_ = nullptr, * report_ = nullptr;

  // -------------------------------------------------------------------------
  // Configuration. Forced overwriting is never saved: the next pile of drives is a different pile
  void load_config()
  {
    wxConfigBase * c = wxConfigBase::Get();
    lang_ = S(c->Read("Language", ""));
    load_report_dir();
    reports_ = c->ReadBool("Reports", true);
    parallel_ = (int)std::min(64L, std::max(0L, c->ReadLong("Parallel", 0)));
    woke_ = c->ReadBool("WakeMessage", true);
    auto_db_ = c->ReadBool("UpdateDatabase", false);
    const long secs = c->ReadLong("SleepSeconds", 0);
    nap_ = secs >= 5 && secs <= 600 ? (unsigned)secs : 0;
    const wxString cf = c->Read("Confirm", CONFIRM[0]);
    for (const char * x : CONFIRM) if (cf == x) confirm_ = x;
    anim_ = c->ReadBool("Animation", true);
    sort_asc_ = c->ReadBool("SortAscending", true);
    confirm_sort_ = { (int)c->ReadLong("ConfirmSortColumn", 1), c->ReadBool("ConfirmSortAscending", true) };
    const wxString sc = c->Read("SortColumn", COL_ID[C_DEVICE]);
    for (int i = 0; i < C_COUNT; i++) if (sc == COL_ID[i]) sort_col_ = i;
    const wxString v = c->Read("Verify", "");
    offer_ = c->ReadBool("OfferUnfreeze", true);
    locked_ = c->ReadBool("ShowLocked", true);
    const wxString sp = c->Read("Overwrite", "");
    for (int i = 0; i < Settings::Force; i++) if (sp == SCOPE[i]) def_.scope = (Settings::Scope)i;
    check_mode_ = std::min<int>(READ_ALL, std::max<int>(0, (int)c->ReadLong("CheckMode", READ_SMART)));
    const wxString ps = c->Read("Passes", "00");
    for (const char * x : PASSES) if (ps == x) def_.passes = x;
    def_.offline = OFFLINE_OPTION && c->ReadBool("Offline", false);
    for (const char * x : VERIFY) if (v == x) def_.verify = x;
    select_language(lang_);
  }
  // Reports go into the folder "Reports" next to the program, like the settings. Only if nothing can be
  // written there, they go to the documents. Only a folder that somebody has chosen is stored, and one below
  // the program relative to it: the stick may be E: today and F: tomorrow
  void load_report_dir()
  {
    static const bool here = can_write(program_dir());
    report_dir_ = here ? program_dir() + wxFileName::GetPathSeparator() + "Reports" : wxStandardPaths::Get().GetDocumentsDir();
    report_chosen_ = false;
    const wxString v = wxConfigBase::Get()->Read("ReportFolder", "");
    if (v.empty()) return;
    wxFileName f = wxFileName::DirName(v);
    if (!f.IsAbsolute()) f.MakeAbsolute(program_dir());
    if (!f.DirExists()) return;          // chosen on another computer. The entry stays, for the way back
    report_dir_ = f.GetPath();
    report_chosen_ = true;
  }
  // The default folder is only made when there is something to put into it
  void make_report_dir()
  {
    if (report_dir_.empty() || wxDirExists(report_dir_)) return;
    wxLogNull quiet;
    if (!wxFileName::Mkdir(report_dir_, 0755, wxPATH_MKDIR_FULL)) { if (!report_chosen_) report_dir_ = wxStandardPaths::Get().GetDocumentsDir(); return; }
#ifndef _WIN32
    // Started with sudo: NoBitsLeft writes reports as the user who called, so the folder has to be theirs
    const char * u = getenv("SUDO_UID"), * g = getenv("SUDO_GID");
    if (geteuid() || !u || !g) return;
    // Not by name: somebody could have put a link to /etc there in the meantime
    const int fd = open(report_dir_.fn_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) return;
    struct stat st;
    if (!fstat(fd, &st) && !st.st_uid && fchown(fd, (uid_t)atol(u), (gid_t)atol(g))) wxLogDebug("fchown");
    ::close(fd);
#endif
  }
  void save_report_dir(const wxString & dir)
  {
    wxString v = dir;
    wxFileName f = wxFileName::DirName(dir);
    if (f.MakeRelativeTo(program_dir())) {
      const wxString p = f.GetPath();
      if (p.empty()) v = ".";
      else if (!p.StartsWith("..") && !f.IsAbsolute()) v = p;
    }
    wxConfigBase::Get()->Write("ReportFolder", v);
    load_report_dir();
  }
  void save_config()
  {
    wxConfigBase * c = wxConfigBase::Get();
    c->Write("Language", U(lang_));
    c->Write("Reports", reports_);
    c->Write("Parallel", (long)parallel_);
    if (nap_) c->Write("SleepSeconds", (long)nap_);
    c->Write("Verify", U(def_.verify));
    c->Write("Overwrite", SCOPE[def_.scope == Settings::Force ? Settings::Auto : def_.scope]);
    c->Write("OfferUnfreeze", offer_);
    for (const char * k : { "SkipEmpty", "OnlyIfData", "OnlyNotEmpty", "TestData", "Fallback", "CheckSmart", "CheckSortColumn", "CheckSortAscending" }) c->DeleteEntry(k, false);      // of older versions
    c->Write("Passes", U(def_.passes));
    c->Write("CheckMode", (long)check_mode_);
    if (OFFLINE_OPTION) c->Write("Offline", def_.offline);
    c->Write("Confirm", U(confirm_));
    c->Write("Animation", anim_);
    c->Write("WakeMessage", woke_);
    c->Write("UpdateDatabase", auto_db_);
    c->Write("Show", FILTER[filter_->GetSelection()]);
    c->Write("ShowLocked", locked_);
    c->Write("SortColumn", COL_ID[sort_col_]);
    c->Write("SortAscending", sort_asc_);
    c->Write("ConfirmSortColumn", (long)confirm_sort_.column);
    c->Write("ConfirmSortAscending", confirm_sort_.ascending);
    c->Write("Maximized", IsMaximized());
    if (!IsMaximized() && !IsIconized()) { wxSize s = ToDIP(GetSize()); c->Write("Width", (long)s.x); c->Write("Height", (long)s.y); }
    flush_settings();
  }

  // -------------------------------------------------------------------------
  // Window. A change of the language simply builds everything again; that is shorter than keeping
  // a list of every label, and nobody changes the language twice a minute
  void build()
  {
    const bool first = !panel_;
    int filter = 0;
    const wxString shown = wxConfigBase::Get()->Read("Show", FILTER[0]);
    for (size_t i = 0; i < WXSIZEOF(FILTER); i++) if (shown == FILTER[i]) filter = (int)i;
    wxString search;
    if (!first) {
      for (Row * r : highlighted()) keep_.insert(r->id);
      filter = filter_->GetSelection();
      search = search_->GetValue();
      Freeze();
      list_->AssociateModel(nullptr);
      panel_->Destroy();
    }
    build_menu();
    panel_ = new wxPanel(this);
    auto * top = new wxBoxSizer(wxVERTICAL);
    const int B = FromDIP(8);

    hero_ = new Hero(panel_);
    hero_->animate(anim_);
    top->Add(hero_, 0, wxEXPAND);

    auto * bar = new wxBoxSizer(wxHORIZONTAL);
    auto quick = [&](wxButton *& b, int id, wxString label, const char * ic) {
      label.Replace("&", "");
      b = new wxButton(panel_, id, label);
      b->SetBitmap(icon(ic, 16, accent()));
      b->SetBitmapMargins(FromDIP(4), 0);
      bar->Add(b, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, B / 2);
    };
    quick(refresh_, ID_REFRESH, tr("menu.refresh"), "refresh");
    quick(all_, ID_ALL, tr("btn.all"), "all");
    quick(none_, ID_NONE, tr("btn.none"), "none");
    refresh_->SetToolTip("F5");
    for (wxButton * b : { refresh_, all_, none_ })
      b->Bind(wxEVT_BUTTON, [this](wxCommandEvent & e) { wxCommandEvent m(wxEVT_MENU, e.GetId()); on_menu(m); });
    bar->AddSpacer(B * 3 / 2);
    search_ = new wxSearchCtrl(panel_, wxID_ANY, search, wxDefaultPosition, FromDIP(wxSize(100, -1)));
    search_->SetMinSize(FromDIP(wxSize(100, -1)));      // gives way first if the window or the language is tight
    search_->SetMaxSize(FromDIP(wxSize(260, -1)));
    search_->SetDescriptiveText(tr("bar.search"));
    search_->ShowCancelButton(true);
    bar->Add(search_, 1000, wxALIGN_CENTER_VERTICAL | wxRIGHT, B * 3 / 2);
    bar->Add(new wxStaticText(panel_, wxID_ANY, tr("bar.filter")), 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, B);
    filter_ = new wxChoice(panel_, wxID_ANY);
    for (size_t i = 0; i < WXSIZEOF(FILTER); i++) filter_->Append(i < FILTER_HEALTH ? tr_args(std::string("filter.") + FILTER[i], {}) : tr("col.health") + ": " + tr_args(std::string("health.") + FILTER[i], {}));
    filter_->SetSelection(filter);
    bar->Add(filter_, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, B * 3 / 2);
    bar->AddStretchSpacer(1);
    top->Add(bar, 0, wxEXPAND | wxALL, B);

    auto * split = new wxSplitterWindow(panel_, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxSP_LIVE_UPDATE | wxSP_NOBORDER);
    split->SetMinimumPaneSize(FromDIP(150));
    split->SetSashGravity(0.7);
    auto * upper = new wxPanel(split);
    auto * us = new wxBoxSizer(wxVERTICAL);
    list_ = new wxDataViewCtrl(upper, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxDV_MULTIPLE | wxDV_ROW_LINES | wxDV_VERT_RULES | wxCLIP_SIBLINGS);
    model_ = new Model;
    model_->changed = [this] { last_result_.clear(); CallAfter([this] { update_state(); }); };
    list_->AssociateModel(model_.get());
    us->Add(list_, 1, wxEXPAND);
    upper->SetSizer(us);
    // Until the first list is there, a note covers the table. An empty table looks like bad news
    wait_ = new wxPanel(upper);
    wait_->SetBackgroundColour(wxSystemSettings::GetColour(wxSYS_COLOUR_LISTBOX));
    auto * ws = new wxBoxSizer(wxVERTICAL);
    ws->AddStretchSpacer();
    wait_busy_ = new wxActivityIndicator(wait_, wxID_ANY, wxDefaultPosition, FromDIP(wxSize(32, 32)));
    ws->Add(wait_busy_, 0, wxALIGN_CENTER_HORIZONTAL);
    wait_text_ = new wxStaticText(wait_, wxID_ANY, tr("bar.reading"), wxDefaultPosition, wxDefaultSize, wxALIGN_CENTRE_HORIZONTAL);
    wait_text_->SetFont(wait_text_->GetFont().Larger().Bold());
    ws->Add(wait_text_, 0, wxALIGN_CENTER_HORIZONTAL | wxTOP, B);
    ws->Add(new wxStaticText(wait_, wxID_ANY, tr("wait.hint")), 0, wxALIGN_CENTER_HORIZONTAL | wxTOP, B / 2);
    ws->AddStretchSpacer();
    wait_->SetSizer(ws);
    wait_->Hide();
    upper->Bind(wxEVT_SIZE, [this](wxSizeEvent & e) { wait_->SetSize(e.GetSize()); e.Skip(); });
    const int F = wxDATAVIEW_COL_RESIZABLE | wxDATAVIEW_COL_SORTABLE;
    list_->AppendToggleColumn(L"\u2713", C_CHECK, wxDATAVIEW_CELL_ACTIVATABLE, FromDIP(34), wxALIGN_CENTER, wxDATAVIEW_COL_SORTABLE);
    auto text = [&](const char * k, Col c, int w, wxAlignment a = wxALIGN_LEFT) { list_->AppendTextColumn(tr(k), c, wxDATAVIEW_CELL_INERT, FromDIP(w), a, F); };
    text("col.device", C_DEVICE, 100);
    list_->AppendIconTextColumn(tr("col.drive"), C_DRIVE, wxDATAVIEW_CELL_INERT, FromDIP(205), wxALIGN_LEFT, F);
    text("col.serial", C_SERIAL, 120);
    text("col.size", C_SIZE, 70, wxALIGN_RIGHT);
    list_->AppendColumn(new wxDataViewColumn(tr("col.bus"), new BadgeRenderer, C_BUS, FromDIP(95), wxALIGN_LEFT, F));
    text("col.content", C_CONTENT, 120);
    list_->AppendColumn(new wxDataViewColumn(tr("col.health"), new StatusRenderer, C_HEALTH, FromDIP(88), wxALIGN_LEFT, F));
    text("col.method", C_METHOD, 168);
    list_->AppendColumn(new wxDataViewColumn(tr("col.status"), new StatusRenderer, C_STATUS, FromDIP(186), wxALIGN_LEFT, F));
    progress_col_ = new wxDataViewColumn(tr("col.progress"), new BarRenderer, C_PROGRESS, FromDIP(100), wxALIGN_LEFT, F);
    list_->AppendColumn(progress_col_);
    list_->SetRowHeight(std::max(FromDIP(24), list_->GetCharHeight() + FromDIP(8)));
    for (const char * k : { "nvme", "ssd", "hdd", "usb" }) model_->icons[k] = icon(k, 16, accent());
    for (unsigned i = 0; i < list_->GetColumnCount(); i++)
      if ((int)list_->GetColumn(i)->GetModelColumn() == sort_col_) list_->GetColumn(i)->SetSortOrder(sort_asc_);
    list_->Bind(wxEVT_DATAVIEW_COLUMN_SORTED, [this](wxDataViewEvent & e) {
      if (wxDataViewColumn * c = list_->GetSortingColumn()) { sort_col_ = (int)c->GetModelColumn(); sort_asc_ = c->IsSortOrderAscending(); save_config(); }
      e.Skip();
    });

    auto * low = new wxPanel(split);
    auto * ls = new wxBoxSizer(wxHORIZONTAL);
    auto * sb = new wxBoxSizer(wxVERTICAL);
    set_title_ = new wxStaticText(low, wxID_ANY, "", wxDefaultPosition, FromDIP(wxSize(470, 34)), wxST_NO_AUTORESIZE);
    set_title_->SetFont(set_title_->GetFont().Bold());
    set_title_->SetForegroundColour(accent());
    sb->Add(set_title_, 0, wxEXPAND);
    // Two frames: what belongs to overwriting, and what applies to every erase. In both of them first what it is
    // for, then what can be chosen
    const int W = FromDIP(470);
    wxFlexGridSizer * g = nullptr;
    wxWindow * in = nullptr;
    int label_width = 0;
    for (const char * k : { "set.scope", "set.pattern" }) label_width = std::max(label_width, low->GetTextExtent(tr(k)).x);
    // hints: all the texts that may ever be shown there. As high as the longest one, or everything below would jump
    auto frame = [&](const wxString & title, const std::vector<wxString> & hints) {
      auto * box = new wxStaticBoxSizer(wxVERTICAL, low, title);
      in = box->GetStaticBox();
      auto * h = new wxStaticText(in, wxID_ANY, "", wxDefaultPosition, wxDefaultSize, wxST_NO_AUTORESIZE);
      size_t n = 0;
      for (const wxString & x : hints) n = std::max(n, (size_t)in_lines(h, x, W - B).Freq('\n') + 1);
      h->SetMinSize(wxSize(W, h->GetTextExtent("X").y * (int)n + FromDIP(2)));
      h->SetLabel(in_lines(h, hints[0], W - B));
      box->Add(h, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, B / 2);
      g = new wxFlexGridSizer(3, B / 2, B);
      g->AddGrowableCol(1);
      box->Add(g, 0, wxEXPAND | wxALL, B / 2);
      sb->Add(box, 0, wxEXPAND | wxTOP, B / 2);
      sb->AddStretchSpacer(1);
      return h;
    };
    auto question = [&] {
      auto * q = new wxStaticBitmap(in, wxID_ANY, icon("help", 18, accent()));
      q->SetToolTip(tr("tip.more"));
      q->SetCursor(wxCursor(wxCURSOR_HAND));
      q->Bind(wxEVT_LEFT_UP, [this](wxMouseEvent &) { CallAfter([this] { HelpDialog(this, !on_linux_).ShowModal(); }); });
      g->Add(q, 0, wxALIGN_CENTER_VERTICAL);
    };
    auto label = [&](const char * k) {
      auto * x = new wxStaticText(in, wxID_ANY, tr(k));
      x->SetMinSize(wxSize(label_width, -1));
      g->Add(x, 0, wxALIGN_CENTER_VERTICAL);
    };
    auto choice = [&] {                  // may be narrower than its longest text
      auto * x = new wxChoice(in, wxID_ANY);
      x->SetMinSize(FromDIP(wxSize(60, -1)));
      g->Add(x, 1, wxEXPAND);
      return x;
    };
    sb->AddStretchSpacer(1);
    wxString ht = tr("set.passes");
    if (ht.EndsWith(":")) ht.RemoveLast();
    hint_ = frame(ht.Trim(), { hint_text("auto", false), hint_text("skip", false), hint_text("all", false), hint_text("force", false), hint_text("auto", true) });
    hint_full_.clear();
    hint_width_ = W - B;
    label("set.scope");
    scope_ = choice();
    question();
    label("set.pattern");
    passes_ = choice();
    question();
    frame(tr("set.verify_title"), { tr("set.verify_hint") });
    label("set.scope");
    verify_ = choice();
    question();
    offline_ = new wxCheckBox(low, wxID_ANY, tr("set.offline"), wxDefaultPosition, wxDefaultSize, wxCHK_3STATE);
    offline_->SetToolTip(tr("help.offline"));
    offline_->Show(OFFLINE_OPTION && !on_linux_);
    if (offline_->IsShown()) sb->Add(offline_, 0, wxTOP, B / 2);
    reset_ = new wxButton(low, wxID_ANY, tr("set.reset"));
    reset_->SetBitmap(icon("undo", 16, accent()));
    sb->Add(reset_, 0, wxTOP, B);
    ls->Add(sb, 0, wxEXPAND | wxTOP | wxBOTTOM | wxRIGHT, B);      // left and right edges in line with the table
    detail_text_.clear();
    detail_ = new wxTextCtrl(low, wxID_ANY, "", wxDefaultPosition, wxDefaultSize, wxTE_MULTILINE | wxTE_READONLY | wxTE_BESTWRAP);
    // The buttons sit below the details only, so the settings can use the full height
    auto * right = new wxBoxSizer(wxVERTICAL);
    right->Add(detail_, 1, wxEXPAND);
    auto * bb = new wxBoxSizer(wxHORIZONTAL);
    report_ = new wxButton(low, ID_OPENREPORT, tr("btn.open_report"));
    cancel_ = new wxButton(low, ID_CANCELWORK, tr("btn.cancel"));
    check_ = new wxButton(low, wxID_ANY, tr("btn.check"));
    erase_ = new wxButton(low, wxID_ANY, tr("btn.erase"));
    erase_->SetFont(erase_->GetFont().Bold());
    erase_->SetBitmap(icon("erase", 16, wxSystemSettings::GetColour(wxSYS_COLOUR_GRAYTEXT)));
    report_->SetBitmap(icon("report", 16, accent()));
    cancel_->SetBitmap(icon("stop", 16, accent()));
    check_->SetBitmap(icon("check", 16, accent()));
    bb->Add(report_, 0, wxALIGN_CENTER_VERTICAL);            // belongs to the details, not to the big red one
    bb->AddStretchSpacer();
    for (wxButton * b : { cancel_, check_, erase_ }) bb->Add(b, 0, wxALIGN_CENTER_VERTICAL | wxLEFT, B);
    right->Add(bb, 0, wxEXPAND | wxTOP, B);
    ls->Add(right, 1, wxEXPAND | wxLEFT | wxTOP | wxBOTTOM, B);
    low->SetSizer(ls);
    low->SetMinSize(wxSize(-1, low->GetBestSize().y));
    split->SplitHorizontally(upper, low, -std::max(FromDIP(255), low->GetBestSize().y));
    top->Add(split, 1, wxEXPAND | wxLEFT | wxRIGHT, B);

    report_->SetToolTip(tr("tip.report"));
    cancel_->SetToolTip(tr("tip.cancel"));
    check_->SetToolTip(tr("tip.check"));
    erase_->SetToolTip(tr("tip.erase"));
    panel_->SetSizer(top);

    filter_->Bind(wxEVT_CHOICE, [this](wxCommandEvent &) { refill(); save_config(); });
    search_->Bind(wxEVT_TEXT, [this](wxCommandEvent &) { refill(); });
    search_->Bind(wxEVT_SEARCHCTRL_CANCEL_BTN, [this](wxCommandEvent &) { search_->Clear(); refill(); });
    list_->Bind(wxEVT_DATAVIEW_SELECTION_CHANGED, [this](wxDataViewEvent &) { show_settings(); show_detail(); update_state(); });
    list_->GetMainWindow()->Bind(wxEVT_MOTION, [this](wxMouseEvent & e) { cell_tip(); e.Skip(); });
    list_->Bind(wxEVT_DATAVIEW_ITEM_ACTIVATED, [this](wxDataViewEvent & e) {
      unsigned r = model_->GetRow(e.GetItem());
      if (r < model_->view.size()) { last_result_.clear(); model_->view[r]->checked = !model_->view[r]->checked; model_->RowChanged(r); update_state(); }
    });
    list_->Bind(wxEVT_DATAVIEW_ITEM_CONTEXT_MENU, [this](wxDataViewEvent & e) { const wxDataViewItem i = e.GetItem(); CallAfter([this, i] { drive_menu(i); }); });
    scope_->Bind(wxEVT_CHOICE, [this](wxCommandEvent &) { int i = scope_->GetSelection(); if (i >= 0 && i < N_SCOPE) apply([i](Settings & s) { s.scope = (Settings::Scope)i; }); });
    verify_->Bind(wxEVT_CHOICE, [this](wxCommandEvent &) { int i = verify_->GetSelection(); if (i >= 0 && i < N_VERIFY) { std::string v = VERIFY[i]; apply([v](Settings & s) { s.verify = v; }); } });
    passes_->Bind(wxEVT_CHOICE, [this](wxCommandEvent &) { int i = passes_->GetSelection(); if (i >= 0 && i < N_PASSES) { std::string v = PASSES[i]; apply([v](Settings & s) { s.passes = v; }); update_state(); } });
    offline_->Bind(wxEVT_CHECKBOX, [this](wxCommandEvent &) { bool v = offline_->GetValue(); apply([v](Settings & s) { s.offline = v; }); });
    reset_->Bind(wxEVT_BUTTON, [this](wxCommandEvent &) {
      auto hs = highlighted();
      if (hs.empty()) def_ = Settings();
      // "Default" means as delivered, not what the user has once chosen for all drives
      for (Row * r : hs) { r->set = Settings(); r->own = !(r->set == def_); row_changed(r); }
      sync_defaults();
    });
    check_->Bind(wxEVT_BUTTON, [this](wxCommandEvent &) { start(Check); });
    erase_->Bind(wxEVT_BUTTON, [this](wxCommandEvent &) { start(Erase); });
    report_->Bind(wxEVT_BUTTON, [this](wxCommandEvent &) { open_report(); });
    cancel_->Bind(wxEVT_BUTTON, [this](wxCommandEvent &) { cancel_work(); });

    auto * fs = new wxBoxSizer(wxVERTICAL);
    fs->Add(panel_, 1, wxEXPAND);
    SetSizer(fs);
    SetMinSize(wxSize(std::min(std::max({ FromDIP(980), bar->CalcMin().x + 4 * B, low->GetBestSize().x + 4 * B }), wxGetClientDisplayRect().width), FromDIP(620)));
    if (first) {
      CreateStatusBar();
      wxConfigBase * c = wxConfigBase::Get();
      wxSize z = FromDIP(wxSize((int)c->ReadLong("Width", 1330), (int)c->ReadLong("Height", 840)));
      z.DecTo(wxGetClientDisplayRect().GetSize());   // the last computer may have had a bigger screen
      z.IncTo(GetMinSize());
      SetSize(z);
      if (c->ReadBool("Maximized", false)) Maximize();
      Centre();
      SetStatusText(tr("bar.connecting"));
    } else {
      Thaw();
      SendSizeEvent();
    }
    SetTitle(wxString("FixSomeBits NoBitsLeft ") + NBL_VERSION + (demo_ ? " - " + tr("title.demo") : wxString()));
    refill();
  }

  void build_menu()
  {
    auto * mb = new wxMenuBar;
    auto * m = new wxMenu;
    m->Append(ID_REFRESH, tr("menu.refresh") + "\tF5");
    m->Append(ID_UNFREEZE, tr("menu.unfreeze"));
    m->Append(ID_DATABASE, tr("menu.database"));
    m->AppendSeparator();
    m->Append(wxID_EXIT, tr("menu.quit"));
    mb->Append(m, tr("menu.drives"));
    m = new wxMenu;
    m->Append(ID_ALL, tr("menu.select_all") + "\tCtrl+Shift+A");
    m->Append(ID_NONE, tr("menu.select_none") + "\tCtrl+Shift+N");
    m->Append(ID_INVERT, tr("menu.select_invert") + "\tCtrl+Shift+I");
    mb->Append(m, tr("menu.select"));
    m = new wxMenu;
    auto * cm = new wxMenu;
    for (int i = 0; i < 6; i++) {
      cm->AppendRadioItem(ID_CONFIRM + i, tr_args(std::string("conf.") + CONFIRM[i], {}));
    }
    for (int i = 0; i < 6; i++) if (confirm_ == CONFIRM[i]) cm->Check(ID_CONFIRM + i, true);
    m->AppendSubMenu(cm, tr("menu.confirm"));
    auto * pm = new wxMenu;
    std::set<int> counts = { 0, 1, 2, 3, 4, 6, 8, 12, 16, 24 };
    counts.insert(parallel_);            // typed into an older version
    for (int i : counts) pm->AppendRadioItem(ID_PARALLEL + i, i ? wxString::Format("%d", i) : tr("parallel.all"));
    pm->Check(ID_PARALLEL + parallel_, true);
    m->AppendSubMenu(pm, tr("menu.parallel"));
    m->AppendCheckItem(ID_REPORTS, tr("menu.reports"))->Check(reports_);
    m->Append(ID_DIR, tr("menu.report_dir"));
    m->Append(ID_OPENDIR, tr("menu.open_reports"));
    m->AppendSeparator();
    auto * l = new wxMenu;
    // Only a language that somebody has chosen gets the mark; with "Automatic" the mark is there
    l->AppendRadioItem(ID_LANG, tr("menu.auto"))->Check(lang_.empty());
    int id = ID_LANG + 1;
    for (const auto & x : languages()) l->AppendRadioItem(id++, U(x.name))->Check(lang_ == x.code);
    m->AppendSubMenu(l, tr("menu.language"));
    auto * th = new wxMenu;
    const wxString look = wxConfigBase::Get()->Read("Theme", "");
    th->AppendRadioItem(ID_THEME, tr("menu.auto"))->Check(look != "light" && look != "dark");
    th->AppendRadioItem(ID_THEME + 1, tr("theme.light"))->Check(look == "light");
    th->AppendRadioItem(ID_THEME + 2, tr("theme.dark"))->Check(look == "dark");
    m->AppendSubMenu(th, tr("menu.theme"));
    m->AppendCheckItem(ID_LOCKED, tr("menu.locked"))->Check(locked_);
    m->AppendCheckItem(ID_ANIM, tr("menu.animation"))->Check(anim_);
    m->AppendCheckItem(ID_OFFER, tr("menu.offer"))->Check(offer_);
    m->AppendCheckItem(ID_WOKE, tr("menu.woke"))->Check(woke_);
    m->AppendCheckItem(ID_AUTODB, tr("menu.auto_database"))->Check(auto_db_);
    mb->Append(m, tr("menu.options"));
    m = new wxMenu;
    m->Append(ID_EXPLAIN, tr("menu.explain") + "\tF1");
    m->Append(ID_MANUAL, tr("menu.manual") + "\tShift+F1");
    m->Append(ID_WEB, tr("menu.website"));
    m->Append(wxID_ABOUT, tr("menu.about"));
    mb->Append(m, tr("menu.help"));
    wxMenuBar * old = GetMenuBar();
    SetMenuBar(mb);
    delete old;
  }

  // -------------------------------------------------------------------------
  // Rows
  std::vector<Row *> highlighted() const
  {
    std::vector<Row *> r;
    wxDataViewItemArray a;
    list_->GetSelections(a);
    for (const auto & i : a) { unsigned n = model_->GetRow(i); if (n < model_->view.size()) r.push_back(model_->view[n]); }
    return r;
  }
  // Ticked drives that have nothing to do. Locked ones may be ticked too, because checking only reads.
  // Erasing gets the others
  using Only = std::set<std::string>;    // "id|fp" of the drives that are meant, instead of the ticked ones
  std::vector<Row *> erasable(const Only * only = nullptr) const
  {
    auto r = checkable(only);
    r.erase(std::remove_if(r.begin(), r.end(), [](Row * x) { return x->locked; }), r.end());
    return r;
  }
  std::vector<Row *> checkable(const Only * only = nullptr) const
  {
    std::vector<Row *> r;
    if (only) { for (const auto & x : rows_) if (only->count(x->id + "|" + x->fp)) r.push_back(x.get()); }
    else r = checked();
    r.erase(std::remove_if(r.begin(), r.end(), [](Row * x) { return x->active(); }), r.end());
    return r;
  }
  // What "Cancel" is about: the ticked ones, else the highlighted ones, else everything. In the order of the table
  std::vector<std::string> cancellable() const
  {
    std::vector<Row *> all;
    for (Row * r : model_->view) if (r->active()) all.push_back(r);
    for (auto & r : rows_) if (r->active() && std::find(all.begin(), all.end(), r.get()) == all.end()) all.push_back(r.get());
    const auto hl = highlighted();
    std::vector<std::string> a, b, c;
    for (Row * r : all) {
      c.push_back(r->id);
      if (r->checked) a.push_back(r->id);
      if (std::find(hl.begin(), hl.end(), r) != hl.end()) b.push_back(r->id);
    }
    return !a.empty() ? a : !b.empty() ? b : c;
  }
  std::vector<Row *> checked() const
  {
    std::vector<Row *> r;
    for (const auto & x : rows_) if (x->checked) r.push_back(x.get());
    return r;
  }
  Row * find(const std::string & id) const
  {
    for (const auto & x : rows_) if (x->id == id) return x.get();
    return nullptr;
  }

  void refill()
  {
    const int f = filter_->GetSelection();
    const wxString q = search_->GetValue().Lower();
    std::vector<Row *> v;
    for (const auto & p : rows_) {
      Row & r = *p;
      const wxString bus = str(r.d, "bus").BeforeFirst(' ').Upper(), type = str(r.d, "type");
      if (r.locked && !locked_) continue;
      switch (f) {                       // see FILTER
        case 1: if (bus != "NVME") continue; break;
        case 2: if (bus != "SATA" && bus != "ATA") continue; break;
        case 3: if (bus != "USB") continue; break;
        case 4: if (type != "ssd") continue; break;
        case 5: if (type != "hdd") continue; break;
        default: if (f >= (int)FILTER_HEALTH && r.health() != FILTER[f]) continue;
      }
      if (!q.empty() && !(r.model() + "\n" + r.serial() + "\n" + str(r.d, "label") + "\n" + r.content()).Lower().Contains(q)) continue;
      v.push_back(&r);
    }
    std::set<std::string> marked = keep_;
    keep_.clear();
    for (Row * x : highlighted()) marked.insert(x->id);
    model_->show(v);
    if (!marked.empty()) {               // Reset() has forgotten the highlighted rows, we have not
      wxDataViewItemArray a;
      for (unsigned i = 0; i < v.size(); i++) if (marked.count(v[i]->id)) a.push_back(model_->GetItem(i));
      list_->SetSelections(a);
    }
    show_settings();
    show_detail();
    update_state();
  }

  void row_changed(const Row * r)
  {
    for (unsigned i = 0; i < model_->view.size(); i++) if (model_->view[i] == r) model_->RowChanged(i);
  }

  void set_list(const json & j)
  {
    // The same drive (same fingerprint) keeps its tick, its settings and its last result. After an
    // erase the partition table is gone and the fingerprint is a new one. Usually the result has told us
    // already; if not, only the result stays, and only in the next list. Later it could be the twin in the same USB port
    std::map<std::string, std::unique_ptr<Row>> old;
    std::map<std::string, std::unique_ptr<Row>> active;      // these belong to an order, whatever the list says
    auto who = [](const Row & r) { return r.id + "|" + S(r.model()) + "|" + S(r.serial()) + "|" + std::to_string(num(r.d, "size")); };
    for (Row * r : highlighted()) keep_.insert(r->id);
    for (auto & r : rows_) if (r->active()) active[r->id] = std::move(r); else old[r->id + "|" + r->fp] = std::move(r);
    rows_.clear();
    model_->show({});
    for (const auto & d : j["drives"]) {
      auto act = active.find(S(str(d, "id")));
      if (act != active.end()) { if (act->second->fp == S(str(d, "fp"))) act->second->d = d; rows_.push_back(std::move(act->second)); active.erase(act); continue; }
      auto r = std::make_unique<Row>();
      r->id = S(str(d, "id"));
      r->fp = S(str(d, "fp"));
      auto o = old.find(r->id + "|" + r->fp);
      if (o == old.end()) {                // same drive under another name: only if there is no doubt
        int a = 0, b = 0;
        for (const auto & x : j["drives"]) a += S(str(x, "fp")) == r->fp;
        auto hit = old.end();
        for (auto x = old.begin(); x != old.end(); ++x) if (x->second && x->second->fp == r->fp) { hit = x; b++; }
        if (a == 1 && b == 1) o = hit;
      }
      const std::string id = r->id;
      if (o != old.end() && o->second) {
        r = std::move(o->second);
        if (r->id != id) {               // after a nap: what is known about it moves along
          auto e = erased_.find(U(r->id) + "|" + r->serial());
          if (e != erased_.end()) { const Erased x = e->second; erased_.erase(e); erased_[U(id) + "|" + r->serial()] = x; }
        }
        r->id = id;
      }
      else r->set = def_;
      r->d = d;
      if (o == old.end())
        for (auto & x : old)
          if (x.second && x.second->changed && who(*x.second) == who(*r)) { r->state = x.second->state; r->job = x.second->job; r->in_run = x.second->in_run; r->result = x.second->result; r->log = x.second->log; r->when = x.second->when; if (r->held()) { r->set = x.second->set; r->own = !(r->set == def_); } break; }
      r->changed = false;
      r->locked = !d["refused"].empty();
      rows_.push_back(std::move(r));
    }
    for (auto & x : active) rows_.push_back(std::move(x.second));      // pulled out? Then its result will say so
    list_notes_ = j.value("notes", json::array());
    refill();
  }

  // -------------------------------------------------------------------------
  // Settings: of the highlighted rows, or the default for all others
  template <class F> void apply(F f)
  {
    if (filling_) return;
    auto hs = highlighted();
    if (hs.empty()) { f(def_); sync_defaults(); return; }
    for (Row * r : hs) {
      if (r->locked || r->active()) continue;      // too late, it works with what was confirmed
      const wxString old = r->method_text();
      f(r->set);
      r->own = !(r->set == def_);
      if (r->method_text() != old) row_changed(r);      // the only setting that the table shows
    }
    show_settings();
    update_state();
    show_detail();                       // the plan depends on them
  }
  void sync_defaults()
  {
    for (auto & r : rows_) {
      if (r->active()) continue;
      const wxString old = r->method_text();
      if (!r->own) r->set = def_; else r->own = !(r->set == def_);
      if (r->method_text() != old) row_changed(r.get());
    }
    show_settings();
    update_state();
    show_detail();
  }

  // This runs while the user is still busy with that very list. Building it again under his mouse is
  // slow and flickers, so only do it if there is something new in it
  static void fill_choice(wxChoice * c, const wxArrayString & items, int selection)
  {
    if (c->GetStrings() != items) c->Set(items);
    if (c->GetSelection() != selection) c->SetSelection(selection);
  }
  static void set_tip(wxWindow * w, const wxString & t) { if (w->GetToolTipText() != t) w->SetToolTip(t); }

  static wxString in_lines(const wxWindow * w, const wxString & t, int width)
  {
    wxString r, l;
    for (const wxString & x : wxSplit(t, ' ', 0)) {
      if (!l.empty() && w->GetTextExtent(l + " " + x).x > width) { r += l + "\n"; l.clear(); }
      l += (l.empty() ? "" : " ") + x;
    }
    return r + l;
  }
  static wxString hint_text(const std::string & scope, bool several)
  {
    if (several && scope != "force") return tr("scope_hint.several");
    return tr_args("scope_hint." + scope, {});
  }
  // The open list may be wider than the closed one. GTK does that by itself, Windows wants to be asked
  static void widen(wxChoice * c)
  {
#ifdef _WIN32
    int w = 0;
    for (const wxString & x : c->GetStrings()) w = std::max(w, c->GetTextExtent(x).x);
    SendMessageW((HWND)c->GetHandle(), CB_SETDROPPEDWIDTH, (WPARAM)(w + c->FromDIP(28)), 0);
#else
    (void)c;
#endif
  }

  void show_settings()
  {
    filling_ = true;
    auto hs = highlighted();
    hs.erase(std::remove_if(hs.begin(), hs.end(), [](Row * r) { return r->locked; }), hs.end());
    if (std::any_of(hs.begin(), hs.end(), [](Row * r) { return !r->active(); })) hs.erase(std::remove_if(hs.begin(), hs.end(), [](Row * r) { return r->active(); }), hs.end());
    set_title_->SetLabel(hs.empty() ? tr("set.title_default") : hs.size() == 1 ? tr("set.title_one", { hs[0]->model() }) : tr("set.title_many", { wxString::Format("%zu", hs.size()) }));
    set_title_->Wrap(set_title_->GetSize().x);
    const Settings & s = hs.empty() ? def_ : hs[0]->set;
    bool mc = false, mv = false, mo = false, mp = false;     // mixed
    bool once = s.passes == "00";
    for (Row * r : hs) {
      mc |= r->set.scope != s.scope; mv |= r->set.verify != s.verify; mo |= r->set.offline != s.offline; mp |= r->set.passes != s.passes;
      once &= r->set.passes == "00";
    }
    wxArrayString cs, vs;
    for (const char * x : SCOPE) cs.Add(tr_args(std::string("scope.") + x, {}));
    if (mc) cs.Add(tr("set.mixed"));
    int vi = 0;
    for (const char * v : VERIFY) vs.Add(verify_text("verify.", v));
    for (int i = 0; i < N_VERIFY; i++) if (s.verify == VERIFY[i]) vi = i;
    if (mv) { vs.Add(tr("set.mixed")); vi = N_VERIFY; }
    wxArrayString ps;
    int pi = 0;
    for (int i = 0; i < N_PASSES; i++) { ps.Add(passes_text(PASSES[i])); if (s.passes == PASSES[i]) pi = i; }
    if (mp) { ps.Add(tr("set.mixed")); pi = N_PASSES; }
    fill_choice(passes_, ps, pi);
    set_tip(passes_, tr("help.passes"));
    fill_choice(scope_, cs, mc ? N_SCOPE : (int)s.scope);
    widen(scope_);
    widen(passes_);
    fill_choice(verify_, vs, vi);
    // The tooltip explains what is selected right now
    set_tip(scope_, mc ? tr("tip.more") : cs[(size_t)s.scope]);          // the closed list is too narrow for its text
    const wxString hint = mc ? wxString() : hint_text(SCOPE[s.scope], !once && s.scope != Settings::All);
    if (hint != hint_full_) {
      hint_full_ = hint;
      hint_->SetLabel(in_lines(hint_, hint, hint_width_));
    }
    const wxColour hc = !mc && s.scope == Settings::Force ? warning_colour() : set_title_->GetParent()->GetForegroundColour();
    if (hint_->GetForegroundColour() != hc) { hint_->SetForegroundColour(hc); hint_->Refresh(); }
    set_tip(verify_, mv ? tr("tip.more") : verify_text("help.v_", s.verify));
    offline_->Set3StateValue(mo ? wxCHK_UNDETERMINED : s.offline ? wxCHK_CHECKED : wxCHK_UNCHECKED);
    filling_ = false;
  }

  // Tooltip for the cell under the mouse. wxDataViewCtrl only knows one tooltip for all of them
  void cell_tip()
  {
    wxWindow * w = list_->GetMainWindow();
    wxDataViewItem item;
    wxDataViewColumn * col = nullptr;
    // From the screen, not from the event: GTK counts that one without the header, HitTest() with it
    list_->HitTest(list_->ScreenToClient(wxGetMousePosition()), item, col);
    wxString t;
    const unsigned n = item.IsOk() ? model_->GetRow(item) : (unsigned)model_->view.size();
    if (col && n < model_->view.size()) {
      const Row & r = *model_->view[n];
      switch (col->GetModelColumn()) {
        case C_STATUS:
          if (r.state == Row::Done) {
            t = r.result_text();
            if (r.result.contains("reason")) t += "\n" + msg_text(r.result["reason"]);
          } else if (r.state == Row::Idle && r.locked) {
            for (const auto & m : r.d["refused"]) t += (t.empty() ? wxString() : wxString("\n")) + msg_text(m);
          } else if (r.state == Row::Idle && r.frozen_matters()) {
            const wxString menu = wxMenuItem::GetLabelText(tr("menu.drives")) + " - " + wxMenuItem::GetLabelText(tr("menu.unfreeze")).BeforeFirst('(').Trim();
            t = tr("help.frozen") + "\n\n" + tr("tip.frozen", { menu });
          }
          break;
        case C_METHOD: {
          const json ms = r.locked ? json::array() : r.methods();
          if (!ms.empty()) t = tr(method_help(ms[0].get<std::string>()));
          break;
        }
        case C_CONTENT: t = r.content(); break;
        case C_HEALTH: {
          t = r.health_reasons("");
          const wxString f = r.health_facts("");
          if (!f.empty()) t += (t.empty() ? "" : "\n\n") + f;
          break;
        }
      }
    }
    set_tip(w, t);
  }

  void detail_changed(const Row * r)     // only worth the effort if somebody is looking at it
  {
    for (const Row * x : highlighted()) if (x == r) { show_detail(); return; }
  }

  // What this drive is doing at the moment, in whole sentences and with all the numbers. The column of the
  // table is too narrow for that
  static wxString now_lines(const Row & r)
  {
    const json & p = r.progress;
    const std::string phase = S(str(p, "phase")), step = S(str(p, "step"));
    wxString t = phase == "before" ? tr("now.before") : phase == "after" ? tr("now.after")
               : phase == "erase" ? (step == "read" || step == "samples" ? tr("now.search") : str(p, "method") == "overwrite" ? tr("now.write") : tr("now.self", { method_name(S(str(p, "method"))) }))
               : phase == "check" ? (step == "scan" ? tr("now.scan") : step == "recheck" ? tr("now.recheck") : step == "all" ? tr("now.all") : tr("now.samples"))
               : tr("now.prepare");
    t += "\n";
    auto line = [&](const wxString & x) { t += L"  \u2022 " + x + "\n"; };
    const uint64_t total = num(p, "total");
    if (total) line(tr("now.progress", { part_text(num(p, "done"), total), part_text(total, total), wxString::Format("%d", std::max(0, r.percent())) }));
    if (num(p, "passes") > 1) line(tr("now.pass", { wxString::Format("%llu", (unsigned long long)num(p, "pass")), wxString::Format("%llu", (unsigned long long)num(p, "passes")) }));
    if (num(p, "speed")) line(tr("now.speed", { wxString::Format("%llu", (unsigned long long)num(p, "speed")) }));
    if (p.contains("elapsed")) line(tr("now.elapsed", { time_text(num(p, "elapsed")) }));
    if (total) line(tr("now.remaining", { p.contains("remaining") && p["remaining"].is_number() ? time_text(num(p, "remaining")) : tr("now.unknown") }));
    return t;
  }

  // The text changes every second while something is running. Whoever has scrolled down or is about to copy
  // something must not be thrown back to the top
  void set_detail(const wxString & t)
  {
    if (t == detail_text_) return;
    long a = 0, b = 0;
    detail_->GetSelection(&a, &b);
    const bool same = highlighted_ids() == detail_of_;
    if (same && a != b && working()) return;
    detail_text_ = t;
    detail_of_ = highlighted_ids();
#ifdef _WIN32
    const HWND h = (HWND)detail_->GetHandle();
    const LRESULT top = same ? SendMessageW(h, EM_GETFIRSTVISIBLELINE, 0, 0) : 0;
    detail_->Freeze();
    detail_->ChangeValue(t);
    if (top) SendMessageW(h, EM_LINESCROLL, 0, top);
    detail_->Thaw();
#else
    wxTextCoord x = 0, y = 0;
    const bool down = same && detail_->HitTest(wxPoint(4, 4), &x, &y) != wxTE_HT_UNKNOWN && y > 0;
    detail_->ChangeValue(t);
    if (down) {                          // to the end first, then back: so the line ends up at the top
      detail_->ShowPosition(detail_->GetLastPosition());
      detail_->ShowPosition(detail_->XYToPosition(0, y));
    }
#endif
  }
  std::set<std::string> highlighted_ids() const
  {
    std::set<std::string> r;
    for (const Row * x : highlighted()) r.insert(x->id);
    return r;
  }

  void show_detail()
  {
    auto hs = highlighted();
    wxString t;
    auto lines = [&](const char * head, const json & a) {
      if (!a.is_array() || a.empty()) return;
      t += tr(head) + "\n";
      for (const auto & m : a) t += L"  \u2022 " + msg_text(m) + "\n";
    };
    if (hs.empty()) {
      t = tr("detail.none") + "\n";
      for (const auto & m : list_notes_) t += "\n" + msg_text(m) + "\n";
    }
    for (Row * r : hs) {
      if (hs.size() > 8 && r != hs[0]) break;
      if (!t.empty()) t += "\n\n";
      // First what this thing is, then under headings what is going on or was done, and what would happen
      // next. Without them the old log looked like the plan
      auto head = [&](const wxString & h) { t += L"\n\u2500\u2500\u2500  " + h + L"  \u2500\u2500\u2500\n"; };
      const std::pair<const char *, wxString> id[] = {
        { "detail.model", r->model() }, { "detail.firmware", str(r->d, "firmware") }, { "detail.serial", r->serial() }, { "detail.device", str(r->d, "label") } };
      for (const auto & x : id) if (!x.second.empty()) t += tr(x.first, { x.second }) + "\n";
      if (!r->d["volumes"].empty()) t += "\n" + tr("detail.volumes") + "\n";
      for (const auto & v : r->d["volumes"]) {
        wxString x = str(v, "label");
        for (const wxString & y : { str(v, "fs"), size_text(num(v, "size")), wxString(yes(v, "bitlocker") ? "BitLocker" : "") }) if (!y.empty()) x += (x.empty() ? "" : ", ") + y;
        t += str(v, "name") + (x.empty() ? "" : " - ") + x + "\n";
      }
      // Whoever is waiting for a result wants to see that first
      auto health = [&] {
        t += "\n" + tr("detail.health", { r->health_text() }) + "\n";
        for (const wxString & x : { r->health_reasons(L"  \u2022 "), r->health_facts(L"  \u2022 ") }) if (!x.empty()) t += x + "\n";
      };
      const bool running = r->state == Row::Running, ran = !str(r->result, "result").empty(), later = running || ran || r->state == Row::Queued;
      if (!later) health();
      if (running) {
        head(tr("detail.head_now"));
        t += now_lines(*r);
        if (r->slow) t += tr("detail.slow") + "\n";
      } else if (r->state == Row::Queued) {
        head(tr("detail.head_now"));
        t += tr("now.queued") + "\n";
      } else if (ran) {
        head(tr("detail.head_last", { r->when }));
        t += tr("detail.result") + " " + r->result_text();
        if (!str(r->result, "method").empty()) t += " - " + method_name(S(str(r->result, "method")));
        if (r->result.contains("seconds") && r->result["seconds"].is_number()) t += " (" + time_text((uint64_t)(r->result["seconds"].get<double>() + 0.5)) + ")";
        t += "\n";
        if (r->result.contains("judgement")) {
          const json & q = r->result["judgement"];
          if (!r->kind().empty()) t += tr("detail.judge", { tr_args("kind." + r->kind(), {}), tr_args("cert." + S(str(q, "certainty")), {}) }) + "\n" + L"  \u2022 " + tr_args("kind_help." + r->kind(), {}) + "\n";
          const double used = (double)(num(q, "pieces_data") + num(q, "pieces_noise") + num(q, "pieces_pattern")), all = used + (double)num(q, "pieces_empty");
          if (all > 0) t += L"  \u2022 " + tr("detail.share", { used / all < 0.001 ? wxString("< 0.1") : wxString::Format("%.0f", std::max(1.0, used * 100 / all)) }) + "\n";
          wxString f;
          for (const auto & x : q["found"]) f += (f.empty() ? "" : ", ") + U(x.get<std::string>());
          if (!f.empty() && r->kind() != "random" && r->kind() != "pattern") t += L"  \u2022 " + tr("detail.found", { f }) + "\n";
          t += L"  \u2022 " + tr("detail.first", { size_text(num(q, "first")) }) + "\n";
        }
        if (str(r->result, "job") == "scan" && num(r->result, "size")) {
          const json & q = r->result;
          auto line = [&](const wxString & x) { t += L"  \u2022 " + x + "\n"; };
          line(tr("detail.scan_good", { size_text(num(q, "bytes") - num(q, "bytes_bad")), size_text(num(q, "size")) }));
          if (!yes(q, "complete")) line(tr("detail.scan_part"));
          if (num(q, "bad_count")) line(tr("detail.scan_bad", { fine_text(num(q, "bytes_bad")), wxString::Format("%llu", (unsigned long long)num(q, "bad_count")) }));
          size_t shown = 0;
          for (const auto & b : q["bad"]) {
            if (shown++ == 10) { t += "      ...\n"; break; }
            t += "      " + tr("detail.scan_where", { fine_text(num(b, "length")), fine_text(num(b, "offset")) }) + "\n";
          }
          if (num(q, "recovered")) line(tr("detail.scan_recovered", { wxString::Format("%llu", (unsigned long long)num(q, "recovered")) }));
          if (num(q, "slow")) line(tr("detail.scan_slow", { wxString::Format("%llu", (unsigned long long)num(q, "slow")) }));
          if (num(q, "bad_count")) line(tr("detail.scan_help_bad"));
          else if (num(q, "recovered") || num(q, "slow")) line(tr("detail.scan_help_weak"));
          if (!r->hard_disk()) line(tr("detail.scan_ssd"));
        }
        if (str(r->result, "result") == "empty" || str(r->result, "result") == "already_empty")
          t += L"  \u2022 " + tr(str(r->result, "result") == "empty" && !yes(r->result, "complete") ? "detail.empty_samples" : "detail.empty_all") + "\n";
        if (yes(r->result, "password_left")) t += tr("detail.password_left", { str(r->result, "password") }) + "\n";
        if (r->result.contains("reason")) t += L"  \u2022 " + msg_text(r->result["reason"]) + "\n";
        if (r->result.contains("warnings")) for (const auto & m : r->result["warnings"]) t += L"  \u2022 " + msg_text(m) + "\n";
        if (!str(r->result, "report").empty()) t += yes(r->result, "report_ok") ? tr("detail.report", { str(r->result, "report") }) + "\n" : tr("detail.report_failed", { str(r->result, "report_error") }) + "\n";
      }
      if ((running || ran) && hs.size() == 1 && !r->log.empty()) t += tr(running ? "detail.log_now" : "detail.log") + "\n" + r->log;
      if (later) health();
      if (r->locked) { t += "\n"; lines("detail.locked", r->d["refused"]); }
      else if (!running) {
        head(tr("detail.head_next"));
        if (r->own) t += tr("detail.own", { tr("set.reset") }) + "\n";
        wxString p;
        const json ms = r->methods();
        for (const auto & m : ms) p += (p.empty() ? wxString() : wxString(L" \u2192 ")) + method_name(m.get<std::string>());
        t += tr("detail.plan", { p }) + "\n";
        if (hs.size() == 1 && !ms.empty()) t += L"  \u2022 " + tr(method_help(ms[0].get<std::string>())) + "\n";
        t += tr("set.verify_ba") + " " + verify_text("verify.", r->set.verify) + "\n";
        if (r->overwrites()) t += tr("set.passes") + " " + passes_text(r->set.passes) + "\n";
        if (r->overwrites()) {
          t += L"  \u2022 " + tr_args(std::string("scope.") + SCOPE[r->set.scope], {}) + "\n";
          if (r->set.passes != "00" && r->set.scope < Settings::All) t += L"  \u2022 " + tr("scope_hint.several") + "\n";
          else if (r->set.scope < Settings::All) t += L"  \u2022 " + tr(r->hard_disk() ? "detail.empty_sure" : r->skip_empty() ? "detail.empty_unsure" : "detail.empty_unsure_all") + "\n";
          if (ms[0] != "overwrite" && r->set.passes != "00") t += L"  \u2022 " + tr("detail.passes_unused") + "\n";
        }
        lines("detail.notes", r->d["notes"]);
        lines("detail.alternatives", r->d["alternatives"]);
      }
    }
    set_detail(t);
  }

  wxString report_path() const
  {
    for (Row * r : highlighted()) if (yes(r->result, "report_ok")) return str(r->result, "report");
    return "";
  }

  void header(bool work, size_t n, size_t done, size_t total, double part)
  {
    if (work) {
      uint64_t rest = 0;
      for (const auto & r : rows_) if (r->state == Row::Running) rest = std::max(rest, num(r->progress, "remaining"));
      wxString t = tr("bar.running", { wxString::Format("%zu", done), wxString::Format("%zu", total) });
      if (rest) t += L"  \u00b7  " + tr("time.remaining", { time_text(rest) });
      const double p = total ? std::min(1.0, part / (double)total) : 0;
      bool erase = false;
      for (const auto & r : rows_) erase |= r->active() && r->job == Erase;
      hero_->set(erase ? Hero::Erasing : Hero::Checking, p, t, wxString::Format("%d %%", (int)(p * 100)));
      return;
    }
    uint64_t bytes = 0;
    for (Row * r : checked()) bytes += num(r->d, "size");
    if (napping_) { hero_->set(Hero::Checking, 0, tr("unfreeze.running"), "zzZ"); return; }
    if (!last_result_.empty() && !n && all_good_) { hero_->set(Hero::Finished, 1, last_result_, "0 bits left"); return; }
    wxString t = !last_result_.empty() ? last_result_ : reading_ && rows_.empty() ? tr("bar.reading") : connected_ ? tr("bar.selected", { wxString::Format("%zu", n), wxString::Format("%zu", rows_.size()) }) : wxString();
    hero_->set(Hero::Idle, 0, t, bytes ? size_text(bytes) : demo_ ? wxString("DEMO") : wxString());
  }

  void show_waiting()
  {
    const bool on = rows_.empty() && client_.running() && (reading_ || !connected_);
    if (on) {
      const wxString t = tr(reading_ ? "bar.reading" : "bar.connecting");
      if (wait_text_->GetLabel() != t) { wait_text_->SetLabel(t); wait_->Layout(); }
    }
    if (on == wait_->IsShown()) return;
    wait_->SetSize(wait_->GetParent()->GetClientSize());
    wait_->Show(on);
#ifdef _WIN32
    list_->Show(!on);                    // would paint over it
#endif
    if (on) { wait_->Raise(); wait_->Layout(); wait_busy_->Start(); }
    else { wait_busy_->Stop(); list_->Refresh(); }
  }

  void update_state()
  {
    show_waiting();
    const size_t n = checked().size();
    size_t can = 0, done = 0, total = 0;
    double part = 0;
    bool frozen = false;
    for (const auto & r : rows_) {
      if (!r->locked) can++;
      frozen |= r->has_flag("frozen");
      if (!r->in_run) continue;
      total++;
      if (r->state == Row::Done) { done++; part += 1; }
      else if (r->state == Row::Running) part += std::max(0, r->percent()) / 100.0;
    }
    const bool work = working(), idle = ready();
    header(work, n, done, total, part);
    check_->Enable(idle && !checkable().empty());
    const bool any = !erasable().empty();
    erase_->Enable(idle && any);
    cancel_->Enable(work && !napping_);      // which ones, the dialog says
    report_->Enable(!report_path().empty());
    auto hs = highlighted();
    const bool editable = !napping_ && (hs.empty() || std::any_of(hs.begin(), hs.end(), [](Row * r) { return !r->locked && !r->active(); }));
    for (wxWindow * w : std::initializer_list<wxWindow *>{ scope_, verify_, offline_, passes_, reset_ }) w->Enable(editable);
    refresh_->Enable(!reading_ && !napping_);
    all_->Enable(idle && can);
    none_->Enable(idle && n);
    // Red only when it can really be pressed: colour is a signal, not wallpaper
    const bool hot = idle && any;
    if (hot != (erase_->GetBackgroundColour() == RED_BUTTON)) {
      erase_->SetBackgroundColour(hot ? RED_BUTTON : wxNullColour);
      erase_->SetForegroundColour(hot ? *wxWHITE : wxNullColour);
      erase_->SetBitmap(icon("erase", 16, hot ? *wxWHITE : wxSystemSettings::GetColour(wxSYS_COLOUR_GRAYTEXT)));
    }
    wxMenuBar * mb = GetMenuBar();
    mb->Enable(ID_REFRESH, !reading_ && !napping_);     // also without a connection: then it starts NoBitsLeft again
    for (int id : { (int)ID_ALL, (int)ID_NONE, (int)ID_INVERT }) mb->Enable(id, idle);
    mb->Enable(ID_DATABASE, connected_ && !updating_ && !napping_);
    if (mb->FindItem(ID_UNFREEZE)) mb->Enable(ID_UNFREEZE, idle && frozen && !work);
    if (work) SetStatusText(tr("bar.running", { wxString::Format("%zu", done), wxString::Format("%zu", total) }));
  }

  // -------------------------------------------------------------------------
  // Talking to NoBitsLeft
  // Its texts only end up in the erase report and in the log, and it speaks two languages
  static std::string cli_lang() { return current_language() == "de" ? "de" : "en"; }

  void connect()
  {
    wxString err;
    if (client_.start(demo_, cli_lang(), err)) { update_state(); return; }
    SetStatusText("");
    tell(this, err, wxICON_ERROR);
  }

  // Only between two runs, or half of a report would be in another language
  void send_language() { if (!working()) client_.send({ { "cmd", "language" }, { "lang", cli_lang() } }); }

  void refresh()
  {
    if (reading_ || napping_) return;
    // Not behind the back of somebody who is confirming an erase: while the list is on its way nothing can be started
    if (modal_open() && connected_ && !rows_.empty()) { late_refresh_ = true; return; }
    if (client_.running() && !connected_) return;                 // still starting
    if (!client_.running()) { connected_ = false; connect(); return; }
    reading_ = true;
    outdated_ = false;
    SetStatusText(tr("bar.reading"));
    send_language();
    // Slow drives tell their health later. Only after an update of the database somebody waits for all of it
    client_.send({ { "cmd", "list" }, { "health", complete_ ? "complete" : "later" } });
    update_state();
  }

  void update_database(int how)
  {
    if (updating_ || !connected_) return;
    updating_ = how;
    if (how == 1) SetStatusText(tr("db.running"));
    client_.send({ { "cmd", "update_database" } });
    update_state();
  }
  // Only if somebody has switched it on. A program for erasing drives that calls somewhere by itself
  // would be a surprise, and not one of the good ones
  void weekly_update()
  {
    static bool asked = false;
    if (!auto_db_ || demo_ || asked) return;
    asked = true;
    wxDateTime last;
    wxString::const_iterator end;
    const wxString s = wxConfigBase::Get()->Read("DatabaseDate", "");
    if (last.ParseFormat(s, "%Y-%m-%d", &end)) { const int days = (wxDateTime::Today() - last).GetDays(); if (days >= 0 && days < 7) return; }
    // The attempt counts, not the success: once a week is once a week
    wxConfigBase::Get()->Write("DatabaseDate", wxDateTime::Now().FormatISODate());
    flush_settings();
    update_database(2);
  }

  void on_end(const wxString & why)
  {
    connected_ = reading_ = napping_ = run_ = late_idle_ = complete_ = late_refresh_ = false;
    updating_ = 0;
    late_list_ = json();
    orders_.clear();
    pending_.clear();
    ask_held_ = false;
    after_list_ = nullptr;
    done_ = nullptr;
    for (auto & r : rows_) {
      if (r->state == Row::Queued) r->state = Row::Idle;
      if (r->state != Row::Running) continue;
      // Nobody can tell how far it got. If it was in the middle of a Secure Erase, the drive may
      // have been left with a password. In WinPE it depends on the driver which one
      const wxString m = str(r->progress, "method");
      const bool pw = str(r->progress, "phase") == "erase" && m.Contains("secure-erase");
      r->result = { { "result", "unknown" }, { "method", S(m) }, { "password_left", pw }, { "password", winpe_ ? "AutoATAWindowsString12345678901 / password" : "password" } };
      r->state = Row::Done;
      r->when = now_text();
    }
    refill();
    SetStatusText("");
    tell(this, why, wxICON_ERROR);
  }

  void on_event(const json & j)
  {
    const std::string e = S(str(j, "event"));
    Row * r = find(S(str(j, "drive")));
    if (e == "hello") {
      admin_ = yes(j, "admin");
      database_ = str(j, "database");
      if (num(j, "protocol") != 1 || str(j, "version") != NBL_VERSION) {
        client_.close();
        SetStatusText("");
        tell(this, tr("err.protocol", { NBL_VERSION, str(j, "version") }), wxICON_ERROR);
        return;
      }
      const bool l = str(j, "os") == "linux";
      if (l != on_linux_) { on_linux_ = l; build(); }
      // In WinPE X: is a RAM disk, gone after the next start. If that is all we have, NoBitsLeft decides
      winpe_ = yes(j, "winpe");
      if (winpe_ && !report_chosen_ && report_dir_.Upper().StartsWith("X:")) report_dir_.clear();
      if (!admin_) return;               // an error event follows
      connected_ = true;
      refresh();
    } else if (e == "drives") {
      // Dialogs hold on to rows, so nobody pulls these away from under them
      if (modal_open()) { late_list_ = j; return; }
      reading_ = false;
      if (outdated_) { refresh(); return; }      // on its way while a drive was finished: it may show the time before
      SetStatusText("");
      complete_ = false;
      set_list(j);
      if (after_list_) CallAfter([f = std::move(after_list_)] { f(); });
      after_list_ = nullptr;
      if (!pending_.empty()) resume_pending();
      else if (ask_held_) { ask_held_ = false; CallAfter([this] { ask_held(); }); }
      else if (!offered_) { offered_ = true; CallAfter([this] { offer_unfreeze(); }); }
      weekly_update();
    } else if (e == "health") {
      auto fits = [&](const json & d) { return str(d, "id") == str(j, "drive") && str(d, "fp") == str(j, "fp"); };
      if (late_list_.contains("drives")) for (auto & d : late_list_["drives"]) if (fits(d)) d["health"] = j["health"];
      if (r && fits(r->d)) {
        r->d["health"] = j["health"];
        if (filter_->GetSelection() >= (int)FILTER_HEALTH) refill();
        else { row_changed(r); detail_changed(r); }
      }
    } else if (e == "accepted") {
      orders_.erase((int)num(j, "tag"));
    } else if (e == "started" && r) {
      r->state = Row::Running;
      r->progress = json::object();
      r->peak = 0;
      r->slow = false;
      row_changed(r);
      detail_changed(r);
    } else if (e == "progress" && r) {
      if (str(j, "phase") != str(r->progress, "phase")) { r->peak = 0; r->slow = false; }
      r->progress = j;
      // Remaining time that grows looks like a bug, so say why. Hard disks get slower towards the end anyway
      const uint64_t v = num(j, "speed");
      r->peak = std::max(r->peak, v);
      if (!r->slow && str(j, "phase") == "erase" && v && v * 2 < r->peak && str(r->d, "type") != "hdd") {
        r->slow = true;
      }
      detail_changed(r);
      row_changed(r);
      update_state();
    } else if (e == "log" && r) {
      if (r->log.size() < 20000) r->log += "  " + str(j, "text") + "\n";
      detail_changed(r);
    } else if (e == "result" && r) {
      // Whoever has cancelled a drive knows that. It shows in the table, but no summary has to repeat it
      const bool given_up = str(j, "result") == "cancelled" || (r->cancelling && str(j, "result") == "erased_unchecked");
      r->state = Row::Done;
      r->cancelling = false;
      r->result = j;
      if (given_up) {
        // Unless there is something older to tell: that erasing it has failed is still true after a check was cancelled
        const wxString key = U(r->id) + "|" + r->serial();
        if (r->job == Erase && yes(j, "erase_started")) { erased_.erase(key); broken_off_ = true; }
        r->in_run = erased_.count(key) > 0;
      }
      r->when = now_text();
      if (!r->own && !r->held()) r->set = def_;      // may have been changed in the meantime
      r->changed = yes(j, "erase_started");
      // Ticked while it was running: to be cancelled. If it was, it may start again with other settings.
      // If it was faster, the tick must not turn into "erase me"
      if (str(j, "result") != "cancelled") r->checked = false;
      if (r->changed) outdated_ = true;
      if (r->job == Erase && r->in_run && !given_up) {
        const wxString x = str(j, "result");
        const bool was = x == "already_empty";
        erased_[U(r->id) + "|" + r->serial()] = { { r->model(), r->serial(), size_text(num(r->d, "size")), r->result_text(),
                                                    x == "erased" || (was && r->hard_disk()) ? 'g' : x.StartsWith("erased") || was ? 'u' : 'b' }, j, r->hard_disk(), num(r->d, "size") };
      }
      if (j.contains("now")) {
        r->d = j["now"];
        r->fp = S(str(r->d, "fp"));
        r->locked = !r->d["refused"].empty();
        r->changed = false;
        r->result.erase("now");
      }
      row_changed(r);
      detail_changed(r);
      show_settings();                   // can be changed again
      update_state();
    } else if (e == "cancel" && r) {
      if (!yes(j, "accepted")) {
        r->cancelling = false;
        if (str(j, "reason") == "not_cancellable") SetStatusText(tr("cancel.refused", { r->model() }));
      }
      row_changed(r);
    } else if (e == "database") {
      const int how = updating_;
      const std::string x = S(str(j, "result"));
      updating_ = 0;
      database_ = str(j, "version");
      if (x == "updated" || x == "current") { wxConfigBase::Get()->Write("DatabaseDate", wxDateTime::Now().FormatISODate()); flush_settings(); }
      SetStatusText("");
      update_state();
      const wxString t = tr_args("db." + x, { str(j, "version"), str(j, x == "updated" ? "before" : "detail") });
      if (x == "updated") {
        // All drives are read again: those that nobody knew may be known now, and for the others the same numbers
        // may mean something else. Drives that are busy get their turn when they are done
        if (how == 1) {
          std::map<wxString, std::pair<bool, bool>> before;
          for (const auto & y : rows_) if (y->health() != "reading") before[y->model() + "|" + y->serial() + "|" + y->id] = { y->in_database(), y->health() != "unknown" };
          after_list([this, t, before] {
            wxString now;
            for (const auto & y : rows_) {
              const auto o = before.find(y->model() + "|" + y->serial() + "|" + y->id);
              if (o == before.end()) continue;
              if ((!o->second.first && y->in_database()) || (!o->second.second && y->health() != "unknown")) now += "\n" + y->model() + " (" + str(y->d, "label") + ")";
            }
            tell(this, t + "\n\n" + (now.empty() ? tr("db.rechecked") : tr("db.recognised") + now));
          });
        }
        complete_ = how == 1;
        if (reading_) outdated_ = true; else refresh();
        return;
      }
      if (how != 1) return;              // nobody has asked, so nobody wants to hear that there is no Internet
      if (modal_open()) SetStatusText(t.BeforeFirst('\n'));
      else tell(this, t, x == "current" ? wxICON_INFORMATION : wxICON_WARNING);
    } else if (e == "idle") {
      finished();
    } else if (e == "unfreeze") {
      napping_ = false;
      const bool ok = yes(j, "ok");
      wxString t = ok ? tr("unfreeze.ok") : tr("unfreeze.failed");
      if (!ok && yes(j, "early")) t += "\n" + tr("unfreeze.early");
      if (!str(j, "error").empty()) t += "\n" + str(j, "error");
      if (pending_.empty()) {
        after_list([this, t, ok] {
          if (!ok) { tell(this, t, wxICON_WARNING); return; }      // bad news cannot be switched off
          if (!woke_) return;
          wxRichMessageDialog d(this, t, tr("err.title"), wxOK | wxICON_INFORMATION);
          d.SetOKLabel(tr("btn.ok"));
          d.ShowCheckBox(tr("wake.hide"));
          d.ShowModal();
          if (d.IsCheckBoxChecked()) { woke_ = false; save_config(); CallAfter([this] { build_menu(); update_state(); }); }
        });
        refresh();
        return;
      }
      // An erase is waiting. Whether it can go on is up to the confirmed drives, not to some other one
      // that is still frozen: the new list will tell
      nap_error_ = ok ? wxString() : t;
      refresh();
    } else if (e == "error") {
      const std::string c = S(str(j, "code"));
      if (c == "still_working") {        // of the window before this one. "Refresh" tries again
        client_.close();
        SetStatusText("");
        update_state();
        tell(this, tr("msg.still_working"), wxICON_WARNING);
        return;
      }
      const auto o = orders_.find((int)num(j, "tag"));
      if (o != orders_.end()) {          // this order was not accepted: everything as it was before. The others go on
        for (const auto & b : o->second) if (Row * y = find(b.id)) { y->state = b.state; y->job = b.job; y->in_run = b.in_run; y->result = b.result; y->log = b.log; y->when = b.when; if (b.ordered) y->checked = true; }
        orders_.erase(o);
        if (run_ && !working()) { if (done_) { run_ = false; CallAfter([this] { show_done(); }); } else finished(); }
      } else {
        reading_ = napping_ = false;
        pending_.clear();
      }
      refill();
      SetStatusText("");
      if (has_text("msg." + c) && c != "drive_replaced" && c != "busy") tell(this, msg_text(j), wxICON_WARNING);
      else if (c == "drive_replaced" || c == "unknown_drive") { after_list([this, t = tr("err.replaced", { str(j, "text") })] { tell(this, t, wxICON_WARNING); }); if (reading_) outdated_ = true; else refresh(); }
      else if (c == "not_admin") tell(this, tr("err.not_authorised"), wxICON_ERROR);
      else tell(this, tr("err.request", { str(j, "code") + ": " + str(j, "text") }), wxICON_ERROR);
    }
  }

  // Right mouse button. Here everything is about the highlighted drives, whatever is ticked: nobody clicks on
  // one drive and wants to erase another one
  void drive_menu(const wxDataViewItem & item)
  {
    if (modal_open()) return;
    if (item.IsOk() && !list_->IsSelected(item)) {
      wxDataViewItemArray a;
      a.push_back(item);
      list_->SetSelections(a);
      show_settings();
      show_detail();
      update_state();
    }
    Only only;
    bool idle = false, erase = false, active = false;
    for (Row * r : highlighted()) {
      only.insert(r->id + "|" + r->fp);
      active |= r->active();
      idle |= !r->active();
      erase |= !r->active() && !r->locked;
    }
    if (only.empty()) return;
    wxMenu m;
    m.Append(ID_ROWCHECK, tr("btn.check") + " ...")->Enable(ready() && idle);
    m.Append(ID_ROWERASE, tr("btn.erase") + " ...")->Enable(ready() && erase);
    m.Append(ID_ROWCANCEL, tr("btn.cancel") + " ...")->Enable(active && !napping_);
    m.AppendSeparator();
    m.Append(ID_OPENREPORT, tr("btn.open_report"))->Enable(!report_path().empty());
    // The list may be another one when the menu is closed, so rows are looked up again by name and fingerprint
    switch (GetPopupMenuSelectionFromUser(m)) {
      case ID_ROWCHECK: start(Check, &only); break;
      case ID_ROWERASE: start(Erase, &only); break;
      case ID_ROWCANCEL: cancel_work(&only); break;
      case ID_OPENREPORT: open_report(); break;
    }
  }

  void start(Job job, const Only * only = nullptr)
  {
    if (!ready()) return;
    auto rs = job == Check ? checkable(only) : erasable(only);
    if (rs.empty()) return;
    if (job == Check) {
      const int answer = CheckDialog(this, rs, names(rs), check_mode_).ShowModal();
      save_config();
      if (answer == wxID_OK && ready()) submit(rs, check_mode_ == READ_ALL ? Scan : Check);
      return;
    }
    unsigned secs = nap();
    wxString left_out;
    for (Row * r : checkable(only)) if (r->locked) left_out += (left_out.empty() ? "" : ", ") + r->model() + " (" + str(r->d, "label") + ")";
    ConfirmDialog dlg(this, rs, confirm_sort_, on_linux_, secs, confirm_, left_out, working());
    const int answer = dlg.ShowModal();
    if (secs != nap()) nap_ = secs;
    save_config();                       // the order of the list
    if (answer != wxID_OK) return;
    if (SureDialog(this, rs).ShowModal() != wxID_OK) return;
    if (!ready()) return;                // the world may have moved on while the dialog was open
    if (dlg.unfreeze()) {
      pending_.clear();
      for (Row * r : rs) pending_.push_back({ r->fp, r->set, {} });
      done_ = nullptr;
      go_to_sleep();
      return;
    }
    submit(rs, Erase);
  }

  static wxString names(const std::vector<Row *> & rs, size_t most = 8)
  {
    wxString t;
    for (size_t i = 0; i < rs.size() && i < most; i++) t += (i ? "\n" : "") + str(rs[i]->d, "label") + "   " + rs[i]->model() + "   " + rs[i]->serial() + "   " + size_text(num(rs[i]->d, "size"));
    return rs.size() > most ? t + wxString::Format("\n... + %zu", rs.size() - most) : t;
  }

  // Once, right after the start: nothing is ticked, nothing is running, a good time for a nap
  void offer_unfreeze()
  {
    if (!offer_ || !ready() || working()) return;
    std::vector<Row *> rs;
    for (auto & r : rows_) if (r->wants_unfreeze()) rs.push_back(r.get());
    if (rs.empty()) return;
    unsigned secs = nap();
    const int answer = NapDialog(this, secs, names(rs)).ShowModal();
    if (secs != nap()) { nap_ = secs; save_config(); }
    if (answer == wxID_OK && ready() && !working()) go_to_sleep();
  }

  // Everything else is finished. The drives that were stopped before overwriting are still waiting
  void ask_held()
  {
    std::vector<Row *> rs;
    for (auto & r : rows_) if (r->in_run && r->held() && !r->locked) rs.push_back(r.get());
    if (rs.empty() || !ready() || working()) { show_done(); return; }
    std::set<std::string> ids;
    for (Row * r : rs) ids.insert(r->id + "|" + r->fp);
    unsigned secs = nap();
    const int answer = HeldDialog(this, secs, names(rs, rs.size())).ShowModal();
    if (secs != nap()) { nap_ = secs; save_config(); }
    // The list may have been read again in the meantime
    rs.clear();
    for (auto & r : rows_) if (ids.count(r->id + "|" + r->fp) && r->held()) rs.push_back(r.get());
    if ((answer != HeldDialog::UNFREEZE && answer != HeldDialog::OVERWRITE) || rs.size() != ids.size() || !ready() || working()) { show_done(); return; }
    if (answer == HeldDialog::OVERWRITE) {
      for (Row * r : rs) { r->set = r->confirmed; r->own = !(r->set == def_); r->rest = json::array({ "overwrite" }); }
      submit(rs, Erase, true);
      return;
    }
    pending_.clear();
    for (Row * r : rs) {
      std::set<std::string> failed;
      for (const auto & a : r->result.value("attempts", json::array())) failed.insert(S(str(a, "method")));
      pending_.push_back({ r->fp, r->confirmed, failed });
    }
    go_to_sleep();
  }

  void show_done()
  {
    auto f = std::move(done_);
    done_ = nullptr;
    if (f) f();
  }

  void go_to_sleep()
  {
    napping_ = true;
    last_result_.clear();
    client_.send({ { "cmd", "unfreeze" }, { "seconds", nap() } });
    update_state();
  }

  // After the nap: find exactly the confirmed drives again, all of them, or erase nothing. Drives
  // without a serial number and with equal fingerprints cannot be told apart: also nothing
  void resume_pending()
  {
    std::vector<Pending> ps;
    ps.swap(pending_);
    std::vector<Row *> rs;
    bool frozen = false, again = false;
    for (const auto & p : ps) {
      Row * hit = nullptr;
      int n = 0;
      for (auto & r : rows_) if (r->fp == p.fp) { hit = r.get(); n++; }
      if (n != 1 || hit->locked) { for (Row * r : rs) r->rest = json(); tell(this, tr("unfreeze.missing"), wxICON_WARNING); show_done(); return; }
      hit->set = p.set;
      hit->own = !(p.set == def_);
      hit->checked = true;
      hit->rest = json();
      frozen |= hit->wants_unfreeze();
      if (!p.failed.empty()) {
        again = true;
        frozen |= hit->has_flag("frozen");
        hit->rest = json::array();
        for (const auto & m : hit->d["methods"]) if (m == "overwrite" || !p.failed.count(m.get<std::string>())) hit->rest.push_back(m);
      }
      rs.push_back(hit);
    }
    // Still frozen: they would be overwritten, and that is not what was confirmed
    if ((frozen && !ask(this, nap_error_.empty() ? tr("unfreeze.failed") : nap_error_, tr("unfreeze.overwrite"), wxICON_WARNING)) || !ready() || working()) {
      for (Row * r : rs) r->rest = json();
      show_done();
      return;
    }
    submit(rs, Erase, again);
  }

  // again: the second half of an erase run. The results of the first half stay, and count.
  // Otherwise: after the summary a new run begins, before it the drives join the one that is running
  void submit(const std::vector<Row *> & rs, Job job, bool again = false)
  {
    const bool check = job != Erase, fresh = !again && !run_;
    std::vector<Before> before;
    for (Row * r : rs) before.push_back({ r->id, r->state, r->job, r->in_run && !fresh, r->result, r->log, r->when, true });
    if (fresh) for (auto & r : rows_) if (r->state == Row::Done && std::find(rs.begin(), rs.end(), r.get()) == rs.end()) before.push_back({ r->id, r->state, r->job, false, r->result, r->log, r->when, false });
    const int tag = ++order_;
    json q = { { "cmd", job == Scan ? "scan" : check ? "check" : "erase" }, { "parallel", parallel_ }, { "tag", tag } };
    if (reports_ && !demo_) make_report_dir();
    q["report"] = reports_;
    q["report_dir"] = S(report_dir_);
    q["drives"] = json::array();
    if (!again) done_ = nullptr;
    late_idle_ = false;                  // finished for a moment, and now it goes on
    if (fresh) {
      send_language();
      erased_.clear();
      broken_off_ = false;
      for (auto & r : rows_) { r->in_run = false; if (r->state == Row::Done) r->state = Row::Idle; }
    }
    for (Row * r : rs) {
      json d = { { "id", r->id }, { "fp", r->fp }, { "verify", check && check_mode_ == READ_SMART ? std::string("auto") : r->set.verify } };
      if (!check) {
        d["passes"] = r->set.passes;
        d["only_if_data"] = r->skip_empty();
        d["offline"] = r->set.offline && !on_linux_;
        if (r->rest.is_array()) d["methods"] = r->rest;                  // the user has already been asked
        else if (r->set.scope == Settings::Force) { d["methods"] = r->methods(); d["forced"] = true; }
        else d["hold_frozen"] = !r->wants_unfreeze();                    // same: then the confirmation has asked
        r->rest = json();
      }
      q["drives"].push_back(d);
      r->state = Row::Queued;
      r->job = job;
      if (!check) r->confirmed = r->set;
      r->in_run = true;
      r->checked = false;                // or the next "Erase" would also hit the drive that was only to be checked
      r->cancelling = false;
      r->result = json::object();
      r->log.clear();
    }
    run_ = true;
    last_result_.clear();
    orders_[tag] = std::move(before);
    if (!client_.send(q)) { on_end(tr("err.ended", { "-" })); return; }
    refill();
  }

  static wxString now_text() { return wxDateTime::Now().Format(current_language() == "en" ? "%Y-%m-%d %H:%M" : "%d.%m.%Y %H:%M"); }

  void finished()
  {
    if (!run_ || working()) return;      // working: the next order is on its way already
    if (modal_open()) { late_idle_ = true; return; }
    run_ = false;
    // Erased and checked in one go: erasing is what the summary is about
    Job kind = NoJob;
    bool red = false;
    for (auto & r : rows_) if (r->in_run) { if (kind != Check) kind = r->job == Scan ? Scan : Check; red |= r->result_class() < 0; }
    if (!erased_.empty()) kind = Erase;
    if (kind == NoJob) { SetStatusText(""); refresh(); return; }      // everything cancelled or refused: nothing to tell
    size_t good = 0, bad = 0, unproven = 0, left_alone = 0;
    bool sure = true;
    std::vector<DoneDialog::Line> lines;
    std::vector<wxString> reports;
    uint64_t bytes = 0;
    for (const auto & e : erased_) {
      const Erased & x = e.second;
      const wxString res = str(x.result, "result");
      if (res == "already_empty") { left_alone++; if (!x.hard_disk) sure = false; }
      else if (res.StartsWith("erased")) { good++; bytes += x.size; if (res != "erased") unproven++; }
      else bad++;
      lines.push_back(x.line);
      if (yes(x.result, "report_ok")) reports.push_back(str(x.result, "report"));
    }
    for (auto & r : rows_) {
      if (kind == Erase || !r->in_run || r->job != kind || r->state != Row::Done) continue;
      const wxString x = str(r->result, "result");
      if (x == (kind == Scan ? "no_errors" : "empty")) { good++; if (kind == Check && !yes(r->result, "complete")) unproven++; }
      else bad++;
    }
    wxString t = tr(kind == Erase ? "bar.done" : kind == Scan ? "bar.done_scan" : "bar.done_check", { wxString::Format("%zu", good), wxString::Format("%zu", bad) });
    const bool erase = kind == Erase;
    if (unproven) t += ". " + tr("bar.unproven", { wxString::Format("%zu", unproven) });
    if (left_alone) t += ". " + tr("bar.already_empty", { wxString::Format("%zu", left_alone) });
    last_result_ = erase ? t : wxString();
    all_good_ = !bad && !unproven && sure && !red && !broken_off_;       // "0 bits left" is a promise
    if (!IsActive()) RequestUserAttention();
    refresh();                           // volumes are gone, the content column should know
    SetStatusText(t);
    if (!erase || lines.empty()) return;
    done_ = [=] {
      // One report is opened, for several there is the folder
      const wxString button = reports.empty() ? wxString() : tr(reports.size() == 1 ? "btn.open_report" : "menu.open_reports");
      if (DoneDialog(this, lines, bytes, t, button).ShowModal() == DoneDialog::SHOW_REPORT)
        wxLaunchDefaultApplication(reports.size() == 1 ? reports[0] : wxFileName(reports[0]).GetPath());
    };
    // Somebody is still waiting for an answer: that comes first, and then the results of all
    for (auto & r : rows_) if (r->in_run && r->held()) { ask_held_ = true; return; }
    CallAfter([this] { show_done(); });
  }

  void cancel_work(const Only * only = nullptr)
  {
    std::vector<std::string> active;
    if (only) { for (Row * r : model_->view) if (r->active() && only->count(r->id + "|" + r->fp)) active.push_back(r->id); }
    else active = cancellable();
    if (active.empty()) return;
    auto source = [this, active] {
      std::vector<CancelDialog::Item> v;
      for (const auto & id : active) {
        CancelDialog::Item x;
        x.id = id;
        if (const Row * r = find(id)) {
          const wxString phase = str(r->progress, "phase");
          x.device = str(r->d, "label"); x.drive = r->model(); x.serial = r->serial(); x.size = size_text(num(r->d, "size"));
          x.status = r->status_text();
          x.icon = drive_icon(*r);
          if (r->state == Row::Running && !r->unknown_progress()) x.percent = wxString::Format("%d %%", std::max(0, r->percent()));
          x.kind = r->cancelling ? 'x' : r->state == Row::Queued ? 'q' : r->state != Row::Running ? 'x' : phase == "erase" ? (yes(r->progress, "cancellable") ? 'o' : 's') : phase == "after" ? 'a' : 'c';
        }
        v.push_back(x);
      }
      return v;
    };
    std::set<std::string> ids;
    {
      CancelDialog dlg(this, source, drive_icons);
      if (dlg.ShowModal() != wxID_OK) return;
      ids = dlg.chosen();
    }
    for (const auto & id : ids) {
      Row * r = find(id);
      if (!r || (r->state != Row::Queued && r->state != Row::Running)) continue;
      r->cancelling = r->state == Row::Running;
      client_.send({ { "cmd", "cancel" }, { "id", id } });
      row_changed(r);
    }
  }

  void open_report()
  {
    wxString p = report_path();
    if (!p.empty()) wxLaunchDefaultApplication(p);
  }

  void on_menu(wxCommandEvent & e)
  {
    const int id = e.GetId();
    auto tick = [&](int how) {
      last_result_.clear();
      for (Row * r : model_->view) if (!r->locked) r->checked = how == 2 ? !r->checked : how == 1;
      refill();
    };
    if (id == ID_REFRESH) refresh();
    else if (id == ID_ALL) tick(1);
    else if (id == ID_NONE) { for (auto & r : rows_) r->checked = false; refill(); }
    else if (id == ID_INVERT) tick(2);
    else if (id == ID_REPORTS) reports_ = e.IsChecked();
    else if (id == ID_DIR) { wxDirDialog d(this, tr("menu.report_dir"), report_dir_); if (d.ShowModal() == wxID_OK) save_report_dir(d.GetPath()); }
    else if (id == ID_OPENDIR) { make_report_dir(); wxLaunchDefaultApplication(report_dir_); }
    else if (id == ID_EXPLAIN) HelpDialog(this, !on_linux_).ShowModal();
    else if (id == ID_MANUAL) {
      // Lies next to the program and needs no network. Only if somebody lost it: the website
      wxFileName f(cli_path());
      f.SetFullName("Manual.html");
      if (!f.FileExists() || !wxLaunchDefaultApplication(f.GetFullPath())) wxLaunchDefaultBrowser(NBL_URL);
    } else if (id == ID_WEB) wxLaunchDefaultBrowser(NBL_URL);
    else if (id == ID_OPENREPORT) open_report();
    else if (id == ID_CANCELWORK) cancel_work();
    else if (id == wxID_EXIT) Close();
    else if (id == wxID_ABOUT) about();
    else if (id == ID_UNFREEZE) {
      if (!ready() || working()) return;
      unsigned secs = nap();
      const int answer = NapDialog(this, secs).ShowModal();
      if (secs != nap()) { nap_ = secs; save_config(); }
      if (answer != wxID_OK || !ready() || working()) return;
      go_to_sleep();
    } else if (id == ID_LOCKED) {
      locked_ = e.IsChecked();
      // What cannot be seen must not stay ticked
      if (!locked_) for (auto & r : rows_) if (r->locked) r->checked = false;
      refill();
      save_config();
    } else if (id == ID_OFFER) {
      offer_ = e.IsChecked();
      save_config();
    } else if (id == ID_DATABASE) {
      update_database(1);
    } else if (id == ID_AUTODB) {
      auto_db_ = e.IsChecked();
      save_config();
    } else if (id == ID_WOKE) {
      woke_ = e.IsChecked();
      save_config();
    } else if (id == ID_ANIM) {
      anim_ = e.IsChecked();
      hero_->animate(anim_);
    } else if (id >= ID_THEME && id < ID_THEME + 3) {
      wxConfigBase::Get()->Write("Theme", id == ID_THEME ? "" : id == ID_THEME + 1 ? "light" : "dark");
      apply_theme();
      CallAfter([this] { build(); });
    } else if (id >= ID_CONFIRM && id < ID_CONFIRM + 6) {
      const std::string c = CONFIRM[id - ID_CONFIRM];
      if (c != "off" || confirm_ == "off" || ask(this, tr("conf.off_warning"), tr("conf.off_yes"), wxICON_WARNING)) confirm_ = c;
      save_config();
      CallAfter([this] { build_menu(); update_state(); });
    } else if (id >= ID_PARALLEL && id <= ID_PARALLEL + 64) {
      parallel_ = id - ID_PARALLEL;
      if (connected_) client_.send({ { "cmd", "parallel" }, { "value", parallel_ } });      // also for what is waiting now
      save_config();
    } else if (id >= ID_LANG && id <= ID_LANG + (int)languages().size()) {
      lang_ = id == ID_LANG ? "" : languages()[(size_t)(id - ID_LANG - 1)].code;
      select_language(lang_);
      CallAfter([this] { build(); refresh(); });   // refresh: the names of the drives ("Disk 1") come from NoBitsLeft
    } else e.Skip();
  }

  void about()
  {
    wxDialog d(this, wxID_ANY, "NoBitsLeft");
    auto * s = new wxBoxSizer(wxVERTICAL);
    const int B = d.FromDIP(10);
    auto * t = new wxStaticText(&d, wxID_ANY, wxString("FixSomeBits NoBitsLeft ") + NBL_VERSION);
    t->SetFont(t->GetFont().Bold().Larger());
    s->Add(t, 0, wxALL, B);
    s->Add(new wxStaticText(&d, wxID_ANY, tr("about.text")), 0, wxLEFT | wxRIGHT, B);
    s->Add(new wxStaticText(&d, wxID_ANY, "(c) 2026 Markus Debus\n" + tr("about.licence")), 0, wxALL, B);
    s->Add(new wxHyperlinkCtrl(&d, wxID_ANY, NBL_URL, NBL_URL), 0, wxLEFT | wxRIGHT, B);
    s->Add(new wxHyperlinkCtrl(&d, wxID_ANY, "www.fixsomebits.net", "https://www.fixsomebits.net"), 0, wxLEFT | wxRIGHT, B);
    s->Add(new wxStaticText(&d, wxID_ANY, "wxWidgets " + wxString(wxVERSION_NUM_DOT_STRING) + ", JSON for Modern C++ (N. Lohmann, MIT)"), 0, wxALL, B);
    s->Add(new wxStaticText(&d, wxID_ANY, "smartmontools drive database " + database_ + " (GPL-2.0-or-later)"), 0, wxLEFT | wxRIGHT, B);
    s->Add(new wxHyperlinkCtrl(&d, wxID_ANY, "www.smartmontools.org", "https://www.smartmontools.org"), 0, wxLEFT | wxRIGHT, B);
    auto * thanks = new wxStaticText(&d, wxID_ANY, tr("about.thanks"));
    thanks->Wrap(d.FromDIP(480));
    s->Add(thanks, 0, wxALL, B);
    s->Add(new wxButton(&d, wxID_OK, tr("btn.close")), 0, wxALIGN_RIGHT | wxALL, B);
    d.SetSizerAndFit(s);
    d.CentreOnParent();
    d.ShowModal();
  }

  void on_close(wxCloseEvent & e)
  {
    if (working() || napping_) {
      size_t n = 0;
      for (auto & r : rows_) if (r->active()) n++;
      if (e.CanVeto() && !ask(this, napping_ ? tr("close.unfreeze") : n == 1 ? tr("close.running_one") : tr("close.running", { wxString::Format("%zu", n) }), tr("close.now"), wxICON_WARNING)) { e.Veto(); return; }
    }
    save_config();
    release_single();                    // whoever starts it now gets a new window
    modals_.closed = nullptr;
    modals_.Unregister();
    client_.on_event = nullptr;
    client_.on_end = nullptr;
    client_.close();
    Destroy();
  }
};

static void apply_theme()
{
  const wxString t = wxConfigBase::Get()->Read("Theme", "");
  wxTheApp->SetAppearance(t == "dark" ? wxAppBase::Appearance::Dark : t == "light" ? wxAppBase::Appearance::Light : wxAppBase::Appearance::System);
}

// Somebody has started NoBitsLeft a second time. If a dialog is open, that is the one who has to come to the front
#ifdef _WIN32
// Called in a thread, so without wxWidgets. (Its events also wait as long as the very first dialog is open)
static void come_forward()
{
  HWND w = nullptr;
  EnumWindows([](HWND h, LPARAM p) -> BOOL {
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    if (pid != GetCurrentProcessId() || !IsWindowVisible(h) || IsWindowVisible(GetWindow(h, GW_OWNER)) || !(GetWindowLongW(h, GWL_STYLE) & WS_SYSMENU)) return TRUE;
    *(HWND *)p = h;
    return FALSE;
  }, (LPARAM)&w);
  if (!w) return;
  if (IsIconic(w)) ShowWindowAsync(w, SW_RESTORE);
  // Windows may say no, if it thinks that the user is busy elsewhere. Alt+Tab is always allowed, and this is the same
  const HWND top = GetLastActivePopup(w);
  if (!SetForegroundWindow(top)) SwitchToThisWindow(top, TRUE);
}
#else
static void come_forward()
{
  wxTheApp->CallAfter([] {
    wxTopLevelWindow * w = nullptr;
    for (wxWindow * x : wxTopLevelWindows) {
      auto * t = dynamic_cast<wxTopLevelWindow *>(x);
      if (t && t->IsShown() && (!w || dynamic_cast<wxFrame *>(t))) w = t;
    }
    if (!w) return;
    if (w->IsIconized()) w->Iconize(false);
    w->Raise();
    for (wxWindow * x : wxTopLevelWindows) {
      auto * d = dynamic_cast<wxDialog *>(x);
      if (d && d != w && d->IsShown() && d->IsModal()) d->Raise();
    }
  });
}
#endif

class App : public wxApp {
public:
  bool OnInit() override
  {
    if (wake_other()) return false;      // before anybody is asked for administrator rights
    SetAppName("NoBitsLeft");
    SetVendorName("fixsomebits");
    SetAppDisplayName("NoBitsLeft");
    wxImage::AddHandler(new wxPNGHandler);
    open_settings();
    apply_theme();
    bool demo = false;
    for (int i = 1; i < argc; i++) if (argv[i] == "--demo") demo = true;
    select_language(S(wxConfigBase::Get()->Read("Language", "")));
#ifdef _WIN32
    if (!demo && !elevated()) {
      // Start ourselves again as administrator. Whoever says no still gets the demo
      std::wstring exe = wxStandardPaths::Get().GetExecutablePath().ToStdWstring();
      if ((INT_PTR)ShellExecuteW(nullptr, L"runas", exe.c_str(), L"", nullptr, SW_SHOWNORMAL) > 32) return false;
      if (!ask(nullptr, tr("admin.ask"), tr("admin.demo"))) return false;
      demo = true;
    }
#endif
    if (!claim_single(come_forward)) return false;
    import_settings();                   // not before we are allowed to write next to the program
    apply_theme();
    select_language(S(wxConfigBase::Get()->Read("Language", "")));
    if (!RiskDialog::accepted()) { release_single(); return false; }
    (new Frame(demo))->Show();
    return true;
  }
  int OnExit() override
  {
    release_single();
    wxLogNull quiet;
    delete wxConfigBase::Set(nullptr);
    return wxApp::OnExit();
  }
#ifdef _WIN32
  static bool elevated()
  {
    HANDLE t;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &t)) return false;
    TOKEN_ELEVATION e{};
    DWORD n = 0;
    const bool r = GetTokenInformation(t, TokenElevation, &e, sizeof(e), &n) && e.TokenIsElevated;
    CloseHandle(t);
    return r;
  }
#endif
};
wxIMPLEMENT_APP(App);
