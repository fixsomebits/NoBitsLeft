// SPDX-License-Identifier: GPL-3.0-or-later
// NoBitsLeft - the drive database of smartmontools
// Copyright (c) 2026 Markus Debus
//
// Parts of this file follow smartmontools (https://www.smartmontools.org, GPL-2.0-or-later):
// lib/knowndrives.cpp and lib/atacmds.cpp, Copyright (C) 2003-11 Philip Williams, Bruce Allen,
// 2008-26 Christian Franke. The database itself (third_party/drivedb.h) is theirs. Thank you!
#include "drivedb.h"
#include "os.h"
#include "pgp.h"
#include <map>
#include <mutex>
#include <regex>

namespace nbl {

// The file is made to be included, entries and nothing else
struct Builtin { const char * family, * model, * firmware, * warning, * presets; };
static const Builtin BUILTIN[] = {
#include "third_party/drivedb.h"
};

// The branch of smartmontools whose format we understand
static const char * const DB_BRANCH = "8.0";
static const char * const DB_PATH = "/smartmontools/smartmontools/refs/heads/drivedb/8.0/drivedb/drivedb.h";
static const char * const DB_FILE = "drivedb.signed";
static const size_t DB_MAX = 4 << 20;

std::vector<DbEntry> db_builtin()
{
  std::vector<DbEntry> r;
  for (const auto & b : BUILTIN) r.push_back({ b.family, b.model, b.firmware, b.warning, b.presets });
  return r;
}

// ---------------------------------------------------------------------------
// Reading the file: a very small part of C. Comments, strings, braces and commas

bool db_parse(const std::string & t, std::vector<DbEntry> & r)
{
  r.clear();
  size_t p = 0;
  auto skip = [&] {
    for (;;) {
      while (p < t.size() && strchr(" \t\r\n", t[p])) p++;
      if (t.compare(p, 2, "//") == 0) { p = t.find('\n', p); if (p == std::string::npos) p = t.size(); }
      else if (t.compare(p, 2, "/*") == 0) { p = t.find("*/", p + 2); if (p == std::string::npos) { p = t.size(); return false; } p += 2; }
      else return true;
    }
  };
  auto symbol = [&](char c) { if (!skip() || p >= t.size() || t[p] != c) return false; p++; return true; };
  auto text = [&](std::string & s) {
    s.clear();
    if (!symbol('"')) return false;
    for (;;) {
      for (;; p++) {
        if (p >= t.size() || t[p] == '\n') return false;
        if (t[p] == '"') break;
        char c = t[p];
        if (c == '\\') {
          if (++p >= t.size()) return false;
          c = t[p] == 'n' ? '\n' : t[p];
          if (c != '\n' && c != '\\' && c != '"') return false;
        }
        s += c;
      }
      p++;
      if (!skip()) return false;
      if (p >= t.size() || t[p] != '"') return true;       // "one" "two" is one string
      p++;
    }
  };
  for (;;) {
    if (!skip()) return false;
    if (p >= t.size()) return !r.empty();
    DbEntry e;
    if (!symbol('{') || !text(e.family) || !symbol(',') || !text(e.model) || !symbol(',') || !text(e.firmware) || !symbol(',') ||
        !text(e.warning) || !symbol(',') || !text(e.presets) || !symbol('}')) return false;
    r.push_back(e);
    if (!skip()) return false;
    if (p < t.size() && !symbol(',')) return false;
  }
}

// ---------------------------------------------------------------------------
// Presets

static std::vector<std::pair<char, std::string>> options(const std::string & presets)
{
  std::vector<std::pair<char, std::string>> r;
  size_t p = 0;
  for (;;) {
    p = presets.find_first_not_of(" \t\n", p);
    if (p == std::string::npos) return r;
    if (presets[p] != '-' || p + 3 >= presets.size() || presets[p + 2] != ' ') return r;
    const size_t a = presets.find_first_not_of(' ', p + 2), e = a == std::string::npos ? a : presets.find(' ', a);
    if (a == std::string::npos) return r;
    r.push_back({ presets[p + 1], presets.substr(a, e == std::string::npos ? e : e - a) });
    if (e == std::string::npos) return r;
    p = e;
  }
}

// "9,min2hour,Power_On_Minutes", "5,raw16(raw16),Name,HDD", "177,raw48:543210"; id 0: "N,..." = all of them
bool db_parse_attr(const std::string & def, int & id, AttrDef & a, char & only)
{
  // Short forms from the time before drivedb.h
  static const std::map<std::string, std::string> OLD = {
    { "9,halfminutes", "9,halfmin2hour,Power_On_Half_Minutes" }, { "9,minutes", "9,min2hour,Power_On_Minutes" }, { "9,seconds", "9,sec2hour,Power_On_Seconds" },
    { "9,temp", "9,tempminmax,Temperature_Celsius" }, { "192,emergencyretractcyclect", "192,raw48,Emerg_Retract_Cycle_Ct" }, { "193,loadunload", "193,raw24/raw24" },
    { "194,10xCelsius", "194,temp10x,Temperature_Celsius_x10" }, { "194,unknown", "194,raw48,Unknown_Attribute" }, { "197,increasing", "197,raw48+,Total_Pending_Sectors" },
    { "198,offlinescanuncsectorct", "198,raw48,Offline_Scan_UNC_SectCt" }, { "198,increasing", "198,raw48+,Total_Offl_Uncorrectabl" },
    { "200,writeerrorcount", "200,raw48,Write_Error_Count" }, { "201,detectedtacount", "201,raw48,Detected_TA_Count" }, { "220,temp", "220,tempminmax,Temperature_Celsius" } };
  const auto old = OLD.find(def);
  const std::string & s = old == OLD.end() ? def : old->second;
  std::vector<std::string> f;
  for (size_t p = 0;;) {
    const size_t q = s.find(',', p);
    f.push_back(s.substr(p, q == std::string::npos ? q : q - p));
    if (q == std::string::npos) break;
    p = q + 1;
  }
  if (f.size() < 2 || f.size() > 4) return false;
  if (f[0] == "N") id = 0;
  else if (f[0].empty() || f[0].size() > 3 || f[0].find_first_not_of("0123456789") != std::string::npos || (id = atoi(f[0].c_str())) < 1 || id > 255) return false;
  a = AttrDef();
  a.format = f[1];
  if (!a.format.empty() && a.format.back() == '+') a.format.pop_back();
  const size_t c = a.format.find(':');
  if (c != std::string::npos) {
    a.order = a.format.substr(c + 1);
    a.format.resize(c);
    if (a.order.empty() || a.order.size() > 8 || a.order.find_first_not_of("012345rvwz") != std::string::npos) return false;
    a.no_value = a.order.find('v') != std::string::npos;
    a.no_worst = a.no_value || a.order.find('w') != std::string::npos;
  } else if (a.format == "raw64" || a.format == "hex64") a.no_value = a.no_worst = true;
  static const char * const FORMATS[] = { "raw8", "raw16", "raw48", "hex48", "raw56", "hex56", "raw64", "hex64", "raw16(raw16)", "raw16(avg16)", "raw24(raw8)",
                                          "raw24/raw24", "raw24/raw32", "sec2hour", "min2hour", "halfmin2hour", "msec24hour32", "tempminmax", "temp10x" };
  bool ok = false;
  for (const char * x : FORMATS) ok |= a.format == x;
  if (!ok) return false;
  if (f.size() > 2) a.name = f[2];
  only = 0;
  if (f.size() > 3) { if (f[3] != "HDD" && f[3] != "SSD") return false; only = f[3][0]; }
  return true;
}

// ---------------------------------------------------------------------------
// Looking things up

struct Version { std::string branch, date; long rev = -1; std::string text() const { return branch.empty() ? "" : branch + "/" + std::to_string(rev) + " " + date; } };

// "VERSION: 8.0/6366 2026-11-29 13:16:31 +0000 24ff7d63e1bc"
static Version version_of(const std::vector<DbEntry> & db)
{
  Version v;
  for (const auto & e : db) {
    if (e.family.rfind("VERSION: ", 0)) continue;
    char b[8] = "", d[11] = "";
    long n = -1;
    if (sscanf(e.family.c_str(), "VERSION: %7[0-9.]/%9ld %10[0-9-]", b, &n, d) == 3 && n >= 0) { v.branch = b; v.rev = n; v.date = d; }
    break;
  }
  return v;
}

struct Db {
  std::vector<DbEntry> e;
  Version v;
  std::map<std::string, std::shared_ptr<const DriveInfo>> seen;      // regular expressions are not the fastest thing in C++
};
static std::mutex g_mx;
static std::shared_ptr<Db> g_db;

// The whole text has to fit. A pattern that this library does not understand fits nothing
static bool fits(const std::string & pattern, const std::string & s)
{
  try { return std::regex_match(s, std::regex(pattern, std::regex::extended)); }
  catch (const std::exception &) { return false; }
}

static std::string joined(const std::string & db, const std::string & asc) { return trim(asc) + "\n" + db; }

// Signature and database in one file, so that they can be exchanged in one step. nullptr: not to be trusted, or not newer
static std::shared_ptr<Db> read_signed(const std::string & file, const Version & newer_than)
{
  static const std::string END = "-----END PGP SIGNATURE-----\n";
  const size_t p = file.find(END);
  if (p == std::string::npos || p > 10000) return nullptr;
  const std::string db = file.substr(p + END.size());
  if (!drivedb_signature_ok(db, file.substr(0, p + END.size()))) return nullptr;
  auto x = std::make_shared<Db>();
  if (!db_parse(db, x->e)) return nullptr;
  x->v = version_of(x->e);
  if (x->v.branch != DB_BRANCH || x->v.rev <= newer_than.rev) return nullptr;
  return x;
}

static Db & db()
{
  if (!g_db) {
    g_db = std::make_shared<Db>();
    g_db->e = db_builtin();
    g_db->v = version_of(g_db->e);
    const Version own = g_db->v;
    std::string f;
    if (os_read_data(DB_FILE, DB_MAX + 10000, f)) if (auto x = read_signed(f, own)) g_db = x;
  }
  return *g_db;
}

bool db_use(const std::string & signed_file)
{
  std::lock_guard<std::mutex> g(g_mx);
  auto x = read_signed(signed_file, db().v);
  if (x) g_db = x;
  return x != nullptr;
}

void db_pretend_older()
{
  std::lock_guard<std::mutex> g(g_mx);
  g_db = std::make_shared<Db>();
  g_db->e = db_builtin();
  g_db->v = version_of(g_db->e);
  g_db->v.rev = 0;
}

std::string db_version() { std::lock_guard<std::mutex> g(g_mx); return db().v.text(); }

std::shared_ptr<const DriveInfo> db_drive(const std::string & model, const std::string & firmware, unsigned rpm)
{
  std::lock_guard<std::mutex> g(g_mx);
  Db & x = db();
  const std::string key = model + "\n" + firmware + "\n" + (rpm > 1 ? "H" : rpm ? "S" : "?");
  auto & hit = x.seen[key];
  if (hit) return hit;
  auto r = std::make_shared<DriveInfo>();
  auto apply = [&](const std::string & presets) {
    bool own[256] = {};
    for (const auto & o : options(presets)) {
      int id;
      AttrDef a;
      char only;
      if (o.first != 'v' || !db_parse_attr(o.second, id, a, only)) continue;
      if ((only == 'H' && rpm == 1) || (only == 'S' && rpm > 1)) a.name = "Unknown_Attribute";
      if (id) { if (a.name.empty()) a.name = r->attr[id].name; r->attr[id] = a; own[id] = true; }
      else for (int i = 1; i < 256; i++) if (!own[i]) { AttrDef b = a; if (b.name.empty()) b.name = r->attr[i].name; r->attr[i] = b; }
    }
  };
  for (const auto & e : x.e) if (e.family == "DEFAULT") { apply(e.presets); break; }
  for (const auto & e : x.e) {
    if (e.family == "DEFAULT" || !e.family.rfind("VERSION:", 0) || !e.family.rfind("USB:", 0) || (!e.family.empty() && e.family[0] == '$')) continue;
    if (!fits(e.model, model) || (!e.firmware.empty() && !fits(e.firmware, firmware))) continue;
    r->known = true;
    r->family = e.family;
    r->warning = e.warning;
    apply(e.presets);
    break;
  }
  return hit = r;
}

UsbInfo db_usb(int vendor, int product, int bcd)
{
  std::lock_guard<std::mutex> g(g_mx);
  const std::string id = fmt("0x%04x:0x%04x", vendor, product), rev = bcd < 0 ? std::string() : fmt("0x%04x", bcd);
  UsbInfo r;
  bool found = false;
  for (const auto & e : db().e) {
    if (e.family.rfind("USB:", 0) || !fits(e.model, id)) continue;
    std::string type;
    for (const auto & o : options(e.presets)) if (o.first == 'd') type = o.second;
    // Two different chips can have the same number. Then the version of the device decides
    // (A pattern like ".*" does not decide anything, it fits everything)
    if (!e.firmware.empty() && !rev.empty() && fits(e.firmware, rev) && !fits(e.firmware, "no version")) return { type, true };
    // A version that nobody has seen yet is not sure, even if there is only one entry: with the wrong handshake
    // some adapters reset the drive or leave the bus
    if (!found) { found = true; r = { type, e.firmware.empty() }; }
    else if (r.type != type) { r.sure = false; break; }
    else r.sure |= e.firmware.empty();
    if (e.firmware.empty()) break;
  }
  return r;
}

// ---------------------------------------------------------------------------
// Update

DbUpdate db_install(const std::string & text, const std::string & asc)
{
  DbUpdate u;
  std::lock_guard<std::mutex> g(g_mx);
  u.before = u.version = db().v.text();
  if (!drivedb_signature_ok(text, asc)) { u.result = "signature"; return u; }
  std::vector<DbEntry> e;
  Version v;
  if (db_parse(text, e)) v = version_of(e);
  if (v.branch != DB_BRANCH) { u.result = "rejected"; return u; }
  // An old database has a good signature, too. So nobody can send us back in time
  if (v.rev <= db().v.rev) { u.result = "current"; return u; }
  // What is written has to be what will be accepted at the next start, or a good file would be lost for a bad one
  const std::string file = joined(text, asc);
  auto x = read_signed(file, db().v);
  if (!x) { u.result = "signature"; return u; }
  if (!os_write_data(DB_FILE, file, u.detail)) { u.result = "write"; return u; }
  g_db = x;
  u.version = v.text();
  u.result = "updated";
  return u;
}

DbUpdate db_update()
{
  DbUpdate u;
  u.before = u.version = db_version();
  std::string text, asc;
  for (int i = 0; i < 2; i++) {
    const std::string why = os_download("raw.githubusercontent.com", DB_PATH + std::string(i ? ".asc" : ""), i ? 10000 : DB_MAX, i ? asc : text, u.detail);
    if (!why.empty()) { u.result = why; return u; }
  }
  return db_install(text, asc);
}

} // namespace nbl
