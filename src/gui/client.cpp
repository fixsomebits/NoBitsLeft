// SPDX-License-Identifier: GPL-3.0-or-later
// NoBitsLeft GUI - connection to the command line program
// Copyright (c) 2026 Markus Debus
#include "client.h"
#include "lang.h"
#include <algorithm>
#include <wx/filename.h>
#include <wx/stdpaths.h>
#include <wx/stream.h>
#include <wx/utils.h>
#ifndef _WIN32
#include <unistd.h>
#endif

namespace gui {

wxString cli_path()
{
  wxFileName f(wxStandardPaths::Get().GetExecutablePath());
#ifdef _WIN32
  f.SetFullName("NoBitsLeft.exe");
#else
  f.SetFullName("NoBitsLeft");
#endif
  return f.GetFullPath();
}

Client::Client()
{
  timer_.SetOwner(this);
  Bind(wxEVT_TIMER, [this](wxTimerEvent &) { poll(); });
}

Client::~Client() { close(); }

bool Client::start(bool demo, const std::string & lang, wxString & err)
{
  if (proc_) return true;
  const wxString exe = cli_path();
  if (!wxFileName::FileExists(exe)) { err = tr("err.no_cli", { exe }); return false; }
  std::vector<wxString> a;
#ifndef _WIN32
  if (!demo && geteuid() != 0) {
    if (!wxFileName::FileExists("/usr/bin/pkexec") && !wxFileName::FileExists("/bin/pkexec")) { err = tr("err.no_pkexec"); return false; }
    a.push_back("pkexec");
  }
#endif
  a.push_back(exe);
  a.push_back("serve");
  if (demo) a.push_back("--demo");
  a.push_back("--lang");
  a.push_back(lang);
  std::vector<const wchar_t *> av;
  std::vector<std::wstring> keep;
  for (const auto & x : a) keep.push_back(x.ToStdWstring());
  for (const auto & x : keep) av.push_back(x.c_str());
  av.push_back(nullptr);
  buf_.clear();
  out_.clear();
  err_.clear();
  proc_ = new Proc(this);
  if (wxExecute(av.data(), wxEXEC_ASYNC | wxEXEC_HIDE_CONSOLE, proc_) <= 0) {
    delete proc_;
    proc_ = nullptr;
    err = tr("err.start", { exe });
    return false;
  }
  timer_.Start(100);
  return true;
}

bool Client::send(const json & j)
{
  if (!proc_ || !proc_->GetOutputStream()) return false;
  out_ += j.dump(-1, ' ', false, json::error_handler_t::replace) + "\n";
  flush();
  return true;
}

// The pipe to the program is small on Windows (4 KB) and does not wait: what does not fit is simply
// not written. So: small bites, and the timer brings the rest
void Client::flush()
{
  while (proc_ && proc_->GetOutputStream() && !out_.empty()) {
    wxOutputStream * o = proc_->GetOutputStream();
    o->Reset();
    const size_t n = o->Write(out_.data(), std::min<size_t>(out_.size(), 1024)).LastWrite();
    if (!n) break;
    out_.erase(0, n);
  }
}

void Client::close()
{
  timer_.Stop();
  if (!proc_) return;
  Proc * p = proc_;
  proc_ = nullptr;
  p->c = nullptr;
  p->CloseOutput();
  p->Detach();
}

void Client::poll()
{
  if (!proc_) return;
  flush();
  char b[65536];
  for (int i = 0; i < 64 && proc_ && proc_->IsInputAvailable(); i++) {
    size_t n = proc_->GetInputStream()->Read(b, sizeof(b)).LastRead();
    if (!n) break;
    buf_.append(b, n);
  }
  while (proc_ && proc_->IsErrorAvailable()) {
    size_t n = proc_->GetErrorStream()->Read(b, sizeof(b)).LastRead();
    if (!n) break;
    if (err_.size() < 4000) err_.append(b, n);
  }
  // Whole lines only. The handler may open a dialog, and a dialog lets this timer fire again:
  // so take each line out of the buffer before handing it over
  for (size_t e; (e = buf_.find('\n')) != std::string::npos;) {
    std::string line = buf_.substr(0, e);
    buf_.erase(0, e + 1);
    json j = json::parse(line, nullptr, false);
    if (j.is_object() && j.contains("event") && on_event) on_event(j);
  }
}

void Client::Proc::OnTerminate(int, int status)
{
  if (c) {
    c->poll();
  }
  if (c) {                                // poll() may have closed the connection
    c->timer_.Stop();
    c->proc_ = nullptr;
    wxString why = wxString::FromUTF8(c->err_.c_str()).Trim();
    // pkexec: 126 = dialog dismissed, 127 = not authorised
    if (status == 126 || status == 127) why = tr("err.not_authorised");
    else why = tr("err.ended", { wxString::Format("%d", status) }) + (why.empty() ? "" : "\n" + why);
    if (c->on_end) c->on_end(why);
  }
  delete this;
}

} // namespace gui
