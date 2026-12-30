// SPDX-License-Identifier: GPL-3.0-or-later
// NoBitsLeft - erase a drive (the point of no return lives here)
// Copyright (c) 2026 Markus Debus
#pragma once
#include "plan.h"
#include "verify.h"
#include "judge.h"
#include "surface.h"
#include "health.h"

namespace nbl {

// Microsoft's fixed ATA password: StorAHCI in WinPE only passes ATA Security commands with
// exactly this one. Yes, a hard-coded password. No, we did not choose it.
extern const char * const WINPE_ATA_PASSWORD;

struct EraseOptions {
  Level verify = DEFAULT_LEVEL;
  std::string password = "password";     // ATA Secure Erase user password
  bool password_given = false;
  std::vector<Method> methods;           // empty: automatic (plan)
  bool fallback = true;                  // try the next method if one fails
  bool forced = false;                   // the user wants to overwrite although there may be a better method (only for the report)
  bool hold_frozen = false;              // do not overwrite after a failed method if unfreezing would allow ATA Secure Erase: stop and let the user decide
  bool offline = false;                  // also take the drive offline while erasing
  uint64_t seed = 0;                     // random verification positions
  std::vector<Pass> passes = { Pass() }; // overwriting: what is written, one after the other; the last one is zeros
  // Overwriting with zeros once, only: read an empty-looking drive first and start writing where data turns
  // up. With several passes this makes no sense: whoever wants them wants them everywhere
  bool only_if_data = false;
  bool sparse() const { return only_if_data && passes.size() == 1; }
  bool test_data = true;                 // nothing found before erasing: write something, so that there is something to erase
};

struct Attempt {
  Method method = Method::Overwrite;
  bool command_ok = false;               // drive/driver accepted and completed the command
  std::string message;
  double seconds = 0;
  bool verified = false;                 // compared afterwards
  Comparison cmp;
  bool status_unknown = false;           // completion could not be confirmed (no status from the drive)
  bool stop = false;                     // do not try further methods (a command may still be running)
  bool stop_if_unverified = false;       // same, but only if there is no verification afterwards
  std::string password;                  // ATA Secure Erase: password that was set
  bool password_left = false;            // password may still be set on the drive
  std::vector<std::string> log;
  uint64_t skipped = 0;                  // overwriting: bytes at the beginning that were read, found empty and left alone
  uint64_t written = 0;                  // overwriting: bytes written, all passes together
  unsigned passes_done = 0;
  std::vector<BadRange> bad;             // overwriting: places that could not be written in at least one pass; what was there may still be there
  bool rest_empty = false;               // bad places, but the verification found nothing anywhere else
};

struct EraseResult {
  Drive drive;                           // state before the erase
  Plan plan;
  bool winpe = false;
  std::string started, finished;
  double seconds = 0;
  Msg refused;                           // reason, if not started at all
  Snapshot before, after;
  bool have_before = false, have_after = false;
  TestData test;                         // written before erasing (places = 0: not needed or not wanted)
  std::vector<Attempt> attempts;
  bool success = false;
  int used = -1;                         // index in attempts
  bool cancelled = false;                // stopped by the user while overwriting or checking
  bool already_empty = false;            // only_if_data: read completely, nothing found, nothing written
  bool held = false;                     // see EraseOptions::hold_frozen
  std::vector<Msg> warnings;
  Health health_before, health_after;    // only for the report; nothing is decided by them
  bool have_health_after = false;
};

// The honest answer in one word: "erased" (verified, and there was something to erase),
// "already_empty" (the whole drive was read, there was nothing to erase, nothing was written),
// "erased_unverified" (nobody looked), "erased_unproven" (looked, but it was empty before as well),
// "erased_unchecked" (method completed, verification cancelled), "not_erased", "cancelled", "refused"
// Shared with the demo: stopped before overwriting, and overwritten although there is something better
bool hold_before(Method m, const EraseOptions & o, EraseResult & r);
void warn_forced(const EraseOptions & o, EraseResult & r);
const char * erase_verdict(const EraseResult & r, Level verify);
std::string verdict_text(const std::string & verdict);

// Erases the drive. Volumes are locked and dismounted; the caller has
// already confirmed the drive with the user.
// pre_locks: volumes already locked by the caller (parallel erase locks all drives before
// starting); erase_drive takes them over and unlocks them at the end
bool erase_drive(const Drive & d, const EraseOptions & o, EraseResult & r, VolumeLocks * pre_locks = nullptr);
// Methods forced with --method that must not be used on this drive (empty = all allowed)
Msg forced_method_problem(const Drive & d, const EraseOptions & o);

// Read-only check: is the drive empty, and if not, what is on it? (check command)
struct CheckResult {
  Snapshot s;
  Evidence e;
  Judgement j;
  bool complete = false;                 // the whole drive was read
  bool cancelled = false;                // by the user
  uint64_t bytes = 0;                    // read
  double seconds = 0;
};
// smart: some places first; reading ends as soon as the answer is known. Only a drive that seems to be
// empty is read completely. Otherwise the samples of the level, all of them
CheckResult check_drive(const Drive & d, bool smart, Level level, uint64_t seed);
// "empty", "data", "unreadable", "cancelled"
const char * check_verdict(const CheckResult & r);

// Read every sector and tell which ones are broken (scan command)
// content: what is on it, as for check_drive()
SurfaceResult scan_drive(const Drive & d, CheckResult & content);
// "empty" (sure), "data" or "unknown" (nothing found, but not everything could be read)
const char * scan_content(const SurfaceResult & r, const CheckResult & content);
std::string content_text(const SurfaceResult & r, const CheckResult & content);
// The result in words, line by line (command line and report)
std::vector<std::string> surface_lines(const SurfaceResult & r, const Drive & d);
std::string surface_text(const SurfaceResult & r);     // "NO ERRORS: ..."

// Extra sample positions at the start of every volume (used by every level except none/full)
std::vector<uint64_t> volume_positions(const Drive & d);
// Progress line for long operations ("\r..." on the console)
// warmup: seconds until the remaining time is shown. Writing starts with some seconds that mean nothing, because everything goes to a cache; reading only needs READ_WARMUP_S
static const double READ_WARMUP_S = 3;
void progress_line(const char * what, uint64_t done, uint64_t total, double seconds, double warmup = 5);

// Parallel erase: progress of the current thread goes into *slot (nullptr: console)
struct ProgressInfo {
  std::string text;                      // for the status block
  std::string phase;                     // prepare, before, erase, after, check
  std::string method;                    // method_id while phase is erase
  std::string step;                      // check: "samples", "all"; overwriting: "read", "write"
  unsigned pass = 0, passes = 0;         // overwriting
  double percent = -1;                   // -1: the drive does not tell
  uint64_t done = 0, total = 0;          // bytes (0: not known)
  double mbs = 0, speed = 0;             // MB/s: average since the start, and right now
  double since = 0, elapsed = 0;         // start of the phase; elapsed is worked out by progress_get()
  double remaining = -1;
  bool cancellable = true;               // at the start nothing has happened yet. Later only while we do the work; a drive that erases itself does not take calls
  bool cancel = false;
};
void progress_slot(ProgressInfo * slot);
ProgressInfo progress_get(const ProgressInfo * slot);   // read a slot from another thread
bool progress_cancel(ProgressInfo * slot);              // from another thread; false: not possible at the moment
// Next phase of the current thread; false: the user has cancelled, do not start it
bool progress_phase(const char * phase, bool cancellable, const char * method = "");

// Finer than a phase: does not touch clock and cancel button
void progress_step(const char * step, unsigned pass = 0, unsigned passes = 0);

bool progress_cancelled();

// Reasons why a drive must not be erased: running system, page file or swap, storage pool, LVM, RAID,
// encryption, read-only
std::vector<Msg> refusal_reasons(const Drive & d);

} // namespace nbl
