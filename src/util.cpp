// SPDX-License-Identifier: GPL-3.0-or-later
// NoBitsLeft - common helpers
// Copyright (c) 2026 Markus Debus
#include "common.h"
#include <algorithm>
#include <chrono>
#include <cstdarg>
#include <ctime>
#include <mutex>
#include <thread>

namespace nbl {

std::atomic<bool> g_de{ false };

bool set_language(const std::string & code)
{
  if (code != "en" && code != "de") return false;
  g_de = code == "de";
  return true;
}

// Where out() goes: straight to the console, or (parallel erase) into one bucket per drive,
// whose lines are printed with a prefix such as "[Disk 2] ". Think IRC, but for SSDs.
struct OutSink {
  std::vector<std::string> lines;
  size_t mark = 0;
  std::string partial;
  std::string prefix;
};
static OutSink g_console;
static thread_local OutSink * t_sink = nullptr;
static std::mutex g_print;
static void (*g_redirect)(const std::string &, const std::string &) = nullptr;
void out_redirect(void (*sink)(const std::string &, const std::string &)) { g_redirect = sink; }

void out_thread_begin(const std::string & prefix, const std::vector<std::string> & earlier)
{
  t_sink = new OutSink;
  t_sink->prefix = prefix;
  t_sink->lines = earlier;            // lines shown before the thread started (drive info, confirmation)
}

void out_thread_end()
{
  if (t_sink && !t_sink->partial.empty()) out("\n");   // flush an unfinished line
  delete t_sink;
  t_sink = nullptr;
}

void out(const char * f, ...)
{
  char buf[4096];
  va_list ap;
  va_start(ap, f);
  vsnprintf(buf, sizeof(buf), f, ap);
  va_end(ap);
  OutSink & k = t_sink ? *t_sink : g_console;
  if (!t_sink && !g_redirect) { std::lock_guard<std::mutex> g(g_print); fputs(buf, stdout); fflush(stdout); }
  k.partial += buf;
  size_t p;
  while ((p = k.partial.find('\n')) != std::string::npos) {
    std::string line = k.partial.substr(0, p);
    k.lines.push_back(line);
    k.partial.erase(0, p + 1);
    if (g_redirect) g_redirect(k.prefix, line);
    else if (t_sink) {
      std::lock_guard<std::mutex> g(g_print);
      printf("%s%s\n", k.prefix.c_str(), line.c_str());
      fflush(stdout);
    }
  }
}

void print_locked(const std::string & text)
{
  if (!g_redirect) print_raw(text);
}

void print_raw(const std::string & text)
{
  std::lock_guard<std::mutex> g(g_print);
  fputs(text.c_str(), stdout);
  fflush(stdout);
}

const std::vector<std::string> & out_lines() { return t_sink ? t_sink->lines : g_console.lines; }
void out_mark() { OutSink & k = t_sink ? *t_sink : g_console; k.mark = k.lines.size(); }
std::vector<std::string> out_since_mark()
{
  OutSink & k = t_sink ? *t_sink : g_console;
  return std::vector<std::string>(k.lines.begin() + std::min(k.mark, k.lines.size()), k.lines.end());
}

std::string fmt(const char * f, ...)
{
  char buf[4096];
  va_list ap;
  va_start(ap, f);
  vsnprintf(buf, sizeof(buf), f, ap);
  va_end(ap);
  return buf;
}

std::string trim(std::string s)
{
  while (!s.empty() && (unsigned char)s.back() <= ' ') s.pop_back();
  size_t i = 0;
  while (i < s.size() && (unsigned char)s[i] <= ' ') i++;
  return s.substr(i);
}

std::string norm(const std::string & s)
{
  std::string r;
  for (char c : s)
    if (isalnum((unsigned char)c)) r += (char)toupper((unsigned char)c);
  return r;
}

std::string hex64(uint64_t v) { return fmt("%016llx", (unsigned long long)v); }

std::string size_str(uint64_t b)
{
  if (b >= 1000000000000ull) return fmt("%.2f TB", b / 1e12);
  if (b >= 1000000000ull) return fmt("%.0f GB", b / 1e9);
  if (b >= 1000000ull) return fmt("%.0f MB", b / 1e6);
  return fmt("%llu bytes", (unsigned long long)b);
}

static std::tm local_time()
{
  std::time_t t = std::time(nullptr);
  std::tm r{};
#ifdef _WIN32
  localtime_s(&r, &t);
#else
  localtime_r(&t, &r);
#endif
  return r;
}

std::string time_str(const char * format)
{
  std::tm t = local_time();
  char b[64];
  return std::string(b, std::strftime(b, sizeof(b), format, &t));
}

std::string now_str() { return time_str("%Y-%m-%d %H:%M:%S"); }

double now_s()
{
  using namespace std::chrono;
  return duration<double>(steady_clock::now().time_since_epoch()).count();
}

void sleep_ms(unsigned ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }

std::string duration_str(double s)
{
  if (!(s >= 0)) s = 0;                                  // catches NaN too: NaN compares false with everything, even itself
  if (s > 359999) return "> 99:59:59";                  // a stalled drive must not overflow unsigned; 100 hours is "go home" anyway
  unsigned t = (unsigned)(s + 0.5);
  if (t >= 3600) return fmt("%u:%02u:%02u", t / 3600, t / 60 % 60, t % 60);
  return fmt("%u:%02u", t / 60, t % 60);
}

} // namespace nbl
