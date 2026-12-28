// SPDX-License-Identifier: GPL-3.0-or-later
// NoBitsLeft GUI - connection to the command line program
// Copyright (c) 2026 Markus Debus
#pragma once
#include "../third_party/json.hpp"
#include <functional>
#include <string>
#include <wx/process.h>
#include <wx/timer.h>

namespace gui {

using json = nlohmann::json;

// Starts "NoBitsLeft serve" once and keeps it: on Linux the password is asked only one time, and
// the part of the software that needs root rights is not the part with the colourful buttons
class Client : public wxEvtHandler {
public:
  std::function<void(const json &)> on_event;
  std::function<void(const wxString & why)> on_end;     // the program has ended although nobody asked it to

  Client();
  ~Client() override;
  bool start(bool demo, const std::string & lang, wxString & err);
  bool running() const { return proc_ != nullptr; }
  bool send(const json & j);
  void close();                                          // closes its stdin: it finishes its work, then ends

private:
  struct Proc : wxProcess {
    Client * c;
    explicit Proc(Client * x) : wxProcess(wxPROCESS_REDIRECT), c(x) {}
    void OnTerminate(int, int status) override;
  };
  Proc * proc_ = nullptr;
  wxTimer timer_;
  std::string buf_, err_, out_;
  void poll();
  void flush();
};

wxString cli_path();                                     // next to the GUI program

} // namespace gui
