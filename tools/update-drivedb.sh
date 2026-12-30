#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Gets the latest drive database of smartmontools for the source code, with its signature. To be called
# before a release; "sh build.sh" then checks the signature and that every entry is understood.
set -e
cd "$(dirname "$0")/.."
U=https://raw.githubusercontent.com/smartmontools/smartmontools/refs/heads/drivedb/8.0/drivedb/drivedb.h
curl -fsS --proto =https -o src/third_party/drivedb.h.new "$U"
curl -fsS --proto =https -o tests/unit/drivedb.h.asc.new "$U.asc"
mv src/third_party/drivedb.h.new src/third_party/drivedb.h
mv tests/unit/drivedb.h.asc.new tests/unit/drivedb.h.asc
grep -m1 -o 'VERSION: [^"]*' src/third_party/drivedb.h
