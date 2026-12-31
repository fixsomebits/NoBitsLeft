# FixSomeBits NoBitsLeft

NoBitsLeft securely erases drives on Windows and Linux using the erase functions built
into the drives themselves (NVMe Sanitize and Format NVM, ATA Sanitize and
Secure Erase), with overwriting as a fallback. It checks before and after
erasing that data was present and is gone, and writes an erase report.

## Graphical interface

![Main window: some drives are being erased while others are checked](docs/images/main-window.png)

`NoBitsLeftGUI` runs on Windows 10/11 and Linux (GTK 3) and must be in the same folder as
NoBitsLeft. It shows all drives in a table that can be sorted, searched and filtered.

- **Every drive on its own:** erase, check or cancel the selected drives at any time, also while
  others are still busy, and look for newly connected drives meanwhile. How many are worked on at
  the same time can be limited.
- **Settings** for overwriting and verification apply to all drives or only to the highlighted
  ones. The best erase method is chosen automatically.
- **Confirmation:** before erasing, the last character of every serial number has to be typed in
  (other kinds of confirmation can be chosen), and a last warning has to be confirmed.
- **Frozen SATA drives** can be unfrozen by a short sleep of the computer, before the erase or
  right at the start.
- **Health:** good, caution or bad, with the reasons, for every drive that answers. Before and after an
  erase it is also in the report.
- **What is going on:** progress, speed, remaining time and every step are shown for each drive.
- **Languages:** English, German, French, Spanish, Italian, Portuguese, Dutch, Polish, Czech and
  Swedish.

The user manual (`Manual.html`) works offline and is part of the package.

![Last question before erasing: type a character of every serial number](docs/images/erase-dialog.png)

![Result of a check: empty, data, encrypted data or random data](docs/images/check-result.png)

Nothing has to be installed. The GUI keeps its settings in `NoBitsLeft.ini` and its reports in the folder `Reports` next to the program,
so they travel along on a USB stick; if that folder is write-protected, they go to the
user's own folder instead.

`NoBitsLeftGUI --demo` works with simulated drives: nothing real is touched. The
screenshots show this mode.

There is only one window: a second start brings the first one to the front. If it is closed
while drives are being worked on, that work is finished in the background.

The GUI erases nothing itself. It runs `NoBitsLeft serve`, which makes all safety checks, and
reads its [JSON output](https://github.com/fixsomebits/NoBitsLeft/blob/main/docs/json-protocol.md). On Linux the GUI runs as a normal user and only
NoBitsLeft gets root rights (pkexec).

## Usage

Run in an administrator console (Windows) or as root (Linux, `sudo ./NoBitsLeft`):

```
NoBitsLeft list                      list drives and their erase options
NoBitsLeft info  <drive>             details, erase functions, plan
NoBitsLeft check <drive> [options]   read-only: is the drive empty, and if not, what is on it?
NoBitsLeft scan  <drive> [options]   read-only: can every sector be read? Shows defects and what is on the drive
NoBitsLeft erase <drive> [options]   erase the drive (ALL DATA IS LOST)
NoBitsLeft unfreeze [options]        sleep briefly to unfreeze SATA drives
NoBitsLeft update-database           get the latest drive database of smartmontools (Internet)
```

`<drive>` is the disk number (as in Disk Management), `disk<N>`, or the
serial number. A serial number made only of digits selects by serial, unless
a disk with that number also exists (then use `disk<N>`). On Linux it is the
device (`/dev/sda`, `sda` or a link such as `/dev/disk/by-id/...`) or the
serial number.
`NoBitsLeft erase <drive> <drive> ...` erases several drives at the same time
(each in its own thread, with one status block for all). All drives are
checked, confirmed and locked first; if one of them is refused there, none is
erased. Errors that only show up later (e.g. a drive that cannot be read) do
not stop the other drives. With `--json`, a volume in use is only found when the drive gets
its turn: then only this drive is refused.
On Windows, do not close the console window while a drive is being erased, that ends the program.
`erase` shows the drive with its volumes and the planned methods and asks for
the serial number as confirmation (`--confirm SERIAL` for scripts). A drive
without a serial number is confirmed by typing its disk number or device name; it cannot be
confirmed with `--confirm` (only interactively).

| Option | Meaning |
|---|---|
| `--verify none\|quick\|random[-N]\|extensive[-N]\|full` | check before and after erasing (default `random-8192`, about 2 GB) |
| `--passes P[,P...]` | overwriting: what is written, e.g. `00,FF,random` (hexadecimal bytes or `random`, at most 35 passes; default `00`). The last pass is always zeros and is added if missing |
| `--only-if-data` | overwriting: read first, start writing where data turns up, and leave an empty drive alone (see below) |
| `--no-test-data` | do not write test data to an empty drive before erasing (see below) |
| `--method M[,M...]` | use these methods instead of the automatic choice; methods the drive cannot use safely are refused (e.g. NVMe methods if other namespaces of the drive may hold data, ATA methods without valid ATA identify data) |
| `--no-fallback` | do not try further methods if the first one fails |
| `--password P` | temporary ATA Secure Erase password (default `password`) |
| `--offline` | Windows: also take the drive offline while erasing |
| `--confirm SERIAL[,SERIAL...]` | confirm without prompt (serial number of each drive) |
| `--report FILE`, `--no-report` | erase report (default `NoBitsLeft-<serial>-<time>.html`, one per drive). `check` and `scan` only write a report with `--report FILE`; the GUI writes them like erase reports (`NoBitsLeft-Check-...`, `NoBitsLeft-Scan-...`) |
| `--sleep N` | `unfreeze`: seconds to sleep, 5-600 (default 15) |
| `--seed N` | start value for the `random` verification level (default: random; written to the report) |
| `--json` | `list`, `info`, `check`, `scan`, `erase`: [output for programs](https://github.com/fixsomebits/NoBitsLeft/blob/main/docs/json-protocol.md) |
| `--lang en\|de` | language of output and report. Default: German on a German system (Windows display language; Linux `LC_ALL`, `LC_MESSAGES`, `LANG`), English everywhere else |

Results: "erased and verified" needs data (or test data) that was there before and
is gone. If the drive was empty and got no test data, the result says that
erasing is not proven; the exit code is 0 all the same, because the method was
completed.

Exit codes: 0 erased (or `check`: no data found; `scan`: no errors), 1 not erased (or data
or errors found), 2 wrong call, 3 drive not found (also: ambiguous drive), 4 refused or
cancelled, 5 not run as administrator or root. `update-database`: 0 updated or up to date, 1 failed. The exit code does not depend on the
report: if it cannot be written, a message is shown and the code stays as it is.

Verification levels: `quick` reads the first and last MiB and 16 positions,
`random` 1024 random positions (the start value is in the report), `extensive`
about 1 % of the drive, `full` the whole drive. `random-N` reads N positions of
256 KiB (16 to 65536, e.g. `random-4096`), `extensive-N` N percent (1 to 50). Except for `full`, the start
of every volume (where the file system structures are) is read as well.

Checking: without `--verify`, `check` reads until the answer is known. It looks at 1024
random positions and the start of every volume and stops as soon as it has seen enough
data; only a drive that seems to be empty (or has nothing but a
partition table or the pattern of an erase program) is read completely. If there is data, it says
what it looks like: real data (with the file systems and file types it recognised), known
encryption (BitLocker, LUKS), random data, a repeated pattern, or only a partition table.
This is an estimate, not a proof. Random data is left behind by a crypto erase, but unknown
encryption looks exactly the same, and strongly compressed files come close, so nobody can
tell these apart.

Overwriting: one pass of zeros is enough for current drives. `--passes` offers more for
those who need them; it takes correspondingly longer and wears out SSDs. `--only-if-data`
is for drives without an erase function of their own: if no data is found in the samples,
the drive is read from the beginning, and as soon as data turns up, everything from there
on is overwritten. What was read does not have to be overwritten, so at worst it takes about
as long as overwriting everything. A drive without any
data is not written to at all; the result is "already empty", and the report says that the
whole drive was read. `0xFF` counts as empty like zeros, because some SSDs return it for erased
blocks. With several passes the option is refused: they are meant for the whole drive.
The manual (`Manual.html` in the release package, `docs/Manual.html` here) plays through all
of this with pictures and examples.
In the GUI (setting "Extent") this is automatic: on for hard disks and off for SSDs, USB sticks and unknown drives, because after a
quick format an SSD reports deleted areas as empty (TRIM) although the data may still be in its
chips. Hard disks that know TRIM (many with SMR), RAID volumes and virtual disks count as unknown. On the command line it is off unless given.

Broken sectors: a place that cannot be written is tried again in smaller pieces and then skipped, and
the rest of the drive is overwritten. The report lists the first 100 of these places (narrowed down to 4 KiB where possible). They may still hold old data, so
the result stays "not erased", also if everything else is empty: decide yourself whether that is
enough, or destroy the drive. If nothing can be written any more (e.g. write protection, drive
unplugged), overwriting stops; near the end of the drive, the rest is listed as not writable instead.

Test data: if no data is found before erasing, the verification proves nothing,
because an ignored erase command looks just the same. So NoBitsLeft then writes
random data to up to 64 of the checked places (at most 64 MiB, only places that were read
completely and are empty), reads it back,
and checks after erasing that it is gone. The report says so. This also exposes
sticks with less capacity than they claim. If the drive is not erased after all, or before it is checked
whether an empty drive has to be overwritten, the test data is removed again. `--no-test-data` turns it off;
`check` and `scan` never write anything to the drive.

Health: `list`, `info`, the GUI and the reports show what a drive says about itself (S.M.A.R.T.), rated as

- **bad:** the drive reports that it is failing, a value has reached its limit, a critical warning
  (NVMe), or the last self-test found a defect
- **caution:** reallocated, pending or uncorrectable sectors, media errors, 90 % of the life time used up, too hot,
  or a value that was at its limit in the past
- **unknown:** the drive does not say, or an adapter or driver does not pass it on

This is only a hint. It never changes how or whether a drive is erased, nor the result. After erasing, the report
compares: pending sectors usually disappear, because the drive has written them again or replaced
them; more reallocated sectors mean that it is getting old. Nothing is written for this and no self-test
is started, and a drive that this NoBitsLeft is working on is not asked. (It does not know about a second NoBitsLeft: do not call `list` or
`info` in another console while a drive is being erased.) NVMe drives in USB adapters are only asked if the chip (JMicron, ASMedia, Realtek) is certain, because the wrong
question can make an adapter hang. For all the details of a drive use
[DriveToolbox](https://github.com/fixsomebits/DriveToolbox).

### Internet connection

What many values of a SATA drive mean depends on the model. NoBitsLeft contains the drive database of
[smartmontools](https://www.smartmontools.org) for this, so it works offline. It only connects to the Internet

- if you call `update-database` or the menu "Drives - Update the drive database",
- or once a week after the start of the GUI, if you have switched on "Update the drive database automatically"
  (off by default).

The file is loaded from the smartmontools project on GitHub (on Linux with `curl`) and only accepted with a valid
signature of the project and if it is newer. It is stored where only administrators can write
(`%ProgramData%\NoBitsLeft`, `/var/lib/NoBitsLeft`). Nothing about you or your drives is sent.

## Warning

NoBitsLeft destroys data for good, and a drive can fail while it is being
erased. It comes without any warranty, and to the extent permitted by law the
author accepts no liability for lost data, damaged drives or any other damage
(GPL-3.0, sections 15 to 17). The GUI shows this once and has to be told that you
agree. The command line tool assumes that you can read.

## Features

- Erase methods, the best one first, chosen per drive by what it supports (the manual explains the
  order and the reasons for it):
  NVMe Sanitize (block, crypto), NVMe Format NVM (user data or
  cryptographic erase), ATA Sanitize, ATA (Enhanced) Secure Erase, overwrite
- Drives with data can be erased directly: NoBitsLeft shows partitions,
  volumes, drive letters and BitLocker state, asks for confirmation by serial
  number, then locks and dismounts the volumes itself (no manual
  `diskpart clean` needed; with `--offline` the drive is also taken offline).
  Refused, with the reason shown: the drive Windows is running or starting
  from, drives with the page file or with volumes in use (open files),
  read-only drives, drives of a storage pool (Storage Spaces, except in WinPE),
  drives that cannot be read before erasing, and every drive if Windows' own
  drive cannot be determined (e.g. Windows started from a VHD).
- Verification before and after erasing, selectable: none, quick, random
  positions (stored and checked again afterwards), extensive, full; the number
  of positions and the percentage can be chosen.
  An empty drive gets some test data first, so that there is something to erase.
  Only checksums and an empty/data classification are stored, never content.
  Crypto erase leaves random-looking data, so a block counts as erased when it
  is empty or completely different from before.
- ATA Secure Erase needs a temporary user password. NoBitsLeft always uses
  `password`; the drive removes it when it has finished. Under WinPE, Microsoft's AHCI driver (StorAHCI) only accepts
  the fixed password `AutoATAWindowsString12345678901`; NoBitsLeft uses it
  automatically there. The password actually set is written to the erase
  report, so a drive that stays locked after an error can be unlocked. After a
  power failure there is no report: then it is one of these two.
  Scripts can set another one with `--password`; the GUI has no setting for it.
- Read-only error check of the whole drive: broken places are narrowed down to 4 KiB, and
  places that are only readable at the second attempt or very slow are shown as well.
- Read-only check mode: is a drive really empty? And if not: real data, encrypted,
  random, or the pattern of an erase program?
- Overwriting with zeros or with several passes, optionally only where there is data
- Report (HTML) for erasing, data check and error check, with drive, serial number, method, time and verification
  result
- Command line tool and graphical interface for Windows and Linux

## Linux

Linux passes the erase commands of the drives on, also for NVMe drives behind
Intel VMD: NVMe Sanitize and Format, ATA Sanitize and Secure Erase. Drives
hidden by older Intel RST chipsets are reported by `list`; they need the
storage mode AHCI.

A drive that belongs to an LVM volume group or RAID array but is not in use at the moment (e.g. added
as a reserve) is not refused. Remove it from the group first, otherwise the group is incomplete.

Mounted volumes are unmounted after the confirmation (also if the erase is cancelled after that, they stay unmounted), and the drive is
reserved while it is erased. Refused, with the reason shown: the drive of the
running system or of the live medium, drives used as swap or by LVM, RAID,
encryption, loop devices or btrfs with several drives, volumes in use, drives
opened for writing by another program, write-protected drives, and every drive
if the drive of the running system cannot be determined (e.g. ZFS).

SATA drives are often frozen by the BIOS, which blocks ATA Secure Erase (but not ATA Sanitize).
`NoBitsLeft unfreeze` puts the computer to sleep for about 15 seconds
(`--sleep N`: 5 to 600 seconds. 5 seconds are tight: if the timer runs out
before the computer is asleep, it does not wake up by itself; press the power
button briefly then); many
computers cut the power of the drives meanwhile, and they are unfrozen
afterwards.
This works on Windows as well, if the computer has the classic sleep mode (S3). The
GUI offers it at the start (can be switched off), before erasing frozen drives, and if Sanitize fails
on a frozen drive. If the Windows user has no password, the sign-in screen after waking up is
skipped.
It reports how long the computer really slept, and whether something (mouse,
keyboard) woke it up before the timer.

## What Windows allows

Windows restricts erase commands on purpose. NoBitsLeft uses every way that
works and tells the user when a drive cannot be erased with its own erase
function, and which alternatives exist.

| Drive and driver | Running Windows | WinPE |
|---|---|---|
| NVMe, Microsoft driver (stornvme) | Sanitize block/crypto erase via `IOCTL_STORAGE_REINITIALIZE_MEDIA` or the SCSI SANITIZE translation, also with volumes (locked and dismounted); direct NVMe Sanitize/Format is refused | additionally NVMe Sanitize and Format directly |
| NVMe behind Intel RST / VMD | Format and Sanitize are blocked by the driver; only overwriting | blocked as well, unless WinPE uses the Microsoft driver |
| SATA (StorAHCI or Intel RST) | `IOCTL_ATA_PASS_THROUGH` is blocked for ATA Security and Sanitize, but the same commands work inside the SCSI command ATA PASS-THROUGH(16) (SAT): Sanitize block erase, Secure Erase and Enhanced Secure Erase tested behind Intel RST. Secure Erase not if the drive is frozen by the BIOS (Sanitize still works). Behind Intel RST a tested hard disk rejected Secure Erase although it offers it; NoBitsLeft then goes on with the next method | also directly; StorAHCI only accepts Microsoft's fixed password |
| USB | depends on the bridge: SATA bridges with SAT pass the ATA commands; a tested Realtek NVMe bridge only passes read commands | same |

Found in tests: an SSD reported success for ATA Sanitize Crypto Scramble but
still returned the old data. NoBitsLeft therefore tries block erase first and
verifies every method.

Alternatives shown when the drive's own erase function cannot be used:
overwriting (always possible, slower, does not reach spare areas), the
BIOS/UEFI erase function of the computer (runs before the drive is frozen),
switching the storage mode from RST/VMD to AHCI, booting a WinPE or
Linux live medium, the manufacturer's tool and NVMe driver.

## Requirements

- Windows 10 or 11, 64 bit, administrator rights. It also runs in WinPE (64 bit)
- Linux, 64 bit, root rights. The command line program is static and runs on
  any distribution. The GUI needs glibc 2.38 or newer (e.g. Ubuntu 24.04,
  Debian 13), GTK 3 and `pkexec` with a polkit agent, which most desktops have.
  It also runs in a Linux live system

The drive of the running system cannot be erased. To erase it, start the computer from another medium, e.g. a USB stick
with WinPE or a Linux live system, and run NoBitsLeft there. WinPE also allows some erase commands that a
running Windows blocks (see [What Windows allows](#what-windows-allows)).

## Is the download genuine?

- Windows: the programs are digitally signed, see the properties of the file
- Linux: GitHub has built the package and vouches for its origin. With the
  [GitHub CLI](https://cli.github.com):

```
gh attestation verify NoBitsLeft-<version>-linux-x64.tar.gz -R fixsomebits/NoBitsLeft
```

## Building

On Ubuntu 24.04 or similar, for both systems:

```
sudo apt install g++ g++-mingw-w64-x86-64-posix libgtk-3-dev zip curl python3
export CXX=x86_64-w64-mingw32-g++-posix WINDRES=x86_64-w64-mingw32-windres
sh tools/update-drivedb.sh  # optional: the latest drive database of smartmontools
sh build.sh                 # command line programs and unit tests; QUICK=1 skips the slowest one
WXCXX=x86_64-w64-mingw32-g++-posix WXCC=x86_64-w64-mingw32-gcc-posix sh tools/build-wx.sh
sh build-gui.sh             # GUI, needs wxWidgets from the step before
sh package.sh               # release packages in out/
```

GitHub Actions does all of this on every push. Common code is in `src/`,
everything that depends on the operating system is behind `src/os.h`
(`os_win.cpp`, `os_linux.cpp`), the GUI is in `src/gui`.

## Roadmap

- **Warn about hidden areas (HPA/DCO), still open.** Mainly older SATA and IDE hard disks can report less capacity
  than they have. The rest at the end is invisible to Windows and Linux:
  - HPA (Host Protected Area): used e.g. by computer manufacturers for a recovery system
  - DCO (Device Configuration Overlay): makes a drive look like a smaller model

  At the moment NoBitsLeft does not detect such areas. Overwriting and verification only reach the visible part, and
  the result can be "erased and verified" although old data is left in the hidden part. The plan is to
  ask the drive for its real size and to show a warning in the program and in the report if it is larger
  than the visible size, or if the drive does not answer this question (some drivers and USB adapters may block it).
  Until then, `hdparm -N /dev/sdX` shows an HPA on Linux.

## Thanks

To Christian Franke and everybody who has been maintaining
[smartmontools](https://www.smartmontools.org) and its drive database for so many years. Without their work, NoBitsLeft
would not know what the numbers of all these drives mean.

## License

GPL-3.0-or-later with an additional attribution term pursuant to section 7(b),
see [`LICENSE`](LICENSE) and [`NOTICE`](NOTICE). Licenses of the libraries used and of the
drive database of smartmontools (GPL-2.0-or-later): `third-party-licenses.txt`.

Contact: info@fixsomebits.net
