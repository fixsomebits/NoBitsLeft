// SPDX-License-Identifier: GPL-3.0-or-later
// NoBitsLeft - JSON interface: how a GUI (or a script) talks to us without reading prose
// Copyright (c) 2026 Markus Debus
//
// One JSON object per line, in both directions. Everything a program has to understand is a
// fixed code or a number; "text" fields are for humans and change whenever somebody finds a
// nicer sentence. See docs/json-protocol.md.
#pragma once
#include "erase.h"
#include "os.h"

namespace nbl {

const int API_PROTOCOL = 1;

// "serve": reads requests from stdin until it is closed and all work is done
int api_serve(bool demo);
// "<command> --json": a single request, then exit with the usual exit code
int api_once(const std::string & cmd, const std::vector<Drive> & drives, const EraseOptions & o,
             const std::vector<std::string> & confirms, bool no_report, bool smart);
// From now on human text on the console becomes "log" events
void api_redirect();
// Prints an error event ("code" is fixed, "text" is not)
void api_error(const char * code, const std::string & text);

// Health of all these drives, asked at the same time. Whoever is busy is not asked: then it is what was known before
std::vector<Health> list_health(const std::vector<Drive> & ds, bool demo = false);
std::string database_text(const DbUpdate & u);   // for people

// main.cpp
int run_unfreeze(unsigned seconds, SleepResult & sr, int & still_frozen);

// demo.cpp: a cabinet full of drives that do not exist
std::vector<Drive> demo_drives();
void demo_erase(const Drive & d, const EraseOptions & o, EraseResult & r);
void demo_unfreeze();
CheckResult demo_check(const Drive & d, bool smart, Level level);
Health demo_health(const Drive & d);
SurfaceResult demo_scan(const Drive & d, CheckResult & content);

} // namespace nbl
