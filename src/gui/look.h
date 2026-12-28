// SPDX-License-Identifier: GPL-3.0-or-later
// NoBitsLeft GUI - everything that is only there because it looks good
// Copyright (c) 2026 Markus Debus
#pragma once
#include <string>
#include <vector>
#include <wx/wx.h>
#include <wx/bmpbndl.h>
#include <wx/dataview.h>
#include <wx/timer.h>

namespace gui {

bool dark();                              // is the window dark at the moment?
wxColour accent();
// Icons: refresh, all, none, check, erase, stop, report, nvme, ssd, hdd, usb, help, good, bad, unproven
wxBitmapBundle icon(const char * name, int size, const wxColour & colour = wxColour());
wxBitmapBundle smash_picture(const wxSize & size);      // for the last warning
wxBitmapBundle done_picture(char kind, const wxSize & size);  // for the end: g good, u unproven, b bad

// The header: a field of bits. While drives are erased, the bits disappear from left to right,
// and at the end there are, well, no bits left
class Hero : public wxPanel {
public:
  enum Mode { Idle, Erasing, Checking, Finished };
  explicit Hero(wxWindow * parent);
  void set(Mode m, double progress, const wxString & line, const wxString & big);
  void animate(bool on);
private:
  Mode mode_ = Idle;
  double p_ = 0, shown_ = 0;              // shown_ follows p_ smoothly
  bool on_ = true;
  int cols_ = 0, rows_ = 0, frame_ = 0;
  wxString line_, big_;
  wxTimer timer_;
  std::vector<unsigned char> bits_, noise_;
  void resize_field();
  unsigned char look(int x, int y, double where) const;
  void draw_field(bool show);
  wxBitmap field_, logo_;                // the bits without the text on top; the scaled logo
  std::vector<unsigned char> looks_;     // what field_ shows, see look()
  void tick();
  void paint();
};

// The top of a dialog: what this is about, in a colour that says how serious it is
class Banner : public wxPanel {
public:
  enum Kind { Erase, Check, Cancel };
  // width: of the dialog; the text is wrapped to it. big: a number on the right, may be empty
  Banner(wxWindow * parent, Kind k, const wxString & title, const wxString & text, const wxString & big, int width);
private:
  Kind kind_;
  wxString title_, text_, big_;
  wxBitmap field_;                       // background with the bits
  void paint();
};

// Connection as a coloured badge. Value: text
class BadgeRenderer : public wxDataViewCustomRenderer {
public:
  BadgeRenderer() : wxDataViewCustomRenderer("string", wxDATAVIEW_CELL_INERT, wxALIGN_LEFT) {}
  bool Render(wxRect r, wxDC * dc, int state) override;
  wxSize GetSize() const override;
  bool SetValue(const wxVariant & v) override { t_ = v.GetString(); return true; }
  bool GetValue(wxVariant & v) const override { v = t_; return true; }
private:
  wxString t_;
};

// Status with a coloured dot. Value: one character for the kind, then the text
//   r ready, l locked, f frozen, q queued, w working, g good, b bad, n neutral
class StatusRenderer : public wxDataViewCustomRenderer {
public:
  StatusRenderer() : wxDataViewCustomRenderer("string", wxDATAVIEW_CELL_INERT, wxALIGN_LEFT) {}
  bool Render(wxRect r, wxDC * dc, int state) override;
  wxSize GetSize() const override;
  bool SetValue(const wxVariant & v) override { t_ = v.GetString(); return true; }
  bool GetValue(wxVariant & v) const override { v = t_; return true; }
private:
  wxString t_;
};

// Progress. Value: percent; -1: busy, but the drive does not tell how far it is
class BarRenderer : public wxDataViewCustomRenderer {
public:
  BarRenderer() : wxDataViewCustomRenderer("long", wxDATAVIEW_CELL_INERT, wxALIGN_LEFT) {}
  bool Render(wxRect r, wxDC * dc, int state) override;
  wxSize GetSize() const override;
  bool SetValue(const wxVariant & v) override { p_ = v.GetLong(); return true; }
  bool GetValue(wxVariant & v) const override { v = p_; return true; }
private:
  long p_ = 0;
};

} // namespace gui
