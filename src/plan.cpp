// SPDX-License-Identifier: GPL-3.0-or-later
// NoBitsLeft - which erase methods fit a drive
// Copyright (c) 2026 Markus Debus
//
// The Windows rules are what Windows really allows, measured on real hardware, because the
// documentation and reality have an open relationship (see README, "What Windows allows").
// Linux passes all commands on and assumes that root knows what root is doing.
#include "plan.h"

namespace nbl {

struct MethodDef { Method m; const char * id; const char * en; const char * de; bool crypto; };
static const MethodDef defs[] = {
  { Method::ReinitCrypto, "reinit-crypto", "Sanitize crypto erase (Windows reinitialize)", "Sanitize Crypto Erase (Windows-Neuinitialisierung)", true },
  { Method::ReinitBlock, "reinit-block", "Sanitize block erase (Windows reinitialize)", "Sanitize Block Erase (Windows-Neuinitialisierung)", false },
  { Method::ReinitDefault, "reinit-default", "Format with crypto erase (Windows reinitialize)", "Format mit Crypto Erase (Windows-Neuinitialisierung)", true },
  { Method::ScsiSanitizeCrypto, "scsi-sanitize-crypto", "Sanitize crypto erase (SCSI translation)", "Sanitize Crypto Erase (SCSI-Übersetzung)", true },
  { Method::ScsiSanitizeBlock, "scsi-sanitize-block", "Sanitize block erase (SCSI translation)", "Sanitize Block Erase (SCSI-Übersetzung)", false },
  { Method::NvmeSanitizeCrypto, "nvme-sanitize-crypto", "NVMe Sanitize crypto erase", "NVMe Sanitize Crypto Erase", true },
  { Method::NvmeSanitizeBlock, "nvme-sanitize-block", "NVMe Sanitize block erase", "NVMe Sanitize Block Erase", false },
  { Method::NvmeFormatCrypto, "nvme-format-crypto", "NVMe Format, cryptographic erase", "NVMe Format, kryptografisches Löschen", true },
  { Method::NvmeFormatUser, "nvme-format", "NVMe Format, user data erase", "NVMe Format, Benutzerdaten löschen", false },
  { Method::AtaSanitizeCrypto, "ata-sanitize-crypto", "ATA Sanitize crypto scramble", "ATA Sanitize Crypto Scramble", true },
  { Method::AtaSanitizeBlock, "ata-sanitize-block", "ATA Sanitize block erase", "ATA Sanitize Block Erase", false },
  { Method::AtaSecureEraseEnh, "ata-secure-erase-enhanced", "ATA Enhanced Secure Erase", "ATA Enhanced Secure Erase", true },
  { Method::AtaSecureErase, "ata-secure-erase", "ATA Secure Erase", "ATA Secure Erase", false },
  { Method::SatSanitizeBlock, "sat-sanitize-block", "ATA Sanitize block erase (SAT)", "ATA Sanitize Block Erase (SAT)", false },
  { Method::SatSecureEraseEnh, "sat-secure-erase-enhanced", "ATA Enhanced Secure Erase (SAT)", "ATA Enhanced Secure Erase (SAT)", true },
  { Method::SatSecureErase, "sat-secure-erase", "ATA Secure Erase (SAT)", "ATA Secure Erase (SAT)", false },
  { Method::SatSanitizeCrypto, "sat-sanitize-crypto", "ATA Sanitize crypto scramble (SAT)", "ATA Sanitize Crypto Scramble (SAT)", true },
  { Method::Overwrite, "overwrite", "Overwrite", "Überschreiben", false },
};

const char * method_id(Method m)
{
  for (auto & d : defs) if (d.m == m) return d.id;
  return "?";
}

std::string method_text(Method m)
{
  for (auto & d : defs) if (d.m == m) return L(d.en, d.de);
  return "?";
}

bool parse_method(const std::string & s, Method & m)
{
  for (auto & d : defs) if (s == d.id) { m = d.m; return true; }
  return false;
}

bool crypto_scramble_unsafe(const Drive & d) { return d.name().find("SUV400S37") != std::string::npos; }   // Kingston UV400

bool method_available(Method m)
{
  if (ON_WINDOWS) return true;
  const char * id = method_id(m);
  return strncmp(id, "reinit-", 7) && strncmp(id, "sat-", 4) && strncmp(id, "scsi-", 5);
}

bool method_is_crypto(Method m)
{
  // Enhanced Secure Erase may write a vendor pattern or change the key: treat as "random allowed"
  for (auto & d : defs) if (d.m == m) return d.crypto;
  return false;
}

static bool is_hdd(const Drive & d)
{
  if (d.ata.ok && d.ata.rpm > 1 && d.ata.rpm != 0xffff) return true;
  return d.seek_known && d.seek_penalty;
}

// Only the drive's own word counts: it names a rotation rate and knows no TRIM. Hard disks with shingled
// tracks (SMR) often do know it, and then they strike deleted areas from the list like an SSD. What the
// system believes is not enough: RAID volumes, virtual disks and USB sticks pose as hard disks as well
bool surely_hard_disk(const Drive & d)
{
  return !d.is_nvme() && d.ata.ok && d.ata.rpm > 1 && d.ata.rpm != 0xffff && !d.ata.trim;
}

bool freeze_blocks_secure_erase(const Drive & d)
{
  return d.ata.ok && d.ata.sec_supported && d.ata.sec_frozen && !d.ata.sec_enabled && !d.ata.sec_locked;
}

Plan make_plan(const Drive & d, bool winpe)
{
  Plan p;
  auto add = [&](Method m) { p.methods.push_back(m); if (m != Method::Overwrite) p.own_erase = true; };
  const bool hdd = is_hdd(d);

  if (d.bustype == BUS_USB && !d.is_ata() && !d.bridge_model.empty()) {
    p.notes.push_back(Msg("usb_nvme", L("NVMe drive in a USB adapter: the adapter does not pass on Sanitize or Format (tested with Realtek RTL9210); NoBitsLeft overwrites the drive.",
                        "NVMe-Laufwerk im USB-Adapter: Der Adapter gibt Sanitize und Format nicht weiter (getestet mit Realtek RTL9210); NoBitsLeft überschreibt das Laufwerk.")));
    p.alternatives.push_back(Msg("install_m2", L("Install the drive directly in an M.2 slot of a computer and erase it there (NVMe Sanitize, a few seconds).",
                               "Laufwerk direkt in einen M.2-Steckplatz eines Rechners einbauen und dort löschen (NVMe Sanitize, wenige Sekunden).")));
  } else if (d.bustype == BUS_USB && !d.is_ata()) {
    p.notes.push_back(Msg("usb_generic", L("USB drive: the erase commands of the drive depend on the USB bridge and are usually not passed on; NoBitsLeft overwrites the drive.",
                        "USB-Laufwerk: Die Löschbefehle des Laufwerks hängen vom USB-Adapter ab und werden meist nicht weitergegeben; NoBitsLeft überschreibt das Laufwerk.")));
    p.alternatives.push_back(Msg("connect_directly", L("Connect the drive directly (SATA/NVMe) to use its own erase function.",
                               "Laufwerk direkt anschließen (SATA/NVMe), um seine eigene Löschfunktion zu nutzen.")));
  } else if (d.is_nvme() && d.rst) {
    p.notes.push_back(Msg("rst_nvme", fmt(L("NVMe behind Intel RST/VMD (driver %s): the driver blocks Sanitize and Format.",
                            "NVMe hinter Intel RST/VMD (Treiber %s): Der Treiber blockiert Sanitize und Format."), d.driver.c_str()), { d.driver }));
    p.alternatives.push_back(Msg("bios_wipe", L("Erase function in the BIOS/UEFI setup of the computer (e.g. \"Data Wipe\", \"Secure Erase\").",
                               "Löschfunktion im BIOS/UEFI-Setup des Rechners (z. B. \"Data Wipe\", \"Secure Erase\").")));
    p.alternatives.push_back(Msg("switch_ahci", L("Switch the storage mode from RST/VMD to AHCI (Windows may then need repair) or erase the drive in another computer.",
                               "Speichermodus von RST/VMD auf AHCI umstellen (Windows startet dann evtl. nicht mehr ohne Reparatur) oder das Laufwerk in einem anderen Rechner löschen.")));
    p.alternatives.push_back(Msg("winpe_ms_driver", L("WinPE medium with the Microsoft NVMe driver (only if VMD is switched off).",
                               "WinPE-Medium mit dem Microsoft-NVMe-Treiber (nur bei ausgeschaltetem VMD).")));
  } else if (d.is_nvme()) {
    const NvmeInfo & n = d.nvme;
    // Block erase first: afterwards the cells are empty, and anybody can see that. After a crypto erase there is
    // noise, and one has to believe that the key is gone
    if (!ON_WINDOWS) {
      if (n.san_block()) add(Method::NvmeSanitizeBlock);
      if (n.san_crypto()) add(Method::NvmeSanitizeCrypto);
      if (n.format_supported()) add(Method::NvmeFormatUser);
      if (n.format_supported() && n.format_crypto()) add(Method::NvmeFormatCrypto);
    } else {
      if (n.san_block()) { add(Method::ReinitBlock); add(Method::ScsiSanitizeBlock); }
      if (n.san_crypto()) { add(Method::ReinitCrypto); add(Method::ScsiSanitizeCrypto); }
      if (!n.san_crypto() && !n.san_block() && n.format_crypto()) add(Method::ReinitDefault);
    }
    if (winpe) {
      if (n.san_block()) add(Method::NvmeSanitizeBlock);
      if (n.san_crypto()) add(Method::NvmeSanitizeCrypto);
      if (n.format_supported()) add(Method::NvmeFormatUser);
      if (n.format_supported() && n.format_crypto()) add(Method::NvmeFormatCrypto);
    }
    // Sanitize (and Format with FNA bit 0) works on the whole drive, i.e. on all namespaces
    // (Windows shows each one as its own disk): only if no other namespace can hold data
    if (n.ok && !n.single_ns && n.nn <= 1) {
      p.methods.clear();
      p.own_erase = false;
      p.notes.push_back(Msg("same_serial_disk", L("Another disk reports the same NVMe serial number and may be part of the same drive; its erase functions could erase that disk too, so only overwriting is used.",
                          "Ein weiterer Datenträger meldet dieselbe NVMe-Seriennummer und gehört evtl. zum selben Laufwerk; die Löschfunktionen könnten ihn mitlöschen, daher wird nur überschrieben.")));
    } else if (n.ok && !n.single_ns) {
      p.methods.clear();
      p.own_erase = false;
      p.notes.push_back(Msg("namespaces", fmt(L("The drive supports up to %u namespaces and other namespaces may hold data (shown as other disks); its erase functions would erase them too, so only overwriting is used.",
                              "Das Laufwerk unterstützt bis zu %u Namensbereiche, und andere Namensbereiche können Daten enthalten (sichtbar als weitere Datenträger); seine Löschfunktionen würden sie mitlöschen, daher wird nur überschrieben."), (unsigned)n.nn), { std::to_string(n.nn) }));
    } else if (n.nn > 1 && !n.nsid) {
      // Format directly needs the namespace ID of this disk, which is not known reliably
      std::vector<Method> keep;
      for (Method m : p.methods) if (m != Method::NvmeFormatCrypto && m != Method::NvmeFormatUser) keep.push_back(m);
      p.methods = keep;
      p.own_erase = !keep.empty();
    }
    if (!ON_WINDOWS && n.ok && !p.own_erase && n.single_ns) {
      p.notes.push_back(Msg("no_sanitize_format", L("The drive offers neither Sanitize nor a usable Format.", "Das Laufwerk bietet weder Sanitize noch ein nutzbares Format.")));
    } else if (ON_WINDOWS && !p.own_erase && n.single_ns && winpe && n.format_supported()) {
      p.notes.push_back(Msg("format_ns_unknown", L("The drive does not offer Sanitize; Format is not used because the drive supports several namespaces and the ID of this one is not known reliably.",
                          "Das Laufwerk bietet kein Sanitize; Format wird nicht verwendet, weil das Laufwerk mehrere Namensbereiche unterstützt und die ID dieses Namensbereichs nicht sicher bekannt ist.")));
    } else if (ON_WINDOWS && !p.own_erase && n.single_ns) {
      p.notes.push_back(Msg("no_windows_erase", L("The drive offers neither Sanitize nor Format with crypto erase, the only erase functions Windows allows here.",
                          "Das Laufwerk bietet weder Sanitize noch Format mit Crypto Erase - nur diese Löschfunktionen lässt Windows hier zu.")));
      if (!winpe && n.format_supported() && n.nn <= 1)
        p.alternatives.push_back(Msg("winpe_format", L("WinPE medium: NVMe Format with user data erase is possible there.",
                                   "WinPE-Medium: Dort ist NVMe Format mit Löschen der Benutzerdaten möglich.")));
    }
    if (!n.ok)
      p.notes.push_back(Msg("nvme_unknown", L("NVMe identify data not readable; capabilities unknown.", "NVMe-Identify-Daten nicht lesbar; Fähigkeiten unbekannt.")));
    if (ON_WINDOWS && !d.driver.empty() && strcasecmp(d.driver.c_str(), "stornvme") != 0)
      p.notes.push_back(Msg("other_driver", fmt(L("Driver %s instead of the Microsoft driver stornvme: erase commands are tried, the driver may refuse them.",
                              "Treiber %s statt des Microsoft-Treibers stornvme: Die Löschbefehle werden versucht, der Treiber lehnt sie evtl. ab."), d.driver.c_str()), { d.driver }));
  } else if (d.is_ata()) {
    const AtaInfo & a = d.ata;
    const bool sec_ok = a.sec_supported && !a.sec_frozen && !a.sec_enabled && !a.sec_locked && !a.sec_count_expired;
    // Block erase before crypto scramble: a tested SSD reported success for crypto scramble
    // and then served the old data as if nothing had happened. Trust, but verify.
    if (!ON_WINDOWS || (winpe && !d.rst && !d.ata_sat)) {
      if (a.san_block) add(Method::AtaSanitizeBlock);
      if (sec_ok && a.sec_enhanced) add(Method::AtaSecureEraseEnh);
      if (sec_ok) add(Method::AtaSecureErase);
    }
    // The same commands through SAT: Windows guards the front door (IOCTL_ATA_PASS_THROUGH)
    // but lets them in through SCSI, also behind Intel RST and for SATA drives in USB adapters
    if (ON_WINDOWS) {
      if (a.san_block) add(Method::SatSanitizeBlock);
      if (sec_ok && a.sec_enhanced) add(Method::SatSecureEraseEnh);
      if (sec_ok) add(Method::SatSecureErase);
    }
    // Last of all, whatever way the command takes
    if (a.san_crypto && !crypto_scramble_unsafe(d)) {
      if (!ON_WINDOWS || (winpe && !d.rst && !d.ata_sat)) add(Method::AtaSanitizeCrypto);
      if (ON_WINDOWS) add(Method::SatSanitizeCrypto);
    }
    if (d.ata_sat)
      p.notes.push_back(Msg("usb_sata", L("SATA drive in a USB adapter: the erase commands are sent through the adapter (SAT); not every adapter passes them on.",
                          "SATA-Laufwerk im USB-Adapter: Die Löschbefehle werden durch den Adapter geschickt (SAT); nicht jeder Adapter gibt sie weiter.")));
    if (a.san_crypto && crypto_scramble_unsafe(d))
      p.notes.push_back(Msg("scramble_unsafe", L("Crypto scramble is not used: this model reports success without erasing, and in a test it no longer answered afterwards.",
                          "Crypto Scramble wird nicht verwendet: Dieses Modell meldet Erfolg, ohne zu löschen, und antwortete in einem Test danach nicht mehr.")));
    else if (a.san_crypto)
      p.notes.push_back(Msg("scramble_last", L("Crypto scramble is tried last: some drives report success without erasing (found in tests); the verification shows it.",
                          "Crypto Scramble wird zuletzt versucht: Manche Laufwerke melden Erfolg, ohne zu löschen (im Test gefunden); die Prüfung zeigt das.")));
    // SECURITY FREEZE LOCK only covers the security commands. Sanitize has a freeze lock of its own, which
    // hardly any BIOS uses. That is why a frozen drive can be erased without a nap. But only block erase is
    // as good as Secure Erase; crypto scramble alone is not (see above)
    p.frozen_matters = freeze_blocks_secure_erase(d) && !a.san_block;
    if (freeze_blocks_secure_erase(d) && !p.frozen_matters)
      p.notes.push_back(Msg("frozen_harmless", L("The drive is frozen (security commands locked by the BIOS). That only blocks ATA Secure Erase. ATA Sanitize has commands of its own and works anyway.",
                          "Das Laufwerk ist eingefroren (Sicherheitsbefehle durch das BIOS gesperrt). Das blockiert nur ATA Secure Erase. ATA Sanitize hat eigene Befehle und funktioniert trotzdem.")));
    else if (p.frozen_matters) {
      p.notes.push_back(Msg("frozen", L("The drive is frozen (security commands locked by the BIOS until the next power cycle), so ATA Secure Erase is not possible now.",
                          "Das Laufwerk ist eingefroren (frozen): Sicherheitsbefehle sind bis zum nächsten Ausschalten gesperrt (durch das BIOS); ATA Secure Erase ist daher jetzt nicht möglich.")));
      p.alternatives.push_back(Msg("unfreeze", L("Unfreeze with \"NoBitsLeft unfreeze\" (the computer sleeps for about 15 seconds), then try again.",
                                   "Mit \"NoBitsLeft unfreeze\" auftauen (der Rechner schläft etwa 15 Sekunden), danach erneut versuchen.")));
      p.alternatives.push_back(Msg("unfreeze_manually", L("Unfreeze: put the computer into sleep mode and wake it up (helps on some computers), or disconnect and reconnect the drive's power while the computer runs (only with hot-plug), then run NoBitsLeft again.",
                                 "Auftauen: Rechner in den Energiesparmodus versetzen und wieder aufwecken (hilft bei manchen Rechnern) oder Stromstecker des Laufwerks im laufenden Betrieb ab- und wieder anstecken (nur mit Hot-Plug), danach NoBitsLeft erneut starten.")));
    }
    if (a.sec_supported && (a.sec_enabled || a.sec_locked))
      p.notes.push_back(Msg("password_set", L("A security password is already set on the drive; ATA Secure Erase is not used.",
                          "Auf dem Laufwerk ist bereits ein Sicherheitspasswort gesetzt; ATA Secure Erase wird nicht verwendet.")));
    if (!p.own_erase && (a.sec_supported || a.san_feature))
      p.alternatives.push_back(Msg("bios_erase", L("Erase function in the BIOS/UEFI setup of the computer (runs before the drive is frozen).",
                                 "Löschfunktion im BIOS/UEFI-Setup des Rechners (läuft, bevor das Laufwerk eingefroren wird).")));
    if (!a.sec_supported && !a.san_feature)
      p.notes.push_back(Msg("no_ata_erase", L("The drive offers neither ATA Security nor Sanitize.", "Das Laufwerk bietet weder ATA Security noch Sanitize.")));
  } else {
    p.notes.push_back(Msg("bus_overwrite", fmt(L("Bus %s: no drive erase function usable; NoBitsLeft overwrites the drive.",
                            "Bus %s: keine Löschfunktion des Laufwerks nutzbar; NoBitsLeft überschreibt das Laufwerk."), d.bus.c_str()), { d.bus }));
  }

  add(Method::Overwrite);
  if (!p.own_erase) {
    if (hdd)
      p.notes.push_back(Msg("hdd_overwrite", L("Hard disk: overwriting once is sufficient (NIST SP 800-88 \"Clear\").",
                          "Festplatte: Einmaliges Überschreiben reicht aus (NIST SP 800-88 \"Clear\").")));
    else
      p.notes.push_back(Msg("ssd_overwrite", L("SSD/flash: overwriting does not reach spare areas of the drive; its own erase function is preferable.",
                          "SSD/Flash: Überschreiben erreicht die Reservebereiche des Laufwerks nicht; die eigene Löschfunktion ist vorzuziehen.")));
    p.alternatives.push_back(Msg("vendor_tool", L("Manufacturer's tool (e.g. Samsung Magician, Crucial Storage Executive, Intel MAS), often with its own boot medium.",
                               "Werkzeug des Herstellers (z. B. Samsung Magician, Crucial Storage Executive, Intel MAS), oft mit eigenem Bootmedium.")));
  }
  return p;
}

bool method_allowed(const Drive & d, Method m, std::string & why)
{
  if (m == Method::Overwrite) return true;
  if (!method_available(m)) {
    why = L("only available on Windows", "nur unter Windows verfügbar");
    return false;
  }
  switch (m) {
    case Method::ReinitCrypto: case Method::ReinitBlock: case Method::ReinitDefault:
    case Method::ScsiSanitizeCrypto: case Method::ScsiSanitizeBlock:
    case Method::NvmeSanitizeCrypto: case Method::NvmeSanitizeBlock:
    case Method::NvmeFormatCrypto: case Method::NvmeFormatUser:
      if (!d.nvme.ok) { why = L("not an NVMe drive (or its identify data is not readable)", "kein NVMe-Laufwerk (oder Identify-Daten nicht lesbar)"); return false; }
      if (!d.nvme.single_ns) { why = L("other namespaces of the drive may hold data; the method would erase them too", "andere Namensbereiche des Laufwerks können Daten enthalten; das Verfahren würde sie mitlöschen"); return false; }
      if ((m == Method::NvmeFormatCrypto || m == Method::NvmeFormatUser) && d.nvme.nn > 1 && !d.nvme.nsid) { why = L("Format needs the namespace ID of this disk, which is not known when the drive supports several namespaces", "Format braucht die Namensbereich-ID dieses Datenträgers, die bei mehreren möglichen Namensbereichen nicht sicher bekannt ist"); return false; }
      return true;
    default:
      if (!d.ata.ok) { why = L("no valid ATA identify data (not an ATA drive, or the adapter does not pass them on)", "keine gültigen ATA-Identify-Daten (kein ATA-Laufwerk oder der Adapter gibt sie nicht weiter)"); return false; }
      return true;
  }
}

std::vector<std::string> capability_lines(const Drive & d)
{
  std::vector<std::string> r;
  auto yn = [](bool b) { return b ? L("yes", "ja") : L("no", "nein"); };
  if (d.nvme.ok) {
    const NvmeInfo & n = d.nvme;
    r.push_back(fmt("NVMe Sanitize: %s%s%s%s", n.sanicap & 7 ? "" : L("not supported", "nicht unterstützt"),
                    n.san_crypto() ? "Crypto Erase " : "", n.san_block() ? "Block Erase " : "", (n.sanicap & 4) ? "Overwrite" : ""));
    r.push_back(fmt("NVMe Format: %s, %s %s", n.format_supported() ? L("supported", "unterstützt") : L("not supported", "nicht unterstützt"),
                    L("crypto erase:", "Crypto Erase:"), yn(n.format_crypto())));
    if (n.nn > 1)
      r.push_back(fmt(L("NVMe namespaces: up to %u; capacity allocated to namespaces %s of %s; only this disk holds data: %s",
                        "NVMe-Namensbereiche: bis zu %u; an Namensbereiche vergeben %s von %s; nur dieser Datenträger enthält Daten: %s"),
                      (unsigned)n.nn, n.tnvmcap ? size_str(n.tnvmcap - std::min(n.unvmcap, n.tnvmcap)).c_str() : "?",
                      n.tnvmcap ? size_str(n.tnvmcap).c_str() : "?", yn(n.single_ns)));
  }
  if (d.ata.ok) {
    const AtaInfo & a = d.ata;
    if (a.sec_supported)
      r.push_back(fmt(L("ATA Security: enabled %s, locked %s, frozen %s, enhanced erase %s, estimated time %s / %s min",
                        "ATA Security: aktiv %s, gesperrt %s, eingefroren %s, Enhanced Erase %s, geschätzte Dauer %s / %s min"),
                      yn(a.sec_enabled), yn(a.sec_locked), yn(a.sec_frozen), yn(a.sec_enhanced),
                      a.erase_min ? fmt("%u", a.erase_min).c_str() : "?", a.erase_enh_min ? fmt("%u", a.erase_enh_min).c_str() : "?"));
    else
      r.push_back(L("ATA Security: not supported", "ATA Security: nicht unterstützt"));
    r.push_back(fmt("ATA Sanitize: %s%s%s%s", a.san_feature ? "" : L("not supported", "nicht unterstützt"),
                    a.san_crypto ? "Crypto Scramble " : "", a.san_block ? "Block Erase " : "", a.san_overwrite ? "Overwrite" : ""));
  }
  if (r.empty())
    r.push_back(d.bridge_model.empty()
                ? L("none known (not readable through this connection)", "keine bekannt (über diesen Anschluss nicht abfragbar)")
                : L("NVMe identify readable through the USB adapter; erase commands are not passed on", "NVMe-Identify über den USB-Adapter lesbar; Löschbefehle werden nicht weitergegeben"));
  return r;
}

} // namespace nbl
