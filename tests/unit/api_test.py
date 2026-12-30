#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""JSON interface, tested with the drives of the demo mode (nothing real is touched).

Usage: api_test.py <NoBitsLeft> [prefix, e.g. wine]
"""
import json, queue, subprocess, sys, threading, time

CMD = sys.argv[2:] + [sys.argv[1], "serve", "--demo"]
fails = 0


def check(name, ok, info=""):
    global fails
    if not ok:
        fails += 1
        print("FAIL", name, str(info)[:500])


class Nbl:
    def __init__(self, *extra):
        self.p = subprocess.Popen(CMD + list(extra), stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)
        self.q = queue.Queue()
        self.seen = []
        threading.Thread(target=self._read, daemon=True).start()

    def _read(self):
        for line in self.p.stdout:
            self.q.put(json.loads(line.decode("utf-8")))      # every line must be valid JSON in valid UTF-8
        self.q.put(None)

    def send(self, obj):
        self.p.stdin.write((obj if isinstance(obj, str) else json.dumps(obj)).encode() + b"\n")
        self.p.stdin.flush()

    def wait(self, event, timeout=60, **match):
        end = time.time() + timeout
        while time.time() < end:
            try:
                e = self.q.get(timeout=max(0.1, end - time.time()))
            except queue.Empty:
                break
            if e is None:
                break
            self.seen.append(e)
            if e["event"] == event and all(e.get(k) == v for k, v in match.items()):
                return e
        check(f"wait for {event} {match}", False, self.seen[-3:])
        return {}


n = Nbl("--lang", "de")
h = n.wait("hello")
check("hello", h.get("protocol") == 1 and h.get("demo") is True, h)
n.send({"cmd": "list"})
ds = n.wait("drives")["drives"]
by = {d["serial"]: d for d in ds}
check("24 drives", len(ds) == 24)
check("system refused", [r["code"] for r in by["DEMO-SYS-0001"]["refused"]][0].startswith("system_"))
check("hard disks", {k for k, d in by.items() if d["hard_disk"]} == {k for k in by if k.startswith("DEMO-HD-")})
check("frozen, but sanitize works", "frozen" in by["DEMO-SA-0007"]["flags"] and by["DEMO-SA-0007"]["own_erase"] and [x["code"] for x in by["DEMO-SA-0007"]["notes"] if x["code"].startswith("frozen")] == ["frozen_harmless"] and not by["DEMO-SA-0007"]["alternatives"], by["DEMO-SA-0007"])
check("frozen matters", not by["DEMO-SA-0007"]["frozen_matters"] and by["DEMO-SA-0008"]["frozen_matters"])
check("frozen", "frozen" in by["DEMO-SA-0008"]["flags"] and "frozen" in [x["code"] for x in by["DEMO-SA-0008"]["notes"]])
k = Nbl("--lang", "de")
k.send({"cmd": "list"})
k.wait("drives")
k.send({"cmd": "list", "health": "later"})
later = {d["id"]: d for d in k.wait("drives")["drives"]}
slow = {i for i, d in later.items() if d["health"].get("reading")}
check("health later", 5 < len(slow) < 24, slow)
# An order for a drive that is still being asked has to wait for the answer
x = by["DEMO-SA-0016"] if "DEMO-SA-0016" in by else [d for d in ds if d["id"] in slow][-1]
k.send({"cmd": "check", "drives": [{"id": x["id"], "fp": x["fp"], "verify": "quick"}]})
order = []
while len([e for e in order if e["event"] == "health"]) < len(slow) or not any(e["event"] == "started" for e in order):
    e = k.q.get(timeout=30)
    order.append(e)
    if e["event"] == "health":
        later[e["drive"]]["health"] = e["health"]
        check("health event", e["drive"] in slow and e["fp"] == later[e["drive"]]["fp"], e)
pos = lambda ev: [i for i, e in enumerate(order) if e["event"] == ev and e.get("drive") == x["id"]]
check("order waits for the answer", x["id"] not in slow or pos("health")[0] < pos("started")[0], [(e["event"], e.get("drive")) for e in order])
check("health later is the same", {i: d["health"] for i, d in later.items()} == {d["id"]: d["health"] for d in ds})
k.wait("idle")
k.p.stdin.close()
m = Nbl()
m.send({"cmd": "list", "health": "later"})
check("nothing known yet", {d["health"]["level"] for d in m.wait("drives")["drives"] if d["health"].get("reading")} == {"reading"})
m.p.stdin.close()
check("ends while drives are being asked", m.p.wait(20) == 0)
n.send({"cmd": "list", "health": "never"})
n.wait("error", code="bad_request")
health = {k: d["health"]["level"] for k, d in by.items()}
check("health", health["DEMO-NV-0002"] == "good" and health["DEMO-HD-0018"] == "caution" and health["DEMO-NV-0005"] == "caution" and health["DEMO-HD-0019"] == "bad" and health["DEMO-US-0022"] == "unknown", health)
check("health: reasons", all(d["health"]["findings"] for d in ds if d["health"]["level"] != "good") and all(x["code"] and x["level"] for d in ds for x in d["health"]["findings"]))
check("health: numbers", by["DEMO-NV-0002"]["health"]["hours"] > 0 and by["DEMO-NV-0002"]["health"]["written"] > 0 and by["DEMO-HD-0018"]["health"]["pending"] == 8 and "wear" not in by["DEMO-HD-0018"]["health"] and "hours" not in by["DEMO-US-0022"]["health"], by["DEMO-HD-0018"]["health"])
check("database in hello", h.get("database", "").startswith("8.0/"), h)
n.send({"cmd": "update_database", "tag": 7})
n.send({"cmd": "update_database"})
check("only one update at a time", n.wait("error").get("code") == "busy")
u = n.wait("database")
check("update", u.get("result") == "current" and u.get("tag") == 7 and u.get("version") == h.get("database"), u)
check("every message has a code", all(x["code"] for d in ds for k in ("notes", "alternatives", "refused") for x in d[k]))

# Requests that must not start anything
for name, req, code in [
    ("garbage", "{not json", "bad_request"),
    ("no cmd", {}, "bad_request"),
    ("unknown cmd", {"cmd": "format c:"}, "unknown_command"),
    ("wrong type", {"cmd": "erase", "drives": "all"}, "bad_request"),
    ("no drives", {"cmd": "erase", "drives": []}, "bad_request"),
    ("unknown drive", {"cmd": "erase", "drives": [{"id": "sdzz", "fp": "0"}]}, "unknown_drive"),
    ("wrong fingerprint", {"cmd": "erase", "drives": [{"id": by["DEMO-NV-0002"]["id"], "fp": by["DEMO-NV-0003"]["fp"]}]}, "drive_replaced"),
    ("missing fingerprint", {"cmd": "erase", "drives": [{"id": by["DEMO-NV-0002"]["id"]}]}, "bad_request"),
    ("bad method", {"cmd": "erase", "drives": [{"id": by["DEMO-NV-0002"]["id"], "fp": by["DEMO-NV-0002"]["fp"], "methods": ["hammer"]}]}, "bad_request"),
    ("bad verify", {"cmd": "erase", "drives": [{"id": by["DEMO-NV-0002"]["id"], "fp": by["DEMO-NV-0002"]["fp"], "verify": "maybe"}]}, "bad_request"),
    ("bad verify number", {"cmd": "erase", "drives": [{"id": by["DEMO-NV-0002"]["id"], "fp": by["DEMO-NV-0002"]["fp"], "verify": "random-1"}]}, "bad_request"),
    ("long password", {"cmd": "erase", "drives": [{"id": by["DEMO-NV-0002"]["id"], "fp": by["DEMO-NV-0002"]["fp"], "password": "x" * 33}]}, "bad_request"),
    ("twice", {"cmd": "erase", "drives": [{"id": by["DEMO-NV-0002"]["id"], "fp": by["DEMO-NV-0002"]["fp"]}] * 2}, "bad_request"),
    ("bad passes", {"cmd": "erase", "drives": [{"id": by["DEMO-NV-0002"]["id"], "fp": by["DEMO-NV-0002"]["fp"], "passes": "00,1"}]}, "bad_request"),
    ("passes and only_if_data", {"cmd": "erase", "drives": [{"id": by["DEMO-NV-0002"]["id"], "fp": by["DEMO-NV-0002"]["fp"], "passes": "FF,00", "only_if_data": True}]}, "bad_request"),
    ("auto is not for erasing", {"cmd": "erase", "drives": [{"id": by["DEMO-NV-0002"]["id"], "fp": by["DEMO-NV-0002"]["fp"], "verify": "auto"}]}, "bad_request"),
    ("bad language", {"cmd": "language", "lang": "xx"}, "bad_request"),
]:
    n.send(req)
    check(name, n.wait("error").get("code") == code, n.seen[-1])

order = lambda sn, **o: dict(id=by[sn]["id"], fp=by[sn]["fp"], **o)
SN = ["DEMO-NV-0002", "DEMO-SYS-0001", "DEMO-SA-0010", "DEMO-HD-0012", "DEMO-HD-0013", "DEMO-HD-0016", "DEMO-HD-0014"]
n.send({"cmd": "erase", "parallel": 3, "drives": [order(SN[0]), order(SN[1]), order(SN[2]), order(SN[3], methods=["overwrite"]),
                                                  order(SN[4], verify="none"), order(SN[5]), order(SN[6])]})
check("accepted", len(n.wait("accepted").get("drives", [])) == 7)
n.send({"cmd": "unfreeze"})
check("busy", n.wait("error").get("code") == "busy")
n.send({"cmd": "cancel", "id": by[SN[6]]["id"]})           # still in the queue
check("cancel queued", n.wait("cancel").get("accepted") is True)
p = n.wait("progress", drive=by[SN[0]]["id"], phase="erase")
check("elapsed without a word from the drive", p["percent"] is None and "elapsed" in p, p)
n.send({"cmd": "cancel", "id": by[SN[0]]["id"]})           # the drive erases itself: no way back
c = n.wait("cancel")
check("cancel sanitize refused", c.get("accepted") is False and c.get("reason") == "not_cancellable", c)
n.wait("progress", drive=by[SN[3]]["id"], phase="erase", method="overwrite")
n.send({"cmd": "cancel", "id": by[SN[3]]["id"]})
check("cancel overwrite", n.wait("cancel").get("accepted") is True)
n.wait("idle", timeout=110)
res = {e["drive"]: e for e in n.seen if e["event"] == "result"}
R = [res.get(by[s]["id"], {}) for s in SN]
check("one result per drive", len(res) == 7 and sum(e["event"] == "result" for e in n.seen) == 7)
check("erased", R[0].get("result") == "erased" and R[0].get("method"), R[0])
check("empty drive gets test data", R[0].get("test_data", {}).get("places", 0) > 0 and "test_data_gone" in [w["code"] for w in R[0]["warnings"]], R[0])
check("drive with data gets none", R[2].get("test_data", {}).get("places") == 0, R[2])
check("system drive", R[1].get("result") == "refused" and R[1]["reason"]["code"].startswith("system_"), R[1])
check("fibber: next method", R[2].get("result") == "erased" and "not_erased" in [w["code"] for w in R[2]["warnings"]] and len(R[2]["attempts"]) > 1, R[2])
check("cancelled overwrite", R[3].get("result") == "cancelled" and R[3]["erase_started"] is True, R[3])
check("not verified", R[4].get("result") == "erased_unverified", R[4])
check("in use", R[5].get("result") == "refused" and R[5]["reason"]["code"] == "in_use", R[5])
check("cancelled in the queue", R[6].get("result") == "cancelled" and R[6]["erase_started"] is False, R[6])
running = most = 0
for e in n.seen:
    running += (e["event"] == "started") - (e["event"] == "result" and e["drive"] != by[SN[6]]["id"])
    most = max(most, running)
check("never more than 3 at once", most <= 3, most)
n.send({"cmd": "list"})
old = by[SN[2]]["fp"]
by = {d["serial"]: d for d in n.wait("drives")["drives"]}
check("volume gone, new fingerprint", not by[SN[2]]["volumes"] and by[SN[2]]["fp"] != old)
n.send({"cmd": "check", "drives": [order(SN[2]), order("DEMO-NV-0003", verify="random-4096")]})
n.wait("idle")
last = {e["drive"]: e["result"] for e in n.seen if e["event"] == "result" and e.get("job") == "check"}
check("check", last == {by[SN[2]]["id"]: "empty", by["DEMO-NV-0003"]["id"]: "data"}, last)
# Without a level: read until the answer is known, and say what it looks like
n.send({"cmd": "check", "drives": [order(s) for s in ("DEMO-NV-0003", "DEMO-NV-0004", "DEMO-NV-0005", "DEMO-SA-0009", "DEMO-US-0022")]})
n.wait("idle")
last = {e["drive"]: e for e in n.seen if e["event"] == "result" and e.get("verify") == "auto"}
kinds = [last.get(by[s]["id"], {}).get("judgement", {}).get("kind") for s in ("DEMO-NV-0003", "DEMO-NV-0004", "DEMO-NV-0005", "DEMO-SA-0009", "DEMO-US-0022")]
check("judgement", kinds == ["data", "encrypted", "random", "pattern", "data"], kinds)
# Pending sectors are gone after overwriting: that is said, and it is no reason to worry
n.send({"cmd": "erase", "drives": [order("DEMO-HD-0018", methods=["overwrite"], verify="quick")]})
r = n.wait("result", drive=by["DEMO-HD-0018"]["id"], timeout=110)
codes = [w["code"] for w in r.get("warnings", [])]
check("health before and after", r.get("health_before", {}).get("pending") == 8 and r.get("health_after", {}).get("pending") == 0 and r["now"]["health"] == r["health_after"], r)
check("what has changed", "hc_pending_less" in codes and "hc_reallocated_more" in codes and "hc_worse" not in codes and r.get("result") == "erased", codes)
n.wait("idle")
n.send({"cmd": "list"})
by = {d["serial"]: d for d in n.wait("drives")["drives"]}
# Error check: a good one, a bad one and one that is about to become bad
n.send({"cmd": "scan", "drives": [order(s) for s in ("DEMO-HD-0017", "DEMO-HD-0018", "DEMO-HD-0019")]})
n.wait("idle")
last = {e["drive"]: e for e in n.seen if e["event"] == "result" and e.get("job") == "scan"}
got = [last.get(by[s]["id"], {}).get("result") for s in ("DEMO-HD-0017", "DEMO-HD-0018", "DEMO-HD-0019")]
check("content of a scan", last[by["DEMO-HD-0017"]["id"]].get("content") == "data" and last[by["DEMO-HD-0017"]["id"]]["judgement"]["kind"] == "data", last[by["DEMO-HD-0017"]["id"]])
check("scan", got == ["no_errors", "weak_places", "read_errors"], got)
b = last.get(by["DEMO-HD-0019"]["id"], {})
check("broken places", b.get("bad_count") == 3 and len(b["bad"]) == 3 and b["complete"] and b["bytes"] == b["size"] and "report" not in b, b)
# Locked drives may be read, but never erased
n.send({"cmd": "scan", "drives": [order("DEMO-SYS-0001")]})
n.wait("idle")
check("scan of a locked drive", [e["result"] for e in n.seen if e["event"] == "result" and e["drive"] == by["DEMO-SYS-0001"]["id"]][-1] == "no_errors")
n.send({"cmd": "erase", "drives": [order("DEMO-SYS-0001")]})
n.wait("idle")
check("erase of a locked drive", [e["result"] for e in n.seen if e["event"] == "result" and e["drive"] == by["DEMO-SYS-0001"]["id"]][-1] == "refused")
# Several passes; and an empty drive that is left alone
n.send({"cmd": "erase", "drives": [order("DEMO-US-0022", methods=["overwrite"], passes="00,FF,random"), order("DEMO-HD-0015", methods=["overwrite"], only_if_data=True)]})
n.wait("idle", timeout=110)
a, b = [[e for e in n.seen if e["event"] == "result" and e["drive"] == by[s]["id"]][-1] for s in ("DEMO-US-0022", "DEMO-HD-0015")]
check("passes", a.get("result") == "erased" and a["passes"] == "00,FF,random,00" and a["attempts"][0]["passes_done"] == 4, a)
check("progress of the passes", {e["pass"] for e in n.seen if e["event"] == "progress" and e["drive"] == by["DEMO-US-0022"]["id"] and e.get("passes") == 4} == {1, 2, 3, 4})
check("already empty", b.get("result") == "already_empty" and b["attempts"][0]["written"] == 0 and b["test_data"]["places"] == 0, b)
# Empty before, and no test data wanted: completed, but nobody can prove anything
n.send({"cmd": "erase", "drives": [order(SN[0], test_data=False)]})
n.wait("idle")
last = [e for e in n.seen if e["event"] == "result"][-1]
check("not proven", last.get("result") == "erased_unproven" and "no_data_before" in [w["code"] for w in last["warnings"]], last)
# A wrong type anywhere: refused before anything is accepted
seen = len(n.seen)
n.send({"cmd": "erase", "parallel": "many", "drives": [order("DEMO-NV-0004")]})
check("bad parallel", n.wait("error").get("code") == "bad_request" and not [e for e in n.seen[seen:] if e["event"] == "accepted"])
# The GUI dies in the middle of an erase: the work is finished, then the program ends by itself
n.send({"cmd": "erase", "drives": [order("DEMO-NV-0003")]})
n.wait("started")
n.p.stdin.close()
check("finished after the GUI is gone", n.wait("result").get("result") == "erased")
check("exit code", n.p.wait(20) == 0)
# Frozen, and the better method does not work: stop before overwriting, unfreeze, go on
n = Nbl("--lang", "de")
n.wait("hello")
n.send({"cmd": "list"})
by = {d["serial"]: d for d in n.wait("drives")["drives"]}
F = "DEMO-SA-0010"
n.send({"cmd": "erase", "drives": [order(F, hold_frozen=True), order("DEMO-SA-0006", hold_frozen=True, forced=True, methods=["overwrite"])]})
n.wait("idle", timeout=110)
a, b = [[e for e in n.seen if e["event"] == "result" and e["drive"] == by[s]["id"]][-1] for s in (F, "DEMO-SA-0006")]
codes = [w["code"] for w in a["warnings"]]
check("held", a["result"] == "not_erased" and a["held"] is True and "held_frozen" in codes and "overwrite" not in [x["method"] for x in a["attempts"]], a)
check("forced", b["result"] == "erased" and b["held"] is False and "overwrite_forced" in [w["code"] for w in b["warnings"]], b)
failed = {x["method"] for x in a["attempts"]}
n.send({"cmd": "unfreeze", "seconds": 15})
check("unfreeze", n.wait("unfreeze").get("ok") is True)
n.send({"cmd": "list"})
by = {d["serial"]: d for d in n.wait("drives")["drives"]}
left = [m for m in by[F]["methods"] if m not in failed]
check("more methods after unfreezing", any("secure-erase" in m for m in left) and left[-1] == "overwrite", by[F]["methods"])
n.send({"cmd": "erase", "drives": [order(F, methods=left, hold_frozen=True)]})
a = n.wait("result", timeout=110)
check("not held again", a["result"] == "erased" and a["held"] is False and a["method"] == "overwrite" and any("secure-erase" in x["method"] for x in a["attempts"]), a)
# New orders while others are being worked on
n.send({"cmd": "list"})
by = {d["serial"]: d for d in n.wait("drives")["drives"]}
start = len(n.seen)
A, B, C, D = "DEMO-HD-0012", "DEMO-HD-0013", "DEMO-NV-0005", "DEMO-HD-0014"
n.send({"cmd": "erase", "tag": 1, "parallel": 2, "drives": [order(A, methods=["overwrite"]), order(B, methods=["overwrite"])]})
check("tag", n.wait("accepted").get("tag") == 1)
n.wait("progress", drive=by[A]["id"], phase="erase")
n.send({"cmd": "list"})
x = n.wait("drives")
check("list while working", x.get("busy") is True and len(x["drives"]) == 24 and {d["serial"]: d["fp"] for d in x["drives"]} == {k: d["fp"] for k, d in by.items()})
n.send({"cmd": "check", "tag": "two", "parallel": 2, "drives": [order(A)]})
x = n.wait("error")
check("drive is busy", x.get("code") == "busy" and x.get("tag") == "two", x)
n.send({"cmd": "check", "parallel": 2, "drives": [order(C), order(D)]})
check("second order", n.wait("accepted").get("job") == "check")
time.sleep(1.5)
check("the limit counts for all", not [e for e in n.seen[start:] if e["event"] == "started" and e["drive"] in (by[C]["id"], by[D]["id"])])
n.send({"cmd": "parallel", "value": 3})
n.wait("started", drive=by[C]["id"])
n.send({"cmd": "cancel", "id": by[A]["id"]})
a = n.wait("result", drive=by[A]["id"])
check("cancelled, others go on", a["result"] == "cancelled" and a["erase_started"] and "now" in a, a)
check("no idle yet", not [e for e in n.seen[start:] if e["event"] == "idle"])
by[A] = a["now"]
n.send({"cmd": "erase", "parallel": 0, "drives": [order(A)]})        # the same drive again, with other settings
check("restart", n.wait("accepted").get("drives") == [by[A]["id"]])
a = n.wait("result", timeout=110, drive=by[A]["id"])
check("erased after restart", a["result"] == "erased" and a["now"]["volumes"] == [] , a)
n.wait("idle", timeout=110)
check("one idle", sum(e["event"] == "idle" for e in n.seen[start:]) == 1)
n.send({"cmd": "list"})
now = {d["id"]: d["fp"] for d in n.wait("drives")["drives"]}
check("fingerprint of the result fits the next list", now[a["drive"]] == a["now"]["fp"])
n.p.stdin.close()
print("api_test:", "all passed" if not fails else f"{fails} FAILED")
sys.exit(1 if fails else 0)
