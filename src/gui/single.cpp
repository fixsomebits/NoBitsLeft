// SPDX-License-Identifier: GPL-3.0-or-later
// NoBitsLeft GUI - one window is enough
// Copyright (c) 2026 Markus Debus
#include "single.h"
#include <string>
#include <thread>
#ifdef _WIN32
#include <windows.h>
#include <sddl.h>
#else
#include <algorithm>
#include <cerrno>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#endif

namespace gui {

static std::thread g_thread;

#ifdef _WIN32

// An event, one per session. Everybody may set it: the running window is an administrator, the one who
// knocks usually is not yet
static const wchar_t NAME[] = L"Local\\fixsomebits.NoBitsLeftGUI";
static HANDLE g_knock = nullptr, g_quit = nullptr;

bool wake_other()
{
  HANDLE h = OpenEventW(EVENT_MODIFY_STATE, FALSE, NAME);
  if (!h) return false;                                  // also if there is something else with this name
  // Windows lets only the program that was just started by the user move windows to the front: pass that on
  AllowSetForegroundWindow(ASFW_ANY);
  SetEvent(h);
  CloseHandle(h);
  return true;
}

bool claim_single(std::function<void()> wake)
{
  SECURITY_ATTRIBUTES sa{};
  sa.nLength = sizeof(sa);
  // Everyone may open and set it, also without administrator rights ("ML": otherwise Windows says no to them)
  ConvertStringSecurityDescriptorToSecurityDescriptorW(L"D:(A;;0x100002;;;WD)(A;;GA;;;OW)S:(ML;;NW;;;LW)", SDDL_REVISION_1, &sa.lpSecurityDescriptor, nullptr);
  HANDLE h = CreateEventW(sa.lpSecurityDescriptor ? &sa : nullptr, FALSE, FALSE, NAME);
  const DWORD e = GetLastError();
  if (sa.lpSecurityDescriptor) LocalFree(sa.lpSecurityDescriptor);
  if (!h) return true;                                   // better two windows than none
  if (e == ERROR_ALREADY_EXISTS) {
    CloseHandle(h);
    return !wake_other();
  }
  g_knock = h;
  g_quit = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  g_thread = std::thread([wake] {
    const HANDLE w[] = { g_quit, g_knock };
    while (WaitForMultipleObjects(2, w, FALSE, INFINITE) == WAIT_OBJECT_0 + 1) wake();
  });
  return true;
}

void release_single()
{
  if (!g_thread.joinable()) return;
  SetEvent(g_quit);
  g_thread.join();
  CloseHandle(g_knock);
  CloseHandle(g_quit);
}

#else

// A socket without a file: it disappears together with the program, also after a crash. One per display
static int g_socket = -1;

static socklen_t address(sockaddr_un & a)
{
  const char * d = getenv("WAYLAND_DISPLAY"), * x = getenv("DISPLAY");
  const std::string n = std::string("fixsomebits.NoBitsLeftGUI.") + (x && *x ? x : d ? d : "");
  memset(&a, 0, sizeof(a));
  a.sun_family = AF_UNIX;
  const size_t len = std::min(n.size(), sizeof(a.sun_path) - 1);
  memcpy(a.sun_path + 1, n.data(), len);                 // begins with a zero byte: no file
  return (socklen_t)(offsetof(sockaddr_un, sun_path) + 1 + len);
}

bool wake_other()
{
  sockaddr_un a;
  const socklen_t n = address(a);
  const int s = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
  if (s < 0) return false;
  bool ok = !connect(s, (sockaddr *)&a, n);
  // The name is free for all. Only believe ourselves and root, or anybody could keep the window from opening
  ucred who{};
  socklen_t len = sizeof(who);
  if (ok) ok = !getsockopt(s, SOL_SOCKET, SO_PEERCRED, &who, &len) && (who.uid == getuid() || !who.uid || (!getuid() && getenv("SUDO_UID") && who.uid == (uid_t)atol(getenv("SUDO_UID"))));
  close(s);
  return ok;
}

bool claim_single(std::function<void()> wake)
{
  sockaddr_un a;
  const socklen_t n = address(a);
  const int s = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
  if (s < 0) return true;                                // better two windows than none
  if (bind(s, (sockaddr *)&a, n) || listen(s, 4)) {
    close(s);
    return !wake_other();
  }
  g_socket = s;
  g_thread = std::thread([wake, s] {
    for (;;) {
      const int c = accept4(s, nullptr, nullptr, SOCK_CLOEXEC);
      if (c < 0 && (errno == EINTR || errno == ECONNABORTED)) continue;
      if (c < 0) return;
      close(c);
      wake();
    }
  });
  return true;
}

void release_single()
{
  if (!g_thread.joinable()) return;
  shutdown(g_socket, SHUT_RDWR);
  g_thread.join();
  close(g_socket);
}

#endif

} // namespace gui
