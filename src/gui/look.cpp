// SPDX-License-Identifier: GPL-3.0-or-later
// NoBitsLeft GUI - looks
// Copyright (c) 2026 Markus Debus
#include "look.h"
#include <wx/app.h>
#include <wx/dcmemory.h>
#ifdef _WIN32
#include <wx/msw/uxtheme.h>
#endif
#include "../common.h"
#include "icon.h"
#include <algorithm>
#include <map>
#include <memory>
#include <random>
#include <wx/dcbuffer.h>
#include <wx/graphics.h>
#include <wx/mstream.h>

namespace gui {

bool dark() { return wxSystemSettings::GetAppearance().IsDark(); }
wxColour accent() { return dark() ? wxColour(70, 215, 195) : wxColour(0, 130, 125); }

// 24 x 24, drawn with a pen of two pixels; C is replaced by the colour
static const std::map<std::string, const char *> SVG = {
  { "refresh", "<path d='M20 11a8 8 0 1 0-2.3 6.6M20 4v7h-7'/>" },
  { "undo", "<path d='M9 4L4 9l5 5M4 9h10a5.5 5.5 0 0 1 0 11H8'/>" },
  { "all", "<rect x='3' y='3' width='18' height='18' rx='4'/><path d='M7.5 12.5l3 3 6-7'/>" },
  { "none", "<rect x='3' y='3' width='18' height='18' rx='4'/>" },
  { "scan", "<path d='M2.5 12.5h4.5l2.5-7 4.5 13 2.5-6h5'/>" },
  { "check", "<circle cx='10.5' cy='10.5' r='6.5'/><path d='M15.5 15.5L21 21'/>" },
  { "erase", "<path d='M4 7h16M9 7V4h6v3M6 7l1 13h10l1-13M10 11v5M14 11v5'/>" },
  { "stop", "<circle cx='12' cy='12' r='9'/><path d='M9 9l6 6M15 9l-6 6'/>" },
  { "report", "<path d='M6 3h8l4 4v14H6zM9 11h6M9 15h6'/>" },
  { "good", "<path d='M4 13l5 6L20 5'/>" },
  { "bad", "<path d='M5 5l14 14M19 5L5 19'/>" },
  { "unproven", "<path d='M7 8Q7 3 12 3T17 8Q17 11 12 14V15M12 20v1'/>" },
  { "help", "<circle cx='12' cy='12' r='9'/><path d='M9.3 9.3a2.8 2.8 0 1 1 4 2.6c-.9.5-1.3 1-1.3 2M12 17v.1'/>" },
  { "nvme", "<rect x='2' y='8' width='20' height='8' rx='1.5'/><path d='M6 8v3M9 8v3M13 11h5v2h-5z'/>" },
  { "ssd", "<rect x='4' y='3' width='16' height='18' rx='2'/><path d='M8 8h8M8 12h5M8 17h8'/>" },
  { "hdd", "<rect x='4' y='3' width='16' height='18' rx='2'/><circle cx='12' cy='10' r='4.5'/><path d='M12 10l-4 7'/>" },
  { "usb", "<rect x='7' y='9' width='10' height='12' rx='2'/><path d='M9 9V3h6v6M11 5.5v1M13 5.5v1'/>" },
};

wxBitmapBundle icon(const char * name, int size, const wxColour & colour)
{
  auto i = SVG.find(name);
  if (i == SVG.end()) return wxBitmapBundle();
  const wxColour c = colour.IsOk() ? colour : wxSystemSettings::GetColour(wxSYS_COLOUR_WINDOWTEXT);
  const std::string s = "<svg xmlns='http://www.w3.org/2000/svg' width='24' height='24' viewBox='0 0 24 24' fill='none' stroke='" +
                        std::string(c.GetAsString(wxC2S_HTML_SYNTAX).utf8_str()) + "' stroke-width='2' stroke-linecap='round' stroke-linejoin='round'>" + i->second + "</svg>";
  return wxBitmapBundle::FromSVG(s.c_str(), wxSize(size, size));
}

// A sledgehammer meets a drive. Bits leave the building
wxBitmapBundle smash_picture(const wxSize & size)
{
  static const char * const PIC = R"SVG(<svg xmlns='http://www.w3.org/2000/svg' width='220' height='300' viewBox='0 0 220 300'>
<path d='M110 122L122 88 134 118 166 96 154 130 196 128 162 150 200 172 150 170 110 178 70 170 20 172 58 150 24 128 66 130 54 96 86 118 98 88Z' fill='#ffd23f'/>
<path d='M110 134L119 112 128 132 148 120 141 141 168 144 144 156 110 168 76 156 52 144 79 141 72 120 92 132 101 112Z' fill='#fff6cf'/>
<g transform='rotate(-13 60 225)'><path d='M22 176H92L82 196 98 214 80 236 96 256 88 276H22Q12 276 12 266V186Q12 176 22 176Z' fill='#26323d' stroke='#0c1116' stroke-width='4'/>
<rect x='24' y='192' width='42' height='30' rx='3' fill='#50e6cd'/><rect x='24' y='234' width='22' height='22' rx='2' fill='#5b6b78'/><rect x='52' y='234' width='16' height='22' rx='2' fill='#5b6b78'/></g>
<g transform='rotate(13 160 225)'><path d='M112 176H198Q208 176 208 186V266Q208 276 198 276H108L116 256 100 236 118 214 102 196Z' fill='#26323d' stroke='#0c1116' stroke-width='4'/>
<rect x='138' y='192' width='56' height='14' rx='2' fill='#5b6b78'/><rect x='138' y='214' width='26' height='26' rx='2' fill='#5b6b78'/><rect x='170' y='214' width='24' height='26' rx='2' fill='#5b6b78'/>
<rect x='138' y='252' width='56' height='8' rx='2' fill='#ffd23f'/></g>
<g transform='rotate(-24 110 90)'><rect x='101' y='-14' width='18' height='86' fill='#b9773c' stroke='#3a200c' stroke-width='4'/>
<rect x='54' y='64' width='112' height='56' rx='8' fill='#c9d3da' stroke='#0c1116' stroke-width='5'/><rect x='54' y='64' width='20' height='56' rx='7' fill='#8f9da7' stroke='#0c1116' stroke-width='5'/>
<rect x='146' y='64' width='20' height='56' rx='7' fill='#8f9da7' stroke='#0c1116' stroke-width='5'/><rect x='82' y='72' width='56' height='9' rx='4' fill='#f2f6f8'/></g>
<g stroke='#ffffff' stroke-width='4' fill='none' stroke-linecap='round'><path d='M16 84v18M34 58v14M204 82v18M190 52v14M12 140v10M210 138v10'/><rect x='8' y='50' width='11' height='17' rx='5'/><rect x='196' y='106' width='11' height='17' rx='5'/><rect x='26' y='104' width='10' height='15' rx='5'/></g>
</svg>)SVG";
  return wxBitmapBundle::FromSVG(PIC, size);
}

// The same drive a little later: clean, shiny and without a single one left. Or with a question
wxBitmapBundle done_picture(char kind, const wxSize & size)
{
  std::string s = R"SVG(<svg xmlns='http://www.w3.org/2000/svg' width='180' height='220' viewBox='0 0 180 220'>
<rect x='34' y='66' width='112' height='140' rx='12' fill='#26323d' stroke='#0c1116' stroke-width='4'/>
<rect x='46' y='78' width='88' height='92' rx='6' fill='#33434f'/>
<path d='M58 206V190M70 206V190M82 206V190M98 206V190M110 206V190M122 206V190' stroke='#ffd23f' stroke-width='5'/>)SVG";
  if (kind == 'g') s += R"SVG(<circle cx='90' cy='124' r='33' fill='#50e6cd'/>
<path d='M74 125L86 137 108 112' fill='none' stroke='#0d1420' stroke-width='9' stroke-linecap='round' stroke-linejoin='round'/>
<g fill='#ffffff'><path d='M152 40L156 53 169 57 156 61 152 74 148 61 135 57 148 53Z'/><path d='M26 92L29 101 38 104 29 107 26 116 23 107 14 104 23 101Z'/><path d='M160 128L162 134 168 136 162 138 160 144 158 138 152 136 158 134Z'/></g>
<g stroke='#50e6cd' stroke-width='4' fill='none'><rect x='50' y='36' width='11' height='17' rx='5'/><rect x='82' y='18' width='11' height='17' rx='5' opacity='.7'/><rect x='108' y='38' width='10' height='15' rx='5' opacity='.5'/><rect x='58' y='6' width='8' height='12' rx='4' opacity='.35'/></g>)SVG";
  else if (kind == 'u') s += R"SVG(<circle cx='90' cy='124' r='33' fill='#ffd23f'/>
<path d='M80 116Q80 106 90 106T100 116Q100 122 90 127V131' fill='none' stroke='#0d1420' stroke-width='7' stroke-linecap='round' stroke-linejoin='round'/><circle cx='90' cy='143' r='4.5' fill='#0d1420'/>)SVG";
  else s += R"SVG(<circle cx='90' cy='124' r='33' fill='#ff6b5e'/>
<path d='M78 112L102 136M102 112L78 136' fill='none' stroke='#ffffff' stroke-width='9' stroke-linecap='round'/>
<g stroke='#ffffff' stroke-width='4' fill='none' stroke-linecap='round'><path d='M58 34v15M112 26v15'/><rect x='80' y='32' width='11' height='17' rx='5'/></g>)SVG";
  s += "</svg>";
  return wxBitmapBundle::FromSVG(s.c_str(), size);
}

// ---------------------------------------------------------------------------
// Header

static const wxColour NIGHT(13, 20, 32), NIGHT2(18, 44, 56), TEAL(80, 230, 205), WHITE(235, 245, 248), GREY(140, 160, 172);

static wxColour mix(const wxColour & a, const wxColour & b, double t)
{
  t = std::max(0.0, std::min(1.0, t));
  auto f = [t](int x, int y) { return (unsigned char)(x + (y - x) * t + 0.5); };
  return wxColour(f(a.Red(), b.Red()), f(a.Green(), b.Green()), f(a.Blue(), b.Blue()));
}

// Quality of randomness: enough for decoration. Please do not erase drives with it
static unsigned rnd() { static std::minstd_rand g(20261225u); return (unsigned)g(); }

Hero::Hero(wxWindow * parent) : wxPanel(parent)
{
  SetBackgroundStyle(wxBG_STYLE_PAINT);
  SetMinSize(FromDIP(wxSize(-1, 84)));
  timer_.SetOwner(this);
  Bind(wxEVT_TIMER, [this](wxTimerEvent &) { tick(); });
  Bind(wxEVT_PAINT, [this](wxPaintEvent &) { paint(); });
  Bind(wxEVT_SIZE, [this](wxSizeEvent & e) { resize_field(); Refresh(false); e.Skip(); });
}

void Hero::animate(bool on)
{
  on_ = on;
  if (on) timer_.Start(mode_ == Erasing || mode_ == Checking ? 90 : 400);
  else timer_.Stop();
  if (!on) shown_ = p_;
  draw_field(false);
  Refresh(false);
}

void Hero::set(Mode m, double progress, const wxString & line, const wxString & big)
{
  const bool other = m != mode_;
  if (m == mode_ && progress == p_ && line == line_ && big == big_) return;
  if (other && (m == Erasing || m == Checking)) shown_ = 0;
  mode_ = m;
  p_ = m == Finished ? 1 : progress;
  if (m == Idle) shown_ = p_ = 0;
  line_ = line;
  big_ = big;
  if (other) animate(on_);
  if (!on_) shown_ = p_;
  draw_field(false);
  Refresh(false);
}

void Hero::resize_field()
{
  const wxSize s = ToDIP(GetClientSize());
  cols_ = std::max(1, s.x / 11);
  rows_ = std::max(1, s.y / 14);
  const size_t n = (size_t)(cols_ * rows_);
  while (bits_.size() < n) { bits_.push_back((unsigned char)(rnd() >> 7 & 1)); noise_.push_back((unsigned char)(rnd() >> 5)); }
  field_ = wxBitmap();                                        // drawn again when it is needed
}

void Hero::tick()
{
  if (!IsShownOnScreen()) return;
#ifdef _WIN32
  if (::GetCapture()) return;                                 // an open drop-down list or a dragged splitter comes first
#endif
  // Nobody watches the header of a window in the background
  if (mode_ != Erasing && mode_ != Checking && !wxTheApp->IsActive()) return;
  frame_++;
  shown_ += (p_ - shown_) * 0.15;
  for (size_t i = 0; i < bits_.size() / 60 + 1; i++) { size_t k = rnd() % bits_.size(); bits_[k] ^= 1; }   // bit rot
  draw_field(true);
}

// How a cell looks right now, in one number: 0-23 brightness, 24 a dot; plus 32 if the bit is set
unsigned char Hero::look(int x, int y, double where) const
{
  const size_t k = (size_t)(y * cols_ + x);
  double light = 0.16 + noise_[k] / 255.0 * 0.22;
  if (mode_ == Erasing || mode_ == Finished) {
    // Every bit has its own moment to go, with a bit of noise, so that the front looks alive
    const double t = where * 0.85 + noise_[k] / 255.0 * 0.13, d = t - shown_;
    if (d < 0) return 24;
    light = d < 0.05 ? 1.0 - d * 12 : 0.42 + noise_[k] / 255.0 * 0.25;
  } else if (mode_ == Checking) {
    const double sweep = frame_ % 60 / 50.0, d = sweep - where;
    light = d >= 0 && d < 0.18 ? 0.95 - d * 4 : 0.22;
  }
  return (unsigned char)(std::max(0, std::min(23, (int)(light * 23 + 0.5))) | (bits_[k] ? 32 : 0));
}

// The field of bits lives in a bitmap. Only cells that look different than last time are drawn, and
// only they are sent to the screen: a few dozen pixels per tick instead of the whole header, which
// slow graphics and remote control software appreciate very much
void Hero::draw_field(bool show)
{
  const wxSize s = GetClientSize();
  if (s.x < 1 || s.y < 1) return;
  if (bits_.empty()) resize_field();
  const bool fresh = !field_.IsOk() || field_.GetLogicalSize() != s;
  if (fresh) { field_ = wxBitmap(); field_.CreateWithLogicalSize(s, GetContentScaleFactor(), 24); looks_.assign((size_t)(cols_ * rows_), 255); }
  wxMemoryDC dc(field_);
  if (fresh) dc.GradientFillLinear(wxRect(s), NIGHT, NIGHT2, wxEAST);
  const int cw = FromDIP(11), ch = FromDIP(14), left = FromDIP(430), ox = FromDIP(4), oy = FromDIP(1);
  dc.SetFont(wxFont(wxFontInfo(FromDIP(wxSize(0, 11))).Family(wxFONTFAMILY_TELETYPE)));
  dc.SetBackgroundMode(wxTRANSPARENT);
  dc.SetPen(*wxTRANSPARENT_PEN);
  for (int x = 0; x < cols_; x++) {
    const int px = x * cw + ox;
    if (px < left) continue;                                  // the text lives there
    const wxColour base = mix(NIGHT, NIGHT2, (double)px / s.x);
    const double where = (double)(px - left) / std::max(1, s.x - left), fade = std::min(1.0, where * 6);   // comes out of the dark next to the text
    for (int y = 0; y < rows_; y++) {
      unsigned char & old = looks_[(size_t)(y * cols_ + x)];
      const unsigned char now = look(x, y, where);
      if (now == old) continue;
      old = now;
      const wxRect cell(px, y * ch + oy, cw, ch);
      if (!fresh) { dc.SetBrush(wxBrush(base)); dc.DrawRectangle(cell); }
      if ((now & 31) == 24) {
        const int q = FromDIP(2);
        dc.SetBrush(wxBrush(mix(base, TEAL, 0.20 * fade)));
        dc.DrawRectangle(px + cw / 3, cell.y + ch / 2, q, q);
      } else {
        const double light = (now & 31) / 23.0;
        dc.SetTextForeground(mix(base, light > 0.9 ? WHITE : TEAL, light * fade));
        dc.DrawText(now & 32 ? "1" : "0", px, cell.y);
      }
      if (show && !fresh) RefreshRect(cell, false);
    }
  }
  if (show && fresh) Refresh(false);
}

void Hero::paint()
{
  wxAutoBufferedPaintDC dc(this);
  const wxSize s = GetClientSize();
  if (!field_.IsOk() || field_.GetLogicalSize() != s) draw_field(false);
  if (field_.IsOk()) dc.DrawBitmap(field_, 0, 0);
  dc.SetBackgroundMode(wxTRANSPARENT);
  const int left = FromDIP(430);

  static const wxImage logo = [] { wxMemoryInputStream m(ICON_PNG, sizeof(ICON_PNG)); return wxImage(m, wxBITMAP_TYPE_PNG); }();
  const int ls = FromDIP(56), m = FromDIP(14);
  if (logo.IsOk() && (!logo_.IsOk() || logo_.GetWidth() != ls)) logo_ = wxBitmap(logo.Scale(ls, ls, wxIMAGE_QUALITY_HIGH));
  if (logo_.IsOk()) dc.DrawBitmap(logo_, m, (s.y - ls) / 2, true);
  const int tx = m * 2 + ls;
  wxFont f = GetFont();
  dc.SetFont(f.Scaled(1.75f).Bold());
  int x = tx;
  const int y = FromDIP(14);
  // No...Bits...Left
  for (const auto & part : { std::make_pair(wxString("No"), WHITE), std::make_pair(wxString("Bits"), TEAL), std::make_pair(wxString("Left"), WHITE) }) {
    dc.SetTextForeground(part.second);
    dc.DrawText(part.first, x, y);
    x += dc.GetTextExtent(part.first).x;
  }
  const int th = dc.GetCharHeight();
  dc.SetFont(f);
  dc.SetTextForeground(GREY);
  dc.DrawText(NBL_VERSION, x + FromDIP(8), y + th - dc.GetCharHeight() - FromDIP(2));
  dc.SetTextForeground(mix(GREY, WHITE, 0.6));
  dc.DrawText(wxControl::Ellipsize(line_, dc, wxELLIPSIZE_END, left + FromDIP(40) - tx), tx, y + th + FromDIP(4));

  if (!big_.empty()) {
    dc.SetFont(f.Scaled(2.2f).Bold());
    const wxSize e = dc.GetTextExtent(big_);
    const wxRect r(s.x - e.x - FromDIP(44), (s.y - e.y) / 2 - FromDIP(6), e.x + FromDIP(28), e.y + FromDIP(12));
    dc.SetBrush(wxBrush(NIGHT));
    dc.SetPen(wxPen(mix(NIGHT, TEAL, 0.6), FromDIP(1)));
    dc.DrawRoundedRectangle(r, FromDIP(8));
    dc.SetTextForeground(TEAL);
    dc.DrawText(big_, r.x + FromDIP(14), r.y + FromDIP(6));
  }
}

// ---------------------------------------------------------------------------
// Cells

// Smooth drawing on whatever DC we get. GTK already paints with a graphics context and lends it to us;
// Windows still lives in GDI and needs one of its own, which must be gone before GDI draws again
class Smooth {
  wxGraphicsContext * g_;
  std::unique_ptr<wxGraphicsContext> own_;
public:
  explicit Smooth(wxDC * dc) : g_(dc->GetGraphicsContext())
  {
    if (!g_) { own_.reset(wxGraphicsContext::CreateFromUnknownDC(*dc)); g_ = own_.get(); }
    if (g_) g_->SetAntialiasMode(wxANTIALIAS_DEFAULT);
  }
  explicit operator bool() const { return g_ != nullptr; }
  wxGraphicsContext * operator->() const { return g_; }
};

static wxColour bus_colour(const wxString & text)
{
  const wxString bus = text.BeforeFirst(' ');      // "NVMe (VMD)" is still an NVMe
  if (bus == "NVMe") return wxColour(108, 92, 220);
  if (bus == "SATA" || bus == "ATA") return wxColour(28, 125, 190);
  if (bus == "USB") return wxColour(205, 110, 25);
  if (bus == "SAS" || bus == "SCSI") return wxColour(25, 135, 95);
  return wxColour(105, 115, 128);
}

// ---------------------------------------------------------------------------
// Banner

static wxString wrapped(const wxDC & dc, const wxString & t, int width)
{
  wxString r;
  for (const wxString & para : wxSplit(t, '\n', 0)) {
    wxString l;
    if (!r.empty()) r += "\n";
    for (const wxString & w : wxSplit(para, ' ', 0)) {
      if (!l.empty() && dc.GetTextExtent(l + " " + w).x > width) { r += l + "\n"; l.clear(); }
      l += (l.empty() ? "" : " ") + w;
    }
    r += l;
  }
  return r;
}

Banner::Banner(wxWindow * parent, Kind k, const wxString & title, const wxString & text, const wxString & big, int width)
  : wxPanel(parent), kind_(k), title_(title), text_(text), big_(big)
{
  SetBackgroundStyle(wxBG_STYLE_PAINT);
  wxClientDC dc(this);
  dc.SetFont(GetFont().Scaled(1.7f).Bold());
  int h = dc.GetCharHeight();
  dc.SetFont(GetFont().Scaled(2.0f).Bold());
  const int right = big_.empty() ? 0 : dc.GetTextExtent(big_).x + FromDIP(60);
  dc.SetFont(GetFont());
  text_ = wrapped(dc, text, width - FromDIP(100) - right);
  h += dc.GetCharHeight() * (int)(text_.Freq('\n') + 1) + FromDIP(36);
  SetMinSize(wxSize(width, std::max(h, FromDIP(84))));
  Bind(wxEVT_PAINT, [this](wxPaintEvent &) { paint(); });
  Bind(wxEVT_SIZE, [this](wxSizeEvent & e) { Refresh(); e.Skip(); });
}

void Banner::paint()
{
  // Left and right end of the background, and the colour of everything that shines
  static const wxColour C[][3] = {
    { wxColour(120, 14, 14), wxColour(190, 34, 26), wxColour(255, 205, 195) },
    { wxColour(13, 27, 42), wxColour(8, 84, 86), wxColour(70, 225, 200) },
    { wxColour(92, 52, 4), wxColour(186, 112, 12), wxColour(255, 224, 150) } };
  static const char * const ICON[] = { "erase", "check", "stop" };
  const wxColour * c = C[kind_];
  wxAutoBufferedPaintDC dc(this);
  const wxSize s = GetClientSize();
  if (s.x < 1 || s.y < 1) return;
  if (!field_.IsOk() || field_.GetLogicalSize() != s) {
    field_.CreateWithDIPSize(ToDIP(s), GetDPIScaleFactor());
    wxMemoryDC m(field_);
    m.GradientFillLinear(wxRect(s), c[0], c[1], wxEAST);
    m.SetFont(wxFont(wxFontInfo(8).Family(wxFONTFAMILY_TELETYPE)));
    m.SetBackgroundMode(wxTRANSPARENT);
    const int w = FromDIP(13), h = FromDIP(14);
    std::minstd_rand rnd(4711);          // the same bits every time, they are not that important
    for (int y = FromDIP(4); y < s.y; y += h)
      for (int x = s.x / 3; x < s.x; x += w) {
        const double p = (double)(x - s.x / 3) / (s.x - s.x / 3);
        const unsigned r = rnd() % 1000;
        if (r > 900 * p) continue;
        m.SetTextForeground(mix(mix(c[0], c[1], (double)x / s.x), c[2], 0.10 + 0.22 * p * (r % 7) / 6));
        m.DrawText(r & 1 ? "1" : "0", x, y);
      }
  }
  dc.DrawBitmap(field_, 0, 0);
  const int d = FromDIP(54), left = FromDIP(18);
  {
    std::unique_ptr<wxGraphicsContext> g(wxGraphicsContext::Create(dc));
    if (g) {
      g->SetBrush(wxBrush(wxColour(c[2].Red(), c[2].Green(), c[2].Blue(), 38)));
      g->SetPen(wxPen(wxColour(c[2].Red(), c[2].Green(), c[2].Blue(), 150), FromDIP(1)));
      g->DrawEllipse(left, (s.y - d) / 2, d, d);
    }
  }
  const wxBitmap ic = icon(ICON[kind_], 30, *wxWHITE).GetBitmapFor(this);
  const wxSize is = ic.GetLogicalSize();
  dc.DrawBitmap(ic, left + (d - is.x) / 2, (s.y - is.y) / 2, true);
  dc.SetBackgroundMode(wxTRANSPARENT);
  const wxFont f = GetFont(), tf = f.Scaled(1.7f).Bold();
  dc.SetFont(tf);
  const int th = dc.GetCharHeight();
  dc.SetFont(f);
  const int lines = (int)text_.Freq('\n') + 1, x = left + d + FromDIP(16);
  int y = (s.y - th - FromDIP(4) - lines * dc.GetCharHeight()) / 2;
  dc.SetFont(tf);
  dc.SetTextForeground(*wxWHITE);
  dc.DrawText(title_, x, y);
  y += th + FromDIP(4);
  dc.SetFont(f);
  dc.SetTextForeground(mix(c[2], *wxWHITE, 0.55));
  for (const wxString & l : wxSplit(text_, '\n', 0)) { dc.DrawText(l, x, y); y += dc.GetCharHeight(); }
  if (big_.empty()) return;
  dc.SetFont(f.Scaled(2.0f).Bold());
  const wxSize e = dc.GetTextExtent(big_);
  const wxRect r(s.x - e.x - FromDIP(42), (s.y - e.y) / 2 - FromDIP(6), e.x + FromDIP(26), e.y + FromDIP(12));
  dc.SetBrush(wxBrush(mix(c[0], *wxBLACK, 0.35)));
  dc.SetPen(wxPen(mix(c[1], c[2], 0.5), FromDIP(1)));
  dc.DrawRoundedRectangle(r, FromDIP(8));
  dc.SetTextForeground(c[2]);
  dc.DrawText(big_, r.x + FromDIP(13), r.y + FromDIP(6));
}

wxSize BadgeRenderer::GetSize() const { return wxSize(GetTextExtent(t_).x + GetView()->FromDIP(16), GetView()->FromDIP(24)); }
bool BadgeRenderer::Render(wxRect r, wxDC * dc, int)
{
  if (t_.empty()) return true;
  wxWindow * w = GetView();
  wxDCFontChanger font(*dc, w->GetFont().Bold().Smaller());      // the next cell wants its own font back
  const wxSize e = dc->GetTextExtent(t_);
  const int h = std::min(r.height - w->FromDIP(2), e.y + w->FromDIP(3)), wd = std::min(r.width, e.x + w->FromDIP(14));
  const int y = r.y + (r.height - h) / 2;
  const wxColour c = GetEnabled() ? bus_colour(t_) : wxColour(130, 136, 144);
  if (Smooth g(dc); g) {
    g->SetBrush(wxBrush(c));
    g->SetPen(*wxTRANSPARENT_PEN);
    g->DrawRoundedRectangle(r.x, y, wd, h, h / 2.0);
  }
  wxDCTextColourChanger ink(*dc, *wxWHITE);
  dc->DrawText(t_, r.x + (wd - e.x) / 2, r.y + (r.height - e.y) / 2);
  return true;
}

// Results are bold, and the rectangle we get is exactly as wide as we ask for here
wxSize StatusRenderer::GetSize() const { return wxSize(GetTextExtent(t_).x * 5 / 4 + GetView()->FromDIP(24), GetView()->FromDIP(24)); }
bool StatusRenderer::Render(wxRect r, wxDC * dc, int state)
{
  if (t_.empty()) return true;
  wxWindow * w = GetView();
  const char k = (char)t_[0].GetValue();
  const bool d = dark();
#ifdef _WIN32
  const bool sel = wxUxThemeIsActive() ? false : state & wxDATAVIEW_CELL_SELECTED;     // the theme marks rows in a pale colour: keep our own
#else
  const bool sel = state & wxDATAVIEW_CELL_SELECTED;
#endif
  wxColour c;
  switch (k) {
    case 'g': c = d ? wxColour(95, 215, 125) : wxColour(20, 135, 60); break;
    case 'b': c = d ? wxColour(255, 115, 105) : wxColour(200, 35, 25); break;
    case 'w': c = accent(); break;
    case 'f': c = d ? wxColour(120, 190, 255) : wxColour(40, 120, 210); break;
    case 'q': c = d ? wxColour(240, 200, 90) : wxColour(200, 140, 0); break;
    case 'n': c = d ? wxColour(240, 200, 90) : wxColour(170, 115, 0); break;
    default: c = wxSystemSettings::GetColour(wxSYS_COLOUR_GRAYTEXT);
  }
  const int q = w->FromDIP(9);
  if (Smooth g(dc); g) {
    const double x = r.x + w->FromDIP(1), y = r.y + (r.height - q) / 2.0;
    if (k == 'r' || k == 'l') { g->SetPen(wxPen(c, w->FromDIP(1))); g->SetBrush(*wxTRANSPARENT_BRUSH); }
    else { g->SetPen(sel ? wxPen(*wxWHITE, w->FromDIP(1)) : *wxTRANSPARENT_PEN); g->SetBrush(wxBrush(c)); }
    g->DrawEllipse(x, y, q, q);
  }
  const bool loud = k == 'g' || k == 'b';
  wxDCFontChanger font(*dc, loud ? w->GetFont().Bold() : w->GetFont());
  wxDCTextColourChanger ink(*dc, sel ? wxSystemSettings::GetColour(wxSYS_COLOUR_HIGHLIGHTTEXT)
                            : k == 'l' || loud ? c : wxSystemSettings::GetColour(wxSYS_COLOUR_LISTBOXTEXT));
  const int tx = r.x + q + w->FromDIP(7);
  const wxString t = wxControl::Ellipsize(t_.Mid(1), *dc, wxELLIPSIZE_END, std::max(1, r.GetRight() - tx));
  dc->DrawText(t, tx, r.y + (r.height - dc->GetTextExtent(t).y) / 2);
  return true;
}

wxSize BarRenderer::GetSize() const { return GetView()->FromDIP(wxSize(90, 24)); }
bool BarRenderer::Render(wxRect r, wxDC * dc, int)
{
  wxWindow * w = GetView();
  const int h = std::min(r.height - w->FromDIP(2), w->FromDIP(15)), y = r.y + (r.height - h) / 2;
  const wxColour track = dark() ? wxColour(52, 60, 70) : wxColour(222, 228, 232), c1(20, 140, 150), c2(50, 200, 165);
  const double W = r.width - w->FromDIP(2), rad = h / 2.0;
  if (Smooth g(dc); g) {
  g->SetPen(*wxTRANSPARENT_PEN);
  g->SetBrush(wxBrush(track));
  g->DrawRoundedRectangle(r.x, y, W, h, rad);
  if (p_ < 0) {
    // No idea how far it is: a light runs from left to right and back, like on a certain talking car
    const double t = (double)(wxGetUTCTimeMillis().GetValue() % 2400) / 1200.0, pos = t < 1 ? t : 2 - t, len = W * 0.3;
    g->SetBrush(g->CreateLinearGradientBrush(r.x + pos * (W - len), y, r.x + pos * (W - len) + len, y, c1, c2));
    g->DrawRoundedRectangle(r.x + pos * (W - len), y, len, h, rad);
    return true;
  }
  if (p_ > 0) {
    g->SetBrush(g->CreateLinearGradientBrush(r.x, y, r.x + W, y, c1, c2));
    g->DrawRoundedRectangle(r.x, y, std::max((double)h, W * p_ / 100.0), h, rad);
  }
  }
  wxDCFontChanger font(*dc, w->GetFont().Bold().Smaller());      // the next cell wants its own font back
  const wxString t = wxString::Format("%ld %%", p_);
  const wxSize e = dc->GetTextExtent(t);
  wxDCTextColourChanger ink(*dc, p_ > 55 ? *wxWHITE : dark() ? wxColour(225, 235, 238) : wxColour(40, 55, 62));
  dc->DrawText(t, r.x + ((int)W - e.x) / 2, y + (h - e.y) / 2);
  return true;
}

} // namespace gui
