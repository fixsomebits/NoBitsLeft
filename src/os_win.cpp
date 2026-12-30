// SPDX-License-Identifier: GPL-3.0-or-later
// NoBitsLeft - Windows: drives, volumes, commands, console. IOCTLs all the way down
// Copyright (c) 2026 Markus Debus
#ifndef UNICODE
#define UNICODE
#endif
#define NOMINMAX
#include <windows.h>
#include <wtsapi32.h>
#include <winioctl.h>
#include <ntddscsi.h>
#include <powrprof.h>
#include <powersetting.h>
#include "os.h"
#include <algorithm>
#include <io.h>
#include <map>
#include <mutex>
#include <set>

#ifndef IOCTL_STORAGE_REINITIALIZE_MEDIA
#define IOCTL_STORAGE_REINITIALIZE_MEDIA CTL_CODE(IOCTL_STORAGE_BASE, 0x0590, METHOD_BUFFERED, FILE_WRITE_ACCESS)
#endif
#ifndef IOCTL_DISK_SET_DISK_ATTRIBUTES
#define IOCTL_DISK_SET_DISK_ATTRIBUTES CTL_CODE(IOCTL_DISK_BASE, 0x003d, METHOD_BUFFERED, FILE_READ_ACCESS | FILE_WRITE_ACCESS)
#endif
#ifndef IOCTL_DISK_GET_DISK_ATTRIBUTES
#define IOCTL_DISK_GET_DISK_ATTRIBUTES CTL_CODE(IOCTL_DISK_BASE, 0x003c, METHOD_BUFFERED, FILE_ANY_ACCESS)
#endif

namespace nbl {

static_assert(BUS_USB == (int)BusTypeUsb && BUS_NVME == (int)BusTypeNvme && BUS_SATA == (int)BusTypeSata && BUS_ATA == (int)BusTypeAta &&
              BUS_SCSI == (int)BusTypeScsi && BUS_SAS == (int)BusTypeSas && BUS_RAID == (int)BusTypeRAID, "bus numbers of hw.h");

// Structures of the Windows SDK that MinGW does not have
struct NBL_REINITIALIZE_MEDIA {
  DWORD Version;
  DWORD Size;
  DWORD TimeoutInSeconds;
  DWORD SanitizeOption;   // bits 3:0 SanitizeMethod (0 default, 1 block erase, 2 crypto erase)
};
struct NBL_GET_DISK_ATTRIBUTES { DWORD Version; DWORD Reserved1; DWORDLONG Attributes; };
struct NBL_SET_DISK_ATTRIBUTES {
  DWORD Version; BOOLEAN Persist; BYTE Reserved1[3]; DWORDLONG Attributes; DWORDLONG AttributesMask; DWORD Reserved2[4];
};
static const DWORDLONG DISK_ATTR_OFFLINE = 1, DISK_ATTR_READONLY = 2;


// ---------------------------------------------------------------------------
// Program, console, texts

static std::string narrow(const std::wstring & w)
{
  if (w.empty()) return std::string();
  int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
  std::string s(n, 0);
  WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), &s[0], n, nullptr, nullptr);
  return s;
}

static std::wstring widen(const std::string & s)
{
  if (s.empty()) return std::wstring();
  int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
  std::wstring w(n, 0);
  MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), &w[0], n);
  return w;
}

std::string err_str(uint32_t e)
{
  wchar_t buf[512] = L"";
  // Text in the output language; if Windows has no text in that language, its own language
  if (!FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, e,
                      MAKELANGID(g_de ? LANG_GERMAN : LANG_ENGLISH, SUBLANG_DEFAULT), buf, 512, nullptr))
    FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, e, 0, buf, 512, nullptr);
  std::string s = trim(narrow(buf));
  if (s.empty()) return fmt(L("Error %lu", "Fehler %lu"), (unsigned long)e);
  return fmt(L("Error %lu (%s)", "Fehler %lu (%s)"), (unsigned long)e, s.c_str());
}

bool os_is_admin()
{
  BOOL member = FALSE;
  SID_IDENTIFIER_AUTHORITY nt = SECURITY_NT_AUTHORITY;
  PSID admins = nullptr;
  if (AllocateAndInitializeSid(&nt, 2, SECURITY_BUILTIN_DOMAIN_RID, DOMAIN_ALIAS_RID_ADMINS, 0, 0, 0, 0, 0, 0, &admins)) {
    CheckTokenMembership(nullptr, admins, &member);
    FreeSid(admins);
  }
  return member;
}

bool os_stdout_console()
{
  static const bool c = GetFileType(GetStdHandle(STD_OUTPUT_HANDLE)) == FILE_TYPE_CHAR;   // thread-safe init
  return c;
}
bool os_stdin_console() { return _isatty(_fileno(stdin)); }
// The display language of the user, not the region: "English Windows, German keyboard" is a valid lifestyle
std::string os_ui_language()
{
  wchar_t b[16] = L"";
  return GetLocaleInfoW(MAKELCID(GetUserDefaultUILanguage(), SORT_DEFAULT), LOCALE_SISO639LANGNAME, b, 16) ? narrow(b) : "";
}

// A power option gets another value for a while and its old one back afterwards. PowerWrite...ValueIndex wants
// a GUID for every step of the way. The old values are noted down first, in case the computer does not wake up
static const wchar_t NAP_KEY[] = L"Software\\fixsomebits\\NoBitsLeft-Power";
struct PowerNote { GUID scheme, group, option; DWORD ac, dc; };
static void power_write(const PowerNote & n, DWORD ac, DWORD dc)
{
  PowerWriteACValueIndex(nullptr, &n.scheme, &n.group, &n.option, ac);
  PowerWriteDCValueIndex(nullptr, &n.scheme, &n.group, &n.option, dc);
  GUID * now = nullptr;                  // takes effect when the current scheme is chosen once more
  if (!PowerGetActiveScheme(nullptr, &now)) { PowerSetActiveScheme(nullptr, now); LocalFree(now); }
}
class PowerOption {
  PowerNote n_{};
  const wchar_t * name_;
  bool ok_ = false, changed_ = false;
public:
  PowerOption(const GUID & group, const GUID & option, const wchar_t * name) : name_(name)
  {
    GUID * scheme = nullptr;
    if (PowerGetActiveScheme(nullptr, &scheme)) return;
    n_ = { *scheme, group, option, 0, 0 };
    LocalFree(scheme);
    ok_ = !PowerReadACValueIndex(nullptr, &n_.scheme, &group, &option, &n_.ac) && !PowerReadDCValueIndex(nullptr, &n_.scheme, &group, &option, &n_.dc);
  }
  ~PowerOption() { back(); }
  PowerOption(const PowerOption &) = delete;
  bool ok() const { return ok_; }
  bool is(DWORD v) const { return n_.ac == v && n_.dc == v; }
  bool changed() const { return changed_; }
  void set(DWORD v)
  {
    if (!ok_ || is(v) || RegSetKeyValueW(HKEY_LOCAL_MACHINE, NAP_KEY, name_, REG_BINARY, &n_, sizeof(n_))) return;
    changed_ = true;
    power_write(n_, v, v);
  }
  void back()
  {
    if (!changed_) return;
    changed_ = false;
    power_write(n_, n_.ac, n_.dc);
    RegDeleteKeyValueW(HKEY_LOCAL_MACHINE, NAP_KEY, name_);
  }
};
void os_power_repair()
{
  for (const wchar_t * name : { L"WakeTimers", L"SignIn" }) {
    PowerNote n;
    DWORD size = sizeof(n);
    if (RegGetValueW(HKEY_LOCAL_MACHINE, NAP_KEY, name, RRF_RT_REG_BINARY, nullptr, &n, &size) || size != sizeof(n)) continue;
    power_write(n, n.ac, n.dc);
    RegDeleteKeyValueW(HKEY_LOCAL_MACHINE, NAP_KEY, name);
  }
  RegDeleteKeyW(HKEY_LOCAL_MACHINE, NAP_KEY);
}
static const GUID PW_SLEEP = { 0x238c9fa8, 0x0aad, 0x41ed, { 0x83, 0xf4, 0x97, 0xbe, 0x24, 0x2c, 0x8f, 0x20 } };
static const GUID PW_WAKE_TIMERS = { 0xbd3b718a, 0x0680, 0x4d9d, { 0x8a, 0xb2, 0xe1, 0xd2, 0xb4, 0xac, 0x80, 0x6d } };
static const GUID PW_NO_GROUP = { 0xfea3413e, 0x7e05, 0x4911, { 0x9a, 0x71, 0x70, 0x03, 0x31, 0xf1, 0xc2, 0x94 } };
static const GUID PW_SIGN_IN = { 0x0e796bdb, 0x100d, 0x47d6, { 0xa2, 0xd5, 0xf7, 0xd2, 0xda, 0xa5, 0x1f, 0x51 } };

// Does the user of this session have no password? Then the sign-in screen after waking up protects nothing.
// Windows tells it in a funny way: with an empty password it answers "right, but not like this". Only for
// accounts of this computer: if there is a password, this counts as one failed attempt, and in a domain
// others would wonder about it
static bool user_without_password()
{
  LPWSTR name = nullptr, domain = nullptr;
  DWORD n = 0;
  bool r = false;
  wchar_t pc[MAX_COMPUTERNAME_LENGTH + 1] = L"";
  DWORD len = MAX_COMPUTERNAME_LENGTH + 1;
  if (GetComputerNameW(pc, &len) && WTSQuerySessionInformationW(WTS_CURRENT_SERVER_HANDLE, WTS_CURRENT_SESSION, WTSUserName, &name, &n) &&
      WTSQuerySessionInformationW(WTS_CURRENT_SERVER_HANDLE, WTS_CURRENT_SESSION, WTSDomainName, &domain, &n) && *name && !_wcsicmp(domain, pc)) {
    HANDLE t = nullptr;
    if (LogonUserW(name, L".", L"", LOGON32_LOGON_INTERACTIVE, LOGON32_PROVIDER_DEFAULT, &t)) { r = true; CloseHandle(t); }
    else r = GetLastError() == ERROR_ACCOUNT_RESTRICTION;
  }
  if (name) WTSFreeMemory(name);
  if (domain) WTSFreeMemory(domain);
  return r;
}

// "Require sign-in after waking up": off for the nap, but only if there is no password anyway
struct NoSignIn {
  PowerOption o{ PW_NO_GROUP, PW_SIGN_IN, L"SignIn" };
  NoSignIn()
  {
    if (is_winpe()) return;
    const char * why = !o.ok() ? L("the setting cannot be read", "die Einstellung ist nicht lesbar") : o.is(0) ? L("is off anyway", "ist ohnehin aus")
                     : !user_without_password() ? L("the user has a password", "der Benutzer hat ein Passwort") : nullptr;
    if (why) { out("%s %s\n", L("Sign-in after waking up stays as it is:", "Anmeldung nach dem Aufwachen bleibt, wie sie ist:"), why); return; }
    out("%s\n", L("The user has no password: no sign-in after waking up this time.", "Der Benutzer hat kein Passwort: diesmal keine Anmeldung nach dem Aufwachen."));
    o.set(0);
    sleep_ms(1000);                      // let it sink in
  }
  ~NoSignIn() { if (o.changed()) sleep_ms(5000); }      // Windows may still be about to decide what to show
};

bool os_sleep_wake(unsigned seconds, SleepResult & r)
{
  SYSTEM_POWER_CAPABILITIES pc{};
  if (!GetPwrCapabilities(&pc) || !pc.SystemS3) {
    r.err = L("the computer has no classic sleep mode (S3); modern standby does not cut the power of the drives",
              "der Rechner hat keinen klassischen Energiesparmodus (S3); Modern Standby schaltet die Laufwerke nicht stromlos");
    return false;
  }
  HANDLE tok;
  if (OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &tok)) {
    TOKEN_PRIVILEGES tp{};
    tp.PrivilegeCount = 1;
    LookupPrivilegeValueW(nullptr, SE_SHUTDOWN_NAME, &tp.Privileges[0].Luid);
    tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
    AdjustTokenPrivileges(tok, FALSE, &tp, 0, nullptr, nullptr);
    CloseHandle(tok);
  }
  os_power_repair();
  NoSignIn quiet;
  PowerOption timers(PW_SLEEP, PW_WAKE_TIMERS, L"WakeTimers");      // "allow wake timers" is often off
  timers.set(1);
  HANDLE t = CreateWaitableTimerW(nullptr, TRUE, nullptr);
  LARGE_INTEGER due;
  due.QuadPart = -(LONGLONG)seconds * 10000000LL;
  SetLastError(0);
  if (!t || !SetWaitableTimer(t, &due, 0, nullptr, nullptr, TRUE) || GetLastError() == ERROR_NOT_SUPPORTED) {
    r.err = err_str(GetLastError());
    if (t) CloseHandle(t);
    return false;
  }
  // The tick count goes on while the computer sleeps, the "unbiased" time does not
  ULONGLONG u0 = 0, u1 = 0;
  const ULONGLONG t0 = GetTickCount64();
  QueryUnbiasedInterruptTime(&u0);
  const bool ok = SetSuspendState(FALSE, FALSE, FALSE);
  if (!ok) r.err = err_str(GetLastError());
  // Woken by a timer, Windows goes back to sleep after two minutes unless somebody objects
  // (unattended idle timeout). Restart that clock once: enough for an erase that follows at once, and
  // without one the computer may go back to bed
  SetThreadExecutionState(ES_SYSTEM_REQUIRED);
  // SetSuspendState sometimes returns before the computer is really asleep: wait until it was
  for (int i = 0; ok && i < 100; i++) {
    QueryUnbiasedInterruptTime(&u1);
    if ((GetTickCount64() - t0) / 1000.0 - (u1 - u0) / 1e7 > 1) break;
    sleep_ms(200);
  }
  QueryUnbiasedInterruptTime(&u1);
  const double total = (GetTickCount64() - t0) / 1000.0;
  r.slept = std::max(0.0, total - (u1 - u0) / 1e7);
  r.early = ok && total < seconds - 1.0;
  CancelWaitableTimer(t);
  CloseHandle(t);
  if (ok && r.slept < 1) { r.err = L("the computer did not go to sleep", "der Rechner ist nicht eingeschlafen"); return false; }
  return ok;
}
bool os_rescan_sata() { return false; }

static const wchar_t FINISHING[] = L"Global\\fixsomebits.NoBitsLeft.Finishing";
void os_finishing() { CreateMutexW(nullptr, FALSE, FINISHING); }       // goes away together with us
bool os_finishing_elsewhere()
{
  HANDLE h = OpenMutexW(SYNCHRONIZE, FALSE, FINISHING);
  if (h) CloseHandle(h);
  return h != nullptr;
}
// A stick without a partition table still gets a drive letter from Windows, and Explorer then opens a window
// and offers to format it. So switch AutoPlay off for a while: the same value as in the settings app. The old
// one is noted down, with our process ID, in case somebody pulls the plug on us
static const wchar_t AUTOPLAY[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\AutoplayHandlers";
static const wchar_t OUR_KEY[] = L"Software\\fixsomebits\\NoBitsLeft-AutoPlay";
static std::mutex g_autoplay_mx;
static int g_autoplay = 0;
static bool reg_get(const wchar_t * key, const wchar_t * name, DWORD & v)
{
  DWORD n = sizeof(v);
  return RegGetValueW(HKEY_CURRENT_USER, key, name, RRF_RT_REG_DWORD, nullptr, &v, &n) == ERROR_SUCCESS;
}
static bool reg_set(const wchar_t * key, const wchar_t * name, DWORD v) { return RegSetKeyValueW(HKEY_CURRENT_USER, key, name, REG_DWORD, &v, sizeof(v)) == ERROR_SUCCESS; }
// Process IDs are recycled, start times are not
static DWORD born(HANDLE process)
{
  FILETIME a{}, x{};
  return GetProcessTimes(process, &a, &x, &x, &x) ? a.dwLowDateTime ^ a.dwHighDateTime : 0;
}
static void autoplay_back()
{
  DWORD was = 0;
  if (!reg_get(OUR_KEY, L"AutoplayWas", was)) return;
  if (was == 2) RegDeleteKeyValueW(HKEY_CURRENT_USER, AUTOPLAY, L"DisableAutoplay");      // 2: there was no value
  else reg_set(AUTOPLAY, L"DisableAutoplay", was);
  RegDeleteKeyW(HKEY_CURRENT_USER, OUR_KEY);
}
void os_autoplay_pause()
{
  std::lock_guard<std::mutex> g(g_autoplay_mx);
  if (g_autoplay++ || is_winpe()) return;
  os_autoplay_repair();
  DWORD v = 0, x = 0;
  const bool there = reg_get(AUTOPLAY, L"DisableAutoplay", v);
  if ((there && v == 1) || reg_get(OUR_KEY, L"AutoplayWas", x)) return;      // off anyway, or another NoBitsLeft is at it
  // First the note, then the change
  if (reg_set(OUR_KEY, L"AutoplayPid", GetCurrentProcessId()) && reg_set(OUR_KEY, L"AutoplayStart", born(GetCurrentProcess())) && reg_set(OUR_KEY, L"AutoplayWas", there ? v : 2)) reg_set(AUTOPLAY, L"DisableAutoplay", 1);
}
void os_autoplay_resume()
{
  std::lock_guard<std::mutex> g(g_autoplay_mx);
  if (--g_autoplay || is_winpe()) return;
  DWORD pid = 0;
  if (reg_get(OUR_KEY, L"AutoplayPid", pid) && pid == GetCurrentProcessId()) autoplay_back();
}
void os_autoplay_repair()
{
  DWORD pid = 0, start = 0;
  if (is_winpe() || !reg_get(OUR_KEY, L"AutoplayPid", pid)) return;
  reg_get(OUR_KEY, L"AutoplayStart", start);
  if (pid == GetCurrentProcessId() && start == born(GetCurrentProcess())) return;
  if (HANDLE h = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid)) {
    const bool alive = WaitForSingleObject(h, 0) == WAIT_TIMEOUT && start == born(h);
    CloseHandle(h);
    if (alive) return;
  }
  autoplay_back();
}

void os_keep_awake() { SetThreadExecutionState(ES_CONTINUOUS | ES_SYSTEM_REQUIRED); }
void os_allow_sleep() { SetThreadExecutionState(ES_CONTINUOUS); }

static void (*g_on_interrupt)() = nullptr;
static BOOL WINAPI ctrl_handler(DWORD type)
{
  if (type != CTRL_C_EVENT && type != CTRL_BREAK_EVENT) return FALSE;
  if (g_on_interrupt) g_on_interrupt();
  return TRUE;
}
void os_catch_interrupt(void (*handler)())
{
  if (handler) g_on_interrupt = handler;
  SetConsoleCtrlHandler(ctrl_handler, handler != nullptr);
}

std::string os_report_dir()
{
  // in WinPE next to NoBitsLeft.exe (on the boot stick) instead of the current directory,
  // which is usually the RAM disk X: and lost after a restart
  if (!is_winpe()) return "";
  wchar_t exe[MAX_PATH];
  if (!GetModuleFileNameW(nullptr, exe, MAX_PATH)) return "";
  std::string dir = narrow(exe);
  size_t p = dir.find_last_of("\\/");
  return p != std::string::npos && toupper((unsigned char)dir[0]) != 'X' ? dir.substr(0, p + 1) : "";
}

std::string os_computer_name()
{
  wchar_t b[256];
  DWORD n = 256;
  return GetComputerNameW(b, &n) ? narrow(b) : std::string();
}

std::string os_version()
{
  HKEY k;
  std::string r = "Windows";
  if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion", 0, KEY_READ, &k) == ERROR_SUCCESS) {
    auto get = [&](const wchar_t * name) {
      wchar_t v[256] = L"";
      DWORD sz = sizeof(v) - sizeof(wchar_t), type = 0;
      if (RegQueryValueExW(k, name, nullptr, &type, (LPBYTE)v, &sz) == ERROR_SUCCESS && type == REG_SZ) return narrow(v);
      return std::string();
    };
    std::string prod = get(L"ProductName"), disp = get(L"DisplayVersion"), build = get(L"CurrentBuild");
    RegCloseKey(k);
    if (!build.empty() && atoi(build.c_str()) >= 22000) {   // Windows 11 still calls itself "Windows 10" in ProductName. The build number knows better
      size_t p = prod.find("Windows 10");
      if (p != std::string::npos) prod.replace(p, 10, "Windows 11");
    }
    r = prod + (disp.empty() ? "" : " " + disp) + (build.empty() ? "" : " (build " + build + ")");
  }
  return r;
}

bool os_write_file(const std::string & path, const std::string & text, uint32_t & err)
{
  err = 0;
  HANDLE f = CreateFileW(widen(path).c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (f == INVALID_HANDLE_VALUE) { err = GetLastError(); return false; }
  DWORD w = 0;
  bool ok = WriteFile(f, text.data(), (DWORD)text.size(), &w, nullptr) && w == text.size();
  if (!ok) err = GetLastError();
  CloseHandle(f);
  return ok;
}

// ---------------------------------------------------------------------------
// Drives and volumes

bool is_winpe()
{
  HKEY k;
  if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Control\\MiniNT", 0, KEY_READ, &k) == ERROR_SUCCESS) {
    RegCloseKey(k);
    return true;
  }
  return false;
}

static HANDLE open_disk(int num, bool write, bool overlapped = false)
{
  wchar_t path[64];
  swprintf(path, 64, L"\\\\.\\PhysicalDrive%d", num);
  DWORD fl = write ? (FILE_FLAG_NO_BUFFERING | FILE_FLAG_WRITE_THROUGH) : 0;
  if (overlapped) fl |= FILE_FLAG_OVERLAPPED;
  return CreateFileW(path, GENERIC_READ | (write ? GENERIC_WRITE : 0), FILE_SHARE_READ | FILE_SHARE_WRITE,
                     nullptr, OPEN_EXISTING, fl, nullptr);
}

// Why the drive of the running Windows is unknown; empty: it is known. Several threads look at it
static std::mutex g_problem_mutex;
static std::string g_problem;
std::string windows_location_problem() { std::lock_guard<std::mutex> g(g_problem_mutex); return g_problem; }
// Only a look at everything may give the all-clear, a look at one drive can just raise the alarm
static void set_problem(const std::string & p, bool all)
{
  std::lock_guard<std::mutex> g(g_problem_mutex);
  if (all || !p.empty()) g_problem = p;
}

static std::wstring strip_bs(std::wstring v) { if (!v.empty() && v.back() == L'\\') v.pop_back(); return v; }

static std::wstring volume_of_path(const wchar_t * path)
{
  wchar_t mp[MAX_PATH], vol[MAX_PATH];
  if (!GetVolumePathNameW(path, mp, MAX_PATH) || !GetVolumeNameForVolumeMountPointW(mp, vol, MAX_PATH))
    return std::wstring();
  return strip_bs(vol);
}

static std::set<std::wstring> pagefile_volumes()
{
  std::set<std::wstring> r;
  HKEY k;
  if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Control\\Session Manager\\Memory Management",
                    0, KEY_READ, &k) != ERROR_SUCCESS)
    return r;
  std::vector<wchar_t> buf(8192);
  DWORD sz = (DWORD)(buf.size() * sizeof(wchar_t)) - 4, type = 0;
  if (RegQueryValueExW(k, L"ExistingPageFiles", nullptr, &type, (LPBYTE)buf.data(), &sz) == ERROR_SUCCESS && type == REG_MULTI_SZ) {
    for (const wchar_t * p = buf.data(); *p; p += wcslen(p) + 1) {
      std::wstring f = p;                      // "\??\C:\pagefile.sys"
      if (f.rfind(L"\\??\\", 0) == 0) f = f.substr(4);
      if (f.size() >= 2 && f[1] == L':') {
        std::wstring root = f.substr(0, 2) + L"\\";
        std::wstring v = volume_of_path(root.c_str());
        if (!v.empty()) r.insert(v);
      }
    }
  }
  RegCloseKey(k);
  return r;
}

// Device name of the system partition the running Windows booted from
// (HKLM\SYSTEM\Setup "SystemPartition", e.g. \Device\HarddiskVolume1)
static std::wstring system_partition_device()
{
  HKEY k;
  std::wstring r;
  if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SYSTEM\\Setup", 0, KEY_READ, &k) == ERROR_SUCCESS) {
    wchar_t v[MAX_PATH] = L"";
    DWORD sz = sizeof(v) - sizeof(wchar_t), type = 0;
    if (RegQueryValueExW(k, L"SystemPartition", nullptr, &type, (LPBYTE)v, &sz) == ERROR_SUCCESS && type == REG_SZ) r = v;
    RegCloseKey(k);
  }
  return r;
}

static std::map<int, std::vector<Volume>> all_volumes(std::string & problem)
{
  std::map<int, std::vector<Volume>> r;
  wchar_t win[MAX_PATH] = L"";
  GetWindowsDirectoryW(win, MAX_PATH);
  std::wstring winvol = volume_of_path(win);
  std::wstring sysdev = system_partition_device();
  bool win_found = false;
  auto pf = pagefile_volumes();
  wchar_t vol[MAX_PATH];
  const std::string not_found = L("The drive Windows is running from (or starting from) could not be determined, so no drive is erased (safety).",
                                  "Das Laufwerk, von dem Windows läuft (oder startet), konnte nicht ermittelt werden; deshalb wird kein Laufwerk gelöscht (Sicherheit).");
  problem.clear();
  bool boot_found = false;
  HANDLE f = FindFirstVolumeW(vol, MAX_PATH);
  if (f == INVALID_HANDLE_VALUE) {
    if (!is_winpe()) problem = not_found;   // fail safe: without volumes nothing is known
    return r;
  }
  do {
    std::wstring v = strip_bs(vol);
    HANDLE h = CreateFileW(v.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE)
      continue;
    std::vector<uint8_t> buf(4096);
    DWORD got = 0;
    bool ext = DeviceIoControl(h, IOCTL_VOLUME_GET_VOLUME_DISK_EXTENTS, nullptr, 0, buf.data(), (DWORD)buf.size(), &got, nullptr);
    if (!ext && GetLastError() == ERROR_MORE_DATA) {   // volume spanning many disks
      buf.resize(65536);
      ext = DeviceIoControl(h, IOCTL_VOLUME_GET_VOLUME_DISK_EXTENTS, nullptr, 0, buf.data(), (DWORD)buf.size(), &got, nullptr);
    }
    CloseHandle(h);
    if (!ext)
      continue;
    Volume x;
    x.id = narrow(v);
    wchar_t label[MAX_PATH + 1] = L"", fsn[MAX_PATH + 1] = L"";
    if (GetVolumeInformationW((v + L"\\").c_str(), label, MAX_PATH, nullptr, nullptr, nullptr, fsn, MAX_PATH)) {
      x.label = narrow(label);
      x.fs = narrow(fsn);
    }
    std::vector<wchar_t> names(4096);
    DWORD len = 0;
    if (GetVolumePathNamesForVolumeNameW((v + L"\\").c_str(), names.data(), (DWORD)names.size(), &len)) {
      for (const wchar_t * p = names.data(); *p; p += wcslen(p) + 1) {
        std::string s = narrow(strip_bs(p));
        if (!x.letters.empty()) x.letters += " ";
        x.letters += s;
      }
    }
    x.windows = !winvol.empty() && _wcsicmp(v.c_str(), winvol.c_str()) == 0;
    x.pagefile = pf.count(v) > 0;
    if (!sysdev.empty() && v.size() > 4) {   // "\\?\Volume{...}" -> "Volume{...}"
      wchar_t dev[MAX_PATH] = L"";
      if (QueryDosDeviceW(v.substr(4).c_str(), dev, MAX_PATH) && _wcsicmp(dev, sysdev.c_str()) == 0) x.boot = true;
    }
    auto * e = (VOLUME_DISK_EXTENTS *)buf.data();
    if (x.windows && e->NumberOfDiskExtents) win_found = true;
    if (x.boot && e->NumberOfDiskExtents) boot_found = true;
    for (DWORD i = 0; i < e->NumberOfDiskExtents; i++) {
      Volume y = x;
      y.offset = e->Extents[i].StartingOffset.QuadPart;
      y.size = e->Extents[i].ExtentLength.QuadPart;
      r[(int)e->Extents[i].DiskNumber].push_back(y);
    }
  } while (FindNextVolumeW(f, vol, MAX_PATH));
  FindVolumeClose(f);
  // The Windows volume and the system (boot) partition must both be found on a disk
  if (!is_winpe() && (!win_found || sysdev.empty() || !boot_found))
    problem = not_found;
  return r;
}

static std::string port_driver(unsigned port)
{
  wchar_t key[96];
  swprintf(key, 96, L"HARDWARE\\DEVICEMAP\\Scsi\\Scsi Port %u", port);
  HKEY hk;
  if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, key, 0, KEY_READ, &hk) != ERROR_SUCCESS)
    return std::string();
  wchar_t drv[64] = L"";
  DWORD sz = sizeof(drv) - sizeof(wchar_t), type = 0;
  bool ok = RegQueryValueExW(hk, L"Driver", nullptr, &type, (LPBYTE)drv, &sz) == ERROR_SUCCESS && type == REG_SZ;
  RegCloseKey(hk);
  return ok ? narrow(drv) : std::string();
}

static const char * bus_name(int b)
{
  switch (b) {
    case BusTypeAta: return "ATA";
    case BusTypeSata: return "SATA";
    case BusTypeUsb: return "USB";
    case BusTypeRAID: return "RAID";
    case BusTypeNvme: return "NVMe";
    case BusTypeScsi: return "SCSI";
    case BusTypeSas: return "SAS";
    case BusTypeSd: return "SD";
    case BusTypeMmc: return "MMC";
    case BusTypeVirtual: return "virtual";
    case BusTypeFileBackedVirtual: return "virtual (file)";
    case BusTypeSpaces: return "Storage Spaces";
    default: return "other";
  }
}

bool get_drive(int n, Drive & d)
{
  HANDLE h = open_disk(n, false);
  if (h == INVALID_HANDLE_VALUE)
    return false;
  d = Drive();
  d.num = n;
  STORAGE_PROPERTY_QUERY q{};
  q.PropertyId = StorageDeviceProperty;
  q.QueryType = PropertyStandardQuery;
  std::vector<uint8_t> buf(4096);
  DWORD got = 0;
  if (DeviceIoControl(h, IOCTL_STORAGE_QUERY_PROPERTY, &q, sizeof(q), buf.data(), (DWORD)buf.size(), &got, nullptr)) {
    auto * dd = (STORAGE_DEVICE_DESCRIPTOR *)buf.data();
    auto str = [&](DWORD off) { return off && off < got ? trim((const char *)buf.data() + off) : std::string(); };
    d.vendor = str(dd->VendorIdOffset);
    d.product = str(dd->ProductIdOffset);
    d.firmware = str(dd->ProductRevisionOffset);
    d.winserial = str(dd->SerialNumberOffset);
    d.bustype = dd->BusType;
    d.removable = dd->RemovableMedia;
  }
  d.bus = bus_name(d.bustype);
  d.model = d.vendor.empty() ? d.product : d.vendor + " " + d.product;
  q.PropertyId = StorageDeviceSeekPenaltyProperty;
  DEVICE_SEEK_PENALTY_DESCRIPTOR sp{};
  if (DeviceIoControl(h, IOCTL_STORAGE_QUERY_PROPERTY, &q, sizeof(q), &sp, sizeof(sp), &got, nullptr) && got >= sizeof(sp)) {
    d.seek_known = true;
    d.seek_penalty = sp.IncursSeekPenalty;
  }
  DISK_GEOMETRY_EX g{};
  if (DeviceIoControl(h, IOCTL_DISK_GET_DRIVE_GEOMETRY_EX, nullptr, 0, &g, sizeof(g), &got, nullptr)) {
    d.size = (uint64_t)g.DiskSize.QuadPart;
    d.sector = g.Geometry.BytesPerSector ? g.Geometry.BytesPerSector : 512;
  }
  std::vector<uint8_t> lay(65536);
  if (DeviceIoControl(h, IOCTL_DISK_GET_DRIVE_LAYOUT_EX, nullptr, 0, lay.data(), (DWORD)lay.size(), &got, nullptr)) {
    auto * L = (DRIVE_LAYOUT_INFORMATION_EX *)lay.data();
    d.layout_known = true;
    for (DWORD i = 0; i < L->PartitionCount; i++) {
      const auto & p = L->PartitionEntry[i];
      if (p.PartitionLength.QuadPart == 0) continue;
      if (L->PartitionStyle == PARTITION_STYLE_MBR && p.Mbr.PartitionType == 0) continue;
      d.partitions++;
      static const GUID SPACES = { 0xE75CAF8F, 0xF680, 0x4CEE, { 0xAF, 0xA3, 0xB0, 0x01, 0xE5, 0x6E, 0xFC, 0x2D } };
      if (L->PartitionStyle == PARTITION_STYLE_GPT && !memcmp(&p.Gpt.PartitionType, &SPACES, sizeof(GUID))) d.pool_member = true;
    }
    if (L->PartitionStyle == PARTITION_STYLE_MBR) d.layout_id = fmt("MBR %08lx", (unsigned long)L->Mbr.Signature);
    else if (L->PartitionStyle == PARTITION_STYLE_GPT) {
      const GUID & g = L->Gpt.DiskId;
      d.layout_id = fmt("GPT %08lx-%04x-%04x-%02x%02x", (unsigned long)g.Data1, g.Data2, g.Data3, g.Data4[0], g.Data4[1]);
      for (int i = 2; i < 8; i++) d.layout_id += fmt("%02x", g.Data4[i]);
    }
  }
  NBL_GET_DISK_ATTRIBUTES at{};
  at.Version = sizeof(at);
  if (DeviceIoControl(h, IOCTL_DISK_GET_DISK_ATTRIBUTES, nullptr, 0, &at, sizeof(at), &got, nullptr)) {
    d.offline = at.Attributes & DISK_ATTR_OFFLINE;
    d.readonly = at.Attributes & DISK_ATTR_READONLY;
  }
  SCSI_ADDRESS sa{};
  if (DeviceIoControl(h, IOCTL_SCSI_GET_ADDRESS, nullptr, 0, &sa, sizeof(sa), &got, nullptr)) {
    d.sa = { sa.PortNumber, sa.PathId, sa.TargetId, sa.Lun };
    // USB drives count their ports for themselves. Port 0 of a stick is not port 0 of the Intel driver, and
    // asking there would get the answer of somebody else's drive
    if (d.bustype != BUS_USB) d.driver = port_driver(sa.PortNumber);
    d.rst = !_strnicmp(d.driver.c_str(), "iaStor", 6);
  }
  CloseHandle(h);
  if (!d.size)
    return false;
  const bool ok = identify_drive(d);
  // Intel's driver says "RAID" about everything it touches, even a lonely SSD. The drive itself just told
  // us what it is. A real array does not answer such questions and stays "RAID"
  if (d.rst && d.bustype == BusTypeRAID && !(d.name().find("Raid") != std::string::npos && d.name().find("Volume") != std::string::npos)) {
    const bool vmd = !_strnicmp(d.driver.c_str(), "iaStorVD", 8);
    if (d.nvme.ok) d.bus = vmd ? "NVMe (VMD)" : "NVMe (RST)";
    else if (d.ata.ok) d.bus = vmd ? "SATA (VMD)" : "SATA (RST)";
  }
  return ok;
}

static void add_volume_details(Drive & d, const std::vector<Volume> & vols)
{
  d.volumes = vols;
  // BitLocker: signature "-FVE-FS-" in the boot sector of the volume
  HANDLE h = open_disk(d.num, false);
  if (h == INVALID_HANDLE_VALUE) return;
  std::vector<uint8_t> b(std::max<size_t>(4096, d.sector));
  for (auto & v : d.volumes) {
    LARGE_INTEGER li; li.QuadPart = (LONGLONG)v.offset;
    DWORD got = 0;
    if (SetFilePointerEx(h, li, nullptr, FILE_BEGIN) && ReadFile(h, b.data(), d.sector, &got, nullptr) && got == d.sector)
      v.bitlocker = !memcmp(b.data() + 3, "-FVE-FS-", 8);
  }
  CloseHandle(h);
}

std::string os_device_name(const std::string &) { return ""; }
Msg os_list_note() { return Msg(); }
uint32_t os_nvme_nsid(const Drive &) { return 0; }

std::vector<Drive> os_list_drives()
{
  std::vector<Drive> r;
  std::string problem;
  auto vols = all_volumes(problem);
  for (int n = 0; n < 256; n++) {
    Drive d;
    if (is_working(n, &d)) { r.push_back(d); continue; }
    if (!get_drive(n, d)) continue;
    add_volume_details(d, vols[n]);
    r.push_back(d);
  }
  // Windows on a virtual disk (native VHD boot): the drive holding the VHD file is unknown
  for (auto & d : r)
    if (d.holds_windows() && d.bustype == BusTypeFileBackedVirtual && problem.empty())
      problem = L("Windows is running from a virtual disk (VHD); the drive holding it cannot be determined, so no drive is erased (safety).",
                            "Windows läuft von einer virtuellen Festplatte (VHD); das Laufwerk, auf dem sie liegt, ist nicht ermittelbar - deshalb wird kein Laufwerk gelöscht (Sicherheit).");
  set_problem(problem, true);
  return r;
}

bool os_read_drive(int num, Drive & d)
{
  std::string problem;
  auto vols = all_volumes(problem);
  set_problem(problem, false);
  if (!get_drive(num, d)) return false;
  add_volume_details(d, vols[num]);
  return true;
}

std::vector<std::string> disks_without_media()
{
  // Only "not ready / no medium" counts; a drive whose query fails otherwise (defective,
  // bridge problem) is not reported as an empty card reader slot
  std::vector<std::string> r;
  for (int n = 0; n < 256; n++) {
    if (is_working(n)) continue;
    HANDLE h = open_disk(n, false);
    if (h == INVALID_HANDLE_VALUE) continue;
    DISK_GEOMETRY_EX g{};
    DWORD got = 0;
    BOOL ok = DeviceIoControl(h, IOCTL_DISK_GET_DRIVE_GEOMETRY_EX, nullptr, 0, &g, sizeof(g), &got, nullptr);
    DWORD e = ok ? 0 : GetLastError();
    CloseHandle(h);
    if ((ok && g.DiskSize.QuadPart == 0) || e == ERROR_NOT_READY || e == ERROR_NO_MEDIA_IN_DRIVE) r.push_back(std::to_string(n));
  }
  return r;
}

// ---------------------------------------------------------------------------
// Commands

// Intel RST: IOCTL_SCSI_MINIPORT "IntelNvm"
static NvmeResult rst_nvme(const Drive & d, uint8_t opcode, uint32_t nsid, uint32_t cdw10, uint32_t cdw11,
                           uint8_t * data, unsigned size, unsigned timeout_s)
{
  NvmeResult r;
  r.how = "Intel RST pass-through";
  char path[32];
  snprintf(path, sizeof(path), "\\\\.\\Scsi%u:", (unsigned)d.sa.port);
  HANDLE h = CreateFileA(path, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
  if (h == INVALID_HANDLE_VALUE) { r.err = GetLastError(); return r; }
  const unsigned hdr = 0xa4;
  unsigned dsz = std::max(0x1000u, (size + 3) & ~3u);
  std::vector<uint8_t> buf(hdr + dsz);
  uint8_t * p = buf.data();
  auto * srbc = (SRB_IO_CONTROL *)p;
  srbc->HeaderLength = sizeof(SRB_IO_CONTROL);
  memcpy(srbc->Signature, "IntelNvm", 8);
  srbc->Timeout = timeout_s;
  srbc->ControlCode = 0xf0002808;
  srbc->Length = (ULONG)(buf.size() - sizeof(SRB_IO_CONTROL));
  p[0x1c] = 1; p[0x1d] = d.sa.path; p[0x1e] = d.sa.target; p[0x1f] = d.sa.lun;
  put32(p + 0x20, opcode); put32(p + 0x24, nsid); put32(p + 0x48, cdw10); put32(p + 0x4c, cdw11);
  put32(p + 0x74, hdr); put32(p + 0x78, dsz);
  DWORD got = 0;
  BOOL ok = DeviceIoControl(h, IOCTL_SCSI_MINIPORT, p, (DWORD)buf.size(), p, (DWORD)buf.size(), &got, nullptr);
  r.err = ok ? 0 : GetLastError();
  CloseHandle(h);
  if (!ok) return r;
  r.sent = true;
  const uint8_t * cqe = p + 0x61;
  r.dw0 = le32(cqe);
  r.status = (le32(cqe + 12) >> 17) & 0x7ff;
  if (!r.status && data && size) memcpy(data, p + hdr, size);
  return r;
}

// stornvme: Identify and Get Log Page via IOCTL_STORAGE_QUERY_PROPERTY
static bool stornvme_query(const Drive & d, int datatype, uint32_t value, uint32_t subvalue, uint8_t * outp, unsigned size)
{
  HANDLE h = open_disk(d.num, false);
  if (h == INVALID_HANDLE_VALUE) return false;
  std::vector<uint8_t> buf(offsetof(STORAGE_PROPERTY_QUERY, AdditionalParameters) + sizeof(STORAGE_PROTOCOL_SPECIFIC_DATA) + size);
  auto * q = (STORAGE_PROPERTY_QUERY *)buf.data();
  auto * ps = (STORAGE_PROTOCOL_SPECIFIC_DATA *)q->AdditionalParameters;
  q->PropertyId = (datatype == NVMeDataTypeIdentify && value == 1) || datatype == NVMeDataTypeLogPage
                    ? StorageAdapterProtocolSpecificProperty : StorageDeviceProtocolSpecificProperty;
  q->QueryType = PropertyStandardQuery;
  ps->ProtocolType = ProtocolTypeNvme;
  ps->DataType = datatype;
  ps->ProtocolDataRequestValue = value;
  ps->ProtocolDataRequestSubValue = subvalue;
  ps->ProtocolDataOffset = sizeof(STORAGE_PROTOCOL_SPECIFIC_DATA);
  ps->ProtocolDataLength = size;
  DWORD got = 0;
  BOOL ok = DeviceIoControl(h, IOCTL_STORAGE_QUERY_PROPERTY, buf.data(), (DWORD)buf.size(), buf.data(), (DWORD)buf.size(), &got, nullptr);
  CloseHandle(h);
  if (!ok) return false;
  auto * dh = (STORAGE_PROTOCOL_DATA_DESCRIPTOR *)buf.data();
  auto * pd = &dh->ProtocolSpecificData;
  if (pd->ProtocolDataOffset + pd->ProtocolDataLength > buf.size() - offsetof(STORAGE_PROTOCOL_DATA_DESCRIPTOR, ProtocolSpecificData))
    return false;
  memcpy(outp, (uint8_t *)pd + pd->ProtocolDataOffset, std::min<unsigned>(size, pd->ProtocolDataLength));
  return true;
}

// stornvme: admin command via IOCTL_STORAGE_PROTOCOL_COMMAND (Format/Sanitize only in WinPE;
// full Windows politely declines)
static NvmeResult stornvme_command(const Drive & d, uint8_t opcode, uint32_t nsid, uint32_t cdw10, unsigned timeout_s)
{
  NvmeResult r;
  r.how = "IOCTL_STORAGE_PROTOCOL_COMMAND";
  HANDLE h = open_disk(d.num, true);
  if (h == INVALID_HANDLE_VALUE) { r.err = GetLastError(); return r; }
  const unsigned cmd_off = offsetof(STORAGE_PROTOCOL_COMMAND, Command);
  const unsigned err_off = cmd_off + STORAGE_PROTOCOL_COMMAND_LENGTH_NVME;
  std::vector<uint8_t> buf(err_off + 64 + 4096);
  auto * c = (STORAGE_PROTOCOL_COMMAND *)buf.data();
  c->Version = STORAGE_PROTOCOL_STRUCTURE_VERSION;
  c->Length = sizeof(STORAGE_PROTOCOL_COMMAND);
  c->ProtocolType = ProtocolTypeNvme;
  c->Flags = STORAGE_PROTOCOL_COMMAND_FLAG_ADAPTER_REQUEST;
  c->CommandLength = STORAGE_PROTOCOL_COMMAND_LENGTH_NVME;
  c->ErrorInfoLength = 64;
  c->ErrorInfoOffset = err_off;
  c->TimeOutValue = timeout_s;
  c->CommandSpecific = STORAGE_PROTOCOL_SPECIFIC_NVME_ADMIN_COMMAND;
  uint8_t * cmd = buf.data() + cmd_off;
  cmd[0] = opcode;
  put32(cmd + 4, nsid);
  put32(cmd + 40, cdw10);
  DWORD got = 0;
  BOOL ok = DeviceIoControl(h, IOCTL_STORAGE_PROTOCOL_COMMAND, buf.data(), (DWORD)buf.size(), buf.data(), (DWORD)buf.size(), &got, nullptr);
  r.err = ok ? 0 : GetLastError();
  CloseHandle(h);
  if (!ok) return r;
  r.sent = true;
  r.dw0 = c->FixedProtocolReturnData;
  r.status = (c->ReturnStatus == STORAGE_PROTOCOL_STATUS_SUCCESS) ? 0 : (0x100 | (c->ErrorCode & 0xff));
  return r;
}

bool nvme_identify(const Drive & d, uint32_t cns, uint32_t nsid, uint8_t * buf)
{
  memset(buf, 0, 4096);
  if (d.rst) {
    NvmeResult r = rst_nvme(d, 0x06, nsid, cns, 0, buf, 4096, 30);
    return r.sent && !r.status;
  }
  return stornvme_query(d, NVMeDataTypeIdentify, cns, nsid, buf, 4096);
}

bool nvme_sanitize_log(const Drive & d, uint8_t * buf)
{
  memset(buf, 0, 512);
  if (d.rst) {
    NvmeResult r = rst_nvme(d, 0x02, 0xffffffff, ((512 / 4 - 1) << 16) | 0x81, 0, buf, 512, 30);
    return r.sent && !r.status;
  }
  return stornvme_query(d, NVMeDataTypeLogPage, 0x81, 0, buf, 512);
}

NvmeResult nvme_admin(const Drive & d, uint8_t opcode, uint32_t nsid, uint32_t cdw10, unsigned timeout_s)
{
  if (d.rst) return rst_nvme(d, opcode, nsid, cdw10, 0, nullptr, 0, timeout_s);
  return stornvme_command(d, opcode, nsid, cdw10, timeout_s);
}

AtaResult os_ata_cmd(const Drive & d, uint8_t cmd, uint16_t feature, uint16_t count, uint64_t lba, bool ext,
                  int dir, uint8_t * data, unsigned size, unsigned timeout_s)
{
  AtaResult r;
  HANDLE h = open_disk(d.num, true);
  if (h == INVALID_HANDLE_VALUE) { r.err = GetLastError(); return r; }
  std::vector<uint8_t> buf(sizeof(ATA_PASS_THROUGH_EX) + size + 8);
  auto * a = (ATA_PASS_THROUGH_EX *)buf.data();
  a->Length = sizeof(ATA_PASS_THROUGH_EX);
  a->AtaFlags = ATA_FLAGS_DRDY_REQUIRED | (ext ? ATA_FLAGS_48BIT_COMMAND : 0) |
                (dir == 1 ? ATA_FLAGS_DATA_IN : dir == 2 ? ATA_FLAGS_DATA_OUT : 0);
  a->DataTransferLength = size;
  a->TimeOutValue = timeout_s;
  a->DataBufferOffset = size ? sizeof(ATA_PASS_THROUGH_EX) : 0;
  UCHAR * t = a->CurrentTaskFile;   // Features, Count, LBA low, mid, high, Device, Command
  UCHAR * pt = a->PreviousTaskFile;
  t[0] = (UCHAR)feature; t[1] = (UCHAR)count;
  t[2] = (UCHAR)lba; t[3] = (UCHAR)(lba >> 8); t[4] = (UCHAR)(lba >> 16);
  t[5] = 0x40; t[6] = cmd;
  if (ext) {
    pt[0] = (UCHAR)(feature >> 8); pt[1] = (UCHAR)(count >> 8);
    pt[2] = (UCHAR)(lba >> 24); pt[3] = (UCHAR)(lba >> 32); pt[4] = (UCHAR)(lba >> 40);
  }
  if (dir == 2 && size) memcpy(buf.data() + sizeof(ATA_PASS_THROUGH_EX), data, size);
  DWORD got = 0;
  BOOL ok = DeviceIoControl(h, IOCTL_ATA_PASS_THROUGH, buf.data(), (DWORD)buf.size(), buf.data(), (DWORD)buf.size(), &got, nullptr);
  r.err = ok ? 0 : GetLastError();
  CloseHandle(h);
  if (!ok) return r;
  r.sent = true;
  r.regs = true;
  r.upper_regs = ext;
  memcpy(r.cur, a->CurrentTaskFile, 8);
  memcpy(r.prev, a->PreviousTaskFile, 8);
  r.status = a->CurrentTaskFile[6];
  r.error = a->CurrentTaskFile[0];
  if (dir == 1 && size) memcpy(data, buf.data() + sizeof(ATA_PASS_THROUGH_EX), size);
  return r;
}

bool scsi_cmd(const Drive & d, const uint8_t * cdb, int cdblen, int dir, uint8_t * data, unsigned size,
                     unsigned timeout_s, uint8_t & status, uint8_t * sense, uint32_t & err)
{
  HANDLE h = open_disk(d.num, true);
  err = 0;
  if (h == INVALID_HANDLE_VALUE) { err = GetLastError(); return false; }
  struct { SCSI_PASS_THROUGH spt; uint8_t sense[64]; uint8_t data[4096]; } p{};
  if (size > sizeof(p.data)) size = sizeof(p.data);
  p.spt.Length = sizeof(SCSI_PASS_THROUGH);
  p.spt.CdbLength = (UCHAR)cdblen;
  p.spt.SenseInfoLength = sizeof(p.sense);
  p.spt.SenseInfoOffset = offsetof(decltype(p), sense);
  p.spt.DataIn = dir == 1 ? SCSI_IOCTL_DATA_IN : dir == 2 ? SCSI_IOCTL_DATA_OUT : SCSI_IOCTL_DATA_UNSPECIFIED;
  p.spt.DataTransferLength = size;
  p.spt.DataBufferOffset = size ? offsetof(decltype(p), data) : 0;
  p.spt.TimeOutValue = timeout_s;
  memcpy(p.spt.Cdb, cdb, cdblen);
  if (dir == 2 && size) memcpy(p.data, data, size);
  DWORD got = 0;
  BOOL ok = DeviceIoControl(h, IOCTL_SCSI_PASS_THROUGH, &p, sizeof(p), &p, sizeof(p), &got, nullptr);
  if (!ok) err = GetLastError();
  CloseHandle(h);
  if (!ok) return false;
  status = p.spt.ScsiStatus;
  memcpy(sense, p.sense, 64);
  if (dir == 1 && size) memcpy(data, p.data, size);
  return true;
}

bool reinit_media(const Drive & d, int method, unsigned timeout_s, std::string & msg)
{
  HANDLE h = open_disk(d.num, true);
  if (h == INVALID_HANDLE_VALUE) { msg = err_str(GetLastError()); return false; }
  NBL_REINITIALIZE_MEDIA rm{};
  rm.Version = sizeof(rm);
  rm.Size = sizeof(rm);
  rm.TimeoutInSeconds = timeout_s;
  rm.SanitizeOption = (DWORD)method & 0xf;
  DWORD got = 0, t0 = GetTickCount();
  BOOL ok = DeviceIoControl(h, IOCTL_STORAGE_REINITIALIZE_MEDIA, &rm, sizeof(rm), nullptr, 0, &got, nullptr);
  DWORD e = ok ? 0 : GetLastError();
  CloseHandle(h);
  msg = ok ? fmt(L("accepted, %s", "angenommen, %s"), duration_str((GetTickCount() - t0) / 1000.0).c_str()) : err_str(e);
  return ok;
}

// ---------------------------------------------------------------------------
// Volumes

bool lock_volumes(const Drive & d, VolumeLocks & l, std::string & why)
{
  l.num = d.num;
  std::set<std::string> done;
  for (const auto & v : d.volumes) {
    if (!done.insert(v.id).second) continue;
    HANDLE h = CreateFileW(widen(v.id).c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    std::string name = v.letters.empty() ? v.id : v.letters;
    if (h == INVALID_HANDLE_VALUE) { why = fmt("%s: %s", name.c_str(), err_str(GetLastError()).c_str()); return false; }
    DWORD got = 0;
    // A few attempts: Explorer, the indexer or the virus scanner always want one last look
    BOOL lk = FALSE;
    for (int i = 0; i < 10 && !lk; i++) {
      lk = DeviceIoControl(h, FSCTL_LOCK_VOLUME, nullptr, 0, nullptr, 0, &got, nullptr);
      if (!lk) Sleep(500);
    }
    if (!lk) {
      why = fmt(L("%s is in use (%s) - close programs and windows using it", "%s wird verwendet (%s) - Programme und Fenster schließen, die darauf zugreifen"),
                name.c_str(), err_str(GetLastError()).c_str());
      CloseHandle(h);
      return false;
    }
    if (!DeviceIoControl(h, FSCTL_DISMOUNT_VOLUME, nullptr, 0, nullptr, 0, &got, nullptr)) {
      why = fmt(L("%s cannot be dismounted (%s)", "%s lässt sich nicht trennen (%s)"), name.c_str(), err_str(GetLastError()).c_str());
      CloseHandle(h);
      return false;
    }
    out("  %s %s\n", L("locked and dismounted:", "gesperrt und getrennt:"), name.c_str());
    l.h.push_back(h);
  }
  return true;
}

bool set_offline(int num, bool off, std::string & msg)
{
  HANDLE h = open_disk(num, true);
  if (h == INVALID_HANDLE_VALUE) { msg = err_str(GetLastError()); return false; }
  NBL_SET_DISK_ATTRIBUTES a{};
  a.Version = sizeof(a);
  a.Persist = FALSE;   // not persistent: a restart brings the drive back online
  a.Attributes = off ? DISK_ATTR_OFFLINE : 0;
  a.AttributesMask = DISK_ATTR_OFFLINE;
  DWORD got = 0;
  BOOL ok = DeviceIoControl(h, IOCTL_DISK_SET_DISK_ATTRIBUTES, &a, sizeof(a), nullptr, 0, &got, nullptr);
  msg = ok ? "ok" : err_str(GetLastError());
  CloseHandle(h);
  return ok;
}

void unlock_volumes(VolumeLocks & l)
{
  for (HANDLE h : l.h) CloseHandle(h);
  l.h.clear();
  if (l.offline) { std::string m; set_offline(l.num, false, m); l.offline = false; }
}

void refresh_drive(int num)
{
  HANDLE h = open_disk(num, false);
  if (h == INVALID_HANDLE_VALUE) return;
  DWORD got;
  DeviceIoControl(h, IOCTL_DISK_UPDATE_PROPERTIES, nullptr, 0, nullptr, 0, &got, nullptr);
  CloseHandle(h);
}

// ---------------------------------------------------------------------------
// Raw access

DiskDev::DiskDev(const Drive & d, bool writable) : sz(d.size), sec(d.sector)
{
  // Overlapped handle: every read carries its own position, so several threads can read at once
  wchar_t path[64];
  swprintf(path, 64, L"\\\\.\\PhysicalDrive%d", d.num);
  HANDLE f = CreateFileW(path, GENERIC_READ | (writable ? GENERIC_WRITE : 0), FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                  FILE_FLAG_NO_BUFFERING | FILE_FLAG_OVERLAPPED | (writable ? FILE_FLAG_WRITE_THROUGH : 0), nullptr);
  opened = f != INVALID_HANDLE_VALUE;
  if (opened) h = f;
  else err = GetLastError();
}

DiskDev::~DiskDev() { if (opened) CloseHandle(h); }

bool DiskDev::read(uint64_t off, uint8_t * buf, unsigned n)
{
  OVERLAPPED ov{};
  ov.Offset = (DWORD)off;
  ov.OffsetHigh = (DWORD)(off >> 32);
  ov.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  if (!ov.hEvent) return false;
  DWORD got = 0;
  bool ok = ReadFile(h, buf, n, nullptr, &ov) || GetLastError() == ERROR_IO_PENDING;
  ok = ok && GetOverlappedResult(h, &ov, &got, TRUE) && got == n;
  CloseHandle(ov.hEvent);
  return ok;
}

bool DiskDev::write(uint64_t off, const uint8_t * buf, unsigned n)
{
  OVERLAPPED ov{};
  ov.Offset = (DWORD)off;
  ov.OffsetHigh = (DWORD)(off >> 32);
  ov.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  if (!ov.hEvent) { err = GetLastError(); return false; }
  DWORD got = 0;
  bool ok = WriteFile(h, buf, n, nullptr, &ov) || GetLastError() == ERROR_IO_PENDING;
  ok = ok && GetOverlappedResult(h, &ov, &got, TRUE) && got == n;
  if (!ok) err = GetLastError();
  CloseHandle(ov.hEvent);
  return ok;
}
bool DiskDev::flush() { return FlushFileBuffers(h); }

bool os_write_pass(const Drive & d, uint64_t from, const Pass & what, uint64_t seed, const std::function<bool(uint64_t)> & progress,
                   uint64_t & done, std::string & err, std::vector<BadRange> & bad)
{
  done = 0;
  bad.clear();
  HANDLE h = open_disk(d.num, true, true);
  if (h == INVALID_HANDLE_VALUE) { err = err_str(GetLastError()); return false; }
  const unsigned CH = 8 << 20, QD = 4;
  // Noise is different everywhere, so every write in flight has its own buffer; one is enough for the rest
  const unsigned NB = what.random ? QD : 1;
  uint8_t * buf = (uint8_t *)VirtualAlloc(nullptr, (size_t)CH * NB, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
  if (buf && !what.random) fill_pass(what, 0, 0, buf, CH);
  OVERLAPPED ov[QD]{};
  bool busy[QD]{};
  unsigned len[QD]{};
  bool res_ok = buf != nullptr;
  for (unsigned i = 0; i < QD; i++) { ov[i].hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr); if (!ov[i].hEvent) res_ok = false; }
  if (!res_ok) {
    err = err_str(GetLastError());
    for (unsigned i = 0; i < QD; i++) if (ov[i].hEvent) CloseHandle(ov[i].hEvent);
    if (buf) VirtualFree(buf, 0, MEM_RELEASE);
    CloseHandle(h);
    return false;
  }
  uint64_t next = from;
  double last = 0;
  bool ok = true;
  std::string first;                     // error
  auto remember = [&](uint64_t pos, DWORD e) {
    if (first.empty()) first = fmt(L("write error in the block at %s: %s", "Schreibfehler im Block bei %s: %s"), size_str(pos).c_str(), err_str(e).c_str());
  };
  HANDLE again = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  WriteRepair repair(d.size - d.size % d.sector, d.sector, [&](uint64_t pos, const uint8_t * p, unsigned n) {
    OVERLAPPED o{};
    o.Offset = (DWORD)pos;
    o.OffsetHigh = (DWORD)(pos >> 32);
    o.hEvent = again;
    DWORD got = 0;
    ResetEvent(again);
    return again && (WriteFile(h, p, n, nullptr, &o) || GetLastError() == ERROR_IO_PENDING) && GetOverlappedResult(h, &o, &got, TRUE) && got == n;
  }, [&] {
    const double t = now_s();
    if (ok && t - last >= 1) {
      last = t;
      if (!progress(done)) { ok = false; err = L("cancelled", "abgebrochen"); }
    }
    return ok;
  });
  // The block of slot i failed. Its buffer still holds the data
  auto trouble = [&](unsigned i, uint64_t pos, unsigned n) {
    if (!ok) return;
    done += repair.block(pos, what.random ? buf + (size_t)CH * i : buf, n);
    if (repair.gave_up() && ok) { ok = false; err = first; }
  };
  for (;;) {
    for (unsigned i = 0; ok && i < QD; i++) {
      if (busy[i] || next >= d.size) continue;
      unsigned n = (unsigned)std::min<uint64_t>(CH, d.size - next);
      n -= n % d.sector;
      if (!n) { next = d.size; break; }
      ov[i].Offset = (DWORD)next;
      ov[i].OffsetHigh = (DWORD)(next >> 32);
      ResetEvent(ov[i].hEvent);
      uint8_t * b = what.random ? buf + (size_t)CH * i : buf;
      if (what.random) fill_pass(what, seed, next, b, n);
      if (!WriteFile(h, b, n, nullptr, &ov[i]) && GetLastError() != ERROR_IO_PENDING) {
        remember(next, GetLastError());
        trouble(i, next, n);
        next += n;
        continue;
      }
      busy[i] = true;
      len[i] = n;
      next += n;
    }
    bool any = false;
    for (unsigned i = 0; i < QD; i++) {
      if (!busy[i]) continue;
      any = true;
      DWORD got = 0;
      BOOL gr = GetOverlappedResult(h, &ov[i], &got, TRUE);
      busy[i] = false;
      if (gr && got == len[i]) { repair.good(); done += got; }
      else {
        const uint64_t pos = ((uint64_t)ov[i].OffsetHigh << 32) | ov[i].Offset;
        remember(pos, gr ? ERROR_WRITE_FAULT : GetLastError());
        trouble(i, pos, len[i]);
      }
      break;
    }
    double t = now_s();
    if (t - last >= 1 || (!any && next >= d.size)) {
      last = t;
      if (!progress(done) && ok) { ok = false; err = L("cancelled", "abgebrochen"); }
    }
    if (!any && (next >= d.size || !ok)) break;
  }
  for (unsigned i = 0; i < QD; i++) CloseHandle(ov[i].hEvent);
  if (again) CloseHandle(again);
  VirtualFree(buf, 0, MEM_RELEASE);
  FlushFileBuffers(h);
  CloseHandle(h);
  bad = repair.bad();
  if (ok) err = first;
  return ok;
}

} // namespace nbl

int wmain(int argc, wchar_t ** argv)
{
  SetConsoleOutputCP(CP_UTF8);
  SetConsoleCP(CP_UTF8);
  std::vector<std::string> args;
  for (int i = 1; i < argc; i++) args.push_back(nbl::narrow(argv[i]));
  return nbl::program_main(args);
}
