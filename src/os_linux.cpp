// SPDX-License-Identifier: GPL-3.0-or-later
// NoBitsLeft - Linux: drives, mounts, commands, console. Everything is a file, so we read files
// Copyright (c) 2026 Markus Debus
//
// Information about drives comes from sysfs, their identify data from the drive itself
// (NVME_IOCTL_ADMIN_CMD, SG_IO).
#include "os.h"
#include <cstddef>
#include <sys/socket.h>
#include <sys/un.h>
#include <algorithm>
#include <atomic>
#include <cerrno>
#include <climits>
#include <csignal>
#include <fstream>
#include <map>
#include <mutex>
#include <set>
#include <sstream>
#include <thread>
#include <dirent.h>
#include <poll.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <linux/fs.h>
#include <linux/nvme_ioctl.h>
#include <scsi/sg.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/mount.h>
#include <sys/fsuid.h>
#include <sys/statvfs.h>
#include <sys/syscall.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <unistd.h>

namespace nbl {

std::string err_str(uint32_t e)
{
  return fmt(L("Error %u (%s)", "Fehler %u (%s)"), (unsigned)e, strerror((int)e));
}

bool os_stdout_console() { static const bool c = isatty(STDOUT_FILENO); return c; }
bool os_stdin_console() { return isatty(STDIN_FILENO); }
std::string os_report_dir() { return ""; }

// "de_DE.UTF-8" -> "de". The first variable that is set wins, as POSIX wants it; "C" and "POSIX"
// mean "talk like it is 1978", which is English
std::string os_ui_language()
{
  for (const char * v : { "LC_ALL", "LC_MESSAGES", "LANG" }) {
    const char * s = getenv(v);
    if (s && *s) return std::string(s, strcspn(s, "_.@"));
  }
  return "";
}

// Ctrl+C with the good old self-pipe trick: the signal handler only writes one byte to a pipe;
// a thread reads it and calls the handler of the program, which prints (printf in a signal
// handler is undefined behaviour with extra steps)
static std::atomic<void (*)()> g_on_interrupt(nullptr);
static int g_pipe[2] = { -1, -1 };
static void on_signal(int) { int e = errno; char c = 1; ssize_t r = write(g_pipe[1], &c, 1); (void)r; errno = e; }

void os_catch_interrupt(void (*handler)())
{
  g_on_interrupt = handler;
  struct sigaction sa{};
  if (!handler) sa.sa_handler = SIG_DFL;
  else {
    if (g_pipe[0] < 0) {
      if (pipe(g_pipe)) return;
      std::thread([] {
        char c;
        while (read(g_pipe[0], &c, 1) == 1) { auto f = g_on_interrupt.load(); if (f) f(); }
      }).detach();
    }
    sa.sa_handler = on_signal;
    sa.sa_flags = SA_RESTART;
  }
  struct sigaction ig{};
  ig.sa_handler = handler ? SIG_IGN : SIG_DFL;
  sigaction(SIGQUIT, &ig, nullptr);
  sigaction(SIGTSTP, &ig, nullptr);
  sigaction(SIGINT, &sa, nullptr);
  sigaction(SIGTERM, &sa, nullptr);
  sigaction(SIGHUP, &sa, nullptr);      // e.g. SSH connection lost
}

std::string os_computer_name()
{
  char b[256] = "";
  return gethostname(b, sizeof(b) - 1) ? std::string() : std::string(b);
}

std::string os_version()
{
  std::string name = "Linux", line;
  std::ifstream f("/etc/os-release");
  while (std::getline(f, line))
    if (line.rfind("PRETTY_NAME=", 0) == 0) {
      name = line.substr(12);
      if (name.size() > 1 && name.front() == '"') name = name.substr(1, name.size() - 2);
    }
  utsname u{};
  return uname(&u) ? name : name + " (Linux " + u.release + ")";
}


// ---------------------------------------------------------------------------
// Files in /sys, /proc and /run. The test program (NBL_TEST_ROOT) reads them from a
// directory tree with recorded or constructed computers instead.

#ifdef NBL_TEST_ROOT
static std::string root() { const char * r = getenv("NBL_TEST_ROOT"); return r ? r : "/nonexistent"; }
static const bool test_root = true;
#else
static std::string root() { return ""; }
static const bool test_root = false;
#endif
bool os_is_admin() { return test_root || geteuid() == 0; }   // constructed computers need no root

typedef std::vector<std::string> Strings;

static std::string read_text(const std::string & path)
{
  std::ifstream f(root() + path, std::ios::binary);
  std::stringstream b;
  b << f.rdbuf();
  return b.str();
}
static std::string read_line(const std::string & path)
{
  std::string s = read_text(path);
  size_t p = s.find('\n');
  return trim(p == std::string::npos ? s : s.substr(0, p));
}
static uint64_t read_num(const std::string & path) { return strtoull(read_line(path).c_str(), nullptr, 10); }
static bool exists(const std::string & path) { return access((root() + path).c_str(), F_OK) == 0; }

static Strings list_dir(const std::string & path)
{
  Strings r;
  if (DIR * d = opendir((root() + path).c_str())) {
    while (dirent * e = readdir(d)) if (e->d_name[0] != '.') r.push_back(e->d_name);
    closedir(d);
  }
  std::sort(r.begin(), r.end());
  return r;
}

// Path with all links resolved, without the test root; "" if it does not exist
static std::string resolve(const std::string & path)
{
  char b[PATH_MAX];
  if (!realpath((root() + path).c_str(), b)) return "";
  std::string s = b, rr = root();
  if (!rr.empty()) {
    char rb[PATH_MAX];
    if (realpath(rr.c_str(), rb) && s.rfind(rb, 0) == 0) s = s.substr(strlen(rb));
  }
  return s;
}
static std::string base(const std::string & p) { return p.substr(p.rfind('/') + 1); }
static std::string parent(const std::string & p) { size_t i = p.rfind('/'); return i == std::string::npos ? "" : p.substr(0, i); }

static Strings split(const std::string & s, char sep)
{
  Strings r;
  std::string x;
  std::stringstream f(s);
  while (std::getline(f, x, sep)) if (!x.empty()) r.push_back(x);
  return r;
}

// The user who started us with pkexec or sudo; false: root itself, or nobody we know
static bool calling_user(uid_t & uid, gid_t & gid)
{
  const char * u = getenv("PKEXEC_UID");
  if (!u) u = getenv("SUDO_UID");
  if (!u || !*u || !strcmp(u, "0")) return false;
  uid = (uid_t)strtoul(u, nullptr, 10);
  gid = 65534;                                  // nogroup
  // getpwuid() and static linking do not like each other, so read the file like it is 1979
  for (const auto & l : split(read_text("/etc/passwd"), '\n')) {
    Strings f = split(l, ':');
    if (f.size() > 3 && f[2] == u) gid = (gid_t)strtoul(f[3].c_str(), nullptr, 10);
  }
  return true;
}

// Root writing into a folder of a normal user is a classic: the user plants a symbolic link with the
// right name, and root happily overwrites /etc/shadow. So for the file system this thread becomes that
// user while it opens the file, and can only touch what the user could touch anyway. (fsuid,
// fsgid and the raw setgroups call belong to the thread, the other drives do not notice)
bool os_write_file(const std::string & path, const std::string & text, uint32_t & err)
{
  err = 0;
  uid_t uid = 0;
  gid_t gid = 0;
  const bool user = geteuid() == 0 && calling_user(uid, gid);
  gid_t groups[256];
  int n = 0;
  if (user) {
    n = getgroups(256, groups);
    if (n < 0 || syscall(SYS_setgroups, 0, nullptr)) { err = errno; return false; }
    setfsgid(gid);
    setfsuid(uid);
  }
  int f = open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0644);
  int e = errno;
  if (user) {
    setfsuid(0);
    setfsgid(0);
    if (syscall(SYS_setgroups, n, groups)) {}
    // "sudo NoBitsLeft" in a folder that belongs to root: write as root, but only a new file.
    // Not with pkexec: there the folder is chosen by a program without root rights
    if (f < 0 && e == EACCES && !getenv("PKEXEC_UID")) {
      f = open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0644);
      e = errno;
    }
  }
  if (f < 0) { err = (uint32_t)e; return false; }
  for (size_t p = 0; p < text.size();) {
    ssize_t w = write(f, text.data() + p, text.size() - p);
    if (w < 0 && errno == EINTR) continue;
    if (w <= 0) { err = w < 0 ? (uint32_t)errno : ENOSPC; close(f); return false; }
    p += (size_t)w;
  }
  if (close(f)) { err = (uint32_t)errno; return false; }
  return true;
}

// ---------------------------------------------------------------------------
// Files of our own, and the way to the Internet

static std::string data_dir()
{
  const char * r = test_root ? getenv("NBL_TEST_ROOT") : nullptr;
  return (r ? r : "") + std::string("/var/lib/NoBitsLeft");
}

bool os_read_data(const char * name, size_t max, std::string & text)
{
  text.clear();
  const int f = open((data_dir() + "/" + name).c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
  if (f < 0) return false;
  struct stat st;
  bool ok = !fstat(f, &st) && S_ISREG(st.st_mode) && st.st_size > 0 && (uint64_t)st.st_size <= max;
  if (ok) {
    text.resize((size_t)st.st_size);
    size_t p = 0;
    for (ssize_t n; p < text.size() && (n = read(f, &text[p], text.size() - p)) > 0;) p += (size_t)n;
    ok = p == text.size();
  }
  close(f);
  if (!ok) text.clear();
  return ok;
}

bool os_write_data(const char * name, const std::string & text, std::string & why)
{
  const std::string dir = data_dir(), fresh = name + std::string(".new");
  auto bad = [&](int e) { why = dir + ": " + err_str((uint32_t)e); return false; };
  if (mkdir(dir.c_str(), 0755) && errno != EEXIST) return bad(errno);
  const int d = open(dir.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
  if (d < 0) return bad(errno);
  struct stat st;
  int e = fstat(d, &st) ? errno : st.st_uid != geteuid() || (st.st_mode & 022) ? EPERM : 0;
  if (!e) {
    unlinkat(d, fresh.c_str(), 0);
    const int f = openat(d, fresh.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0644);
    if (f < 0) e = errno;
    for (size_t p = 0; !e && p < text.size();) {
      const ssize_t n = write(f, text.data() + p, text.size() - p);
      if (n > 0) p += (size_t)n;
      else if (n == 0 || errno != EINTR) e = n ? errno : ENOSPC;
    }
    if (f >= 0) { if (fchmod(f, 0644) || fsync(f)) { if (!e) e = errno; } if (close(f) && !e) e = errno; }
    if (!e && renameat(d, fresh.c_str(), d, name)) e = errno;
    if (e) unlinkat(d, fresh.c_str(), 0);
    else if (fsync(d)) {}
  }
  close(d);
  return e ? bad(e) : true;
}

// HTTPS needs certificates and a library that somebody keeps up to date. curl of the system has both
std::string os_download(const std::string & host, const std::string & path, size_t max, std::string & text, std::string & why)
{
  text.clear();
  const char * exe = nullptr;
  for (const char * x : { "/usr/bin/curl", "/bin/curl", "/usr/local/bin/curl", "/run/current-system/sw/bin/curl" }) if (!exe && !access(x, X_OK)) exe = x;
  if (!exe) return "no_curl";
  const std::string url = "https://" + host + path, limit = std::to_string(max);
  // -q: no settings of anybody; no redirects, no other protocol
  const char * a[] = { exe, "-q", "-sS", "-f", "--proto", "=https", "--connect-timeout", "10", "--max-time", "60", "--max-filesize", limit.c_str(), "--", url.c_str(), nullptr };
  int o[2], e[2];
  if (pipe2(o, O_CLOEXEC)) { why = err_str(errno); return "no_connection"; }
  if (pipe2(e, O_CLOEXEC)) { why = err_str(errno); close(o[0]); close(o[1]); return "no_connection"; }
  const pid_t p = fork();
  if (!p) {
    const int n = open("/dev/null", O_RDONLY);
    dup2(n, 0); dup2(o[1], 1); dup2(e[1], 2);
    signal(SIGPIPE, SIG_DFL);
    execv(exe, (char * const *)a);
    _exit(127);
  }
  close(o[1]); close(e[1]);
  std::string err;
  bool open_o = p > 0, open_e = p > 0, big = false;
  while (open_o || open_e) {
    pollfd f[2] = { { open_o ? o[0] : -1, POLLIN, 0 }, { open_e ? e[0] : -1, POLLIN, 0 } };
    if (poll(f, 2, -1) < 0) { if (errno == EINTR) continue; break; }
    char b[16384];
    for (int i = 0; i < 2; i++) {
      if (!f[i].revents) continue;
      const ssize_t n = read(f[i].fd, b, sizeof(b));
      if (n <= 0) { if (n < 0 && errno == EINTR) continue; (i ? open_e : open_o) = false; continue; }
      if (i) { if (err.size() < 500) err.append(b, (size_t)n); }
      else if (text.size() + (size_t)n > max) { big = true; kill(p, SIGKILL); open_o = false; }
      else text.append(b, (size_t)n);
    }
  }
  close(o[0]); close(e[0]);
  int st = -1;
  while (p > 0 && waitpid(p, &st, 0) < 0 && errno == EINTR) {}
  if (p > 0 && !big && WIFEXITED(st) && !WEXITSTATUS(st)) return "";
  text.clear();
  why = big ? "too big" : trim(err).empty() ? "curl" : trim(err);
  return "no_connection";
}

// "\040" etc. in /proc/self/mountinfo and /proc/swaps
static std::string unescape(const std::string & s)
{
  std::string r;
  for (size_t i = 0; i < s.size(); i++)
    if (s[i] == '\\' && i + 3 < s.size() && isdigit((unsigned char)s[i + 1])) { r += (char)strtol(s.substr(i + 1, 3).c_str(), nullptr, 8); i += 3; }
    else r += s[i];
  return r;
}

// Kernel name ("sda1", "dm-0") of a device path; "" if it is not a block device
static std::string block_name(const std::string & path)
{
  if (path.rfind("/dev/", 0) != 0) return "";
  std::string t = resolve(path);
  std::string n = base(t.empty() ? path : t);
  return exists("/sys/class/block/" + n) ? n : "";
}

std::string os_device_name(const std::string & spec)
{
  if (spec.empty()) return "";
  if (spec[0] == '/') return block_name(spec);
  return spec.find('/') == std::string::npos && exists("/sys/class/block/" + spec) ? spec : "";
}

// ---------------------------------------------------------------------------
// What is in use: mounts, swap, LVM/RAID/encryption, live medium

struct Mount { std::string dev /*kernel name or ""*/, point, fs, source; bool lost = false; };

struct Usage {
  std::vector<Mount> mounts;
  std::map<std::string, Strings> points;    // kernel name -> mount points
  std::map<std::string, Strings> loops;     // kernel name -> loop devices built directly on it
  std::map<std::string, std::string> shared;   // part of a file system on several devices
  std::set<std::string> system, swap;       // kernel names used by the running system / as swap
  std::vector<Mount> lost;                  // system mounts whose device is gone
  std::string problem;                      // drive of the running system not found
};

static std::vector<Mount> read_mounts(const char * only = nullptr)
{
  std::vector<Mount> r;
  std::set<std::string> seen;
  // Also the mounts of process 1: started in a container or with its own mount namespace
  // (snap, systemd service), the own list could be incomplete
  for (const char * file : { "/proc/self/mountinfo", "/proc/1/mountinfo" }) {
    if (only && strcmp(only, file)) continue;
    for (const auto & l : split(read_text(file), '\n')) {
      size_t p = l.find(" - ");
      if (p == std::string::npos) continue;
      Strings a = split(l.substr(0, p), ' '), b = split(l.substr(p + 3), ' ');
      if (a.size() < 5 || b.size() < 2) continue;
      Mount m;
      m.point = unescape(a[4]);
      m.fs = b[0];
      m.source = unescape(b[1]);
      std::string t = resolve("/sys/dev/block/" + a[2]);     // major:minor
      // btrfs has its own number (0:x): by name. Any other number that is missing: the device was
      // removed or reconnected under a new name - its old name may now belong to another drive
      if (!t.empty()) m.dev = base(t);
      else if (a[2].rfind("0:", 0) == 0) m.dev = block_name(m.source);
      else m.lost = true;
      if (only || seen.insert(m.dev + "|" + m.point + "|" + m.source).second) r.push_back(m);
    }
  }
  return r;
}

// Device that a file is on (longest matching mount point)
static std::string dev_of_path(const std::vector<Mount> & ms, const std::string & path)
{
  size_t best = 0;
  std::string r;
  for (const auto & m : ms) {
    std::string p = m.point == "/" ? "/" : m.point + "/";
    if (path.rfind(p, 0) == 0 && p.size() >= best) { best = p.size(); r = m.dev; }
  }
  return r;
}

static Usage read_usage()
{
  Usage u;
  u.mounts = read_mounts();
  for (const auto & m : u.mounts)
    if (!m.dev.empty()) {
      auto & v = u.points[m.dev];
      if (std::find(v.begin(), v.end(), m.point) == v.end()) v.push_back(m.point);
    }
  // Mount points of the running system and of live media (Ubuntu, Debian, Fedora, Arch, SystemRescue)
  static const std::set<std::string> sys = {
    "/", "/home", "/opt", "/srv", "/nix", "/root", "/usr", "/boot", "/boot/efi", "/efi", "/var", "/etc", "/cdrom", "/run/live/medium", "/lib/live/mount/medium",
    "/run/initramfs/live", "/run/archiso/bootmnt", "/run/media/live", "/isodevice", "/run/live/persistence", "/run/rootfsbase" };
  auto is_sys_point = [&](const std::string & p) {
    if (sys.count(p)) return true;
    for (const char * x : { "/usr/", "/var/", "/boot/", "/nix/" }) if (p.rfind(x, 0) == 0) return true;
    return false;
  };
  bool root_seen = false, root_on_device = false, root_memory = false;
  for (const auto & m : u.mounts) {
    if (is_sys_point(m.point) && !m.dev.empty()) u.system.insert(m.dev);
    if (sys.count(m.point) && m.lost) u.lost.push_back(m);
    if (m.point == "/") {
      root_seen = true;
      if (!m.dev.empty()) root_on_device = true;
      for (const char * f : { "overlay", "aufs", "tmpfs", "ramfs", "rootfs", "nfs", "nfs4", "9p", "virtiofs" })
        if (m.fs == f) root_memory = true;          // live system or network: its medium is found below
    }
  }
  // Loop devices that are mounted or used (files pretending to be disks): the drive with their file (e.g. filesystem.squashfs
  // on the live stick, snaps) belongs to the running system
  for (const auto & n : list_dir("/sys/block")) {
    std::string bf = read_line("/sys/block/" + n + "/loop/backing_file");
    if (n.rfind("loop", 0) != 0 || bf.empty()) continue;
    // Loop device on a drive or partition: the kernel does not reserve it, so it must be
    // treated like LVM or RAID on it
    std::string on = block_name(bf);
    if (!on.empty()) { u.loops[on].push_back(n); continue; }
    if (!u.points.count(n) && list_dir("/sys/block/" + n + "/holders").empty()) continue;
    std::string d = dev_of_path(u.mounts, bf);
    if (!d.empty()) u.system.insert(d);
  }
  // btrfs on several devices: mountinfo names only one of them
  for (const auto & id : list_dir("/sys/fs/btrfs")) {
    Strings devs = list_dir("/sys/fs/btrfs/" + id + "/devices");
    Strings pts;
    bool is_sys = false;
    for (const auto & d : devs) {
      if (u.points.count(d)) pts = u.points[d];
      if (u.system.count(d)) is_sys = true;
    }
    if (pts.empty()) pts.push_back("btrfs");
    for (const auto & d : devs) {
      u.points[d] = pts;
      if (is_sys) u.system.insert(d);
      if (devs.size() > 1) u.shared[d] = fmt(L("btrfs with %zu drives or partitions", "btrfs aus %zu Laufwerken oder Partitionen"), devs.size());
    }
  }
  // Swap: device or file
  Strings sw = split(read_text("/proc/swaps"), '\n');
  for (size_t i = 1; i < sw.size(); i++) {
    std::string p = unescape(split(sw[i], ' ')[0]);
    p = split(p, '\t')[0];
    std::string d = block_name(p);
    if (d.empty()) d = dev_of_path(u.mounts, p);
    if (!d.empty()) u.swap.insert(d);
  }
  if (!root_seen || (!root_on_device && !root_memory))
    u.problem = L("The drive the running Linux uses could not be determined (e.g. ZFS as root file system), so no drive is erased (safety).",
                  "Das Laufwerk des laufenden Linux konnte nicht ermittelt werden (z. B. ZFS als Wurzel-Dateisystem); deshalb wird kein Laufwerk gelöscht (Sicherheit).");
  return u;
}

// Everything built on a device (LVM on LUKS on RAID on ...): it is turtles all the way up
static void add_holders(const std::string & name, const Usage & u, std::set<std::string> & r)
{
  Strings hs = list_dir("/sys/class/block/" + name + "/holders");
  auto l = u.loops.find(name);
  if (l != u.loops.end()) hs.insert(hs.end(), l->second.begin(), l->second.end());
  for (const auto & h : hs)
    if (r.insert(h).second) {
      add_holders(h, u, r);
      for (const auto & p : list_dir("/sys/class/block/" + h))          // partitions of a loop or RAID device
        if (exists("/sys/class/block/" + h + "/" + p + "/partition") && r.insert(p).second) add_holders(p, u, r);
    }
}

static std::string holder_text(const std::string & n)
{
  std::string dm = read_line("/sys/class/block/" + n + "/dm/name"), uuid = read_line("/sys/class/block/" + n + "/dm/uuid");
  std::string kind = uuid.rfind("LVM-", 0) == 0 ? "LVM " : uuid.rfind("CRYPT-", 0) == 0 ? L("encryption ", "Verschlüsselung ")
                   : uuid.rfind("mpath-", 0) == 0 ? "Multipath " : n.rfind("md", 0) == 0 ? "RAID " : "";
  return kind + (dm.empty() ? n : dm);
}

// ---------------------------------------------------------------------------
// Drives

// Why the drive of the running system is unknown; empty: it is known. Several threads look at it
static std::mutex g_problem_mutex;
static std::string g_problem;

std::string windows_location_problem()
{
  std::lock_guard<std::mutex> g(g_problem_mutex);
  return g_problem;
}

// Only a look at everything may give the all-clear, a look at one drive can just raise the alarm
static void set_problem(const std::string & p, bool all)
{
  std::lock_guard<std::mutex> g(g_problem_mutex);
  if (all || !p.empty()) g_problem = p;
}

bool is_winpe() { return false; }

// Physical drives in /sys/block; empty: with size 0 (card reader without a card)
static Strings drive_names()
{
  Strings r;
  for (const auto & n : list_dir("/sys/block")) {
    std::string t = resolve("/sys/block/" + n);
#ifdef NBL_LOOP_TEST                    // test program only: loop devices count as drives
    bool loop_test = n.rfind("loop", 0) == 0 && !read_line("/sys/block/" + n + "/loop/backing_file").empty();
#else
    const bool loop_test = false;
#endif
    // virtual: loop, dm, md, zram ... but not NVMe drives with multipath support
    if (t.find("/devices/virtual/") != std::string::npos && t.find("/nvme-subsystem/") == std::string::npos && !loop_test) continue;
    if (read_num("/sys/block/" + n + "/hidden")) continue;                 // single paths of NVMe multipath
    if (n.rfind("sr", 0) == 0 || n.rfind("fd", 0) == 0) continue;           // optical and floppy drives
    if (n.rfind("mmcblk", 0) == 0 && (n.find("boot") != std::string::npos || n.find("rpmb") != std::string::npos)) continue;
    r.push_back(n);
  }
  return r;
}

static int dev_number(const std::string & sysdir)
{
  unsigned ma = 0, mi = 0;
  return sscanf(read_line(sysdir + "/dev").c_str(), "%u:%u", &ma, &mi) == 2 ? (int)(ma << 20 | mi) : -1;
}

// Driver of the controller (ahci, nvme, uas ...); vmd: behind Intel VMD
static std::string find_driver(const std::string & name, bool & vmd)
{
  std::string p = resolve("/sys/block/" + name + "/device"), r;
  if (p.find("/nvme-subsystem/") != std::string::npos)                     // multipath: over the controller
    for (const auto & n : list_dir(p))
      if (n.rfind("nvme", 0) == 0 && n.find('n', 4) == std::string::npos) { p = resolve(p + "/" + n); break; }
  for (; p.size() > 5 && p != "/sys/devices"; p = parent(p)) {
    std::string d = resolve(p + "/driver");
    if (d.empty()) continue;
    d = base(d);
    if (d == "vmd") vmd = true;
    if (r.empty() && d != "sd") r = d;
  }
  return r;
}

static int open_dev(const Drive & d, int flags = O_RDONLY)
{
  if (test_root) { errno = ENXIO; return -1; }
  return open(d.dev.c_str(), flags | O_NONBLOCK | O_CLOEXEC);
}

// Label and file system from the udev database
static void udev_info(const std::string & devno, Volume & v)
{
  for (const auto & l : split(read_text("/run/udev/data/b" + devno), '\n')) {
    if (l.rfind("E:ID_FS_TYPE=", 0) == 0) v.fs = l.substr(13);
    if (l.rfind("E:ID_FS_LABEL=", 0) == 0) v.label = l.substr(14);
  }
  if (v.fs == "BitLocker") v.bitlocker = true;
}

static void add_volumes(Drive & d, const Usage & u)
{
  const std::string name = d.short_id(), sys = "/sys/block/" + name;
  auto add = [&](const std::string & n, const std::string & dir, uint64_t off, uint64_t size, bool always) {
    Volume v;
    v.id = "/dev/" + n;
    v.letters = v.id;
    v.offset = off;
    v.size = size;
    udev_info(read_line(dir + "/dev"), v);
    std::set<std::string> all = { n }, hold;
    add_holders(n, u, hold);
    all.insert(hold.begin(), hold.end());
    for (const auto & x : all) {
      auto p = u.points.find(x);
      if (p != u.points.end()) {
        if (x == n) v.mounted = true;
        v.letters += L(" on ", " auf ");
        for (size_t i = 0; i < p->second.size(); i++) v.letters += (i ? ", " : "") + p->second[i];
      }
      if (u.swap.count(x)) v.pagefile = true;
      if (u.system.count(x)) v.windows = true;
    }
    for (const auto & h : hold) v.used_by += (v.used_by.empty() ? "" : ", ") + holder_text(h);
    auto sh = u.shared.find(n);
    if (sh != u.shared.end()) v.used_by += (v.used_by.empty() ? "" : ", ") + sh->second;
    if (always || v.mounted || v.pagefile || v.windows || !hold.empty() || !v.fs.empty()) d.volumes.push_back(v);
  };
  for (const auto & p : list_dir(sys))
    if (exists(sys + "/" + p + "/partition"))
      add(p, sys + "/" + p, read_num(sys + "/" + p + "/start") * 512, read_num(sys + "/" + p + "/size") * 512, true);
  d.partitions = (int)d.volumes.size();
  std::sort(d.volumes.begin(), d.volumes.end(), [](const Volume & a, const Volume & b) { return a.offset < b.offset; });
  add(name, sys, 0, d.size, false);                  // file system, LVM or RAID on the whole drive
}

// Partition table ID like on Windows (disk signature / disk GUID)
static void read_layout(Drive & d)
{
  int f = open_dev(d);
  if (f < 0) return;
  std::vector<uint8_t> b(2 * std::max<size_t>(d.sector, 512));
  if (pread(f, b.data(), b.size(), 0) == (ssize_t)b.size()) {
    d.layout_known = true;
    const uint8_t * g = b.data() + d.sector;
    if (!memcmp(g, "EFI PART", 8)) { d.layout_id = "GPT "; for (int i = 0; i < 16; i++) d.layout_id += fmt("%02x", g[56 + i]); }
    else if (b[510] == 0x55 && b[511] == 0xaa) d.layout_id = fmt("MBR %08x", (unsigned)le32(b.data() + 440));
  }
  close(f);
  // An exclusive open fails if anything uses the drive or one of its partitions
  // Another NoBitsLeft that asks the same question at the same moment also counts, so ask again
  for (int i = 0; i < 3; i++) {
    f = open_dev(d, O_RDONLY | O_EXCL);
    if (f >= 0) close(f);
    d.busy = f < 0 && errno == EBUSY;
    if (!d.busy) break;
    sleep_ms(50 + 30 * i);
  }
}

static bool read_drive(const std::string & n, Drive & d)
{
  const std::string sys = "/sys/block/" + n;
  d = Drive();
  d.dev = "/dev/" + n;
  d.num = dev_number(sys);
  if (d.num < 0) return false;
  d.size = read_num(sys + "/size") * 512;
  if (!d.size) return false;
  d.sector = (uint32_t)read_num(sys + "/queue/logical_block_size");
  if (!d.sector) d.sector = 512;
  d.removable = read_num(sys + "/removable");
  d.readonly = read_num(sys + "/ro");
  std::string rot = read_line(sys + "/queue/rotational");
  d.vendor = read_line(sys + "/device/vendor");
  if (d.vendor.rfind("0x", 0) == 0) d.vendor.clear();          // virtio: a number
  d.product = read_line(sys + "/device/model");
  if (d.product.empty()) d.product = read_line(sys + "/device/name");   // SD/MMC
  d.model = d.vendor.empty() || d.vendor == "ATA" ? d.product : d.vendor + " " + d.product;
  d.firmware = read_line(sys + "/device/firmware_rev");
  if (d.firmware.empty()) d.firmware = read_line(sys + "/device/rev");
  d.winserial = read_line(sys + "/device/serial");
  if (d.winserial.empty()) d.winserial = read_line(sys + "/serial");    // virtio
  if (d.winserial.empty()) {
    std::string pg = read_text(sys + "/device/vpd_pg80");               // SCSI unit serial number
    if (pg.size() > 4) d.winserial = trim(pg.substr(4, std::min<size_t>((uint8_t)pg[3], pg.size() - 4)));
  }
  if (n.rfind("loop", 0) == 0) d.winserial = "LOOPTEST-" + n;       // only with NBL_LOOP_TEST
  bool vmd = false;
  d.driver = find_driver(n, vmd);
  std::string path = resolve(sys);
  if (n.rfind("nvme", 0) == 0) { d.bustype = BUS_NVME; d.bus = vmd ? "NVMe (VMD)" : "NVMe"; }
  else if (path.find("/usb") != std::string::npos) { d.bustype = BUS_USB; d.bus = "USB"; }
  else if (n.rfind("mmcblk", 0) == 0) { d.bustype = BUS_SD; d.bus = "SD/MMC"; }
  else if (n.rfind("vd", 0) == 0 || n.rfind("xvd", 0) == 0 || n.rfind("loop", 0) == 0) { d.bustype = BUS_VIRTUAL; d.bus = "virtual"; }
  else if (path.find("/ata") != std::string::npos) { d.bustype = BUS_SATA; d.bus = "SATA"; }
  else if (path.find("/end_device-") != std::string::npos) { d.bustype = BUS_SAS; d.bus = d.vendor == "ATA" ? "SAS/SATA" : "SAS"; }
  else { d.bustype = BUS_SCSI; d.bus = "SCSI"; }
  // USB and virtual drives claim to rotate even if nothing in there has ever moved
  d.seek_known = rot == "0" || (rot == "1" && d.bustype != BUS_USB && d.bustype != BUS_VIRTUAL);
  d.seek_penalty = d.seek_known && rot == "1";
  if (d.bustype == BUS_USB)
    for (std::string q = path; q.size() > 12; q = parent(q)) {     // the USB device it hangs on
      if (!exists(q + "/idVendor")) continue;
      if (d.winserial.find_first_not_of("0 ") == std::string::npos) d.winserial = read_line(q + "/serial");
      auto hex = [&](const char * f) { const std::string s = read_line(q + "/" + f); return s.size() == 4 && s.find_first_not_of("0123456789abcdefABCDEF") == std::string::npos ? (int)strtol(s.c_str(), nullptr, 16) : -1; };
      d.usb_vendor = hex("idVendor"); d.usb_product = hex("idProduct"); d.usb_version = hex("bcdDevice");
      break;
    }
  read_layout(d);
  return identify_drive(d);
}

bool get_drive(int num, Drive & d)
{
  for (const auto & n : drive_names())
    if (dev_number("/sys/block/" + n) == num) return read_drive(n, d);
  return false;
}

// Size of the mounted file system
static uint64_t fs_size(const std::string & point)
{
  if (test_root) return read_num(point + "/.size");
  struct statvfs v{};
  return statvfs(point.c_str(), &v) ? 0 : (uint64_t)v.f_blocks * v.f_frsize;
}

// The live medium was reconnected (seen: USB stick sdb came back as sdc). It is recognised by
// file system and size; if that fails, every USB drive counts as the medium
static void find_lost_medium(std::vector<Drive> & r, const Usage & u)
{
  for (const auto & m : u.lost) {
    uint64_t n = fs_size(m.point);
    int usb = 0;
    for (auto & d : r)
      for (const auto & v : d.volumes)
        if (n && v.size >= n && v.size - n <= v.size / 10 && (v.fs.empty() || v.fs == m.fs)) {
          d.system_medium = true;
          if (d.bustype == BUS_USB) usb++;
        }
    if (usb != 1)
      for (auto & d : r) if (d.bustype == BUS_USB || d.removable) d.system_medium = true;
  }
}

// fresh: this one is asked even if work is going on there (by whom? by the one who asks)
static std::vector<Drive> all_drives(int fresh)
{
  const Usage u = read_usage();
  set_problem(u.problem, true);
  std::vector<Drive> r;
  for (const auto & n : drive_names()) {
    Drive d;
    const int num = dev_number("/sys/block/" + n);
    if (num != fresh && leave_alone(num, &d)) { r.push_back(d); continue; }
    if (!read_drive(n, d)) continue;
    add_volumes(d, u);
    r.push_back(d);
  }
  find_lost_medium(r, u);
  return r;
}
std::vector<Drive> os_list_drives() { return all_drives(-1); }

bool os_read_drive(int num, Drive & d)
{
  const Usage u = read_usage();
  set_problem(u.problem, false);
  if (!u.lost.empty()) {          // which drive the reconnected live medium is can only be told by comparing all of them
    for (const auto & x : all_drives(num)) if (x.num == num) { d = x; return true; }
    return false;
  }
  if (!get_drive(num, d)) return false;
  add_volumes(d, u);
  return true;
}

// Older Intel RST chipsets (not VMD) hide NVMe drives behind the SATA controller
Msg os_list_note()
{
  uint64_t n = 0;
  for (const auto & x : list_dir("/sys/bus/pci/drivers/ahci")) n += read_num("/sys/bus/pci/drivers/ahci/" + x + "/remapped_nvme");
  if (!n) return Msg();
  return Msg("hidden_nvme", fmt(L("%u NVMe drive(s) are hidden from Linux by Intel RST (storage mode RAID/RST in the BIOS). Switch the storage mode to AHCI to erase them; switch it back afterwards if Windows needs it.",
               "%u NVMe-Laufwerk(e) sind durch Intel RST vor Linux versteckt (Speichermodus RAID/RST im BIOS). Zum Löschen den Speichermodus auf AHCI umstellen, danach bei Bedarf für Windows wieder zurück."), (unsigned)n), { std::to_string(n) });
}

Strings disks_without_media()
{
  Strings r;
  for (const auto & n : drive_names()) if (!read_num("/sys/block/" + n + "/size")) r.push_back(n);
  return r;
}

// ---------------------------------------------------------------------------
// Commands

static NvmeResult nvme_cmd(const Drive & d, uint8_t opcode, uint32_t nsid, uint32_t cdw10, uint8_t * data, unsigned size, unsigned timeout_s)
{
  NvmeResult r;
  r.how = "NVME_IOCTL_ADMIN_CMD";
  int f = open_dev(d);
  if (f < 0) { r.err = errno; return r; }
  nvme_admin_cmd c{};
  c.opcode = opcode;
  c.nsid = nsid;
  c.cdw10 = cdw10;
  c.addr = (uint64_t)(uintptr_t)data;
  c.data_len = size;
  c.timeout_ms = timeout_s * 1000;
  int e = ioctl(f, NVME_IOCTL_ADMIN_CMD, &c);
  if (e < 0) { r.err = errno; r.timed_out = r.err == EINTR; }
  else { r.sent = true; r.status = (uint32_t)e & 0x7ff; r.dw0 = c.result; }
  close(f);
  return r;
}

uint32_t os_nvme_nsid(const Drive & d) { return (uint32_t)read_num("/sys/block/" + d.short_id() + "/nsid"); }

bool nvme_identify(const Drive & d, uint32_t cns, uint32_t nsid, uint8_t * buf)
{
  memset(buf, 0, 4096);
  NvmeResult r = nvme_cmd(d, 0x06, nsid, cns, buf, 4096, 30);
  return r.sent && !r.status;
}

bool nvme_log(const Drive & d, uint8_t page, uint8_t * buf, unsigned size)
{
  memset(buf, 0, size);
  NvmeResult r = nvme_cmd(d, 0x02, 0xffffffff, ((size / 4 - 1) << 16) | page, buf, size, 30);
  return r.sent && !r.status;
}

bool scsi_cmd(const Drive & d, const uint8_t * cdb, int cdblen, int dir, uint8_t * data, unsigned size,
              unsigned timeout_s, uint8_t & status, uint8_t * sense, uint32_t & err)
{
  err = 0;
  int f = open_dev(d);
  if (f < 0) { err = errno; return false; }
  sg_io_hdr_t h{};
  h.interface_id = 'S';
  h.dxfer_direction = dir == 1 ? SG_DXFER_FROM_DEV : dir == 2 ? SG_DXFER_TO_DEV : SG_DXFER_NONE;
  h.cmd_len = (unsigned char)cdblen;
  h.cmdp = (unsigned char *)cdb;
  h.mx_sb_len = 64;
  h.sbp = sense;
  h.dxfer_len = dir ? size : 0;
  h.dxferp = dir ? data : nullptr;
  h.timeout = timeout_s * 1000;
  memset(sense, 0, 64);
  if (ioctl(f, SG_IO, &h) < 0) err = errno;
  else if (h.host_status) err = h.host_status == 3 ? ETIMEDOUT : EIO;   // 3 = DID_TIME_OUT
  close(f);
  status = h.status;
  return !err;
}

// Linux has no separate way for ATA commands: always SAT, also for SATA ports (libata translates)
AtaResult os_ata_cmd(const Drive & d, uint8_t cmd, uint16_t feature, uint16_t count, uint64_t lba, bool ext,
                     int dir, uint8_t * data, unsigned size, unsigned timeout_s)
{
  return ata_cmd(d, cmd, feature, count, lba, ext, dir, data, size, timeout_s, true);
}

// ---------------------------------------------------------------------------
// Raw access

DiskDev::DiskDev(const Drive & d, bool writable) : sz(d.size), sec(d.sector)
{
  int f = open_dev(d, (writable ? O_RDWR : O_RDONLY) | O_DIRECT);
  if (f < 0) { err = errno; return; }
  h = (void *)(intptr_t)f;
  opened = true;
}

DiskDev::~DiskDev() { if (opened) close((int)(intptr_t)h); }

bool DiskDev::read(uint64_t off, uint8_t * buf, unsigned n)
{
  while (n) {
    ssize_t g = pread((int)(intptr_t)h, buf, n, (off_t)off);
    if (g < 0 && errno == EINTR) continue;
    if (g <= 0) return false;
    off += (uint64_t)g; buf += g; n -= (unsigned)g;
  }
  return true;
}

bool DiskDev::write(uint64_t off, const uint8_t * buf, unsigned n)
{
  while (n) {
    ssize_t w = pwrite((int)(intptr_t)h, buf, n, (off_t)off);
    if (w < 0 && errno == EINTR) continue;
    if (w <= 0) { err = w < 0 ? errno : EIO; return false; }
    off += (uint64_t)w; buf += w; n -= (unsigned)w;
  }
  return true;
}
bool DiskDev::flush() { return !fsync((int)(intptr_t)h); }

// ---------------------------------------------------------------------------
// Erasing

NvmeResult nvme_admin(const Drive & d, uint8_t opcode, uint32_t nsid, uint32_t cdw10, unsigned timeout_s)
{
  return nvme_cmd(d, opcode, nsid, cdw10, nullptr, 0, timeout_s);
}

bool reinit_media(const Drive &, int, unsigned, std::string & msg) { msg = L("only available on Windows", "nur unter Windows verfügbar"); return false; }
bool set_offline(int, bool, std::string & msg) { msg = L("not needed on Linux", "unter Linux nicht nötig"); return false; }

// Read the partition table again; only after unlock_volumes()
void refresh_drive(int num)
{
  if (test_root) return;
  for (const auto & n : drive_names()) {
    if (dev_number("/sys/block/" + n) != num) continue;
    int f = open(("/dev/" + n).c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (f < 0) return;
    ioctl(f, BLKFLSBUF, 0);
    ioctl(f, BLKRRPART, 0);          // fails while the drive is reserved: then nothing happens
    close(f);
    return;
  }
}

// Who is holding a pen? Name of another program that has one of these devices open for writing
static std::string writer_of(const std::set<std::string> & names)
{
  const std::string me = std::to_string(getpid());
  for (const auto & pid : list_dir("/proc")) {
    if (!isdigit((unsigned char)pid[0]) || pid == me) continue;
    for (const auto & n : list_dir("/proc/" + pid + "/fd")) {
      char b[PATH_MAX];
      ssize_t l = readlink(("/proc/" + pid + "/fd/" + n).c_str(), b, sizeof(b) - 1);
      if (l <= 5 || strncmp(b, "/dev/", 5)) continue;
      b[l] = 0;
      if (!names.count(b + 5)) continue;
      for (const auto & x : split(read_text("/proc/" + pid + "/fdinfo/" + n), '\n'))
        if (x.rfind("flags:", 0) == 0 && (strtoul(x.c_str() + 6, nullptr, 8) & O_ACCMODE) != O_RDONLY)
          return read_line("/proc/" + pid + "/comm") + " (PID " + pid + ")";
    }
  }
  return "";
}

// Unmounts all volumes of the drive and reserves it: an exclusive open succeeds only if nothing
// in the system uses the drive or its partitions, and prevents mounting until it is closed
bool lock_volumes(const Drive & d, VolumeLocks & l, std::string & why)
{
  l.num = d.num;
  if (test_root) { why = "test"; return false; }
  std::set<std::string> names = { d.short_id() };
  for (const auto & v : d.volumes) names.insert(base(v.id));
  // Trust no cache: something may have been mounted since the confirmation
  Usage u = read_usage();
  if (!u.problem.empty()) { why = u.problem; return false; }
  std::vector<std::string> points;
  for (const auto & m : u.mounts) {
    if (!names.count(m.dev)) continue;
    if (u.system.count(m.dev)) { why = fmt(L("%s belongs to the running system", "%s gehört zum laufenden System"), m.point.c_str()); return false; }
    points.push_back(m.point);
  }
  std::sort(points.begin(), points.end(), [](const std::string & a, const std::string & b) { return a.size() > b.size(); });
  points.erase(std::unique(points.begin(), points.end()), points.end());
  for (const auto & p : points) {
    // What a path means here: the last mount on it. Another file system may be mounted over it,
    // or the mount only exists in the name space of process 1 (then the exclusive open decides)
    std::string top;
    bool here = false;
    for (const auto & m : read_mounts("/proc/self/mountinfo")) if (m.point == p) { here = true; top = m.dev; }
    if (!here) continue;
    if (!names.count(top)) {
      why = fmt(L("another file system is mounted over %s - unmount it first", "über %s ist ein weiteres Dateisystem eingehängt - bitte zuerst aushängen"), p.c_str());
      return false;
    }
    int e = 0;
    bool ok = false;
    for (int i = 0; i < 10 && !ok; i++) {
      ok = umount2(p.c_str(), UMOUNT_NOFOLLOW) == 0;
      e = errno;
      if (!ok && e == EINVAL) ok = true;      // not mounted any more (also seen through another namespace)
      if (!ok) { if (e != EBUSY) break; sleep_ms(500); }
    }
    if (!ok) {
      why = fmt(L("%s is in use (%s) - close programs and terminals using it", "%s wird verwendet (%s) - Programme und Terminals schließen, die darauf zugreifen"),
                p.c_str(), err_str((uint32_t)e).c_str());
      return false;
    }
    out("  %s %s\n", L("unmounted:", "ausgehängt:"), p.c_str());
  }
  int f = -1, e = 0;
  for (int i = 0; i < 10 && f < 0; i++) {
    f = open_dev(d, O_RDONLY | O_EXCL);
    e = errno;
    if (f < 0) { if (e != EBUSY) break; sleep_ms(500); }
  }
  if (f < 0) {
    why = fmt(L("%s is in use (%s) - e.g. LVM, RAID, ZFS or another program", "%s wird verwendet (%s) - z. B. von LVM, RAID, ZFS oder einem anderen Programm"),
              d.dev.c_str(), err_str((uint32_t)e).c_str());
    return false;
  }
  // Programs that opened the drive directly for writing (e.g. a virtual machine) do not
  // prevent the exclusive open
  std::string prog;
  for (int i = 0; i < 6; i++) {
    prog = writer_of(names);
    if (prog.empty()) break;
    sleep_ms(500);
  }
  if (!prog.empty()) {
    close(f);
    why = fmt(L("%s is opened for writing by the program %s", "%s ist vom Programm %s zum Schreiben geöffnet"), d.dev.c_str(), prog.c_str());
    return false;
  }
  if (points.empty()) out("  %s %s\n", L("reserved:", "reserviert:"), d.dev.c_str());
  l.h.push_back((void *)(intptr_t)f);
  return true;
}

void unlock_volumes(VolumeLocks & l)
{
  for (void * h : l.h) close((int)(intptr_t)h);
  l.h.clear();
}

#ifdef NBL_LOOP_TEST
// Test program only: NBL_BROKEN="offset:length,..." cannot be written
static bool broken_for_test(uint64_t pos, uint64_t n)
{
  static const std::vector<BadRange> v = [] {
    std::vector<BadRange> r;
    const char * s = getenv("NBL_BROKEN");
    for (const auto & x : split(s ? s : "", ',')) r.push_back({ strtoull(x.c_str(), nullptr, 10), strtoull(x.c_str() + x.find(':') + 1, nullptr, 10) });
    return join_ranges(r);
  }();
  return in_ranges(v, pos, n);
}
#endif

bool os_write_pass(const Drive & d, uint64_t from, const Pass & what, uint64_t seed, const std::function<bool(uint64_t)> & progress,
                   uint64_t & done, std::string & err, std::vector<BadRange> & bad)
{
  done = 0;
  bad.clear();
  const unsigned CH = 8u << 20, QD = 4;
  int f = open_dev(d, O_RDWR | O_DIRECT);
  if (f < 0) { err = err_str(errno); return false; }
  // Noise is different everywhere, so every thread has its own buffer; one is enough for the rest
  const size_t BS = (size_t)CH * (what.random ? QD : 1);
  void * buf = mmap(nullptr, BS, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);   // page aligned
  if (buf == MAP_FAILED) { err = err_str(errno); close(f); return false; }
  if (!what.random) fill_pass(what, 0, 0, (uint8_t *)buf, CH);
  const uint64_t end = d.size - d.size % d.sector;
  std::atomic<uint64_t> next(from), written(0);
  std::atomic<unsigned> who(0);
  std::atomic<unsigned> running(QD);
  std::atomic<bool> stop(false);
  std::mutex mx;
  auto fail = [&](uint64_t pos, const std::string & text) {
    std::lock_guard<std::mutex> g(mx);
    if (err.empty()) err = fmt(L("write error at %s: %s", "Schreibfehler bei %s: %s"), size_str(pos).c_str(), text.c_str());
    stop = true;
  };
  std::string first;                     // error
  auto write_one = [&](uint64_t pos, const uint8_t * q, unsigned n) {
    int e = 0;
    while (n) {
#ifdef NBL_LOOP_TEST
      const ssize_t w = broken_for_test(pos, n) ? (errno = EIO, -1) : pwrite(f, q, n, (off_t)pos);
#else
      const ssize_t w = pwrite(f, q, n, (off_t)pos);
#endif
      if (w < 0 && errno == EINTR) continue;
      if (w <= 0 || w % d.sector) { e = w < 0 ? errno : EIO; break; }
      pos += (uint64_t)w; q += w; n -= (unsigned)w;
    }
    if (!n) return true;
    std::lock_guard<std::mutex> g(mx);
    if (first.empty()) first = fmt(L("write error in the block at %s: %s", "Schreibfehler im Block bei %s: %s"), size_str(pos).c_str(), err_str(e).c_str());
    return false;
  };
  WriteRepair repair(end, d.sector, write_one, [&] { return !stop; });
  std::mutex trouble;                    // one patient at a time
  auto work = [&] {
    uint8_t * b = (uint8_t *)buf + (what.random ? (size_t)CH * who++ : 0);
    while (!stop) {
      uint64_t pos = next.fetch_add(CH);
      if (pos >= end) break;
      const unsigned n = (unsigned)std::min<uint64_t>(CH, end - pos);
      if (what.random) fill_pass(what, seed, pos, b, n);
      if (write_one(pos, b, n)) { repair.good(); written += n; continue; }
      std::lock_guard<std::mutex> one(trouble);
      if (stop) break;
      written += repair.block(pos, b, n);
      if (repair.gave_up()) {
        std::lock_guard<std::mutex> g(mx);
        if (err.empty()) err = first;
        stop = true;
      }
    }
    running--;
  };
  std::vector<std::thread> th;
  try { for (unsigned i = 0; i < QD; i++) th.emplace_back(work); }
  catch (...) { running -= QD - (unsigned)th.size(); if (th.empty()) fail(0, "thread"); }
  for (unsigned t = 0; running; t++) {
    if (t % 10 == 0 && !stop && !progress(written)) {
      std::lock_guard<std::mutex> g(mx);
      if (err.empty()) err = L("cancelled", "abgebrochen");
      stop = true;
    }
    sleep_ms(100);
  }
  for (auto & t : th) t.join();
  progress(written);
  // Flush the drive's write cache: zeros in volatile RAM do not count
  if (fsync(f) && err.empty()) err = std::string("fsync: ") + err_str(errno);
  munmap(buf, BS);
  close(f);
  done = written;
  bad = repair.bad();
  const bool ok = err.empty();
  if (ok) err = first;
  return ok;
}

// ---------------------------------------------------------------------------
// Sleep

static bool write_sys(const std::string & path, const std::string & v)
{
  int f = open(path.c_str(), O_WRONLY | O_CLOEXEC);
  if (f < 0) return false;
  bool ok = write(f, v.data(), v.size()) == (ssize_t)v.size();
  int e = errno;
  close(f);
  errno = e;
  return ok;
}

// Only ports with a link but without a working drive: their link is reset, others are untouched
bool os_rescan_sata()
{
  if (test_root) return false;
  bool done = false;
  std::set<std::string> ok;                          // "ata5" with a drive that answers
  for (const auto & n : drive_names()) {
    if (!read_num("/sys/block/" + n + "/size")) continue;
    for (const auto & p : split(resolve("/sys/block/" + n), '/')) if (p.rfind("ata", 0) == 0) ok.insert(p);
  }
  for (const auto & h : list_dir("/sys/class/scsi_host")) {
    std::string path = resolve("/sys/class/scsi_host/" + h), port;
    for (const auto & p : split(path, '/')) if (p.rfind("ata", 0) == 0) port = p;
    if (port.empty() || ok.count(port)) continue;
    std::string link = "/sys/class/ata_link/link" + port.substr(3) + "/sata_spd";
    if (read_line(link).find("Gbps") == std::string::npos) continue;           // nothing connected
    // An optical drive is a working device as well
    bool other = false;
    for (const auto & t : list_dir("/sys/class/scsi_device"))
      if (h == "host" + t.substr(0, t.find(':')) && read_line("/sys/class/scsi_device/" + t + "/device/type") != "0") other = true;
    if (!other && write_sys("/sys/class/scsi_host/" + h + "/scan", "- - -")) done = true;
  }
  return done;
}

static double clock_s(clockid_t c)
{
  timespec t{};
  clock_gettime(c, &t);
  return (double)t.tv_sec + t.tv_nsec / 1e9;
}

bool os_sleep_wake(unsigned seconds, SleepResult & r)
{
  std::string & err = r.err;
  if (test_root) { err = "test"; return false; }
  if (read_line("/sys/power/state").find("mem") == std::string::npos) { err = L("the computer does not support sleep", "der Rechner unterstützt keinen Energiesparmodus"); return false; }
  std::string ms = read_line("/sys/power/mem_sleep");
  if (ms.find("deep") == std::string::npos) {
    err = L("the computer only supports a light sleep (s2idle) that does not cut the power of the drives", "der Rechner unterstützt nur einen leichten Schlaf (s2idle), der die Laufwerke nicht stromlos schaltet");
    return false;
  }
  const std::string alarm = "/sys/class/rtc/rtc0/wakealarm";
  sync();                                // may take long; the alarm must not run out before the sleep
  write_sys(alarm, "0");
  if (!write_sys(alarm, "+" + std::to_string(seconds))) { err = "wakealarm: " + err_str(errno); return false; }
  // CLOCK_BOOTTIME keeps counting while the computer sleeps, CLOCK_MONOTONIC sleeps along with it:
  // the difference is exactly the nap
  const double boot0 = clock_s(CLOCK_BOOTTIME), mono0 = clock_s(CLOCK_MONOTONIC);
  const bool was_deep = ms.find("[deep]") != std::string::npos;
  bool ok = write_sys("/sys/power/mem_sleep", "deep") && write_sys("/sys/power/state", "mem");   // returns after waking up
  if (!ok) err = err_str(errno);
  const double total = clock_s(CLOCK_BOOTTIME) - boot0;
  r.slept = total - (clock_s(CLOCK_MONOTONIC) - mono0);
  r.early = ok && total < seconds - 1.0;   // the RTC only knows whole seconds
  if (!was_deep) write_sys("/sys/power/mem_sleep", "s2idle");
  write_sys(alarm, "0");
  return ok;
}

// No automatic standby during long operations: a helper process holds an inhibitor of systemd
// and ends a few seconds after NoBitsLeft
static pid_t g_inhibit = 0;
// A socket without a file, which goes away together with us
static socklen_t finishing_address(sockaddr_un & a)
{
  static const char NAME[] = "fixsomebits.NoBitsLeft.finishing";
  memset(&a, 0, sizeof(a));
  a.sun_family = AF_UNIX;
  memcpy(a.sun_path + 1, NAME, sizeof(NAME) - 1);
  return (socklen_t)(offsetof(sockaddr_un, sun_path) + sizeof(NAME));
}
void os_finishing()
{
  sockaddr_un a;
  const socklen_t n = finishing_address(a);
  const int s = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
  if (s >= 0 && (bind(s, (sockaddr *)&a, n) || listen(s, 16))) close(s);
}
bool os_finishing_elsewhere()
{
  sockaddr_un a;
  const socklen_t n = finishing_address(a);
  const int s = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
  if (s < 0) return false;
  ucred who{};
  socklen_t len = sizeof(who);
  const bool r = !connect(s, (sockaddr *)&a, n) && !getsockopt(s, SOL_SOCKET, SO_PEERCRED, &who, &len) && !who.uid;      // only root erases drives
  close(s);
  return r;
}

void os_autoplay_pause() {}
void os_autoplay_resume() {}
void os_autoplay_repair() {}
void os_power_repair() {}

void os_keep_awake()
{
  if (test_root || access("/run/systemd/system", F_OK)) return;
  const std::string cmd = "while kill -0 " + std::to_string(getpid()) + " 2>/dev/null; do sleep 2; done";
  if (g_inhibit > 0) return;
  g_inhibit = fork();
  if (g_inhibit) return;
  setsid();                                   // Ctrl+C must not end it
  int n = open("/dev/null", O_RDWR);
  if (n >= 0) { dup2(n, 0); dup2(n, 1); dup2(n, 2); }
  execlp("systemd-inhibit", "systemd-inhibit", "--what=sleep:idle", "--who=NoBitsLeft", "--why=Erasing drives", "--mode=block",
         "sh", "-c", cmd.c_str(), (char *)nullptr);
  _exit(0);
}
void os_allow_sleep()
{
  if (g_inhibit <= 0) return;
  kill(-g_inhibit, SIGTERM);              // setsid() made it the leader of its own process group
  kill(g_inhibit, SIGTERM);
  waitpid(g_inhibit, nullptr, 0);
  g_inhibit = 0;
}

} // namespace nbl

int main(int argc, char ** argv)
{
  signal(SIGPIPE, SIG_IGN);     // "NoBitsLeft erase ... | tee log": the end of tee must not end an erase
  return nbl::program_main(std::vector<std::string>(argv + 1, argv + argc));
}
