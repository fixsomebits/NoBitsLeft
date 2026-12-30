#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Wraps up what build.sh and build-gui.sh have built, ready for a GitHub release:
#   out/NoBitsLeft-<version>.zip                Windows x64
#   out/NoBitsLeft-<version>-linux-x64.tar.gz   Linux x64 (tar, because zip forgets the x bit)
set -e
cd "$(dirname "$0")"
V=$(sed -n 's/^#define NBL_VERSION "\(.*\)"/\1/p' src/common.h)
N=NoBitsLeft-$V
rm -rf out/pkg "out/$N.zip" "out/$N-linux-x64.tar.gz"
for os in win linux; do
  d=out/pkg/$os/$N
  mkdir -p "$d"
  cp LICENSE NOTICE docs/Manual.html docs/third-party-licenses.txt "$d/"
  # The pictures stay on GitHub
  sed 's#](docs/images/#](https://raw.githubusercontent.com/fixsomebits/NoBitsLeft/main/docs/images/#' README.md > "$d/README.md"
done
cp out/x64/NoBitsLeft.exe out/x64/NoBitsLeftGUI.exe "out/pkg/win/$N/"
cp out/linux-x64/NoBitsLeft out/linux-x64/NoBitsLeftGUI "out/pkg/linux/$N/"
chmod 755 "out/pkg/linux/$N"/NoBitsLeft*
(cd out/pkg/win && zip -qr "../../$N.zip" "$N")
tar -czf "out/$N-linux-x64.tar.gz" --owner=0 --group=0 -C out/pkg/linux "$N"
rm -rf out/pkg
(cd out && sha256sum "$N.zip" "$N-linux-x64.tar.gz")
