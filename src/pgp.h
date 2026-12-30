// SPDX-License-Identifier: GPL-3.0-or-later
// NoBitsLeft - is this really from the smartmontools project?
// Copyright (c) 2026 Markus Debus
//
// The drive database can be updated from the Internet, by a program with administrator rights. So the
// file only counts if it has a good OpenPGP signature. Only the one kind is supported that the
// smartmontools project uses: detached, version 4, RSA 4096, SHA-256 or SHA-512, and only their key.
#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace nbl {

std::vector<uint8_t> sha2(bool sha512, const std::string & data);
// asc: signature in ASCII armor
bool drivedb_signature_ok(const std::string & data, const std::string & asc);

} // namespace nbl
