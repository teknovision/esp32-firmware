// Plane board firmware guard: an update that cannot fetch the next update undoes itself, a version that was rolled back
// is not installed again by itself, the Auto update setting lives off the web page, and the monitor's small commands.
//
// Why: two boards will live in homes where the owner can never reach the LAN. A release that breaks the network
// would leave such a board stranded for good, because only the network brings the next release. ESPHome 2026.9.1
// confirms a new image after 60 s of running or on any orderly shutdown, with or without network
// (safe_mode.cpp:150-157 and :285-297), so the bootloader's rollback never gets the chance.
//
// How (all in this file, wired up in devices/plane-board.yaml):
// - A start whose own app slot is still unconfirmed (PENDING_VERIFY, or NEW under a bootloader without rollback
//   support) is a trial. The image is confirmed only after it has run 60 s (the boot-loop rule ESPHome uses) AND has
//   proven it can still fetch its next update: a manifest check that ended well (manifest_ok below). A heartbeat
//   answered with 2xx is NOT proof: a release that breaks only the update path (wrong manifest address, a manifest
//   parse regression, a broken update component) still reaches the monitor, and once confirmed it could never be
//   updated again, the one failure this guard exists for. While on trial without proof the board starts a check
//   every few minutes (trial_check_due), so a good image is not sent back for lack of trying. Without the proof
//   30 min after the start, the slot is marked invalid and the chip restarts into the previous image
//   (esp_ota_mark_app_invalid_rollback_and_reboot, esp_ota_ops.c in ESP-IDF 5.5.5). The yaml turns off
//   safe_mode's own confirmations (boot_is_good_after far out, boot_is_good_on_shutdown false) and keeps the board
//   out of deep sleep during a trial.
// - A start of a confirmed image looks at the other app slot. Marked INVALID or ABORTED means this board went back
//   from that image (our 30 min rule, or the bootloader after a crash or reset during a trial). Its version is
//   stored in NVS (one write per rollback) and skipped by Auto update, until a different version is installed. The
//   owner's "install" from the monitor installs it anyway (once per order) and clears the note first; if it rolls
//   back again, the note is written and reported again.
// - A normal start (image already confirmed) never restarts or rolls back for any reason here: it only marks the
//   boot good at 60 s, exactly what safe_mode did before.
#pragma once
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>

namespace plane_fw {

// ---------------------------------------------------------------- pure logic (unit tested on a computer)

// One heartbeat answer from the monitor. autoset: -1 not asked, 0 turn Auto update off, 1 turn it on.
struct Cmd {
  bool check{false};
  bool install{false};
  int8_t autoset{-1};
};

// The monitor's answer is a tiny JSON object. Accepted is only an object of at most 60 bytes whose keys are
// "check", "install" and "auto", each at most once, each with the bare value 0 or 1, with optional blanks between
// the parts. Anything else (another key, a string, 2, 01, 1.0, true, escapes, a second object, text after it, a NUL
// byte, more than 60 bytes) makes the WHOLE answer void: false, and out stays empty. A strict hand-written check
// instead of the JSON library, so a hostile answer can neither crash the board nor do anything half-way.
inline bool parse_reply(const char *s, size_t n, Cmd &out) {
  out = Cmd{};
  if (s == nullptr || n == 0 || n > 60) return false;
  Cmd c{};
  bool seen_check = false, seen_install = false, seen_auto = false;
  size_t i = 0;
  auto blank = [&]() {
    while (i < n && (s[i] == ' ' || s[i] == '\t' || s[i] == '\r' || s[i] == '\n')) i++;
  };
  blank();
  if (i >= n || s[i] != '{') return false;
  i++;
  blank();
  if (i < n && s[i] == '}') {
    i++;
  } else {
    while (true) {
      if (i >= n || s[i] != '"') return false;
      i++;
      const size_t k0 = i;
      while (i < n && s[i] != '"') {
        // No escapes and no control bytes in a key: none of the three keys needs them
        if (s[i] == '\\' || (unsigned char) s[i] < 0x20) return false;
        i++;
      }
      if (i >= n) return false;
      const size_t klen = i - k0;
      i++;  // closing quote
      blank();
      if (i >= n || s[i] != ':') return false;
      i++;
      blank();
      if (i >= n || (s[i] != '0' && s[i] != '1')) return false;
      const bool one = s[i] == '1';
      i++;
      // 0 or 1 alone: "01", "10", "1.0", "1e0" are not allowed
      if (i < n && ((s[i] >= '0' && s[i] <= '9') || s[i] == '.' || s[i] == 'e' || s[i] == 'E')) return false;
      if (klen == 5 && std::memcmp(s + k0, "check", 5) == 0) {
        if (seen_check) return false;
        seen_check = true;
        c.check = one;
      } else if (klen == 7 && std::memcmp(s + k0, "install", 7) == 0) {
        if (seen_install) return false;
        seen_install = true;
        c.install = one;
      } else if (klen == 4 && std::memcmp(s + k0, "auto", 4) == 0) {
        if (seen_auto) return false;
        seen_auto = true;
        c.autoset = one ? 1 : 0;
      } else {
        return false;
      }
      blank();
      if (i < n && s[i] == ',') {
        i++;
        blank();
        continue;
      }
      if (i < n && s[i] == '}') {
        i++;
        break;
      }
      return false;
    }
  }
  blank();
  if (i != n) return false;
  out = c;
  return true;
}

// A firmware version as the release workflow makes it (tag v2026.12.3-1 gives 2026.12.3.1, local builds 0.0.0):
// 1 to 23 characters, digits and dots only, starting with a digit. Only such a text is stored or sent, so the
// heartbeat can put it into its JSON without escaping.
inline bool version_ok(const char *v) {
  if (v == nullptr || v[0] < '0' || v[0] > '9') return false;
  size_t i = 0;
  for (; v[i] != '\0'; i++) {
    if (i >= 23) return false;
    if (!((v[i] >= '0' && v[i] <= '9') || v[i] == '.')) return false;
  }
  return i > 0;
}

// Rollback record, kept in NVS. bad: the version this board went back from (skipped from then on), at: the version
// that was running when it was noted. Both empty = no rollback to report. Fixed size, so NVS can hold it as is.
struct Rec {
  char bad[24];
  char at[24];
};

inline void rec_clear(Rec &r) { std::memset(&r, 0, sizeof(r)); }

// A record read from flash is trusted only when both texts are proper versions
inline void rec_sanitize(Rec &r) {
  r.bad[sizeof(r.bad) - 1] = '\0';
  r.at[sizeof(r.at) - 1] = '\0';
  if (!version_ok(r.bad) || !version_ok(r.at)) rec_clear(r);
}

enum class RecAct : uint8_t { KEEP, SET, CLEAR };

// Run on a confirmed image: at the start (other_bad and other_ver from the other app slot) and once a trial image
// is confirmed (other_bad false). other_bad: the other slot is marked INVALID or ABORTED, so this board went back
// from the image in it. Returns what changed; KEEP means nothing to write, so each event costs one write at most.
// - A new rollback (another version than the one stored, or noted on another running version): SET.
// - No rollback seen and the running version is not the one the record was noted on, so a different version was
//   installed since: CLEAR.
// A failed image of the same version as the running one (a reinstall of the same release) is not stored: skipping
// the version the board already runs would mean nothing.
inline RecAct rec_update(Rec &r, bool other_bad, const char *other_ver, const char *running) {
  if (running == nullptr) return RecAct::KEEP;
  if (other_bad && version_ok(other_ver) && version_ok(running) && std::strcmp(other_ver, running) != 0) {
    if (std::strcmp(r.bad, other_ver) == 0 && std::strcmp(r.at, running) == 0) return RecAct::KEEP;
    rec_clear(r);
    std::strncpy(r.bad, other_ver, sizeof(r.bad) - 1);
    std::strncpy(r.at, running, sizeof(r.at) - 1);
    return RecAct::SET;
  }
  if (r.bad[0] != '\0' && std::strcmp(r.at, running) != 0) {
    rec_clear(r);
    return RecAct::CLEAR;
  }
  return RecAct::KEEP;
}

// The version offered by the manifest is the one this board went back from: never install it
inline bool is_skipped(const Rec &r, const char *latest) {
  return r.bad[0] != '\0' && latest != nullptr && std::strcmp(r.bad, latest) == 0;
}

enum class Act : uint8_t { NONE, MARK_GOOD, CONFIRM, ROLL_BACK };

static constexpr uint32_t GOOD_AFTER_MS = 60000UL;           // safe_mode's default boot_is_good_after (1 min)
static constexpr uint32_t TRIAL_MS = 30UL * 60UL * 1000UL;   // a trial image gets 30 min to prove itself

// One step of the confirm / roll back decision, run every second until it returns something other than NONE.
// trial: this start runs an unconfirmed image. done: decided already. proof: a manifest check ended well since the
// start (manifest_ok). up_ms: milliseconds since the start.
// - Normal start: mark the boot good at 60 s (clears safe_mode's boot-loop count, as safe_mode did itself).
// - Trial: never before 60 s, so an image that crashes within its first minute is rolled back by the bootloader
//   at the crash; then confirm as soon as there is proof; with no proof at 30 min, roll back.
inline Act trial_step(bool trial, bool done, bool proof, uint32_t up_ms) {
  if (done) return Act::NONE;
  if (!trial) return up_ms >= GOOD_AFTER_MS ? Act::MARK_GOOD : Act::NONE;
  if (up_ms < GOOD_AFTER_MS) return Act::NONE;
  if (proof) return Act::CONFIRM;
  return up_ms >= TRIAL_MS ? Act::ROLL_BACK : Act::NONE;
}

// A publish of the update entity as the guard sees it: its state and whether the entity's error is set.
enum class Pub : uint8_t { OTHER, NO_UPDATE, AVAILABLE, INSTALLING };

// The only proof a trial image accepts: a manifest check that ended well. In ESPHome 2026.9.1
// (components/http_request/update/http_request_update.cpp) the only publish of NO UPDATE or UPDATE AVAILABLE with the
// error cleared is the end of a check whose fetch answered 200 (:94-102; over HTTPS with the certificate checked, as
// verify_ssl is on and redirects are off for this board) and was read in full (:114-126) and parsed with a build
// for this chip and its OTA path and md5 (:133-180): :219-236. Every failed check sets the error and publishes
// nothing (:213-216); a failed install publishes UPDATE AVAILABLE with the error set first (:62-65); an install
// publishes INSTALLING (:57-61, :251-252). The state is not restored at boot (it starts UNKNOWN, update_entity.h:53,
// and neither component keeps a preference), and the guard listens from its start, before the first check.
inline bool manifest_ok(Pub p, bool has_error) { return (p == Pub::NO_UPDATE || p == Pub::AVAILABLE) && !has_error; }

// Checks a trial image starts itself, so 30 min never pass with the Wi-Fi up and no check tried. ESPHome's own come
// only at boot (every 10 s until the network is up, for 60 s at most, http_request_update.cpp:36-53), 15 s after a
// first connect later than that (update_check_soon in devices/plane-board.yaml) and every 6 h; one failed fetch
// would otherwise leave the rest of the trial without a check. The first is due at 75 s, after ESPHome's boot window
// and the first heartbeat, then every 3 min while there is no proof and the Wi-Fi is up: at most 10 in a trial.
static constexpr uint32_t TRIAL_FIRST_CHECK_MS = 75000UL;
static constexpr uint32_t TRIAL_CHECK_EVERY_MS = 3UL * 60UL * 1000UL;
// last_ms: up_ms of the last check this rule started, 0 = none yet
inline bool trial_check_due(bool trial, bool done, bool proof, bool connected, uint32_t up_ms, uint32_t last_ms) {
  if (!trial || done || proof || !connected) return false;
  if (up_ms < TRIAL_FIRST_CHECK_MS || up_ms >= TRIAL_MS) return false;
  return last_ms == 0 || up_ms - last_ms >= TRIAL_CHECK_EVERY_MS;
}

// Install after a manifest check that ended well? avail: an update is offered. asked: the monitor sent "install".
// skipped: the offered version is the one this board went back from. held: an install of that very version was
// started before in this start and its retry is not due (OfferState WAIT or USED_UP below); a good install restarts
// the board, so a version tried before has failed.
// - The automatic path (Auto update on) installs an offered version unless it is the skipped one or held. A failed
//   install is tried again at the first firmware check at least 5 hours after the last try began (usually about 6
//   hours, at most about 11 when the checks succeed, each failed check adds up to 6 more: they come every 6 h), 3 tries per version and start at most; after the third it
//   waits for a restart, a newer release or the owner's Install. Before 30 Dec 2026 it was one try per start (ESPHome
//   itself does the same for any version: its trigger fires only on the change into "available",
//   http_request_update.cpp:226-228, and a failed install leaves it "available", :62-65); on 28 Dec 2026 the first
//   try failed on the home board and about 30 checks did nothing, while a second try hours later worked. A newer
//   release, a different version, is taken at once, and so is an offer that came while Auto update was off once it is
//   turned on. It cannot loop fast, except by a crash during an install (a restart forgets the count): 5 hours between tries, a failed install does not restart the board
//   (ota_http_request.cpp:57-63) and a rolled back one is skipped from then on. The cost: a release that can never
//   install costs up to 3 full downloads (about 1.6 MB each) per start.
// - The owner's "install" does what it says (YES), also for a version tried before, and also for the skipped one
//   (OVERRIDE): a version can be noted bad without being bad (power cut, RESET or a Wi-Fi reset hold during its first
//   minute), and without this the owner could not get that board onto it until the next release. The trial still
//   protects the board if the version really is bad, and the note is cleared first (before_install), so a new
//   rollback writes it again.
enum class Go : uint8_t { NO, YES, OVERRIDE };

inline Go install_go(bool avail, bool auto_on, bool asked, bool skipped, bool held) {
  if (!avail) return Go::NO;
  if (asked) return skipped ? Go::OVERRIDE : Go::YES;
  return (auto_on && !skipped && !held) ? Go::YES : Go::NO;
}

// What the guard remembers about installs during one start, in RAM only (no flash write; a restart forgets it, so a
// crash or restart during an install does not count against the limit). tried: the version an install was last
// started for, whatever started it (the guard, the owner's order, or a request on the LAN), seen as the entity's
// INSTALLING publish. tries: installs of that version so far (0 = none, so time 0 needs no special meaning). last_ms:
// wall_ms() at the BEGIN of the last one. running: INSTALLING was published and nothing else since.
struct Offers {
  char tried[24];
  uint32_t last_ms;
  uint8_t tries;
  bool running;
};

// 5 hours between two tries of one version, at most 3 tries of it. The time is wall time (plane_clock::wall_ms(), awake
// plus slept, plane-board/clock.h), never millis(), which stands still in naps. The sums use unsigned subtraction,
// which is safe over the 32 bit wrap. The pure part takes `now` as an argument and does not include clock.h.
static constexpr uint32_t RETRY_AFTER_MS = 5UL * 3600UL * 1000UL;
static constexpr uint8_t MAX_TRIES = 3;

// Every publish of the update entity goes in here first, before manifest_ok may throw it away. One install is the
// change into INSTALLING: the entity publishes INSTALLING on perform() and on each progress step
// (http_request_update.cpp:57-61, :251-252) and any other publish ends it; a failed install publishes AVAILABLE with
// the error set (:62-65), which manifest_ok rejects, so the end has to be seen here. INSTALLING many times is one try,
// with the time of the first. In a rare race one install could count as two tries; that only makes the board more
// careful. A version that fails version_ok (1 to 23 characters, digits and dots) is not kept: it is installed only on
// the owner's order (offer_go). Either way the version tried before is forgotten: the offer moved on.
inline void offer_publish(Offers &o, Pub p, const char *v, uint32_t now) {
  if (p != Pub::INSTALLING) {
    o.running = false;
    return;
  }
  if (!version_ok(v)) {
    std::memset(&o, 0, sizeof(o));
    return;
  }
  if (std::strncmp(o.tried, v, sizeof(o.tried)) != 0) {
    std::memset(&o, 0, sizeof(o));
    std::strncpy(o.tried, v, sizeof(o.tried) - 1);
  }
  if (o.running) return;
  o.running = true;
  o.last_ms = now;
  if (o.tries < 255) o.tries++;
}

// NEVER: no install of that version in this start. WAIT: tried, the next try is not due. USED_UP: tried MAX_TRIES
// times. AGAIN: tried before and due now.
enum class OfferState : uint8_t { NEVER, WAIT, USED_UP, AGAIN };

inline OfferState offer_state(const Offers &o, const char *latest, uint32_t now) {
  if (o.tries == 0 || latest == nullptr || std::strcmp(o.tried, latest) != 0) return OfferState::NEVER;
  if (o.tries >= MAX_TRIES) return OfferState::USED_UP;
  return (uint32_t) (now - o.last_ms) >= RETRY_AFTER_MS ? OfferState::AGAIN : OfferState::WAIT;
}

// Milliseconds until the next try is due (0 when due), for the log
inline uint32_t offer_left_ms(const Offers &o, uint32_t now) {
  const uint32_t gone = now - o.last_ms;
  return gone >= RETRY_AFTER_MS ? 0 : RETRY_AFTER_MS - gone;
}

// The decision for one manifest check that ended well: avail and latest from the entity, the rest from the guard.
// A latest version that is not digits and dots is installed only on the owner's order.
inline Go offer_go(const Offers &o, const Rec &r, bool avail, const char *latest, bool auto_on, bool asked,
                   uint32_t now) {
  if (!avail) return Go::NO;
  if (!version_ok(latest)) return asked ? Go::YES : Go::NO;
  const OfferState s = offer_state(o, latest, now);
  return install_go(true, auto_on, asked, is_skipped(r, latest), s == OfferState::WAIT || s == OfferState::USED_UP);
}

// Auto update was just turned on (it was off): if an offer is waiting that the automatic path would take now, one
// check is started so the install follows from a fresh manifest (offer_go then says YES). Before the 5 hours are
// over or after the third try it says no: that check's result would only be thrown away.
inline bool auto_on_recheck(const Offers &o, const Rec &r, bool avail, const char *latest, uint32_t now) {
  return offer_go(o, r, avail, latest, true, false, now) == Go::YES;
}

// An install wanted (want_install) needs the network: perform() defers flash() to the next loop pass, and flash()
// without a network fails at once (OTA_CONNECTION_ERROR) and would use up a try. So tick() starts it only when
// connected. Not connected: the wish waits; after NO_NET_DROP_MS (awake time, millis()) without network in a row it is
// dropped, because sleep_ok is false while it is set and it must not hold the naps and the night sleep for long. A
// dropped wish is not a try: for an automatic install the next good check offers it again, but an owner's Install that was dropped is gone and must be pressed again (the monitor deletes the order when it delivers it, and asked_ms is cleared once a check has answered). offline_ms: millis() of the first tick that found it
// ready but offline, 0 = not offline now; it starts anew once the board was online. During a trial tick() installs
// nothing: wait, and the time does not count.
enum class Net : uint8_t { WAIT, GO, DROP };
static constexpr uint32_t NO_NET_DROP_MS = 120000UL;

inline Net install_net(bool connected, bool trial_running, uint32_t &offline_ms, uint32_t now_ms) {
  if (trial_running) {
    offline_ms = 0;
    return Net::WAIT;
  }
  if (connected) {
    offline_ms = 0;
    return Net::GO;
  }
  if (offline_ms == 0) {
    offline_ms = now_ms == 0 ? 1 : now_ms;  // 0 means "not offline", so a stamp is never 0
    return Net::WAIT;
  }
  if (now_ms - offline_ms >= NO_NET_DROP_MS) {
    offline_ms = 0;
    return Net::DROP;
  }
  return Net::WAIT;
}

enum class Pre : uint8_t { SKIP, GO, GO_CLEARED };

// Right before the install starts (the record may have changed since the check): a skipped version goes ahead only
// with the owner's override, and then the record is cleared (the caller writes it once). GO_CLEARED: write it.
inline Pre before_install(Rec &r, const char *latest, bool override_skip) {
  if (!is_skipped(r, latest)) return Pre::GO;
  if (!override_skip) return Pre::SKIP;
  rec_clear(r);
  return Pre::GO_CLEARED;
}

// The heartbeat's firmware part: ,"auto":0|1,"rb":0|1 and, after a rollback, ,"bad":"<version>". The Worker takes
// "bad" only up to 16 characters (BAD_RE in monitor/src/index.js) and answers 400 to the whole report otherwise, so a
// longer one goes out as "rb":1 alone (releases are like 2026.12.3.1: at most 14). The record passed version_ok
// (digits and dots), so it needs no escaping. Returns the length, or 0 with out empty when it does not fit.
static constexpr size_t BAD_MAX = 16;
inline size_t hb_fields(char *out, size_t n, bool auto_on, const Rec &r) {
  if (out == nullptr || n == 0) return 0;
  const int a = auto_on ? 1 : 0;
  const size_t bl = strnlen(r.bad, sizeof(r.bad));
  const int m = bl == 0        ? std::snprintf(out, n, ",\"auto\":%d,\"rb\":0", a)
                : bl <= BAD_MAX ? std::snprintf(out, n, ",\"auto\":%d,\"rb\":1,\"bad\":\"%s\"", a, r.bad)
                                : std::snprintf(out, n, ",\"auto\":%d,\"rb\":1", a);
  if (m < 0 || static_cast<size_t>(m) >= n) {
    out[0] = '\0';
    return 0;
  }
  return static_cast<size_t>(m);
}

// ---------------------------------------------------------------- device part (ESPHome build only)
#ifdef USE_ESP32
}  // namespace plane_fw

#include <esp_app_desc.h>
#include <esp_ota_ops.h>

#include "esphome/components/network/util.h"
// wall_ms() for the retry times; only here, so the pure part above stays testable on a computer. The same folder, and
// devices/plane-board.yaml includes clock.h before this file
#include "clock.h"

namespace plane_fw {

static const char *const TAG = "fw";

// The NVS key of the "Auto update" switch of packages/pull-update.yaml. ESPHome 2026.9.1 keys a switch's saved
// state by the hash of its object id (switch.cpp:33-41, entity_base.cpp:136-147, no devices in this build):
// "App.register_switch(auto_update, "Auto update", 356533432, 0)" in the generated main.cpp, and
// fnv1_hash_object_id("Auto update") = 356533432 in esphome/helpers.py. The plane board removes the switch from its
// web page (a POST to an internal switch still works: web_server.cpp:736-760 has no internal check) and keeps the
// value under the very same key and size, so the saved choice carries over, and an older firmware it goes back to
// reads the same value. A fixed number, not the hash function, so an ESPHome change of the hash cannot move it.
static constexpr uint32_t AUTO_KEY = 356533432UL;
// A failed manifest check leaves an install asked by the monitor waiting; after this long it is dropped, so a much
// later check cannot install a release nobody asked for while Auto update is off
static constexpr uint32_t ASK_MS = 120000UL;

struct Dev {
  // The http_request update: an UpdateEntity (state, latest version) and a Component (its error status)
  esphome::http_request::HttpRequestUpdate *upd{nullptr};
  esphome::safe_mode::SafeModeComponent *sm{nullptr};
  esphome::ESPPreferenceObject auto_pref;
  esphome::ESPPreferenceObject rec_pref;
  bool started{false};
  bool trial{false};          // this start runs an unconfirmed image
  bool done{false};           // trial decided (or the normal start marked good)
  bool proof{false};          // a manifest check ended well since the start (manifest_ok)
  bool auto_on{true};         // Auto update (default on, as RESTORE_DEFAULT_ON before)
  bool want_install{false};   // a check result asks for an install, done by tick() once the network is up (install_net)
  bool override_skip{false};  // that install is the owner's order and may install the skipped version
  Offers offers{};            // RAM only: the installs of this start (version, time of the last, number)
  uint32_t offline_ms{0};     // millis() of the first tick that found an install ready but offline, 0 = not offline
  uint32_t recheck_ms{0};     // millis() of the check started because Auto update was turned on, 0 = none
  bool recheck_go{false};     // that check is still to be started by tick()
  uint32_t asked_ms{0};       // millis() of the monitor's "install", 0 = none waiting
  uint32_t trial_check_ms{0}; // millis() of the last check trial_check_due started, 0 = none
  Rec rec{};
};

inline Dev &dev() {
  static Dev d;
  return d;
}

inline const Rec &rec() { return dev().rec; }
inline bool auto_on() { return dev().auto_on; }

// Night deep sleep must wait: a trial is running (a deep-sleep wake is a restart, which would roll it back), an
// install is asked for or about to start, or a check started because Auto update was turned on has not ended
inline bool sleep_ok() {
  const Dev &d = dev();
  return d.started && !(d.trial && !d.done) && !d.want_install && d.asked_ms == 0 && d.recheck_ms == 0;
}

inline void save_rec_() {
  Dev &d = dev();
  const bool saved = d.rec_pref.save(&d.rec);
  if (!esphome::global_preferences->sync() || !saved) ESP_LOGW(TAG, "rollback record not saved");
}

// A manifest check ended well (manifest_ok): this firmware can fetch its next update. Called only from
// on_update_state_; the heartbeat no longer counts.
inline void note_proof_() {
  Dev &d = dev();
  if (!d.proof && d.trial && !d.done) ESP_LOGI(TAG, "new firmware fetched the update manifest");
  d.proof = true;
}

// Every publish of the update entity (UpdateEntity::publish_state calls the state callbacks, update_entity.cpp:19-45).
// Only a manifest check that ended well counts (manifest_ok, which lists every other publish).
inline void on_update_state_() {
  Dev &d = dev();
  if (d.upd == nullptr) return;
  const uint8_t s = d.upd->state;
  const Pub p = s == esphome::update::UPDATE_STATE_NO_UPDATE    ? Pub::NO_UPDATE
                : s == esphome::update::UPDATE_STATE_AVAILABLE  ? Pub::AVAILABLE
                : s == esphome::update::UPDATE_STATE_INSTALLING ? Pub::INSTALLING
                                                                : Pub::OTHER;
  const char *latest = d.upd->update_info.latest_version.c_str();
  // Wall time, never millis(): it stands still in naps (clock.h)
  const uint32_t now = plane_clock::wall_ms();
  // First, for every publish: the start and the end of an install are seen here, and a failed install ends in
  // AVAILABLE with the error set, which manifest_ok throws away just below. Any install counts, whoever started it
  // (perform() publishes INSTALLING first, http_request_update.cpp:251-252).
  offer_publish(d.offers, p, latest, now);
  if (p == Pub::INSTALLING) return;
  if (!manifest_ok(p, d.upd->status_has_error())) return;
  note_proof_();
  const bool avail = p == Pub::AVAILABLE;
  const bool asked = d.asked_ms != 0;
  const Go go = offer_go(d.offers, d.rec, avail, latest, d.auto_on, asked, now);
  if (go != Go::NO) {
    ESP_LOGI(TAG, "new firmware %s found: installing (%s)", latest,
             go == Go::OVERRIDE ? "asked by the monitor, although this board went back from it once"
             : asked            ? "asked by the monitor"
                                : "Auto update is on");
    d.want_install = true;
    d.override_skip = go == Go::OVERRIDE;
  } else if (avail && is_skipped(d.rec, latest)) {
    ESP_LOGW(TAG, "firmware %s is the one this board went back from: not installed by itself (Install on the "
                  "monitor still can)", latest);
  } else if (avail && !d.auto_on) {
    ESP_LOGI(TAG, "new firmware %s found, Auto update is off: not installed", latest);
  } else if (avail && offer_state(d.offers, latest, now) == OfferState::WAIT) {
    ESP_LOGI(TAG, "firmware %s failed to install earlier in this start: tried again by itself at the first check "
                  "after %u min (%u of %u tries used)",
             latest, (unsigned) ((offer_left_ms(d.offers, now) + 59999UL) / 60000UL), (unsigned) d.offers.tries,
             (unsigned) MAX_TRIES);
  } else if (avail && offer_state(d.offers, latest, now) == OfferState::USED_UP) {
    ESP_LOGW(TAG, "firmware %s failed to install %u times in this start: not tried again by itself until a restart, a "
                  "newer release or Install on the monitor", latest, (unsigned) d.offers.tries);
  } else if (avail) {
    ESP_LOGW(TAG, "firmware \"%s\" is not a release version: installed only on Install from the monitor", latest);
  } else if (asked) {
    ESP_LOGI(TAG, "install asked, but no other firmware is offered");
  }
  // One check answers one request
  d.asked_ms = 0;
  d.recheck_ms = 0;
}

// Once, from the 1 s interval in devices/plane-board.yaml: reads the saved settings, decides whether this start is
// a trial, notes a rollback, and listens to the update entity. That is before the entity's first check, which comes
// 10 s after the start at the earliest (http_request_update.cpp:33, :44), so the guard sees every check's result and
// takes nothing from a state it did not see published.
inline void start(esphome::http_request::HttpRequestUpdate *upd, esphome::safe_mode::SafeModeComponent *sm) {
  Dev &d = dev();
  if (d.started) return;
  d.started = true;
  d.upd = upd;
  d.sm = sm;

  d.auto_pref = esphome::global_preferences->make_preference<bool>(AUTO_KEY);
  bool a = true;
  d.auto_on = d.auto_pref.load(&a) ? a : true;

  d.rec_pref = esphome::global_preferences->make_preference<Rec>(esphome::fnv1_hash("plane-board fw rollback"));
  if (!d.rec_pref.load(&d.rec)) rec_clear(d.rec);
  rec_sanitize(d.rec);

  // ESP_OTA_IMG_PENDING_VERIFY: the bootloader booted a new image and rolls it back at the next restart unless it is
  // confirmed (bootloader_utility.c:396-405 and :446-451). ESP_OTA_IMG_NEW at run time: a bootloader without
  // rollback support (it never moves NEW on); a crash then does not roll back, but marking the slot invalid does,
  // because every bootloader skips INVALID entries (bootloader_common_loader.c:74-82). A USB flash leaves no state
  // (ESP_ERR_NOT_FOUND) and a confirmed image is VALID: both are normal starts.
  const esp_partition_t *run = esp_ota_get_running_partition();
  esp_ota_img_states_t st = ESP_OTA_IMG_UNDEFINED;
  const bool known = run != nullptr && esp_ota_get_state_partition(run, &st) == ESP_OK;
  d.trial = known && (st == ESP_OTA_IMG_PENDING_VERIFY || st == ESP_OTA_IMG_NEW);
  if (d.trial) {
    ESP_LOGW(TAG, "new firmware %s on trial: kept once it fetches the update manifest, else back to the previous one "
                  "after 30 min (%s bootloader rollback)",
             ESPHOME_PROJECT_VERSION, st == ESP_OTA_IMG_PENDING_VERIFY ? "with" : "without");
  } else {
    // The other slot: INVALID (our 30 min rule) or ABORTED (bootloader, restart during a trial) means this board went
    // back from the image in it. esp_ota_get_next_update_partition is the other slot of the two (app0, app1).
    const esp_partition_t *other = esp_ota_get_next_update_partition(nullptr);
    esp_ota_img_states_t ost = ESP_OTA_IMG_UNDEFINED;
    bool other_bad = false;
    char ver[sizeof(esp_app_desc_t::version)] = "";
    if (other != nullptr && other != run && esp_ota_get_state_partition(other, &ost) == ESP_OK &&
        (ost == ESP_OTA_IMG_INVALID || ost == ESP_OTA_IMG_ABORTED)) {
      esp_app_desc_t desc;
      if (esp_ota_get_partition_description(other, &desc) == ESP_OK) {
        std::memcpy(ver, desc.version, sizeof(ver));
        ver[sizeof(ver) - 1] = '\0';
        other_bad = true;
      }
    }
    switch (rec_update(d.rec, other_bad, ver, ESPHOME_PROJECT_VERSION)) {
      case RecAct::SET:
        ESP_LOGW(TAG, "this board went back from firmware %s: that version is skipped until another one is installed",
                 d.rec.bad);
        save_rec_();
        break;
      case RecAct::CLEAR:
        ESP_LOGI(TAG, "another firmware is installed: the old rollback note is cleared");
        save_rec_();
        break;
      default:
        if (d.rec.bad[0] != '\0') ESP_LOGW(TAG, "firmware %s is still skipped (this board went back from it)", d.rec.bad);
        break;
    }
  }

  if (upd != nullptr) {
    upd->add_on_state_callback([]() { on_update_state_(); });
  }
}

// Auto update on or off (the monitor's "auto"). Written only on a change; true when it changed.
inline bool set_auto(bool on) {
  Dev &d = dev();
  if (!d.started || d.auto_on == on) return false;
  d.auto_on = on;
  bool v = on;
  const bool saved = d.auto_pref.save(&v);
  if (!esphome::global_preferences->sync() || !saved) ESP_LOGW(TAG, "Auto update setting not saved");
  // Turned on with an offer waiting (it came while Auto update was off): one check now, tick() starts it, and its
  // result installs (offer_go). Without this the offer would wait for the next check, up to 6 h. Not for a version
  // whose retry is not due or used up (auto_on_recheck): that check could not install it.
  if (on && d.upd != nullptr &&
      auto_on_recheck(d.offers, d.rec, d.upd->state == esphome::update::UPDATE_STATE_AVAILABLE,
                      d.upd->update_info.latest_version.c_str(), plane_clock::wall_ms()))
    d.recheck_ms = std::max<uint32_t>(esphome::millis(), 1), d.recheck_go = true;
  return true;
}

// The monitor's "install": the next check that ends well installs what it offers, Auto update on or off, even the
// version this board went back from (install_go)
inline void ask_install() { dev().asked_ms = std::max<uint32_t>(esphome::millis(), 1); }

inline void confirm_() {
  Dev &d = dev();
  // mark_successful clears the boot-loop count and confirms the image (safe_mode.cpp:121-148)
  d.sm->mark_successful();
  const esp_partition_t *run = esp_ota_get_running_partition();
  esp_ota_img_states_t st = ESP_OTA_IMG_UNDEFINED;
  if (run != nullptr && esp_ota_get_state_partition(run, &st) == ESP_OK && st != ESP_OTA_IMG_VALID) {
    // safe_mode confirms only while the running slot is also the boot slot (safe_mode.cpp:133-135): try directly
    const esp_err_t e = esp_ota_mark_app_valid_cancel_rollback();
    if (e != ESP_OK) ESP_LOGE(TAG, "could not confirm the new firmware (%s)", esp_err_to_name(e));
  }
  d.done = true;
  ESP_LOGI(TAG, "new firmware %s fetched the update manifest: kept", ESPHOME_PROJECT_VERSION);
  if (rec_update(d.rec, false, "", ESPHOME_PROJECT_VERSION) == RecAct::CLEAR) {
    ESP_LOGI(TAG, "another firmware is installed: the old rollback note is cleared");
    save_rec_();
  }
}

inline void roll_back_() {
  Dev &d = dev();
  ESP_LOGW(TAG, "new firmware %s did not fetch the update manifest in 30 min: going back to the previous one",
           ESPHOME_PROJECT_VERSION);
  // As an orderly restart would (safe_mode.cpp:274-287): the old firmware must not count this as a failed boot.
  // Then every setting changed in the last 30 min goes to flash.
  d.sm->clean_rtc();
  esphome::global_preferences->sync();
  // Marks this slot INVALID and restarts straight away, without ESPHome's shutdown hooks, so nothing can confirm it
  // on the way out. Returns only when going back is impossible (no valid image in the other slot).
  const esp_err_t e = esp_ota_mark_app_invalid_rollback_and_reboot();
  ESP_LOGE(TAG, "going back failed (%s): keeping this firmware, it is the only one", esp_err_to_name(e));
  d.sm->mark_successful();
  d.done = true;
}

// Every second, from the 1 s interval in devices/plane-board.yaml
inline void tick() {
  Dev &d = dev();
  if (!d.started) return;
  const uint32_t up = esphome::millis();
  switch (trial_step(d.trial, d.done, d.proof, up)) {
    case Act::MARK_GOOD:
      d.sm->mark_successful();
      d.done = true;
      break;
    case Act::CONFIRM:
      confirm_();
      break;
    case Act::ROLL_BACK:
      roll_back_();
      break;
    default:
      break;
  }
  // A trial without proof tries a check itself every few minutes (update() returns at once when one is running,
  // http_request_update.cpp:76-79). A trial never deep sleeps (sleep_ok), so these run through the whole trial.
  if (d.upd != nullptr &&
      trial_check_due(d.trial, d.done, d.proof, esphome::network::is_connected(), up, d.trial_check_ms)) {
    d.trial_check_ms = std::max<uint32_t>(up, 1);
    ESP_LOGI(TAG, "new firmware on trial: checking the update manifest");
    d.upd->update();
  }
  if (d.recheck_go) {
    d.recheck_go = false;
    // Not during an install (an install started in the meantime, for example from the LAN): the heartbeat's own
    // checks keep out of one the same way
    if (d.upd != nullptr && esphome::network::is_connected() &&
        d.upd->state != esphome::update::UPDATE_STATE_INSTALLING) {
      ESP_LOGI(TAG, "Auto update turned on with firmware %s waiting: checking now",
               d.upd->update_info.latest_version.c_str());
      d.upd->update();
    } else {
      d.recheck_ms = 0;   // no Wi-Fi: the next check takes the offer (offer_go)
    }
  }
  if (d.recheck_ms != 0 && up - d.recheck_ms > ASK_MS) d.recheck_ms = 0;
  if (d.asked_ms != 0 && up - d.asked_ms > ASK_MS) {
    ESP_LOGW(TAG, "install asked, but no firmware check ended well within 2 min: dropped");
    d.asked_ms = 0;
  }
  // A trial image installs nothing before it is confirmed: the install would confirm it on the way
  // (ota_backend_esp_idf.cpp:51-56) before it has run its first minute. And no install without the network
  // (install_net): perform() only defers flash(), which without a network fails at once and uses up the try.
  if (!d.want_install || d.upd == nullptr) {
    d.offline_ms = 0;
    return;
  }
  // is_disabled too: wifi.disable sets the state DISABLED at once (wifi_component.cpp:1339-1347), but the cached
  // connected_ behind is_connected() is refreshed only when an event is processed (:777-779), so for a moment after it
  // is_connected() still says yes, which is the gap between nap_go's wifi.disable and its sleep
  const Net net = install_net(esphome::network::is_connected() && !esphome::network::is_disabled(), d.trial && !d.done, d.offline_ms, up);
  if (net == Net::DROP) {
    // Not a try: an automatic install is offered again by the next good check; an owner's Install is gone and
    // must be pressed again (see install_net)
    ESP_LOGW(TAG, "install wanted, but no network for 2 min: dropped");
    d.want_install = false;
    d.override_skip = false;
  } else if (net == Net::GO) {
    const bool ovr = d.override_skip;
    d.want_install = false;
    d.override_skip = false;
    if (d.upd->state != esphome::update::UPDATE_STATE_AVAILABLE) return;
    const char *latest = d.upd->update_info.latest_version.c_str();
    switch (before_install(d.rec, latest, ovr)) {
      case Pre::SKIP:
        ESP_LOGW(TAG, "firmware %s is the one this board went back from: not installed", latest);
        return;
      case Pre::GO_CLEARED:
        // One write. The new firmware then reports no rollback; if it goes back again, the next start notes it anew.
        ESP_LOGW(TAG, "installing %s again as asked: the rollback note is cleared", latest);
        save_rec_();
        break;
      default:
        break;
    }
    d.upd->perform(false);  // false: only when the check found a release, as update.perform
  }
}

#endif  // USE_ESP32

}  // namespace plane_fw
