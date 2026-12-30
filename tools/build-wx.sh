#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Downloads wxWidgets and builds it as a small static library for the GUI: "win", "lin" or both.
# Result: out/wx/win and out/wx/lin. Takes a coffee (about 10 minutes on two cores).
# Linux needs the GTK 3 headers (Debian/Ubuntu: libgtk-3-dev), Windows needs MinGW-w64.
set -e
cd "$(dirname "$0")/.."
V=3.3.4
SHA=815c16cafa4fcbfcf25c5c0a3418309c62257b8a3b6f91d85a1367a134f98c98
OPTS="--disable-shared --disable-debug_info --disable-mediactrl --disable-webview --disable-stc --disable-ribbon --disable-propgrid --without-opengl --disable-richtext --disable-xrc --disable-aui --disable-html --disable-webrequest --disable-secretstore --disable-tests --without-libtiff --without-libjpeg --without-liblzma --without-libcurl --without-libwebp --without-libmspack --without-sdl --without-gtkprint --without-libnotify --disable-sys-libs --disable-printarch --disable-mdi --disable-joystick --disable-sound --disable-fswatcher"
mkdir -p out/wx && cd out/wx
W=$PWD
if [ ! -d "wxWidgets-$V" ]; then
  curl -sSfL -o wx.tar.bz2 "https://github.com/wxWidgets/wxWidgets/releases/download/v$V/wxWidgets-$V.tar.bz2"
  echo "$SHA  wx.tar.bz2" | sha256sum -c -
  tar xjf wx.tar.bz2 && rm wx.tar.bz2
fi
build() {   # name, configure options
  n=$1; shift
  [ -x "$W/$n/bin/wx-config" ] && return 0
  mkdir -p "b-$n"
  # shellcheck disable=SC2086
  (cd "b-$n" && "../wxWidgets-$V/configure" $OPTS "$@" --prefix="$W/$n" CXXFLAGS=-O2 > configure.log 2>&1 \
    && make -j"$(nproc)" > make.log 2>&1 && make install > install.log 2>&1) || { tail -n 30 "b-$n"/*.log; exit 1; }
  rm -rf "b-$n"
}
[ "$1" = lin ] || build win --host=x86_64-w64-mingw32 --build=x86_64-linux-gnu --with-msw ${WXCXX:+CXX=$WXCXX} ${WXCC:+CC=$WXCC}
[ "$1" = win ] || build lin --with-gtk=3 CXX=g++ CC=gcc   # not the exported CXX: that one is for Windows
