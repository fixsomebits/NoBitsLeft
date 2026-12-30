// SPDX-License-Identifier: GPL-3.0-or-later
// NoBitsLeft - the airlock between portable code and the operating systems
// Copyright (c) 2026 Markus Debus
//
// Implemented in os_win.cpp and os_linux.cpp. Everything else is common code and must not
// touch a system call, not even a cute little one. Further functions that are implemented there are
// declared in hw.h: get_drive, disks_without_media, windows_location_problem, is_winpe,
// nvme_identify, nvme_sanitize_log, nvme_admin, reinit_media, volumes, DiskDev; and
// err_str in common.h.
#pragma once
#include "repair.h"
#include "hw.h"
#include <functional>

namespace nbl {

// Common entry point, called by main()/wmain() with the arguments in UTF-8
int program_main(const std::vector<std::string> & args);

// Program and console
bool os_is_admin();
bool os_stdout_console();
bool os_stdin_console();
std::string os_ui_language();                       // two-letter code of the system language ("en", "de", "fr" ...); "" = unknown
// Suspend to RAM (S3) with a wake timer. slept: seconds really spent asleep; early: something
// (mouse, keyboard, a curious admin) was faster than the timer
struct SleepResult { double slept = 0; bool early = false; std::string err; };
bool os_sleep_wake(unsigned seconds, SleepResult & r);
bool os_rescan_sata();                              // Linux: "hello, anybody there?" on SATA ports with a link but no drive; true: asked
void os_keep_awake();                               // no standby from now on; Windows ties this to the calling thread
void os_allow_sleep();                              // standby is fine again
void os_autoplay_pause();                           // Windows: Explorer keeps its windows to itself while drives lose their file systems. Counts, thread-safe
void os_autoplay_resume();
// The GUI was closed and the rest of the work is done without it: tell those who come later
void os_finishing();
bool os_finishing_elsewhere();
void os_power_repair();                           // Windows: the same for the power options that unfreeze changes
void os_autoplay_repair();                          // a run that died in between has left it switched off
void os_catch_interrupt(void (*handler)());         // Ctrl+C only calls handler; nullptr: normal again
std::string os_report_dir();                        // "" = current directory, otherwise with separator
std::string os_computer_name();
std::string os_version();                           // for the report
bool os_write_file(const std::string & path, const std::string & text, uint32_t & err);

// A file that only administrators can change (ProgramData, /var/lib)
bool os_read_data(const char * name, size_t max, std::string & text);
bool os_write_data(const char * name, const std::string & text, std::string & why);
// HTTPS, the certificate is checked. "": fine, otherwise "no_connection" or "no_curl" (Linux: the program is missing)
std::string os_download(const std::string & host, const std::string & path, size_t max, std::string & text, std::string & why);

// Drives: all drives with volumes; get_drive() fills the basic data and then calls identify_drive()
std::vector<Drive> os_list_drives();
bool os_read_drive(int num, Drive & d);              // one drive with its volumes; several threads may do this at once
// Linux: kernel name ("sda") of a device path, link or name; "" if there is none
std::string os_device_name(const std::string & spec);
bool identify_drive(Drive & d);
uint32_t os_nvme_nsid(const Drive & d);              // namespace ID of the disk; 0 = not known
Msg os_list_note();                                 // for "list": e.g. drives hidden from the system

// SCSI command (dir 0 none, 1 in, 2 out; at most 4096 bytes; sense: 64 bytes).
// false + err: not sent. status: SCSI status
bool scsi_cmd(const Drive & d, const uint8_t * cdb, int cdblen, int dir, uint8_t * data, unsigned size,
              unsigned timeout_s, uint8_t & status, uint8_t * sense, uint32_t & err);
// ATA command on the direct way (not through SAT, if the system has one)
AtaResult os_ata_cmd(const Drive & d, uint8_t cmd, uint16_t feature, uint16_t count, uint64_t lba, bool ext,
                     int dir, uint8_t * data, unsigned size, unsigned timeout_s);

// One pass over the drive from an offset (a multiple of 4 MiB) to its end, unbuffered; calls
// progress(bytes) about once a second. progress returns false: stop (done then says how far we got).
// Places that cannot be written are left out and end up in bad; if nothing can be written any more, the
// pass fails. err: the reason; with true and bad places: the first error
bool os_write_pass(const Drive & d, uint64_t from, const Pass & what, uint64_t seed, const std::function<bool(uint64_t)> & progress,
                   uint64_t & done, std::string & err, std::vector<BadRange> & bad);

} // namespace nbl
