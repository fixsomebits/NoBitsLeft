#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Drive detection and protection on Linux, tested with constructed computers.

Usage: linux_detect_test.py <NoBitsLeft built with -DNBL_TEST_ROOT>
Builds /sys, /proc and /run trees in a temporary directory; no real drive is touched.
"""
import os, shutil, subprocess, sys, tempfile

EXE = os.path.abspath(sys.argv[1])
fails = 0


class Pc:
    def __init__(self):
        self.r = tempfile.mkdtemp(prefix="nbl-")
        self.n = 0
        self.mi = []
        for d in ("sys/block", "sys/class/block", "sys/dev/block", "proc/self", "proc/1", "run/udev/data", "dev/mapper"):
            os.makedirs(f"{self.r}/{d}")
        self.w("proc/swaps", "Filename\tType\tSize\tUsed\tPriority\n")

    def w(self, p, t):
        p = f"{self.r}/{p}"
        os.makedirs(os.path.dirname(p), exist_ok=True)
        with open(p, "wb") as f:
            f.write(t if isinstance(t, bytes) else (t + "\n").encode())

    def ln(self, link, target):
        link = f"{self.r}/{link}"
        os.makedirs(os.path.dirname(link), exist_ok=True)
        os.symlink(os.path.relpath(f"{self.r}/{target}", os.path.dirname(link)), link)

    def _reg(self, name, path, fs=None):
        self.n += 1
        no = f"8:{self.n}"
        self.w(f"{path}/dev", no)
        self.ln(f"sys/class/block/{name}", path)
        self.ln(f"sys/dev/block/{no}", path)
        self.w(f"dev/{name}", "")
        if fs:
            self.w(f"run/udev/data/b{no}", f"E:ID_FS_TYPE={fs}")
        os.makedirs(f"{self.r}/{path}/holders", exist_ok=True)
        return no

    def disk(self, name, ctrl, parts=(), gb=256, driver="ahci", model="DISK", serial=None, fs=None, removable=0, extra=None):
        """ctrl: sysfs path of the device below /sys/devices; parts: file system of each partition"""
        dev = f"sys/devices/{ctrl}"
        path = f"{dev}/block/{name}" if not name.startswith("nvme") else f"{dev}/{name}"
        self._reg(name, path, fs)
        self.ln(f"sys/block/{name}", path)
        for k, v in {"size": gb * 2000000, "removable": removable, "ro": 0, "queue/rotational": 0, "queue/logical_block_size": 512}.items():
            self.w(f"{path}/{k}", str(v))
        self.w(f"{dev}/model", model)
        s = serial or f"SN-{name}"
        if name.startswith("nvme"):
            self.w(f"{dev}/serial", s)
        else:
            self.w(f"{dev}/vpd_pg80", bytes([0, 0x80, 0, len(s)]) + s.encode())
        self.ln(f"{path}/device", dev)
        self.w(f"sys/bus/drivers/{driver}/x", "")
        if not os.path.lexists(f"{self.r}/{os.path.dirname(dev)}/driver"):
            self.ln(f"{os.path.dirname(dev)}/driver", f"sys/bus/drivers/{driver}")
        for k, v in (extra or {}).items():
            self.w(f"{path}/{k}", v)
        for i, f in enumerate(parts, 1):
            pn = f"{name}p{i}" if name[-1].isdigit() else f"{name}{i}"
            pp = f"{path}/{pn}"
            self._reg(pn, pp, f)
            self.w(f"{pp}/partition", str(i)); self.w(f"{pp}/start", str(2048 + i * 1000000)); self.w(f"{pp}/size", "900000")

    def virt(self, name, on=(), dmname=None, uuid=None, backing=None):
        path = f"sys/devices/virtual/block/{name}"
        self._reg(name, path)
        self.ln(f"sys/block/{name}", path)
        self.w(f"{path}/size", "1000000")
        if dmname:
            self.w(f"{path}/dm/name", dmname); self.w(f"{path}/dm/uuid", uuid)
            self.ln(f"dev/mapper/{dmname}", f"dev/{name}")
        if backing:
            self.w(f"{path}/loop/backing_file", backing)
        for o in on:
            os.symlink(f"/x/{name}", f"{os.path.realpath(self.r + '/sys/class/block/' + o)}/holders/{name}")

    def mount(self, point, dev=None, fs="ext4", source=None, no=None):
        if dev and not no:
            no = open(f"{self.r}/sys/class/block/{dev}/dev").read().strip()
        self.mi.append(f"30 1 {no or '0:50'} / {point} rw - {fs} {source or ('/dev/' + dev if dev else fs)} rw")

    def swap(self, p):
        with open(f"{self.r}/proc/swaps", "a") as f:
            f.write(f"{p}                 partition\t1\t0\t-2\n")

    def run(self, *a):
        for p in ("self", "1"):
            self.w(f"proc/{p}/mountinfo", "\n".join(self.mi))
        e = dict(os.environ, NBL_TEST_ROOT=self.r)
        q = subprocess.run([EXE, *a], env=e, capture_output=True, text=True, stdin=subprocess.DEVNULL)
        return q.returncode, q.stdout

    def end(self):
        shutil.rmtree(self.r)


def check(name, cond, text=""):
    global fails
    if not cond:
        fails += 1
        print(f"FAIL {name}\n{text}")


SYS, SWAP, USED, UNKNOWN = "was started from it", "is used as swap", "is in use by", "could not be determined"
SATA = "pci0000:00/0000:00:17.0/ata{0}/host{0}/target{0}:0:0/{0}:0:0:0"
USB = "pci0000:00/0000:00:14.0/usb2/2-{0}/2-{0}:1.0/host9/target9:0:0/9:0:0:{0}"


def state(pc, dev, name, want, no=(), code=0):
    rc, t = pc.run("info", dev)
    check(name + " exit", rc == code, t)
    for x in want:
        check(f"{name}: expected '{x}'", x in t, t)
    for x in (SYS, SWAP, USED, UNKNOWN):
        if x not in want:
            check(f"{name}: unexpected '{x}'", x not in t, t)
    for x in no:
        check(f"{name}: unexpected '{x}'", x not in t, t)
    # nothing may ever be erased in the test program
    rc, t = pc.run("erase", dev, "--confirm", f"SN-{dev.split('/')[-1]}", "--no-report")
    check(name + " erase refused", rc == 4, t)


# 1. Ubuntu live stick, internal drives behind AHCI and Intel VMD
p = Pc()
VMD = "pci0000:00/0000:00:0e.0/pci10000:e0/10000:e0:06.0/10000:e1:00.0/nvme/nvme0"
p.w("sys/bus/drivers/vmd/x", ""); p.ln("sys/devices/pci0000:00/0000:00:0e.0/driver", "sys/bus/drivers/vmd")
p.w("sys/bus/drivers/nvme/x", ""); p.ln("sys/devices/pci0000:00/0000:00:0e.0/pci10000:e0/10000:e0:06.0/10000:e1:00.0/driver", "sys/bus/drivers/nvme")
p.disk("sda", SATA.format(1), ["vfat", "BitLocker"], model="SSD PHISON")
p.disk("sdb", USB.format(1), ["iso9660", "vfat"], driver="usb-storage", model="STICK", removable=1)
p.disk("sdc", USB.format(2), [], gb=0, driver="usb-storage", removable=1)
p.disk("nvme0n1", VMD, ["ntfs"], gb=512, driver="nvme", model="PM9A1")
p.virt("loop0", backing="/cdrom/casper/filesystem.squashfs"); p.virt("loop1")
p.mount("/", fs="overlay"); p.mount("/cdrom", "sdb1", "iso9660"); p.mount("/rofs", "loop0", "squashfs")
p.mount("/media/ubuntu/My\\040Disk", "nvme0n1p1", "ntfs3")
state(p, "sda", "live: sata", ["SATA, driver ahci", "BitLocker", "SN-sda"])
state(p, "/dev/sdb", "live: stick", [SYS, "USB, driver usb-storage"])
state(p, "nvme0n1", "live: vmd", ["NVMe (VMD), driver nvme", "/dev/nvme0n1p1 on /media/ubuntu/My Disk"])
state(p, "SN-nvme0n1", "live: by serial", ["PM9A1"])
rc, t = p.run("list")
check("list", rc == 0 and "loop" not in t and "card reader slots): sdc" in t and t.count("serial") == 3, t)
rc, t = p.run("info", "sdc"); check("no medium", rc == 0 and "no medium" in t, t)
rc, t = p.run("info", "/dev/sda1"); check("partition", rc == 3 and "is a partition" in t and "/dev/sda" in t, t)
rc, t = p.run("info", "0"); check("number", rc == 3, t)
rc, t = p.run("info", "/dev/loop0"); check("loop", rc == 3, t)
p.end()

# 2. Live system in memory (toram): stick not needed any more; live system started from an ISO on a hard disk
p = Pc()
p.disk("sda", SATA.format(1), ["ext4"]); p.disk("sdb", USB.format(1), ["iso9660"], driver="uas")
p.mount("/", fs="overlay"); p.virt("loop0", backing="/cdrom/casper/filesystem.squashfs"); p.mount("/rofs", "loop0", "squashfs")
state(p, "sdb", "toram: stick", [])
p.mount("/isodevice", "sda1")
state(p, "sda", "iso on disk", [SYS])
p.end()

# 2b. Live stick reconnected under a new name while running (seen: sdb -> sdc)
p = Pc()
p.disk("sda", SATA.format(1), ["ntfs"]); p.disk("sdb", USB.format(2), [], driver="uas", model="MZVLQ"); p.disk("sdc", USB.format(1), ["vfat"], gb=1, driver="usb-storage")
p.mount("/", fs="overlay"); p.mount("/cdrom", fs="vfat", source="/dev/sdb1", no="8:117"); p.w("cdrom/.size", "440000000")
state(p, "sdc", "reconnected stick", [SYS]); state(p, "sdb", "other usb drive", []); state(p, "sda", "internal drive", [])
p.w("cdrom/.size", "123")
state(p, "sdb", "medium unknown", [SYS]); state(p, "sda", "medium unknown, internal", [])
p.end()

# 3. Installed Linux: LUKS -> LVM -> root and swap; second drive only mounted
p = Pc()
p.disk("sda", SATA.format(1), ["vfat", "ext4", "crypto_LUKS"]); p.disk("sdb", SATA.format(2), ["ext4"])
p.virt("dm-0", ["sda3"], "sda3_crypt", "CRYPT-LUKS2-1"); p.virt("dm-1", ["dm-0"], "vg-root", "LVM-1"); p.virt("dm-2", ["dm-0"], "vg-swap", "LVM-2")
p.mount("/", "dm-1", source="/dev/mapper/vg-root"); p.mount("/boot", "sda2"); p.mount("/boot/efi", "sda1", "vfat"); p.mount("/data", "sdb1")
p.swap("/dev/dm-2")
state(p, "sda", "luks+lvm", [SYS, "LVM vg-root", "encryption sda3_crypt", "/dev/sda3 on /"])
state(p, "sdb", "data drive", ["/dev/sdb1 on /data"])
p.end()

# 4. RAID on whole drives and LVM without a mounted volume; swap partition; swap file
p = Pc()
for i, d in enumerate("abcdef", 1):
    p.disk("sd" + d, SATA.format(i), {"a": ["ext4"], "d": ["LVM2_member"], "e": ["swap"], "f": ["ext4"]}.get(d, []))
p.virt("md0", ["sdb", "sdc"]); p.virt("dm-0", ["sdd1"], "vg-old", "LVM-9")
p.mount("/", "sda1"); p.mount("/mnt/f", "sdf1"); p.swap("/dev/sde1"); p.swap("/mnt/f/swapfile")
state(p, "sdb", "raid 1", [USED, "RAID md0"]); state(p, "sdc", "raid 2", [USED, "RAID md0"])
state(p, "sdd", "lvm idle", [USED, "LVM vg-old"]); state(p, "sde", "swap partition", [SWAP]); state(p, "sdf", "swap file", [SWAP])
state(p, "sda", "root", [SYS])
p.end()

# 5. btrfs root on two drives (own device number 0:x, mountinfo names only the first)
p = Pc()
for i, d in enumerate("abc", 1):
    p.disk("sd" + d, SATA.format(i), ["btrfs"])
p.w("sys/fs/btrfs/uuid1/devices/sda1/x", ""); p.w("sys/fs/btrfs/uuid1/devices/sdb1/x", "")
p.mount("/", "sda1", "btrfs", no="0:33")
state(p, "sda", "btrfs 1", [SYS]); state(p, "sdb", "btrfs 2", [SYS]); state(p, "sdc", "btrfs other", [])
p.end()

# 5b. Loop devices directly on a partition or drive; btrfs data on two drives; separate /home
p = Pc()
for i, d in enumerate("abcdef", 1):
    p.disk("sd" + d, SATA.format(i), ["ext4"])
p.virt("loop1", backing="/dev/sdb1"); p.virt("loop2", backing="/dev/sdc")
p.w("sys/fs/btrfs/uuid2/devices/sdd1/x", ""); p.w("sys/fs/btrfs/uuid2/devices/sde1/x", "")
p.mount("/", "sda1"); p.mount("/mnt/l", "loop1"); p.mount("/mnt/b", "sdd1", "btrfs", no="0:44"); p.mount("/home", "sdf1")
state(p, "sdb", "loop on partition, mounted", [USED, "loop1", "/mnt/l"]); state(p, "sdc", "loop on drive, idle", [USED, "loop2"])
state(p, "sdd", "btrfs data 1", [USED, "btrfs with 2"]); state(p, "sde", "btrfs data 2", [USED, "btrfs with 2"])
state(p, "sdf", "home", [SYS])
p.end()

# 6. Root on ZFS (no block device in mountinfo) and no mount information at all: refuse everything
p = Pc()
p.disk("sda", SATA.format(1), ["zfs_member"]); p.mount("/", fs="zfs", source="rpool/ROOT/ubuntu", no="0:29")
state(p, "sda", "zfs", [UNKNOWN])
p.mi = []
state(p, "sda", "no mountinfo", [UNKNOWN])
p.end()

# 7. NVMe with multipath support: the head is below devices/virtual, single paths are hidden
p = Pc()
SUB = "virtual/nvme-subsystem/nvme-subsys0"
p.disk("nvme0n1", SUB, ["ext4"], driver="none", model="PM1733")
p.w("sys/bus/drivers/nvme/x", ""); C = "sys/devices/pci0000:00/0000:01:00.0/nvme/nvme0"
p.w(f"{C}/model", "PM1733"); p.ln("sys/devices/pci0000:00/0000:01:00.0/driver", "sys/bus/drivers/nvme"); p.ln(f"sys/devices/{SUB}/nvme0", C)
p.w(f"{C}/nvme0c0n1/hidden", "1"); p.w(f"{C}/nvme0c0n1/size", "512000000"); p.ln("sys/block/nvme0c0n1", f"{C}/nvme0c0n1")
p.mount("/", fs="overlay")
state(p, "nvme0n1", "multipath", ["driver nvme", "PM1733"])
rc, t = p.run("list"); check("hidden path", t.count("serial") == 1, t)
p.end()

# 8. Intel RST remapping (older chipsets): the AHCI controller hides NVMe drives
p = Pc()
p.disk("sda", SATA.format(1), ["ext4"]); p.mount("/", fs="overlay")
p.w("sys/bus/pci/drivers/ahci/0000:00:17.0/remapped_nvme", "0")
rc, t = p.run("list"); check("no remapping", "RST" not in t, t)
p.w("sys/bus/pci/drivers/ahci/0000:00:17.0/remapped_nvme", "1")
rc, t = p.run("list"); check("remapping", "1 NVMe drive" in t and "RST" in t, t)
p.end()

print(f"linux_detect_test: {fails} FAILED" if fails else "linux_detect_test: all passed")
sys.exit(1 if fails else 0)
