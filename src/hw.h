// SPDX-License-Identifier: GPL-3.0-or-later
// NoBitsLeft - drives and low-level commands
// Copyright (c) 2026 Markus Debus
#pragma once
#include "common.h"
#include "verify.h"

namespace nbl {

// Same numbers as STORAGE_BUS_TYPE on Windows, so os_win.cpp can just cast (and static_assert it)
enum Bus {
  BUS_UNKNOWN = 0, BUS_SCSI = 1, BUS_ATA = 3, BUS_USB = 7, BUS_RAID = 8, BUS_SAS = 10, BUS_SATA = 11, BUS_SD = 12,
  BUS_MMC = 13, BUS_VIRTUAL = 14, BUS_FILE_VIRTUAL = 15, BUS_SPACES = 16, BUS_NVME = 17
};
struct ScsiAddress { uint8_t port = 0, path = 0, target = 0, lun = 0; };

struct Volume {
  std::string id;                 // unique; Windows: \\?\Volume{...} (without trailing backslash)
  std::string letters;            // Windows: "D: E:\Mount"; Linux: "/dev/sda1 on /home"
  std::string label, fs;
  uint64_t size = 0, offset = 0;  // on the drive
  bool bitlocker = false;
  bool windows = false;           // the running system (Windows directory; Linux: root, /boot, live medium)
  bool pagefile = false;          // page file / swap in use
  bool mounted = false;           // Linux: mounted somewhere
  std::string used_by;            // Linux: in use by LVM, RAID, dm-crypt ... (device name)
  bool boot = false;              // system partition the running Windows booted from (EFI/boot manager)
};

struct NvmeInfo {
  bool ok = false;
  std::string model, serial, firmware;
  uint32_t sanicap = 0;           // bit 0 crypto, 1 block, 2 overwrite
  uint8_t fna = 0;                // Format NVM attributes, bit 2 crypto erase
  uint16_t oacs = 0;              // bit 1 Format NVM, bit 0 Security
  uint32_t nn = 0;                // NN: highest *possible* namespace ID. NOT the number in use - classic spec trap
  uint64_t tnvmcap = 0, unvmcap = 0;   // total / unallocated NVM capacity (0 = not reported)
  uint16_t warn_temp = 0;         // warning temperature in Kelvin (0 = not given)
  uint32_t nsid = 0;              // namespace ID of this disk (Linux; 0 = not known)
  bool single_ns = false;         // only this disk's namespace holds data (NN = 1, or capacity check)
  bool format_supported() const { return oacs & 2; }
  bool format_crypto() const { return fna & 4; }
  bool san_crypto() const { return sanicap & 1; }
  bool san_block() const { return sanicap & 2; }
};

struct AtaInfo {
  bool ok = false;
  std::string model, serial, firmware;
  bool sec_supported = false, sec_enabled = false, sec_locked = false, sec_frozen = false, sec_count_expired = false, sec_enhanced = false;
  unsigned erase_min = 0, erase_enh_min = 0;   // drive's estimate in minutes (0 = unknown)
  bool san_feature = false, san_crypto = false, san_block = false, san_overwrite = false;
  bool trim = false;
  bool smart = false, smart_on = false;        // S.M.A.R.T. supported, switched on
  bool logs = false;                           // READ LOG EXT
  unsigned sector = 512;                       // logical sector, as the drive itself counts
  unsigned rpm = 0;               // 1 = SSD (yes, really: ATA says "1 rpm" for "no moving parts"), 0 = unknown, else rotation rate
};

struct Drive {
  int num = -1;                   // Windows: disk number; Linux: device number (major << 20 | minor)
  std::string dev;                // Linux: "/dev/sda"; empty on Windows
  bool system_medium = false;     // Linux: medium of the running live system (reconnected under a new name)
  bool busy = false;              // Linux: the kernel reports the drive as in use
  std::string vendor, product, model, winserial, devserial, bus, driver, firmware;
  std::string layout_id;          // MBR disk signature or GPT disk GUID ("" if none)
  std::string bridge_model;       // NVMe drive behind a USB bridge
  int bustype = 0;
  int usb_vendor = -1, usb_product = -1, usb_version = -1;   // of the stick or the adapter; -1 = not known
  uint64_t size = 0;
  uint32_t sector = 512;
  int partitions = 0;
  bool layout_known = false;
  bool pool_member = false;       // has a Storage Spaces partition (part of a storage pool)
  bool rst = false;               // behind Intel RST/VMD (iaStor*)
  bool removable = false;
  bool seek_penalty = false;      // rotating (HDD)
  bool seek_known = false;
  bool readonly = false;
  bool offline = false;
  ScsiAddress sa;
  std::vector<Volume> volumes;
  NvmeInfo nvme;
  AtaInfo ata;
  bool ata_sat = false;           // ATA identify data only reachable through SAT (e.g. USB adapter)
  bool is_nvme() const { return bustype == BUS_NVME || nvme.ok; }
  bool is_ata() const { return ata.ok; }
  bool holds_windows() const;     // Windows directory or the boot (system) partition is on it
  std::string serial() const { return devserial.empty() ? winserial : devserial; }
  std::string name() const;       // model, from the drive itself if possible
  std::string label() const;      // "Disk 3" or "/dev/sda"
  std::string short_id() const;   // "3" or "sda" (typed as confirmation, file names)
};

bool is_winpe();
// We could not find the drive the running system lives on (or Windows runs from a VHD).
// Not knowing which branch we are sitting on means: put the saw down, erase nothing
// (except in WinPE, which lives in RAM). Empty if all is clear.
std::string windows_location_problem();
// "Are you still the drive I was talking to?" (serial numbers, size, model). Asked again after
// the confirmation, because humans take coffee breaks and USB plugs come loose
bool same_drive(const Drive & a, const Drive & b);
// same_drive, and also the same partition table
// (disk signature / GPT disk GUID); used after the confirmation
bool same_drive_confirmed(const Drive & a, const Drive & b);
// Drive with this number, read again (including volumes)
// The same drive number again, with fresh volumes and usage. Only this one drive is asked: the others may
// be in the middle of an erase, and some of them do not answer until they are done. Thread-safe
bool reread_drive(const Drive & old, Drive & now);
// Work is going on there: until it is done, lists use what is known about the drive instead of asking it.
// A drive in the middle of a Secure Erase answers when it has finished, and that can take hours
void set_working(const Drive & d, bool on);
bool is_working(int num, Drive * known = nullptr);
void none_working();
// The same for a drive that is just being asked for its health, which some answer only after a long time
void set_asked(const Drive & d, bool on);
bool leave_alone(int num, Drive * known = nullptr);      // one or the other
std::vector<Drive> list_drives();
bool get_drive(int num, Drive & d);
// Finds a drive by number ("3", "disk3", "\\.\PhysicalDrive3") or serial number
// On Linux: "/dev/sda", "sda", a link such as /dev/disk/by-id/..., or a serial number
bool find_drive(const std::string & spec, Drive & d, std::string & why, bool * no_media = nullptr);

// Disk numbers that exist without a medium (e.g. empty card reader slots)
std::vector<std::string> disks_without_media();

// NVMe
struct NvmeResult { bool sent = false, timed_out = false; uint32_t err = 0; uint32_t dw0 = 0, status = 0; std::string how; };
std::string nvme_status_str(uint32_t st);
bool nvme_identify(const Drive & d, uint32_t cns, uint32_t nsid, uint8_t * buf);
bool nvme_log(const Drive & d, uint8_t page, uint8_t * buf, unsigned size);     // size: a multiple of 4, at most 4096
inline bool nvme_sanitize_log(const Drive & d, uint8_t * buf) { return nvme_log(d, 0x81, buf, 512); }
bool realtek_nvme_in(const Drive & d, uint8_t opcode, uint8_t cdw10, uint8_t * buf, unsigned size);    // Realtek USB bridge, read-only
NvmeResult nvme_admin(const Drive & d, uint8_t opcode, uint32_t nsid, uint32_t cdw10, unsigned timeout_s);

// ATA pass-through
struct AtaResult {
  uint8_t scsi = 0, sense[3] = {};        // sent as a SCSI command: its status, sense key, ASC, ASCQ
  bool guessed = false;                   // no word from the drive itself: the driver or the adapter has said no
  bool sent = false; uint32_t err = 0; uint8_t status = 0, error = 0; uint8_t cur[8]{}, prev[8]{};
  bool regs = false;        // ATA registers (cur) returned by the drive/adapter
  bool upper_regs = false;  // also the upper bytes of the 48-bit registers (prev)
};
// sat=true: the ATA command travels inside the SCSI command ATA PASS-THROUGH(16) (SAT).
// Windows blocks ATA Security and Sanitize on IOCTL_ATA_PASS_THROUGH outside WinPE, but
// not this way (tested behind Intel RST); it also reaches SATA drives in USB adapters.
AtaResult ata_cmd(const Drive & d, uint8_t cmd, uint16_t feature, uint16_t count, uint64_t lba, bool ext,
                  int dir /*0 none, 1 in, 2 out*/, uint8_t * data, unsigned size, unsigned timeout_s, bool sat = false);
bool ata_identify(const Drive & d, uint16_t * w, bool sat = false);
void parse_ata_identify(const uint16_t * w, AtaInfo & a);
std::string ata_res_str(const AtaResult & r);

// SCSI SANITIZE (sa 2 block erase, 3 crypto erase); returns sense as text
bool scsi_sanitize(const Drive & d, int sa, unsigned timeout_s, std::string & msg);

// IOCTL_STORAGE_REINITIALIZE_MEDIA (method 0 default, 1 block erase, 2 crypto erase)
bool reinit_media(const Drive & d, int method, unsigned timeout_s, std::string & msg);

// A volume (spanned, striped ...) that lies on two of these drives; empty: none
Msg shared_volume(const std::vector<Drive> & drives);

// Volumes: lock + dismount (handles stay open until unlock), offline/online
struct VolumeLocks { std::vector<void *> h; bool offline = false; int num = -1; };
bool lock_volumes(const Drive & d, VolumeLocks & l, std::string & why);
bool set_offline(int num, bool off, std::string & msg);
void unlock_volumes(VolumeLocks & l);
void refresh_drive(int num);

// Raw access for the verification, past cache and file system. read() is thread-safe; write() is
// only used by one thread at a time
struct DiskDev : BlockDev {
  void * h = nullptr;             // handle of the operating system (os_*.cpp)
  bool opened = false;
  uint32_t err = 0;               // last error: opening or writing
  uint64_t sz = 0;
  unsigned sec = 512;
  explicit DiskDev(const Drive & d, bool writable = false);
  ~DiskDev();
  bool ok() const { return opened; }
  uint64_t size() const override { return sz; }
  unsigned sector() const override { return sec; }
  bool read(uint64_t off, uint8_t * buf, unsigned n) override;
  bool write(uint64_t off, const uint8_t * buf, unsigned n) override;
  bool flush() override;
};

} // namespace nbl
