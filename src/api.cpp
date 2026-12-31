// SPDX-License-Identifier: GPL-3.0-or-later
// NoBitsLeft - JSON interface
// Copyright (c) 2026 Markus Debus
#include "api.h"
#include "report.h"
#include "third_party/json.hpp"
#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <iostream>
#include <map>
#include <memory>
#include <mutex>
#include <random>
#include <set>
#include <thread>

namespace nbl {

using json = nlohmann::ordered_json;

// Serial numbers and labels come from the outside world, and the outside world has never read
// RFC 3629: broken UTF-8 becomes U+FFFD instead of an exception
static void send(const json & j) { print_raw(j.dump(-1, ' ', false, json::error_handler_t::replace) + "\n"); }

static thread_local json g_tag;            // of the request that is being answered: comes back with "accepted" and "error"
static void send_error(json j)
{
  j["event"] = "error";
  if (!g_tag.is_null()) j["tag"] = g_tag;
  send(j);
}
void api_error(const char * code, const std::string & text) { send_error({ { "event", "error" }, { "code", code }, { "text", text } }); }

static json msg(const Msg & m) { return { { "code", m.code }, { "args", m.args }, { "text", std::string(m) } }; }
static json msgs(const std::vector<Msg> & v)
{
  json a = json::array();
  for (const auto & m : v) a.push_back(msg(m));
  return a;
}

// What makes a drive "that drive". The GUI gets this string with the list and has to hand it back
// with every order: if somebody swaps the drive meanwhile, the strings differ and nothing happens
static std::string fingerprint(const Drive & d)
{
  // The partition table is part of it, because cheap USB adapters all claim to be the one and only 0123456789
  std::string s = norm(d.devserial) + "|" + norm(d.winserial) + "|" + std::to_string(d.size) + "|" + norm(d.name()) + "|" + d.layout_id;
  return hex64(checksum64((const uint8_t *)s.data(), s.size()));
}

static json health_json(const Health & h)
{
  json j = { { "level", health_name(h.level) } }, f = json::array();
  for (const auto & x : h.findings) { json m = msg(x.text); m["level"] = health_name(x.level); f.push_back(m); }
  j["findings"] = f;
  auto number = [&](const char * k, int64_t v) { if (v >= 0) j[k] = v; };
  number("hours", h.hours);
  number("written", h.written);
  number("wear", h.wear);
  number("spare", h.spare);
  number("temperature", h.temperature);
  number("reallocated", h.reallocated);
  number("pending", h.pending);
  number("uncorrectable", h.uncorrectable);
  number("media_errors", h.media_errors);
  j["family"] = h.family;
  return j;
}

static std::mutex g_health_mx;
static std::map<std::string, Health> g_health;      // cheap USB adapters can be twins, so the number belongs to it
static std::string health_key(const Drive & d) { return std::to_string(d.num) + "|" + fingerprint(d); }
// We have given up on these, but they may still be erasing themselves. They are listed again, but nobody bothers
// them with further questions until an order for them has come to a good end
static std::set<std::string> g_stuck;
static std::string stuck_name(const Drive & d) { return std::to_string(d.num) + "|" + norm(d.winserial); }

// A drive that has other things to do is not asked. true: h is all there is to say about it
static bool not_to_be_asked(const Drive & d, Health & h)
{
  const bool working = is_working(d.num);
  std::lock_guard<std::mutex> g(g_health_mx);
  if (working) {
    const auto x = g_health.find(health_key(d));
    if (x != g_health.end()) h = x->second;
    return true;
  }
  if (!g_stuck.count(stuck_name(d))) return false;
  h.findings.push_back({ Health::Unknown, Msg("h_busy", L("Not asked, because the drive may still be busy with the last erase.", "Nicht abgefragt, weil das Laufwerk evtl. noch mit dem letzten Löschen beschäftigt ist.")) });
  return true;
}

std::vector<Health> list_health(const std::vector<Drive> & ds, bool demo)
{
  std::vector<Health> r(ds.size());
  std::vector<std::thread> th;
  for (size_t i = 0; i < ds.size(); i++) {
    if (demo) { r[i] = demo_health(ds[i]); continue; }
    if (not_to_be_asked(ds[i], r[i])) continue;
    auto ask = [&r, &ds, i] { try { r[i] = read_health(ds[i]); } catch (...) {} };
    try { th.emplace_back(ask); } catch (...) { ask(); }
  }
  for (auto & t : th) t.join();
  std::lock_guard<std::mutex> g(g_health_mx);
  std::map<std::string, Health> now;
  for (size_t i = 0; i < ds.size(); i++) now[health_key(ds[i])] = r[i];
  g_health.swap(now);
  return r;
}

// Some drives take their time to answer, above all those behind a USB adapter. The list does not wait for them:
// what is missing follows drive by drive. But nobody else may talk to a drive as long as it is being asked, because
// some adapters need several commands in a row for one question. So whoever wants a drive has to wait for it here
// A list that comes while a drive is still being asked repeats what is known about it, like for drives that are busy.
class HealthReader {
public:
  ~HealthReader() { for (auto & t : th_) t.second.join(); }

  // Starts asking. The threads are silent until announce() has been called
  void start(const std::vector<Drive> & ds, bool demo)
  {
    std::set<std::string> there;
    for (const auto & d : ds) there.insert(health_key(d));
    {
      std::lock_guard<std::mutex> g(g_health_mx);
      for (auto x = g_health.begin(); x != g_health.end();) if (there.count(x->first)) ++x; else x = g_health.erase(x);
    }
    std::vector<std::shared_ptr<Question>> todo;
    std::unique_lock<std::mutex> g(m_);
    for (auto & q : list_) q->announced = false;
    list_.clear();
    for (const auto & d : ds) {
      const auto old = open_.find(d.num);
      if (old != open_.end()) { list_.push_back(old->second); continue; }
      auto q = std::make_shared<Question>();
      q->d = d;
      q->fp = fingerprint(d);
      list_.push_back(q);
      if (demo) q->h = demo_health(d);            // here, because the demo drives change now and then
      else if (not_to_be_asked(d, q->h)) continue;
      open_[d.num] = q;
      todo.push_back(q);
      if (!demo) set_asked(d, true);
    }
    // Those that are through do not keep anybody waiting
    for (auto t = th_.begin(); t != th_.end();) if (open_.count(t->first->d.num) && open_[t->first->d.num] == t->first) ++t; else { t->second.join(); t = th_.erase(t); }
    g.unlock();
    for (auto & q : todo) {
      auto ask = [this, q, demo] {
        Health h;
        if (demo) { h = q->h; sleep_ms(100 * (q->d.num % 20)); }
        else try { h = read_health(q->d); } catch (...) {}
        { std::lock_guard<std::mutex> k(g_health_mx); g_health[health_key(q->d)] = h; }
        if (!demo) set_asked(q->d, false);
        std::lock_guard<std::mutex> k(m_);
        q->h = h;
        open_.erase(q->d.num);
        if (q->announced) send({ { "event", "health" }, { "drive", q->d.short_id() }, { "fp", q->fp }, { "health", health_json(h) } });
        cv_.notify_all();
      };
      try { th_.emplace_back(q, std::thread(ask)); } catch (...) { ask(); }
    }
  }

  // Gives them a moment, then calls f with what is known. Everything else follows as an event, and never before f is done
  void announce(unsigned ms, const std::function<void(const std::vector<json> &)> & f)
  {
    std::unique_lock<std::mutex> g(m_);
    auto open = [this](const std::shared_ptr<Question> & q) { const auto x = open_.find(q->d.num); return x != open_.end() && x->second == q; };
    cv_.wait_for(g, std::chrono::milliseconds(ms), [this] { return open_.empty(); });
    std::vector<json> v;
    for (const auto & q : list_) {
      if (!open(q)) { v.push_back(health_json(q->h)); continue; }
      json j = { { "level", "reading" } };
      std::lock_guard<std::mutex> h(g_health_mx);
      const auto x = g_health.find(health_key(q->d));
      if (x != g_health.end()) j = health_json(x->second);      // from the last time
      j["reading"] = true;
      v.push_back(j);
    }
    f(v);
    for (auto & q : list_) q->announced = true;
  }

  // Until nobody asks this drive any more; -1: any drive. seconds: false if that is not enough
  bool wait(int num, unsigned seconds = 0)
  {
    std::unique_lock<std::mutex> g(m_);
    auto free = [&] { return num < 0 ? open_.empty() : !open_.count(num); };
    if (seconds) return cv_.wait_for(g, std::chrono::seconds(seconds), free);
    cv_.wait(g, free);
    return true;
  }
  bool busy() { std::lock_guard<std::mutex> g(m_); return !open_.empty(); }

private:
  struct Question { Drive d; std::string fp; Health h; bool announced = false; };
  std::mutex m_;
  std::condition_variable cv_;
  std::vector<std::shared_ptr<Question>> list_;              // in the order of the last list
  std::map<int, std::shared_ptr<Question>> open_;            // not answered yet, by the number of the drive
  std::vector<std::pair<std::shared_ptr<Question>, std::thread>> th_;
};
static HealthReader & health_reader() { static HealthReader r; return r; }

std::string database_text(const DbUpdate & u)
{
  const std::string & r = u.result;
  if (r == "updated") return fmt(L("The drive database was updated: %s, before %s.", "Die Laufwerksdatenbank wurde aktualisiert: %s, vorher %s."), u.version.c_str(), u.before.c_str());
  if (r == "current") return fmt(L("The drive database is up to date: %s.", "Die Laufwerksdatenbank ist aktuell: %s."), u.version.c_str());
  if (r == "no_curl") return L("The program curl is missing. Please install it (e.g. sudo apt install curl).", "Das Programm curl fehlt. Bitte installieren (z. B. sudo apt install curl).");
  if (r == "signature") return L("The downloaded drive database is not signed by smartmontools and was not used.", "Die heruntergeladene Laufwerksdatenbank ist nicht von smartmontools signiert und wurde nicht übernommen.");
  if (r == "rejected") return L("The downloaded drive database does not fit this version of NoBitsLeft.", "Die heruntergeladene Laufwerksdatenbank passt nicht zu dieser Version von NoBitsLeft.");
  if (r == "write") return L("The drive database could not be saved: ", "Die Laufwerksdatenbank konnte nicht gespeichert werden: ") + u.detail;
  return L("The drive database could not be downloaded: ", "Die Laufwerksdatenbank konnte nicht heruntergeladen werden: ") + u.detail;
}

static json drive_json(const Drive & d, const json & health, bool pe)
{
  Plan p = make_plan(d, pe);
  json j = { { "id", d.short_id() }, { "fp", fingerprint(d) }, { "label", d.label() }, { "model", d.name() }, { "serial", d.serial() },
             { "firmware", !d.firmware.empty() ? d.firmware : d.nvme.ok ? d.nvme.firmware : d.ata.firmware },
             { "size", d.size }, { "sector", d.sector }, { "bus", d.bus }, { "driver", d.driver } };
  j["type"] = !d.seek_known ? "unknown" : d.seek_penalty ? "hdd" : "ssd";
  j["hard_disk"] = surely_hard_disk(d);
  j["usb_bridge"] = d.bridge_model.empty() ? "" : d.model;
  json f = json::array();
  auto flag = [&](bool on, const char * name) { if (on) f.push_back(name); };
  bool pagefile = false, bitlocker = false;
  json vols = json::array();
  for (const auto & v : d.volumes) {
    pagefile |= v.pagefile;
    bitlocker |= v.bitlocker;
    vols.push_back({ { "name", v.letters }, { "label", v.label }, { "fs", v.fs }, { "size", v.size }, { "bitlocker", v.bitlocker },
                     { "system", v.windows || v.boot }, { "pagefile", v.pagefile }, { "mounted", v.mounted }, { "used_by", v.used_by } });
  }
  flag(d.holds_windows(), "system");
  flag(pagefile, "pagefile");
  flag(bitlocker, "bitlocker");
  flag(d.ata.ok && d.ata.sec_frozen, "frozen");
  flag(d.ata.ok && (d.ata.sec_enabled || d.ata.sec_locked), "password");
  flag(d.offline, "offline");
  flag(d.readonly, "readonly");
  flag(d.removable, "removable");
  j["flags"] = f;
  j["partitions"] = d.partitions;
  j["volumes"] = vols;
  json ms = json::array();
  for (Method m : p.methods) ms.push_back(method_id(m));
  j["methods"] = ms;                       // in the order in which they are tried
  j["own_erase"] = p.own_erase;
  j["frozen_matters"] = p.frozen_matters;
  j["notes"] = msgs(p.notes);
  j["alternatives"] = msgs(p.alternatives);
  j["refused"] = msgs(refusal_reasons(d));
  j["capabilities"] = capability_lines(d);
  j["health"] = health;
  return j;
}

// ---------------------------------------------------------------------------
// Work: a queue, and as many threads as the user dares to run at the same time. New orders may come in
// at any time, also while others are being worked on

struct Task {
  Drive d;                                // as read when the order came in
  std::string id;
  bool check = false, smart = false;      // check: only reads
  bool scan = false;                      // check, and that means every sector: any errors?
  const char * job() const { return scan ? "scan" : check ? "check" : "erase"; }
  EraseOptions o;
  bool no_report = false;
  bool stuck = false;                     // given up, but the drive itself may still be erasing
  std::string report_dir;
  ProgressInfo progress;
  enum { Queued, Running, Done } state = Queued;
  int exit_code = 0;                      // 0 erased/empty, 1 not erased/data, 4 refused or cancelled
};

class Worker {
public:
  explicit Worker(bool demo) : demo_(demo) {}
  ~Worker() { wait(); }

  bool idle() { std::lock_guard<std::mutex> g(m_); return !open_; }

  // Unfinished tasks. Only the thread that calls add() may rely on it that no new ones appear
  std::vector<std::shared_ptr<Task>> open()
  {
    std::lock_guard<std::mutex> g(m_);
    std::vector<std::shared_ptr<Task>> r;
    for (auto & t : tasks_) if (t->state != Task::Done) r.push_back(t);
    return r;
  }

  // parallel < 0: not given. Then the limit of the others also counts for these
  void add(const std::vector<std::shared_ptr<Task>> & tasks, int parallel)
  {
    auto g = tidy();
    tasks_.erase(std::remove_if(tasks_.begin(), tasks_.end(), [&](const std::shared_ptr<Task> & x) {
      if (x->state != Task::Done) return false;
      for (auto & t : tasks) if (t->id == x->id) return true;
      return false; }), tasks_.end());
    for (auto & t : tasks) { tasks_.push_back(t); queue_.push_back(t); }
    if (parallel >= 0) parallel_ = (unsigned)parallel;
    else if (!open_) parallel_ = 0;
    open_ += tasks.size();
    hire();
  }

  // Takes effect at once if it grows. If it shrinks, nobody is thrown out, there are just no new ones
  void limit(unsigned parallel)
  {
    auto g = tidy();
    parallel_ = parallel;
    hire();
  }

  // While somebody asks all drives for their names, no task may begin: the drive would stop answering
  // in the middle of the conversation
  struct Hold {
    Worker & w;
    explicit Hold(Worker & x) : w(x) { std::lock_guard<std::mutex> g(w.m_); w.hold_ = true; }
    ~Hold() { { std::lock_guard<std::mutex> g(w.m_); w.hold_ = false; } w.cv_.notify_all(); }
  };

  // "" = will be cancelled
  std::string cancel(const std::string & id)
  {
    std::unique_lock<std::mutex> g(m_);
    for (auto & t : tasks_) {
      if (t->id != id) continue;
      if (t->state == Task::Done) return "done";
      if (t->state == Task::Queued) {
        for (auto q = queue_.begin(); q != queue_.end(); ++q) if (*q == t) { queue_.erase(q); break; }
        t->state = Task::Done;
        result_cancelled(*t);
        finished();
        return "";
      }
      return progress_cancel(&t->progress) ? "" : "not_cancellable";
    }
    return "unknown_drive";
  }

  void wait()
  {
    std::map<std::thread::id, std::thread> all;
    { std::lock_guard<std::mutex> g(m_); all.swap(th_); }
    for (auto & t : all) t.second.join();
    std::lock_guard<std::mutex> g(m_);
    gone_.clear();
  }

  int exit_code()
  {
    int r = 0;
    bool failed = false;
    for (auto & t : tasks_) { if (t->exit_code == 1) failed = true; if (t->exit_code) r = t->exit_code; }
    return failed ? 1 : r;
  }

private:
  std::mutex m_;
  std::condition_variable cv_;
  std::vector<std::shared_ptr<Task>> tasks_;             // the last one of every drive
  std::deque<std::shared_ptr<Task>> queue_;
  std::map<std::thread::id, std::thread> th_;
  std::vector<std::thread::id> gone_;     // have nothing more to do and can be joined
  size_t open_ = 0;                       // tasks without a result
  unsigned parallel_ = 0, hands_ = 0;     // 0: no limit; threads that work or are about to
  bool ticker_ = false, hold_ = false;
  bool demo_;

  // Joins the threads that are through. The old ticker has to be gone before a new one starts, or it
  // would let the computer fall asleep behind the back of the new one
  std::unique_lock<std::mutex> tidy()
  {
    std::unique_lock<std::mutex> g(m_);
    while (!gone_.empty()) {
      std::vector<std::thread> old;
      for (auto id : gone_) { auto x = th_.find(id); if (x != th_.end()) { old.push_back(std::move(x->second)); th_.erase(x); } }
      gone_.clear();
      g.unlock();
      for (auto & t : old) t.join();
      g.lock();
    }
    return g;
  }

  // m_ is held in the following three
  bool room() const { return !parallel_ || hands_ < parallel_; }
  void hire()
  {
    size_t idle = queue_.size();
    try {
      for (; idle && room(); idle--) {
        std::thread t([this] { run(); });
        hands_++;
        const auto id = t.get_id();
        th_.emplace(id, std::move(t));
      }
    } catch (...) {}
    if (!hands_ && !queue_.empty()) {
      for (auto & t : queue_) { t->state = Task::Done; result_refused(*t, Msg("no_thread", "could not start a thread")); }
      open_ -= queue_.size();
      queue_.clear();
      if (!open_) send({ { "event", "idle" } });
      return;
    }
    if (ticker_ || !open_) return;
    try { std::thread t([this] { ticker(); }); const auto id = t.get_id(); th_.emplace(id, std::move(t)); ticker_ = true; } catch (...) {}      // no ticker: no progress, but still a result
  }
  void finished()
  {
    if (--open_) return;
    send({ { "event", "idle" } });
  }

  void run()
  {
    for (;;) {
      std::shared_ptr<Task> t;
      {
        std::unique_lock<std::mutex> g(m_);
        cv_.wait(g, [this] { return !hold_; });
        if (queue_.empty() || (parallel_ && hands_ > parallel_)) { hands_--; gone_.push_back(std::this_thread::get_id()); return; }
        t = queue_.front();
        queue_.pop_front();
        t->state = Task::Running;
        if (!demo_) set_working(t->d, true);
      }
      send({ { "event", "started" }, { "drive", t->id } });
      out_thread_begin(t->id);
      progress_slot(&t->progress);
      json res;
      // Some drives never answer, and nobody should have to wait for these for ever
      progress_phase("prepare", true);
      bool tired = false;
      while (!tired && !health_reader().wait(t->d.num, 1)) tired = progress_cancelled();
      if (tired) { t->exit_code = 4; res = base(*t, "cancelled"); res["erase_started"] = false; }
      else
      // An exception (out of memory, most likely) must not take the other drives down with it
      try { res = t->check ? do_check(*t) : do_erase(*t); }
      catch (const std::exception & e) {
        t->exit_code = 1;
        res = base(*t, t->check ? "unreadable" : "not_erased");
        res["reason"] = msg(Msg("internal", e.what()));
        if (!t->check) res["erase_started"] = progress_get(&t->progress).phase == "erase" || progress_get(&t->progress).phase == "after";
      }
      progress_slot(nullptr);
      out_thread_end();
      std::lock_guard<std::mutex> g(m_);
      t->state = Task::Done;
      if (!demo_ && !t->stuck) set_working(t->d, false);
      if (!demo_ && !t->check) { std::lock_guard<std::mutex> h(g_health_mx); if (t->stuck) g_stuck.insert(stuck_name(t->d)); else g_stuck.erase(stuck_name(t->d)); }
      send(res);
      finished();
    }
  }

  void ticker()
  {
    // Lives exactly as long as the work, so it is also the one who keeps the computer awake
    struct Awake { Awake() { os_keep_awake(); } ~Awake() { os_allow_sleep(); } } awake;
    for (int tick = 1;; tick++) {
      sleep_ms(100);
      std::lock_guard<std::mutex> g(m_);
      if (!open_) { ticker_ = false; gone_.push_back(std::this_thread::get_id()); return; }
      if (tick % 10) continue;
      for (auto & t : tasks_) {
        if (t->state != Task::Running) continue;
        ProgressInfo p = progress_get(&t->progress);
        json j = { { "event", "progress" }, { "drive", t->id }, { "phase", p.phase.empty() ? "prepare" : p.phase }, { "method", p.method }, { "step", p.step }, { "pass", p.pass }, { "passes", p.passes },
                   { "percent", nullptr }, { "done", p.done }, { "total", p.total }, { "mbs", (uint64_t)p.mbs }, { "speed", (uint64_t)p.speed }, { "elapsed", (uint64_t)p.elapsed },
                   { "remaining", nullptr }, { "cancellable", p.cancellable && !p.cancel } };
        if (p.percent >= 0) j["percent"] = (int)(p.percent * 10) / 10.0;
        if (p.remaining >= 0) j["remaining"] = (uint64_t)p.remaining;
        send(j);
      }
    }
  }

  static json base(const Task & t, const char * result)
  {
    return { { "event", "result" }, { "drive", t.id }, { "job", t.job() }, { "result", result } };
  }
  static void result_refused(Task & t, const Msg & why)
  {
    t.exit_code = 4;
    json j = base(t, "refused");
    j["reason"] = msg(why);
    send(j);
  }
  static void result_cancelled(Task & t)
  {
    t.exit_code = 4;
    json j = base(t, "cancelled");
    j["erase_started"] = false;
    send(j);
  }

  // The order may have waited in the queue for hours: look at the drive again before touching it
  bool same_again(Task & t, Drive & cur, Msg & why)
  {
    if (demo_) { cur = t.d; return true; }
    if (!reread_drive(t.d, cur) || !same_drive_confirmed(cur, t.d) || fingerprint(cur) != fingerprint(t.d)) {
      why = Msg("drive_replaced", L("The drive is no longer the one that was confirmed.", "Das Laufwerk ist nicht mehr das bestätigte."));
      return false;
    }
    return true;
  }

  static json judgement_json(const CheckResult & c)
  {
    json f = json::array();
    for (const auto & x : c.e.found) f.push_back(signature_name(x.first));
    return { { "kind", c.j.kind }, { "certainty", c.j.certainty }, { "found", f }, { "first", c.e.first }, { "pattern", c.e.pattern_hex },
             { "pieces_empty", c.e.empty }, { "pieces_data", c.e.data }, { "pieces_noise", c.e.noise }, { "pieces_pattern", c.e.pattern },
             { "text", judgement_text(c.j, c.e) } };
  }

  json do_check(Task & t)
  {
    Drive cur;
    Msg why;
    if (!same_again(t, cur, why)) { t.exit_code = 4; json j = base(t, "refused"); j["reason"] = msg(why); return j; }
    Level lv = t.o.verify == Level::None ? Level::Quick : t.o.verify;
    progress_phase("check", true);
    ReadReport rr;
    rr.drive = cur;
    rr.scan = t.scan;
    rr.started = now_str();
    if (t.scan) {
      const SurfaceResult & x = rr.surface = demo_ ? demo_scan(cur, rr.check) : scan_drive(cur, rr.check);
      const std::string r = surface_verdict(x);
      t.exit_code = r == "cancelled" ? 4 : r == "no_errors" ? 0 : 1;
      json j = base(t, r.c_str());
      j["complete"] = x.complete();
      j["size"] = x.size;
      j["bytes"] = x.good + x.bad_bytes;
      j["bytes_bad"] = x.bad_bytes;
      j["bad_count"] = x.bad.size();
      json b = json::array();
      for (size_t i = 0; i < x.bad.size() && i < 100; i++) b.push_back({ { "offset", x.bad[i].off }, { "length", x.bad[i].len }, { "exact", x.bad[i].exact } });
      j["bad"] = b;
      j["recovered"] = x.recovered.size();
      j["slow"] = x.slow.size();
      j["seconds"] = x.seconds;
      j["content"] = scan_content(x, rr.check);
      if (rr.check.e.used()) j["judgement"] = judgement_json(rr.check);
      if (x.good + x.bad_bytes) add_report(t, rr, j);
      return j;
    }
    const CheckResult & c = rr.check = demo_ ? demo_check(cur, t.smart, lv) : check_drive(cur, t.smart, lv, t.o.seed);
    const Snapshot & s = c.s;
    const std::string r = check_verdict(c);
    t.exit_code = r == "cancelled" ? 4 : r == "empty" ? 0 : 1;
    json j = base(t, r.c_str());
    j["verify"] = t.smart ? "auto" : level_name(lv);
    j["complete"] = c.complete;
    if (r == "data") {
      j["judgement"] = judgement_json(c);
    }
    j["blocks_data"] = s.n_data;
    j["blocks_empty"] = s.n_zero + s.n_ff;
    j["blocks_unreadable"] = s.n_unreadable;
    j["bytes"] = c.bytes;
    j["seconds"] = c.seconds;
    rr.smart = t.smart;
    rr.level = lv;
    rr.seed = t.o.seed;
    if (c.bytes) add_report(t, rr, j);
    return j;
  }

  void add_report(const Task & t, ReadReport & rr, json & j)
  {
    if (t.no_report || demo_) return;
    rr.finished = now_str();
    rr.health = read_health(rr.drive);
    const std::string path = (t.report_dir.empty() ? os_report_dir() : t.report_dir + "/") + default_report_name(rr.drive, true, rr.scan ? "Scan" : "Check");
    uint32_t e = 0;
    const bool ok = write_read_report(path, rr, e);
    j["report"] = path;
    j["report_ok"] = ok;
    if (!ok) j["report_error"] = err_str(e);
  }

  json do_erase(Task & t)
  {
    EraseResult r;
    Drive cur;
    Msg why;
    if (!same_again(t, cur, why)) { t.exit_code = 4; json j = base(t, "refused"); j["reason"] = msg(why); return j; }
    if (demo_) demo_erase(cur, t.o, r);
    else erase_drive(cur, t.o, r);
    const char * res = erase_verdict(r, t.o.verify);
    t.exit_code = r.success ? 0 : r.refused.empty() ? 1 : 4;
    json j = base(t, res);
    // A method that was refused has not changed anything
    bool started = false;
    for (const auto & a : r.attempts) started |= a.command_ok || a.written || a.stop || a.password_left;
    j["erase_started"] = started;
    j["method"] = r.used >= 0 ? method_id(r.attempts[r.used].method) : "";
    j["verify"] = level_name(t.o.verify);
    j["seconds"] = r.seconds;
    if (!r.refused.empty()) j["reason"] = msg(r.refused);
    j["passes"] = passes_name(t.o.passes);
    j["only_if_data"] = t.o.sparse();
    j["test_data"] = { { "places", r.test.places }, { "intact", r.test.intact }, { "bytes", r.test.bytes }, { "removed", r.test.removed } };
    j["held"] = r.held;
    j["warnings"] = msgs(r.warnings);
    json as = json::array();
    bool left = false;
    for (const auto & a : r.attempts) {
      json x = { { "method", method_id(a.method) }, { "accepted", a.command_ok }, { "message", a.message }, { "seconds", a.seconds }, { "verified", a.verified } };
      if (a.verified) { x["blocks"] = a.cmp.subblocks; x["data_before"] = a.cmp.data_before; x["empty_after"] = a.cmp.empty_after; x["changed"] = a.cmp.changed_after; x["unchanged"] = a.cmp.unchanged_data; }
      if (a.method == Method::Overwrite) { x["skipped"] = a.skipped; x["written"] = a.written; x["passes_done"] = a.passes_done; }
      if (!a.bad.empty()) {
        x["bad_count"] = a.bad.size();
        x["bytes_bad"] = range_bytes(a.bad);
        json l = json::array();
        for (size_t i = 0; i < a.bad.size() && i < 100; i++) l.push_back({ { "offset", a.bad[i].off }, { "length", a.bad[i].len } });
        x["bad"] = l;
      }
      if (a.password_left) { left = true; j["password"] = a.password; }
      as.push_back(x);
    }
    j["attempts"] = as;
    j["password_left"] = left;
    j["alternatives"] = msgs(r.plan.alternatives);
    // The volumes are gone and the fingerprint is a new one, so say what the drive looks like now. Not if it
    // may still be busy with itself: it would answer in a few hours
    t.stuck = !r.attempts.empty() && r.attempts.back().stop;
    if (r.refused.empty() || r.cancelled) j["health_before"] = health_json(r.health_before);
    if (r.have_health_after) j["health_after"] = health_json(r.health_after);
    if (!r.attempts.empty() && !t.stuck && !left) {
      Drive now;
      bool known = false;
      if (demo_) { for (const auto & x : demo_drives()) if (x.num == cur.num) { now = x; known = true; } }
      else known = reread_drive(cur, now) && same_drive(now, cur);
      if (known) {
        const Health h = r.have_health_after ? r.health_after : demo_ ? demo_health(now) : read_health(now);
        if (!demo_) { std::lock_guard<std::mutex> g(g_health_mx); g_health[health_key(now)] = h; }
        j["now"] = drive_json(now, health_json(h), is_winpe());
      }
    }
    if (!t.no_report && !demo_) {
      std::string path = (t.report_dir.empty() ? os_report_dir() : t.report_dir + "/") + default_report_name(cur, true);
      uint32_t e = 0;
      bool ok = write_report(path, r, t.o, e);
      j["report"] = path;
      j["report_ok"] = ok;
      if (!ok) j["report_error"] = err_str(e);
    }
    return j;
  }
};

// ---------------------------------------------------------------------------
// Requests

static void on_line(const std::string & tag, const std::string & line)
{
  if (!trim(line).empty()) send({ { "event", "log" }, { "drive", tag }, { "text", line } });
}

void api_redirect() { out_redirect(on_line); }

static void send_hello(bool demo)
{
  send({ { "event", "hello" }, { "name", "NoBitsLeft" }, { "version", NBL_VERSION }, { "protocol", API_PROTOCOL }, { "os", ON_WINDOWS ? "windows" : "linux" },
         { "winpe", is_winpe() }, { "admin", demo || os_is_admin() }, { "demo", demo }, { "database", db_version() } });
}

static json drive_json(const Drive & d, const Health & h, bool pe) { return drive_json(d, health_json(h), pe); }

// wait_ms < 0: the list comes when it is complete
static std::vector<Drive> send_list(bool demo, bool busy = false, int wait_ms = -1)
{
  std::vector<Drive> ds = demo ? demo_drives() : list_drives();
  const bool pe = is_winpe();
  json a = json::array();
  if (wait_ms >= 0) health_reader().start(ds, demo);
  else { const std::vector<Health> h = list_health(ds, demo); for (size_t i = 0; i < ds.size(); i++) a.push_back(drive_json(ds[i], h[i], pe)); }
  json j = { { "event", "drives" }, { "drives", a }, { "empty_slots", demo ? std::vector<std::string>() : disks_without_media() } };
  std::vector<Msg> notes;
  if (!demo && !windows_location_problem().empty()) notes.push_back(Msg("system_unknown", windows_location_problem()));
  Msg n = demo ? Msg() : os_list_note();
  if (!n.empty()) notes.push_back(n);
  j["notes"] = msgs(notes);
  j["busy"] = busy;
  if (wait_ms < 0) { send(j); return ds; }
  health_reader().announce((unsigned)wait_ms, [&](const std::vector<json> & h) {
    for (size_t i = 0; i < ds.size(); i++) a.push_back(drive_json(ds[i], h[i], pe));
    j["drives"] = a;
    send(j);
  });
  return ds;
}

static uint64_t random_seed()
{
  std::random_device rd;
  return ((uint64_t)rd() << 32) ^ rd();
}

struct BadRequest { std::string code, text; };

// Turns one entry of "drives" into a task. Anything odd throws: with a tool like this one,
// "I think I know what you meant" is not a feature
static std::shared_ptr<Task> parse_task(const json & x, const std::vector<Drive> & known, bool demo, bool check)
{
  auto t = std::make_shared<Task>();
  t->id = x.at("id").get<std::string>();
  t->check = check;
  const std::string fp = x.at("fp").get<std::string>();
  const Drive * d = nullptr;
  for (const auto & y : known) if (y.short_id() == t->id) d = &y;
  if (!d) throw BadRequest{ "unknown_drive", t->id };
  // Only this drive is asked who it is. The others may be busy
  if (demo) t->d = *d;
  else if (is_working(d->num)) throw BadRequest{ "busy", t->id };
  else if (leave_alone(d->num)) t->d = *d;      // is being asked for its health. The worker waits for that and then looks again
  else if (!reread_drive(*d, t->d)) throw BadRequest{ "unknown_drive", t->id };
  if (t->d.short_id() != t->id || fingerprint(t->d) != fp) throw BadRequest{ "drive_replaced", t->id };
  const std::string level = x.value("verify", check ? "auto" : level_name(DEFAULT_LEVEL));
  t->smart = check && level == "auto";
  if (!t->smart && !parse_level(level, t->o.verify)) throw BadRequest{ "bad_request", "verify" };
  t->o.seed = random_seed();
  if (check) return t;
  for (const auto & m : x.value("methods", json::array())) {
    Method y;
    if (!parse_method(m.get<std::string>(), y)) throw BadRequest{ "bad_request", "methods: " + m.get<std::string>() };
    t->o.methods.push_back(y);
  }
  t->o.fallback = x.value("fallback", true);
  t->o.forced = x.value("forced", false);
  t->o.hold_frozen = x.value("hold_frozen", false);
  t->o.offline = x.value("offline", false);
  t->o.test_data = x.value("test_data", true);
  if (!parse_passes(x.value("passes", "00"), t->o.passes)) throw BadRequest{ "bad_request", "passes" };
  t->o.only_if_data = x.value("only_if_data", false);
  if (t->o.only_if_data && t->o.passes.size() > 1) throw BadRequest{ "bad_request", "only_if_data: only with one pass" };
  if (x.contains("password")) {
    t->o.password = x.at("password").get<std::string>();
    t->o.password_given = true;
    if (t->o.password.empty() || t->o.password.size() > 32) throw BadRequest{ "bad_request", "password: 1-32" };
  }
  return t;
}

static void ignore_interrupt() {}

static void answer_cancel(Worker & w, const std::string & id)
{
  const std::string why = w.cancel(id);
  send({ { "event", "cancel" }, { "drive", id }, { "accepted", why.empty() }, { "reason", why } });
}

int api_serve(bool demo)
{
  api_redirect();
  send_hello(demo);
  if (!demo && !os_is_admin()) { api_error("not_admin", "administrator or root rights are required"); return 5; }
  if (!demo && os_finishing_elsewhere()) {
    // It does not tell us which drives it is busy with, and asking these could take hours
    api_error("still_working", "NoBitsLeft is still finishing the work of a window that was closed");
    return 4;
  }
  if (!demo) { os_autoplay_repair(); os_power_repair(); }
  // The Internet can be slow, and nobody has to wait for it
  struct Update { std::thread t; std::atomic<bool> busy{ false }; ~Update() { if (t.joinable()) t.join(); } } update;
  os_catch_interrupt(ignore_interrupt);       // Ctrl+C belongs to the GUI; we stop when stdin ends
  Worker w(demo);
  std::vector<Drive> known;                   // the last list
  // Reading the drives can take a while if one of them has a bad day. Whoever wants to stop something does
  // not have to wait for that: a drive that is being worked on is cancelled by the reader itself
  std::mutex mx;
  std::condition_variable cv;
  std::deque<std::string> lines;
  bool eof = false, handling = false;      // a request is being answered
  std::thread reader([&] {
    std::string l;
    while (std::getline(std::cin, l)) {
      if (trim(l).empty()) continue;
      const json q = json::parse(l, nullptr, false);
      if (q.is_object() && q.value("cmd", json()) == "cancel" && q.contains("id") && q["id"].is_string()) {
        const std::string id = q["id"].get<std::string>();
        bool open = false;
        for (auto & t : w.open()) open |= t->id == id;
        if (open) { answer_cancel(w, id); continue; }
      }
      { std::lock_guard<std::mutex> g(mx); lines.push_back(l); }
      cv.notify_one();
    }
    // An order may still be waiting for a drive to answer. In this order: when it is through, the worker knows it
    bool more;
    { std::lock_guard<std::mutex> g(mx); more = handling || !lines.empty(); }
    if (!demo && (more || !w.idle() || health_reader().busy())) os_finishing();
    { std::lock_guard<std::mutex> g(mx); eof = true; }
    cv.notify_one();
  });
  std::string line;
  for (;;) {
    {
      std::unique_lock<std::mutex> g(mx);
      handling = false;
      cv.wait(g, [&] { return eof || !lines.empty(); });
      if (lines.empty()) break;
      handling = true;
      line = lines.front();
      lines.pop_front();
    }
    g_tag = nullptr;
    try {
      const json q = json::parse(line);
      g_tag = q.value("tag", json());
      const std::string cmd = q.at("cmd").get<std::string>();
      if (cmd == "cancel") {
        answer_cancel(w, q.at("id").get<std::string>());
        continue;
      }
      if (cmd != "hello" && cmd != "list" && cmd != "check" && cmd != "scan" && cmd != "erase" && cmd != "unfreeze" && cmd != "language" && cmd != "parallel" && cmd != "update_database") throw BadRequest{ "unknown_command", cmd };
      if (cmd == "hello") { send_hello(demo); continue; }
      if (cmd == "update_database") {
        if (update.busy) throw BadRequest{ "busy", cmd };
        if (update.t.joinable()) update.t.join();
        update.busy = true;
        try { update.t = std::thread([&update, demo, tag = g_tag] {
          DbUpdate u;
          if (demo) { sleep_ms(1500); u.before = u.version = db_version(); u.result = "current"; }      // a demo has no business on the Internet
          else try { u = db_update(); } catch (const std::exception & e) { u.result = "no_connection"; u.detail = e.what(); }
          json j = { { "event", "database" }, { "result", u.result }, { "before", u.before }, { "version", u.version }, { "detail", u.detail }, { "text", database_text(u) } };
          if (!tag.is_null()) j["tag"] = tag;
          update.busy = false;
          send(j);
        }); } catch (...) { update.busy = false; throw; }
        continue;
      }
      if (cmd == "parallel") { w.limit((unsigned)std::max(0, q.at("value").get<int>())); continue; }
      // Drives that may still be busy although we have given up on them are only asked if nobody else has to
      // wait for the answer
      if (!demo && w.idle()) none_working();
      if (cmd == "list") {
        const std::string health = q.value("health", "complete");
        if (health != "complete" && health != "later") throw BadRequest{ "bad_request", "health" };
        if (health == "complete") health_reader().wait(-1);
        Worker::Hold h(w);
        known = send_list(demo, !w.idle(), health == "later" ? 500 : -1);
        continue;
      }
      // A nap would interrupt the others, and texts in two languages in one report help nobody
      if ((cmd == "unfreeze" || cmd == "language") && !w.idle()) throw BadRequest{ "busy", cmd };
      if (cmd == "language") { if (!set_language(q.at("lang").get<std::string>())) throw BadRequest{ "bad_request", "lang" }; continue; }
      if (cmd == "unfreeze") {
        const int s = q.value("seconds", (int)DEFAULT_SLEEP);
        if (s < 5 || s > 600) throw BadRequest{ "bad_request", "seconds: 5-600" };
        SleepResult sr;
        int frozen = 0, rc = 0;
        health_reader().wait(-1);
        if (demo) { sleep_ms(3000); sr.slept = s; demo_unfreeze(); }
        else rc = run_unfreeze((unsigned)s, sr, frozen);
        send({ { "event", "unfreeze" }, { "ok", rc == 0 }, { "slept", (int)(sr.slept + 0.5) }, { "early", sr.early }, { "still_frozen", frozen }, { "error", sr.err } });
        continue;
      }
      const bool check = cmd == "check" || cmd == "scan";
      if (demo) known = demo_drives();
      else if (known.empty()) { Worker::Hold h(w); known = list_drives(); }
      const auto running = w.open();          // may only become fewer until add()
      std::vector<std::shared_ptr<Task>> tasks;
      std::set<std::string> seen;
      for (const auto & x : q.at("drives")) {
        const std::string id = x.at("id").get<std::string>();
        for (auto & o : running) if (o->id == id) throw BadRequest{ "busy", id };
        auto t = parse_task(x, known, demo, check);
        if (!seen.insert(t->id).second) throw BadRequest{ "bad_request", "drive given twice: " + t->id };
        t->scan = cmd == "scan";
        t->no_report = !q.value("report", !check);
        t->report_dir = q.value("report_dir", "");
        tasks.push_back(t);
      }
      if (tasks.empty()) throw BadRequest{ "bad_request", "no drives" };
      if (!check) {
        std::vector<Drive> all;
        for (auto & t : tasks) all.push_back(t->d);
        for (auto & t : running) if (!t->check) all.push_back(t->d);
        Msg sv = shared_volume(all);
        if (!sv.empty()) { send_error(msg(sv)); continue; }
      }
      const int parallel = q.contains("parallel") ? std::max(0, q.at("parallel").get<int>()) : -1;
      json ids = json::array();
      for (auto & t : tasks) ids.push_back(t->id);
      json a = { { "event", "accepted" }, { "job", cmd }, { "drives", ids } };
      if (!g_tag.is_null()) a["tag"] = g_tag;
      send(a);
      w.add(tasks, parallel);
    }
    catch (const BadRequest & e) { api_error(e.code.c_str(), e.text); }
    catch (const std::exception & e) { api_error("bad_request", e.what()); }
  }
  // stdin is gone: the GUI was closed, or it crashed. What runs keeps running until it is
  // finished, reports included. A half-erased drive helps nobody
  reader.join();
  w.wait();
  health_reader().wait(-1);
  return 0;
}

int api_once(const std::string & cmd, const std::vector<Drive> & drives, const EraseOptions & o,
             const std::vector<std::string> & confirms, bool no_report, bool smart)
{
  if (cmd == "list") return send_list(false).empty() ? 3 : 0;
  if (cmd == "info") {
    json j = { { "event", "drive" } };
    j.update(drive_json(drives[0], read_health(drives[0]), is_winpe()));
    send(j);
    return 0;
  }
  std::vector<std::shared_ptr<Task>> tasks;
  const bool check = cmd == "check" || cmd == "scan";
  // If one drive must not be erased, or is not confirmed by its serial number, none is. (A volume
  // in use is only found when the drive gets its turn; then this drive is refused, the others go on)
  std::set<int> nums;
  std::vector<std::string> left = confirms;
  for (const auto & d : drives) {
    auto t = std::make_shared<Task>();
    t->d = d;
    t->id = d.short_id();
    t->check = check;
    t->scan = cmd == "scan";
    t->smart = smart;
    t->o = o;
    t->o.seed = drives.size() == 1 ? o.seed : o.seed ^ ((uint64_t)(d.num + 1) * 0x9e3779b97f4a7c15ull);
    t->no_report = no_report || check;
    tasks.push_back(t);
    if (!nums.insert(d.num).second) { api_error("bad_request", "drive given twice: " + t->id); return 2; }
    if (check) continue;
    std::vector<Msg> rs = refusal_reasons(d);
    Msg fm = forced_method_problem(d, o);
    if (!fm.empty()) rs.push_back(fm);
    if (!rs.empty()) { api_error(rs[0].code.c_str(), d.label() + ": " + rs[0]); return 4; }
    bool ok = false;
    for (size_t i = 0; i < left.size() && !ok; i++)
      if (!norm(d.serial()).empty() && norm(left[i]) == norm(d.serial())) { left.erase(left.begin() + (long)i); ok = true; }
    if (!ok) { api_error("not_confirmed", d.label() + " (--confirm)"); return 4; }
  }
  if (!check) {
    for (size_t i = 0; i < drives.size(); i++)
      for (size_t j = i + 1; j < drives.size(); j++)
        if (norm(drives[i].serial()) == norm(drives[j].serial())) { api_error("bad_request", "two drives with the serial number " + drives[i].serial() + ": erase them one at a time"); return 4; }
    Msg sv = shared_volume(drives);
    if (!sv.empty()) { api_error(sv.code.c_str(), sv); return 4; }
  }
  if (!left.empty()) { api_error("not_confirmed", "--confirm: " + left[0]); return 4; }
  os_catch_interrupt(ignore_interrupt);
  Worker w(false);
  w.add(tasks, 0);
  w.wait();
  return w.exit_code();
}

} // namespace nbl
