// SPDX-License-Identifier: GPL-3.0-or-later
// NoBitsLeft - overwriting around the broken places
// Copyright (c) 2026 Markus Debus
//
// One sector that cannot be written used to be the end of the whole pass, and everything behind it kept
// its old data. Now the block is written again in smaller and smaller pieces, what really does
// not work is noted, and the rest of the drive gets its zeros.
//
// This file is platform independent (also built and tested on Linux).
#pragma once
#include "surface.h"
#include <atomic>
#include <functional>
#include <vector>

namespace nbl {

// Joins neighbours and overlaps, sorts
std::vector<BadRange> join_ranges(std::vector<BadRange> v);
uint64_t range_bytes(const std::vector<BadRange> & v);
bool in_ranges(const std::vector<BadRange> & v, uint64_t off, uint64_t len);     // sorted; true: they overlap

class WriteRepair {
public:
  using Write = std::function<bool(uint64_t off, const uint8_t * p, unsigned n)>;
  // go: asked before every attempt, because a dying drive may take many seconds for each. false: stop
  WriteRepair(uint64_t end, unsigned sector, Write write, std::function<bool()> go, double narrow = 600)
    : end_(end), sector_(sector), write_(std::move(write)), go_(std::move(go)), narrow_(narrow) {}
  // A block was written without any trouble (from any thread)
  void good() { ever_ = true; dead_ = 0; }
  // A block failed: save what can be saved. Returns the bytes written. One call at a time.
  // p: the data, must be aligned like for a normal write
  uint64_t block(uint64_t off, const uint8_t * p, unsigned len);
  bool gave_up() const { return gave_up_; }        // nothing can be written any more, wherever we try: it is not the place, it is the drive
  std::vector<BadRange> bad() const { return join_ranges(bad_); }

private:
  bool somewhere_else(uint64_t off, const uint8_t * p);
  const uint64_t end_;
  const unsigned sector_;
  const Write write_;
  const std::function<bool()> go_;
  const double narrow_;                            // seconds for narrowing down to sectors, all blocks together
  double used_ = 0;
  std::atomic<bool> ever_{false};
  std::atomic<unsigned> dead_{0};                  // blocks in a row where nothing worked
  bool gave_up_ = false;
  std::vector<BadRange> bad_;
};

} // namespace nbl
