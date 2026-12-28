// SPDX-License-Identifier: GPL-3.0-or-later
// NoBitsLeft GUI - texts in ten languages
// Copyright (c) 2026 Markus Debus
#pragma once
#include <initializer_list>
#include <string>
#include <vector>
#include <wx/string.h>

namespace gui {

struct Language { const char * code; const char * name; const char * texts; };   // texts: "key=text" lines
const std::vector<Language> & languages();
// "" = automatic. Returns the code that is really used
std::string select_language(const std::string & code);
const std::string & current_language();

// Text for a key; {1}, {2} ... are replaced by args. Missing in this language: English.
// Missing in English as well: the key itself, which is ugly on purpose
wxString tr(const char * key, std::initializer_list<wxString> args = {});
wxString tr_args(const std::string & key, const std::vector<wxString> & args);
bool has_text(const std::string & key);

} // namespace gui
