// SPDX-License-Identifier: GPL-3.0-or-later
// NoBitsLeft - common helpers: the junk drawer every C++ project ends up with
// Copyright (c) 2026 Markus Debus
#pragma once
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
#include <strings.h>

#define NBL_VERSION "1.9.0"
#define NBL_URL "https://github.com/fixsomebits/NoBitsLeft"

namespace nbl {

const unsigned DEFAULT_SLEEP = 15;                 // unfreeze: seconds. The GUI has the same number

// Compile-time answer to "which universe are we in?" - for texts and rules that differ
#ifdef _WIN32
constexpr bool ON_WINDOWS = true;
#else
constexpr bool ON_WINDOWS = false;
#endif

// Output language. English is the default; a system that speaks one of our other languages gets
// that one, and --lang beats both. For a third language, turn g_de into an enum, give L() one
// more parameter, and let the compiler show you every text that still needs a translation
bool set_language(const std::string & code);   // "en", "de"; false: we do not speak that (yet)
extern std::atomic<bool> g_de;
inline const char * L(const char * en, const char * de) { return g_de ? de : en; }

// A text for humans with a code for machines. It is a std::string wearing a name badge, so
// everything that only wants to print it does not even notice. The GUI looks at code and args
// and translates by itself; it never has to guess what a sentence means
struct Msg : std::string {
  std::string code;
  std::vector<std::string> args;
  Msg() {}
  Msg(const char * c, const std::string & text, std::vector<std::string> a = {}) : std::string(text), code(c), args(std::move(a)) {}
};

// printf with a memory: every line also goes into the erase report
void out(const char * fmt, ...) __attribute__((format(gnu_printf, 1, 2)));
const std::vector<std::string> & out_lines();
void out_mark();                       // start of the lines that belong to the next report section
std::vector<std::string> out_since_mark();
// Parallel erase: each thread talks into its own bucket (for its own report), and every line
// gets a prefix. print_locked() keeps the threads from finishing each other's sentences
void out_thread_begin(const std::string & prefix, const std::vector<std::string> & earlier = {});
void out_thread_end();
void print_locked(const std::string & text);
// JSON mode: finished lines go to sink(tag, line) instead of the console; tag is the thread's prefix
void out_redirect(void (*sink)(const std::string & tag, const std::string & line));
void print_raw(const std::string & text);        // the only thing that still reaches stdout then

std::string fmt(const char * f, ...) __attribute__((format(gnu_printf, 1, 2)));
std::string trim(std::string s);
std::string norm(const std::string & s);          // upper case, only letters and digits
std::string err_str(uint32_t e);                  // error code of the operating system as text
std::string size_str(uint64_t bytes);             // "256 GB"
std::string now_str();                            // "2026-12-24 20:39:00"
std::string time_str(const char * format);        // local time, strftime format
std::string hex64(uint64_t v);
double now_s();                                   // monotonic seconds
void sleep_ms(unsigned ms);
std::string duration_str(double seconds);         // "1:02:03"

inline uint16_t le16(const uint8_t * p) { return (uint16_t)(p[0] | (p[1] << 8)); }
inline uint32_t le32(const uint8_t * p) { return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24); }
inline void put32(uint8_t * p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }

} // namespace nbl
