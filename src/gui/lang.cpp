// SPDX-License-Identifier: GPL-3.0-or-later
// NoBitsLeft GUI - texts
// Copyright (c) 2026 Markus Debus
//
// One file per language in lang/: "key=text", one per line, "\n" for a line break. They are
// raw string literals, so the compiler swallows them whole and the program stays one file.
// Another language: copy en.inc, translate, add it below. tests/unit/lang_test.py tells you
// what you forgot.
#include "lang.h"
#include <map>
#include <wx/intl.h>
#include <wx/uilocale.h>

namespace gui {

static const char * const T_EN =
#include "lang/en.inc"
;
static const char * const T_DE =
#include "lang/de.inc"
;
static const char * const T_FR =
#include "lang/fr.inc"
;
static const char * const T_ES =
#include "lang/es.inc"
;
static const char * const T_IT =
#include "lang/it.inc"
;
static const char * const T_PT =
#include "lang/pt.inc"
;
static const char * const T_NL =
#include "lang/nl.inc"
;
static const char * const T_PL =
#include "lang/pl.inc"
;
static const char * const T_CS =
#include "lang/cs.inc"
;
static const char * const T_SV =
#include "lang/sv.inc"
;

const std::vector<Language> & languages()
{
  static const std::vector<Language> l = {
    { "en", "English", T_EN }, { "de", "Deutsch", T_DE }, { "fr", "Français", T_FR }, { "es", "Español", T_ES }, { "it", "Italiano", T_IT },
    { "pt", "Português", T_PT }, { "nl", "Nederlands", T_NL }, { "pl", "Polski", T_PL }, { "cs", "Čeština", T_CS }, { "sv", "Svenska", T_SV },
  };
  return l;
}

using Table = std::map<std::string, std::string>;
static Table g_en, g_cur;
static std::string g_code = "en";

static Table parse(const char * t)
{
  Table r;
  std::string s = t;
  for (size_t p = 0; p < s.size();) {
    size_t e = s.find('\n', p);
    if (e == std::string::npos) e = s.size();
    std::string line = s.substr(p, e - p);
    p = e + 1;
    size_t q = line.find('=');
    if (q == std::string::npos) continue;
    std::string v = line.substr(q + 1);
    for (size_t n; (n = v.find("\\n")) != std::string::npos;) v.replace(n, 2, "\n");
    r[line.substr(0, q)] = v;
  }
  return r;
}

static std::string system_language()
{
  for (const wxString & x : wxUILocale::GetPreferredUILanguages()) {
    std::string c = std::string(x.Left(2).Lower().utf8_str());
    for (const auto & l : languages()) if (c == l.code) return c;
    // The first preference is not one of ours: try the next one before falling back to English
  }
  return "en";
}

std::string select_language(const std::string & code)
{
  if (g_en.empty()) g_en = parse(T_EN);
  std::string c = code.empty() ? system_language() : code;
  g_code = "en";
  g_cur = g_en;
  for (const auto & l : languages()) if (c == l.code) { g_cur = parse(l.texts); g_code = c; }
  return g_code;
}
const std::string & current_language() { return g_code; }

bool has_text(const std::string & key) { return g_en.count(key) != 0; }

wxString tr_args(const std::string & key, const std::vector<wxString> & args)
{
  auto i = g_cur.find(key);
  if (i == g_cur.end()) {
    i = g_en.find(key);
    if (i == g_en.end()) return wxString::FromUTF8(key.c_str());
  }
  wxString s = wxString::FromUTF8(i->second.c_str()), r;
  // One pass over the text, so that a serial number called "{1}" cannot start a recursion
  for (size_t p = 0; p < s.size(); p++) {
    if (s[p] == '{' && p + 2 < s.size() && s[p + 2] == '}' && s[p + 1] >= '1' && s[p + 1] <= '9') {
      size_t n = (size_t)((wchar_t)s[p + 1] - L'1');
      if (n < args.size()) r += args[n];
      p += 2;
    } else r += s[p];
  }
  return r;
}

wxString tr(const char * key, std::initializer_list<wxString> args) { return tr_args(key, std::vector<wxString>(args)); }

} // namespace gui
