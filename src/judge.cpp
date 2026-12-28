// SPDX-License-Identifier: GPL-3.0-or-later
// NoBitsLeft - what is on this drive?
// Copyright (c) 2026 Markus Debus
#include "judge.h"
#include "common.h"
#include <algorithm>

namespace nbl {

static const unsigned PIECE = 4096;

// solid: long or checked enough that noise does not produce it by accident, not even on 20 TB.
// (Three bytes "match" once in 16 million pieces of noise, and that is only 64 GB)
struct Sig { const char * code, * name; bool solid; };
static const Sig SIGS[] = {
  { "ntfs", "NTFS", true }, { "exfat", "exFAT", true }, { "fat", "FAT", true }, { "refs", "ReFS", true }, { "ext", "ext2/3/4", true },
  { "xfs", "XFS", true }, { "btrfs", "Btrfs", true }, { "apfs", "APFS", true }, { "hfs", "HFS+", true }, { "lvm", "LVM", true },
  { "mdraid", "Linux RAID", true }, { "swap", "Linux swap", true }, { "bitlocker", "BitLocker", true }, { "luks", "LUKS", true },
  { "gpt", "GPT", true }, { "mbr", "MBR", true },
  { "sqlite", "SQLite", true }, { "exe", "EXE/DLL", true }, { "elf", "ELF", true }, { "registry", "Windows registry", true }, { "evtx", "Windows event log", true },
  { "office", "Office (old)", true }, { "png", "PNG", true }, { "text", "text", true }, { "riff", "WAV/AVI/WebP", true }, { "mp4", "MP4/MOV", true },
  { "pdf", "PDF", true }, { "zip", "ZIP/Office", true }, { "7z", "7-Zip", true }, { "rar", "RAR", true }, { "xz", "xz", true }, { "bz2", "bzip2", true },
  { "jpeg", "JPEG", false }, { "mp3", "MP3", false }, { "mkv", "MKV/WebM", false }, { "gz", "gzip", false }, { "zst", "Zstandard", false },
};

std::string signature_name(const std::string & code)
{
  for (const Sig & s : SIGS) if (code == s.code) return s.name;
  return code;
}

static bool is(const uint8_t * p, unsigned at, const char * magic, size_t len) { return !memcmp(p + at, magic, len); }
template <size_t N> static bool is(const uint8_t * p, unsigned at, const char (&magic)[N]) { return is(p, at, magic, N - 1); }

// p: a whole piece. Returns the code of the first signature that fits, nullptr: none
static const char * signature(const uint8_t * p, uint64_t off)
{
  // Containers and partition tables
  if (is(p, 3, "-FVE-FS-") || is(p, 0, "-FVE-FS-")) return "bitlocker";
  if (is(p, 0, "LUKS\xba\xbe") || is(p, 0, "SKUL\xba\xbe")) return "luks";
  for (unsigned s = 0; s < PIECE; s += 512) {
    if (is(p, s, "EFI PART")) return "gpt";
    if (s < 2048 && is(p, s, "LABELONE")) return "lvm";
  }
  // File systems
  if (is(p, 3, "NTFS    ")) return "ntfs";
  if (is(p, 3, "EXFAT   ")) return "exfat";
  if (is(p, 3, "ReFS\0\0\0\0")) return "refs";
  if (p[510] == 0x55 && p[511] == 0xaa && (is(p, 82, "FAT32   ") || is(p, 54, "FAT16   ") || is(p, 54, "FAT12   "))) return "fat";
  if (le16(p + 1080) == 0xef53 && le16(p + 1082) < 8 && le16(p + 1084) >= 1 && le16(p + 1084) <= 3 && le32(p + 1096) <= 4 && le32(p + 1100) <= 1) return "ext";
  if (is(p, 0, "XFSB\0\0") && (p[6] || p[7] || p[5])) return "xfs";
  if (is(p, 64, "_BHRfS_M")) return "btrfs";
  if (is(p, 32, "NXSB") && le32(p + 36) >= 4096 && le32(p + 36) <= 65536 && !(le32(p + 36) & 4095)) return "apfs";
  if (is(p, 1024, "H+\0\x04") || is(p, 1024, "HX\0\x05")) {
    const uint32_t bs = ((uint32_t)p[1064] << 24) | (p[1065] << 16) | (p[1066] << 8) | p[1067];
    if (bs >= 512 && !(bs & (bs - 1))) return "hfs";
  }
  if (le32(p) == 0xa92b4efc && le32(p + 4) == 1 && le32(p + 8) < 256) return "mdraid";
  if (is(p, 4086, "SWAPSPACE2")) return "swap";
  if ((is(p, 0, "FILE0\0") || is(p, 0, "FILE*\0")) && le16(p + 6) < 8) return "ntfs";       // the famous MFT
  if (is(p, 0, "INDX(\0") && le16(p + 6) < 16) return "ntfs";
  // Files. They start at a cluster, so at the beginning of a piece
  if (is(p, 0, "SQLite format 3\0")) return "sqlite";
  if (is(p, 0, "\x89PNG\r\n\x1a\n")) return "png";
  if (is(p, 0, "\xd0\xcf\x11\xe0\xa1\xb1\x1a\xe1")) return "office";
  if (is(p, 0, "ElfFile\0")) return "evtx";
  if (is(p, 0, "regf") && le32(p + 20) == 1) return "registry";
  if (is(p, 0, "MZ")) { const uint32_t e = le32(p + 60); if (e >= 64 && e < PIECE - 4 && is(p, e, "PE\0\0")) return "exe"; }
  if (is(p, 0, "\x7f" "ELF") && (p[4] == 1 || p[4] == 2) && (p[5] == 1 || p[5] == 2) && p[6] == 1) return "elf";
  if (is(p, 0, "RIFF") && (is(p, 8, "WAVE") || is(p, 8, "AVI ") || is(p, 8, "WEBP"))) return "riff";
  if (is(p, 4, "ftyp") && !p[0] && !p[1]) return "mp4";
  if (is(p, 0, "\xff\xd8\xff") && (p[3] == 0xe0 || p[3] == 0xe1 || p[3] == 0xdb || p[3] == 0xee)) return "jpeg";
  if (is(p, 0, "%PDF-1") || is(p, 0, "%PDF-2")) return "pdf";
  if (is(p, 0, "PK\x03\x04") && p[4] < 64 && !p[5]) return "zip";
  if (is(p, 0, "7z\xbc\xaf\x27\x1c")) return "7z";
  if (is(p, 0, "Rar!\x1a\x07")) return "rar";
  if (is(p, 0, "\xfd" "7zXZ\0")) return "xz";
  if (is(p, 0, "BZh") && is(p, 4, "1AY&SY")) return "bz2";
  if (is(p, 0, "\x1f\x8b\x08") && p[3] < 32 && (p[8] == 0 || p[8] == 2 || p[8] == 4) && (p[9] < 14 || p[9] == 255)) return "gz";
  if (is(p, 0, "\x28\xb5\x2f\xfd")) return "zst";
  if (is(p, 0, "ID3") && p[3] >= 2 && p[3] <= 4 && !p[4]) return "mp3";
  if (is(p, 0, "\x1a\x45\xdf\xa3")) return "mkv";
  // Last, because a FAT boot sector has the same two bytes at the end
  if (!off && p[510] == 0x55 && p[511] == 0xaa) return "mbr";
  return nullptr;
}

static bool is_text(const uint8_t * p, unsigned n)
{
  unsigned good = 0;
  for (unsigned i = 0; i < n; i++) good += (p[i] >= 32 && p[i] < 127) || p[i] == '\n' || p[i] == '\r' || p[i] == '\t';
  return good == n;
}

// Pearson's chi-squared test: are all 256 bytes equally popular? Noise gives 255 +- 23
static double chi2(const uint64_t * h, uint64_t n)
{
  const double e = n / 256.0;
  double s = 0;
  for (int i = 0; i < 256; i++) s += (h[i] - e) * (h[i] - e);
  return s / e;
}

void look_at(Evidence & e, uint64_t off, const uint8_t * p, unsigned n)
{
  bool something = false;
  for (unsigned o = 0; o < n; o += PIECE) {
    const uint8_t * q = p + o;
    const unsigned m = std::min(PIECE, n - o);
    // The same bytes again and again: period 1 to 512
    unsigned period = 0;
    for (unsigned k : { 1u, 2u, 3u, 4u, 8u, 16u, 32u, 64u, 128u, 256u, 512u })
      if (m > k && !memcmp(q, q + k, m - k)) { period = k; break; }
    if (period == 1 && (q[0] == 0 || q[0] == 0xff)) { e.empty++; continue; }
    something = true;
    e.first = std::min(e.first, off + o);
    if (period) {
      e.pattern++;
      std::string x;
      for (unsigned i = 0; i < std::min(period, 8u); i++) x += fmt("%02X", q[i]);
      if (period > 8) x += "...";
      if (e.pattern_hex.empty()) e.pattern_hex = x;
      else if (e.pattern_hex != x) e.pattern_hex = "*";
      continue;
    }
    if (m == PIECE)
      if (const char * s = signature(q, off + o)) {
        e.found[s]++;
        const std::string c = s;
        if (c == "gpt" || c == "mbr" || c == "bitlocker" || c == "luks") { e.tables++; e.data++; continue; }
      }
    uint64_t h[256] = {};
    for (unsigned i = 0; i < m; i++) h[q[i]]++;
    const double c = chi2(h, m);
    if (m >= 2048 && c > 150 && c < 400) {
      e.noise++;
      for (int i = 0; i < 256; i++) e.bytes[(size_t)i] += h[i];
    } else {
      e.data++;
      // 34 sectors at the start, 33 at the end (4K drives: 6 and 5)
      if (off + o < 6 * PIECE || (e.size && off + o + m > e.size - std::min<uint64_t>(e.size, 5 * PIECE))) e.edge++;
      if (is_text(q, m)) e.found["text"]++;
    }
  }
  if (something) e.places++;
}

void add(Evidence & t, const Evidence & f)
{
  t.empty += f.empty; t.pattern += f.pattern; t.noise += f.noise; t.data += f.data;
  t.tables += f.tables; t.edge += f.edge; t.places += f.places;
  t.first = std::min(t.first, f.first);
  for (size_t i = 0; i < 256; i++) t.bytes[i] += f.bytes[i];
  for (const auto & x : f.found) t.found[x.first] += x.second;
  if (t.pattern_hex.empty()) t.pattern_hex = f.pattern_hex;
  else if (!f.pattern_hex.empty() && f.pattern_hex != t.pattern_hex) t.pattern_hex = "*";
}

// Signatures of file systems and files (not of tables and containers)
static bool solid_find(const Evidence & e)
{
  for (const Sig & s : SIGS) {
    const std::string c = s.code;
    if (s.solid && c != "gpt" && c != "mbr" && c != "bitlocker" && c != "luks" && e.found.count(c)) return true;
  }
  // The short ones happen by accident, but not again and again
  uint64_t weak = 0;
  for (const Sig & s : SIGS) if (!s.solid) { const auto x = e.found.find(s.code); if (x != e.found.end()) weak += x->second; }
  return weak >= 3 + e.noise / 100000000;
}

Judgement judge(const Evidence & e, bool complete)
{
  const uint64_t used = e.used(), structure = e.structure();
  if (!used) return { e.empty ? "empty" : "unknown", e.empty && complete ? "sure" : "unclear" };
  // A container with a name tag. What else is there matters: a boot partition is no secret, but the
  // unencrypted partition with the holiday photos next to it would be. We cannot tell which it is, so say it
  if ((e.found.count("bitlocker") || e.found.count("luks")) && e.noise * 2 >= used) {
    if (solid_find(e) || structure + e.pattern > 64 + e.noise / 1000) return { "mixed", "sure" };
    return { "encrypted", structure > 2 ? "likely" : "sure" };
  }
  // Noise that looks like data by bad luck: less than one piece in a million
  const bool chance = e.noise > 1000 && structure <= 1 + e.noise / 1000000;
  if (solid_find(e)) return { "data", structure >= 4 ? "sure" : "likely" };
  if (structure && !chance) return { "data", structure >= 64 ? "sure" : structure >= 8 ? "likely" : "unclear" };
  if (e.noise) {
    // Every single piece of a film or an archive may pass as noise, but all of them together mostly do
    // not: compressed data has favourite bytes, and with enough of it they show. The best packers (xz)
    // leave nothing to see, so "random" is never more than likely
    uint64_t n = 0;
    for (uint64_t x : e.bytes) n += x;
    if (n >= 1u << 20 && chi2(e.bytes.data(), n) > 400) return { "data", "likely" };
    if (e.noise * 10 >= used * 9 || !e.pattern) return { "random", e.noise >= 1000 ? "likely" : "unclear" };
    return { "pattern", "unclear" };
  }
  if (e.pattern) return { "pattern", complete ? "sure" : "likely" };
  return { "table", complete ? "sure" : "unclear" };
}

bool enough(const Evidence & e)
{
  // Real data: several places, so that one forgotten block does not speak for the whole drive. With
  // encryption go on: there may be something unencrypted further back
  if (e.places < 4 || e.found.count("bitlocker") || e.found.count("luks")) return false;
  return (solid_find(e) && e.structure() >= 16) || (e.structure() >= 256 && e.data * 4 > e.noise);
}

static std::string join_found(const Evidence & e)
{
  std::string s;
  for (const Sig & x : SIGS) if (e.found.count(x.code)) s += (s.empty() ? "" : ", ") + std::string(x.name);
  return s;
}

std::string judgement_text(const Judgement & j, const Evidence & e)
{
  std::string t;
  if (j.kind == "data") t = L("real data", "echte Daten");
  else if (j.kind == "encrypted") t = L("encrypted data (known kind of encryption)", "verschlüsselte Daten (bekannte Verschlüsselung)");
  else if (j.kind == "mixed") t = L("encrypted data (known kind of encryption), and unencrypted data as well", "verschlüsselte Daten (bekannte Verschlüsselung) und außerdem unverschlüsselte");
  else if (j.kind == "random") t = L("random data: left behind by an erase (crypto erase, random overwrite), encrypted, or strongly compressed. These cannot be told apart",
                                     "Zufallsdaten: Rest eines Löschvorgangs (Crypto Erase, Überschreiben mit Zufall), verschlüsselt oder stark komprimiert. Das lässt sich nicht unterscheiden");
  else if (j.kind == "pattern") t = L("a repeated pattern, as written by erase programs", "ein sich wiederholendes Muster, wie es Löschprogramme schreiben");
  else if (j.kind == "table") t = j.certainty == "sure" ? L("only a partition table, otherwise empty", "nur eine Partitionstabelle, sonst leer")
                                           : L("only a partition table, nothing else in the places that were read", "nur eine Partitionstabelle, sonst nichts an den gelesenen Stellen");
  else if (j.kind == "empty") return L("nothing", "nichts");
  else return L("cannot be judged", "nicht zu beurteilen");
  if (j.kind == "pattern" && e.pattern_hex != "*") t += " (" + e.pattern_hex + ")";
  t += std::string(" - ") + (j.certainty == "sure" ? L("quite sure", "ziemlich sicher") : j.certainty == "likely" ? L("likely", "wahrscheinlich") : L("uncertain", "unsicher"));
  // A freshly formatted drive is "data" as well, but hardly any
  const double share = 100.0 * (double)e.used() / (double)std::max<uint64_t>(1, e.used() + e.empty);
  t += std::string("; ") + (share < 0.1 ? L("less than 0.1 % of what was read is in use", "weniger als 0,1 % der gelesenen Blöcke enthalten Daten") : fmt(L("%.0f %% of what was read is in use", "%.0f %% der gelesenen Blöcke enthalten Daten"), share < 1 ? 1.0 : share));
  const std::string f = join_found(e);
  if (!f.empty() && j.kind != "pattern") t += std::string("; ") + L("found: ", "gefunden: ") + f;
  return t;
}

} // namespace nbl
