#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Texts of the GUI: every language has every key and the same placeholders, every message code
of NoBitsLeft and every key used by the GUI has a text, no accelerator is used twice in a menu."""
import glob, os, re, sys

root = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "src")
fails = 0


def fail(*a):
    global fails
    fails += 1
    print("FAIL", *a)


def load(p):
    r = {}
    for line in open(p, encoding="utf-8").read().split("\n")[1:]:
        if "=" in line:
            k, v = line.split("=", 1)
            if k in r:
                fail(p, "twice:", k)
            r[k] = v
    return r


T = {os.path.basename(p)[:2]: load(p) for p in glob.glob(f"{root}/gui/lang/*.inc")}
en = T["en"]
for code, t in sorted(T.items()):
    for k, v in en.items():
        if k not in t:
            if not k.startswith("m."):        # names of methods may stay English
                fail(code, "missing:", k)
        elif sorted(set(re.findall(r"\{\d\}", v))) != sorted(set(re.findall(r"\{\d\}", t[k]))):
            fail(code, "placeholders:", k)
        elif v.count("\\n") != t[k].count("\\n"):
            fail(code, "line breaks:", k)
        elif not t[k].strip():
            fail(code, "empty:", k)
    for k in t:
        if k not in en:
            fail(code, "unknown key:", k)
    for group in (["menu.drives", "menu.select", "menu.options", "menu.help"], ["menu.refresh", "menu.unfreeze", "menu.database", "menu.quit"],
                  ["menu.select_all", "menu.select_none", "menu.select_invert"],
                  ["menu.reports", "menu.report_dir", "menu.open_reports", "menu.language", "menu.theme", "menu.animation", "menu.locked", "menu.woke", "menu.offer", "menu.confirm", "menu.parallel", "menu.auto_database"], ["menu.explain", "menu.manual", "menu.website", "menu.about"],
                  ["btn.check", "btn.erase", "btn.cancel", "btn.open_report"]):
        acc = [t[k][t[k].index("&") + 1].lower() for k in group if k in t and "&" in t[k]]
        if len(acc) != len(group) or len(set(acc)) != len(acc):
            fail(code, "accelerators:", group[0], acc)

cli = "".join(open(p, encoding="utf-8").read() for p in glob.glob(f"{root}/*.cpp"))
for c in sorted(set(re.findall(r'Msg\("([a-z0-9_]+)"', cli))):
    if c not in ("internal", "no_thread") and "msg." + c not in en:
        fail("no text for the message code", c)
for c in sorted(set(re.findall(r'"(hc?_[a-z_]+)"', cli))):          # health of the drives
    if "msg." + c not in en:
        fail("no text for the message code", c)
for m in re.findall(r'\{ Method::\w+, "([a-z-]+)"', open(f"{root}/plan.cpp", encoding="utf-8").read()):
    if "m." + m not in en:
        fail("no name for the method", m)
gui = "".join(open(p, encoding="utf-8").read() for p in glob.glob(f"{root}/gui/*.cpp"))
for k in set(re.findall(r'"((?:menu|now|scope|scope_hint|offer|held|bar|filter|col|content|set|method|detail|btn|parallel|status|time|title|confirm|conf|sure|risk|wake|check|cancel|close|unfreeze|theme|help|tip|admin|err|about|passes|kind|kind_help|cert|result|verify|health|fact|db)\.[a-z_]+)"', gui)):
    if k not in en and not any(k.endswith("_") and x.startswith(k) for x in en):
        fail("GUI uses an unknown key:", k)
print("lang_test:", f"{len(T)} languages, {len(en)} texts, all passed" if not fails else f"{fails} FAILED")
sys.exit(1 if fails else 0)
