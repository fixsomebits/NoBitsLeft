#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Builds the GUI for Windows and Linux (x64), next to the command line programs of build.sh.
# Needs wxWidgets 3.3 as static library, see tools/build-wx.sh:
#   WX_WIN, WX_LIN   where it is installed (default: out/wx/win, out/wx/lin)
# "sh build-gui.sh win" or "... lin" builds only one of them.
set -e
cd "$(dirname "$0")"
CXX=${CXX:-x86_64-w64-mingw32-g++}
WINDRES=${WINDRES:-x86_64-w64-mingw32-windres}
WX_WIN=${WX_WIN:-out/wx/win}
WX_LIN=${WX_LIN:-out/wx/lin}
SRC="src/gui/main.cpp src/gui/client.cpp src/gui/lang.cpp src/gui/look.cpp src/gui/single.cpp"
# Nobody needs to know in which folder wxWidgets was built
FLAGS="-std=c++17 -O2 -Wall -Wextra -ffile-prefix-map=$WX_WIN/=wx/ -ffile-prefix-map=$WX_LIN/=wx/"
mkdir -p out/x64 out/linux-x64
if [ "$1" != lin ]; then
  # shellcheck disable=SC2046
  $WINDRES $("$WX_WIN/bin/wx-config" --cppflags | tr ' ' '\n' | grep '^-[ID]') -Isrc/gui src/gui/NoBitsLeftGUI.rc -O coff -o out/x64/gui.res
  $CXX $FLAGS $("$WX_WIN/bin/wx-config" --cxxflags) $SRC out/x64/gui.res -o out/x64/NoBitsLeftGUI.exe \
    -static -s -mwindows $("$WX_WIN/bin/wx-config" --libs core,base,adv | sed 's/[^ ]*wx_msw[^ ]*_rc[^ ]*//')
  rm -f out/x64/gui.res
fi
if [ "$1" != win ]; then
  # GTK itself stays dynamic: it belongs to the desktop, and a static GTK is a cursed object
  g++ $FLAGS $("$WX_LIN/bin/wx-config" --cxxflags) $SRC -o out/linux-x64/NoBitsLeftGUI \
    -static-libstdc++ -static-libgcc -s $("$WX_LIN/bin/wx-config" --libs core,base,adv)
fi
