// Heartbeat monitor for the boards. These routes, everything else is 404, no CORS headers at all.
//   POST /hb      a board reports how it is (header X-Board-Key, JSON body, at most 1 KB). Answers 200 with a tiny
//                 JSON object (keys "check", "install", "auto", values 0 or 1) once when the owner left that board an
//                 order on /status, else 204 (202 when not stored, 403 for a board id that is not enrolled)
//   GET  /status  HTML table of the boards (HTTP Basic auth, any user name, password STATUS_PASSWORD)
//   GET  /history ?id=<id>: the kept reports of one board as a battery chart and a table (same login and per-IP
//                 counter as /status, linked from each row there). Unknown or bad id: 404.
//   POST /update  "Update now": the board checks for an update once
//   POST /install "Install": the board checks and installs the newest release once, even with its auto update off
//   POST /auto    "Updates: by itself / only when I press Install": the board switches its own auto update once
//   POST /forget  "Forget this board": deletes its report, orders and alert state (it is then refused until enrolled).
//                 The history sits inside the report record, so this deletes it too.
//   POST /enrol   "Allow this board for 1 hour": the owner types the id of the new board (form field id); with
//                 cancel=1 it takes that id off the waiting list again
//                 All five are buttons of /status: same-origin only, then the same login (ownerPost()).
//   GET  /where   a board still on its fallback place asks roughly where it is (header X-Board-Key). Answers the
//                 town and the rough latitude and longitude Cloudflare derives from the caller IP (request.cf), so the board
//                 has a first guess for weather and planes. Stores nothing (no KV) and logs nothing about the
//                 caller or the place.
// Cron (scheduled, every 30 min, wrangler.toml): mails the owner once per board state change (quiet, back, crash
// restart, rolled back), at most one mail per board and kind in 6 hours, see runAlerts().
// Storage: Workers KV, binding HB. "hb:<id>" holds the latest report of one board; the board list is a KV list()
// of that prefix (no shared index key: KV is eventually consistent, developers.cloudflare.com/kv/concepts/how-kv-works/,
// so a read-modify-write index could lose a board). "upd:<id>" holds the owner's pending orders for one board,
// "al:<id>" the last state the cron mailed about and when, "enrol" the board ids the owner let in, each until when
// ({"list":[{"id","until"}]}, at most ENROL_MAX).
// History: the "hb:<id>" record also holds "h", one short entry per stored report, oldest first: [time in s, batt,
// up_s, reset, wx_fail, pl_fail, rssi, free RAM in KB, sleep_s, fw]. It rides in the same put as the report, so it
// costs no extra KV read or write. Only the newest HIST_MAX entries are kept (about 10 days at one report every
// 30 min, under 60 KB per record). Only the Worker sets "h" ("h" is not in FIELDS, so a board that sends it gets a
// 400), and it is cleaned on every write and read (cleanHist()), so a record from an older Worker or a damaged one
// never breaks /hb, /status or the cron. Nothing is kept per entry that the report did not already hold: no caller
// address, no country, no place.
// Addresses: a report may hold the board's address inside its home network (body field "ip", only a private or
// link-local IPv4 is kept), so the owner can find the settings page. The caller's public address is never stored.
// KV free plan: 1,000 writes, 100,000 reads and 1,000 list requests a day (developers.cloudflare.com/kv/platform/
// limits/ and /kv/platform/pricing/). One board every 30 min is 48 writes a day.
// Rate Limiting bindings (developers.cloudflare.com/workers/runtime-apis/bindings/rate-limit/): per caller IP on
// every route, per board, and for all writes together. They count per Cloudflare location and only over 10 or 60 s,
// so they cut bursts; the 5 min floor per board is the KV check below. A strict daily cap would need a Durable
// Object (same page, "Strict limits"), which the free plan does not include.

const MAX_BODY = 1024;
const MAX_IDS = 20;
const LIST_MAX = 50; // /status shows at most this many rows
const MIN_GAP_MS = 5 * 60 * 1000;
const QUIET_MS = 2 * 60 * 60 * 1000;
const MAX_SLEEP_S = 86400; // a sleep report says at most one day
const SLEEP_PASS_MS = 60 * 60 * 1000; // a sleep report may pass the 5 min floor once an hour per board
const UPD_MAX_MS = 6 * 60 * 60 * 1000; // an "Update now" flag is live for 6 hours at most
const UPD_BODY = 256; // the owner form bodies are "id=<id>" or "id=<id>&v=1", far below this
const ENROL_MS = 60 * 60 * 1000; // "Allow this board for 1 hour"
const ENROL_MAX = 5; // board ids waiting at once
const ALERT_GAP_MS = 6 * 60 * 60 * 1000; // at most one alert mail per board and kind in this time
const HIST_MAX = 480; // history entries kept per board, newest last (about 10 days at one report every 30 min)
const ID_RE = /^[a-z0-9-]{1,32}$/;
const FW_RE = /^[0-9A-Za-z.+_-]{1,32}$/;
const RESET_RE = /^[A-Za-z_]{1,24}$/;
const BAD_RE = /^[0-9.]{0,16}$/; // "bad": the version a board rolled back from; empty allowed (no rollback)
// Reset reasons the firmware sends for a crash (esp_reset_reason() names in devices/plane-board.yaml)
const CRASH_RESETS = new Set(["PANIC", "BROWNOUT", "INT_WDT", "TASK_WDT", "WDT"]);
// The boot time of a report is received_at minus uptime, so it wobbles by the report's travel time. Two crash
// reports whose boot times are closer than this are the same boot (one mail), farther apart a new crash.
const BOOT_SLACK_MS = 10 * 60 * 1000;
// One owner order per key. A flag record is {fw, at, check?, install?, auto?}; a record with none of the three
// keys was written by the Worker before /install and /auto existed and means "check".
const ORDER_KEYS = ["check", "install", "auto"];
// The owner buttons of /status, path to route name (all of them share the "login" per-IP rate limit counter)
const OWNER_ROUTES = { "/update": "up", "/install": "in", "/auto": "au", "/forget": "fg", "/enrol": "en" };
// Plain address check for ALERT_TO and ALERT_FROM: no spaces, line breaks, brackets, quotes, commas or
// semicolons, so a wrong secret can never add a recipient or a header.
const MAIL_RE = /^[A-Za-z0-9._%+-]{1,64}@[A-Za-z0-9.-]{1,190}\.[A-Za-z]{2,24}$/;

// The fields a board may send, with the allowed range. A number outside it is clamped; anything else is a 400.
const NUMS = {
  up_s: [0, 1e9],
  wx_fail: [0, 1e6],
  pl_fail: [0, 1e6],
  batt: [-1, 100], // -1 = no reading
  rssi: [-127, 0],
  heap: [0, 1e8],
};
const FIELDS = new Set(["id", "fw", "reset", "ip", "sleep_s", "auto", "rb", "bad", ...Object.keys(NUMS)]);
// Strict dotted IPv4: four decimal groups 0 to 255, nothing else (no signs, spaces, hex or IPv6)
const OCTET = "(25[0-5]|2[0-4][0-9]|1[0-9][0-9]|[1-9]?[0-9])";
const IPV4_RE = new RegExp(`^${OCTET}\\.${OCTET}\\.${OCTET}\\.${OCTET}$`);

export default {
  async fetch(request, env) {
    const url = new URL(request.url);
    // workers.dev also answers plain http (checked after the first deploy, 30 Nov 2026). Never take a key or a
    // Basic login over http: send browsers to https and refuse anything else before any auth is read.
    if (url.protocol !== "https:") {
      if (request.method === "GET") {
        url.protocol = "https:";
        return new Response(null, { status: 301, headers: { Location: url.toString(), "Cache-Control": "no-store" } });
      }
      return text(403, "https only");
    }
    try {
      const owner = request.method === "POST" && Object.hasOwn(OWNER_ROUTES, url.pathname) ? OWNER_ROUTES[url.pathname] : "";
      const route =
        url.pathname === "/hb" && request.method === "POST"
          ? "hb"
          : url.pathname === "/status" && request.method === "GET"
            ? "st"
            : url.pathname === "/history" && request.method === "GET"
              ? "hi"
              : url.pathname === "/where" && request.method === "GET"
                ? "wh"
                : owner;
      if (!route) return text(404, "not found");
      // Per caller IP first, before any secret is compared or KV is touched. The IP is only a counter key here,
      // never stored. /status, /history and the five owner buttons all check the status password, so they share ONE
      // counter ("login:"): 10 password tries a minute per IP in all, not 10 per route. /hb and /where keep their own.
      const ip = request.headers.get("CF-Connecting-IP") || "unknown";
      const counter = route === "st" || route === "hi" || owner ? "login" : route;
      if (!(await allowed(env.IP_LIMIT, counter + ":" + ip))) return text(429, "slow down");
      if (route === "hb") return await heartbeat(request, env);
      if (route === "wh") return await where(request, env);
      // Its own branch: without it /history would fall through to status() below
      if (route === "hi") return await history(request, env, url);
      if (owner) return await ownerPost(request, env, url, owner);
      return await status(request, env);
    } catch (err) {
      // Never echo details to the caller; the log keeps them
      console.error("request failed", url.pathname, err && err.stack ? err.stack : String(err));
      return text(500, "error");
    }
    return text(404, "not found");
  },

  // Cron Trigger (wrangler.toml [triggers], UTC, developers.cloudflare.com/workers/configuration/cron-triggers/).
  // runAlerts() catches per board; this outer catch only meets a failed list() or a bug, logged by type only.
  async scheduled(controller, env, ctx) {
    try {
      await runAlerts(env, Date.now());
    } catch (err) {
      console.error("alerts failed", errName(err));
    }
  },
};

// A missing binding throws (500): failing closed beats running without limits.
async function allowed(limiter, key) {
  if (!limiter || typeof limiter.limit !== "function") throw new Error("rate limit binding missing");
  const { success } = await limiter.limit({ key });
  return success;
}

// Constant-time string compare. Both sides are hashed first, so the compare also takes the same time whatever
// the lengths (timingSafeEqual needs equal lengths and is not constant time across lengths:
// developers.cloudflare.com/workers/examples/protect-against-timing-attacks/).
async function sameSecret(given, secret) {
  if (typeof secret !== "string" || secret.length === 0) return false; // secret not set: nobody gets in
  const enc = new TextEncoder();
  const [a, b] = await Promise.all([
    crypto.subtle.digest("SHA-256", enc.encode(String(given))),
    crypto.subtle.digest("SHA-256", enc.encode(secret)),
  ]);
  return crypto.subtle.timingSafeEqual(a, b);
}

async function heartbeat(request, env) {
  if (!(await sameSecret(request.headers.get("X-Board-Key") || "", env.BOARD_KEY))) return text(401, "unauthorized");

  const declared = Number(request.headers.get("Content-Length") || "0");
  if (!Number.isFinite(declared) || declared > MAX_BODY) return text(400, "bad request");
  const raw = await readCapped(request, MAX_BODY);
  if (raw === null) return text(400, "bad request");

  let body;
  try {
    body = JSON.parse(raw);
  } catch {
    return text(400, "bad request");
  }
  const hb = validate(body);
  if (!hb) return text(400, "bad request");

  // Bursts from one board (limiter, 60 s) and the 5 min floor (KV, may be up to 60 s stale): extra reports are
  // accepted but not stored
  if (!(await allowed(env.BOARD_LIMIT, hb.id))) return text(202, "ignored");
  const key = "hb:" + hb.id;
  const now = Date.now();
  const last = await env.HB.get(key, "json");
  // Enrol lock: the board key is in the public firmware, so anyone can send reports. An id with no stored report is
  // only let in when the owner typed exactly that id on /status in the last hour (the "enrol" waiting list). Checked
  // before WRITE_LIMIT and before any write, so made-up ids cannot use up the write budget the real boards need or
  // take free places. Boards already stored are not affected.
  if (!last && !(await enrolList(env, now)).some((e) => e.id === hb.id)) return text(403, "not enrolled");
  // A sleep report (sleep_s > 0, sent right before a board deep sleeps) may pass the 5 min floor, so the status page
  // learns of the sleep even when a normal report went out minutes before. At most one pass per board an hour
  // (sleep_at, carried in the stored record). BOARD_LIMIT above and WRITE_LIMIT below still run before any write, so
  // the all-boards write cap is unchanged. The pass is only as strict as the KV read: KV may be up to 60 s stale and
  // BOARD_LIMIT counts per Cloudflare location, so reports sent through several locations within that minute could
  // each pass once. A real board sends one sleep report per sleep, so this only matters for a leaked key, which
  // gains a few extra writes per board id, still under WRITE_LIMIT.
  const lastSleepAt = last && typeof last.sleep_at === "number" ? last.sleep_at : 0;
  const sleepPass = hb.sleep_s > 0 && now - lastSleepAt >= SLEEP_PASS_MS;
  if (last && typeof last.received_at === "number" && now - last.received_at < MIN_GAP_MS && !sleepPass) return text(202, "ignored");
  // All writes together, so many fake ids cannot burn the daily KV writes in one go
  if (!(await allowed(env.WRITE_LIMIT, "writes"))) return text(429, "slow down");
  if (!last) {
    // A new board: at most MAX_IDS boards, counted from the stored reports themselves
    const listed = await env.HB.list({ prefix: "hb:", limit: MAX_IDS + 1 });
    if (listed.keys.length >= MAX_IDS && !listed.keys.some((k) => k.name === key)) return text(403, "too many boards");
  }
  // Country only from the request (the caller's public IP address is not stored): enough to notice a board that
  // moved or a key used from elsewhere. The only address kept is the private one from the body (validate()).
  const country = String(request.headers.get("CF-IPCountry") || "").replace(/[^A-Z0-9]/g, "").slice(0, 2);
  // sleep_until: when the board said it wakes (0 = awake). A normal report clears it.
  const sleep_until = hb.sleep_s > 0 ? now + hb.sleep_s * 1000 : 0;
  const sleep_at = hb.sleep_s > 0 ? now : lastSleepAt;
  // History: the cleaned old entries plus this report, cut to the newest HIST_MAX. Only this stored path adds an
  // entry (never the 202, 403 or 429 answers above). "h" comes after the spread, so it is always the server's.
  const entry = [Math.floor(now / 1000), hb.batt, hb.up_s, hb.reset, hb.wx_fail, hb.pl_fail, hb.rssi, Math.round(hb.heap / 1024), hb.sleep_s, hb.fw];
  const h = [...cleanHist(last && last.h), entry].slice(-HIST_MAX);
  await env.HB.put(key, JSON.stringify({ ...hb, received_at: now, country, sleep_until, sleep_at, h }));
  // Owner orders ("Update now", "Install", "Updates: by itself / only when I press Install" on the status page): the
  // board is told once, at its next stored report (never on the 202 paths above). All pending orders of this board
  // sit in one record "upd:<id>", so they go out merged in one reply, for example {"check":1,"auto":0}, at most
  // 32 bytes, keys check/install/auto only, values 0 or 1. A live record (the board still runs the firmware it had
  // when the owner pressed the last button, pressed less than 6 hours ago) is answered and deleted in the same
  // request. A stale one (another firmware, so it updated, or older than 6 hours) is deleted and the answer is 204.
  // A delete is a write: when the write limit refuses it, the record stays, so a refused delete can at worst cause
  // one more delivery (or one more try at a stale one). Older firmware ignores the body. A leaked board key can only
  // clear orders (by faking a different fw or by reporting), never set one: setting needs the status password and a
  // same-origin form post (ownerPost). Orders are per board id; there is no broadcast.
  const flag = await env.HB.get("upd:" + hb.id, "json");
  if (flag) {
    const live = isLive(flag, hb.fw, now);
    if (await allowed(env.WRITE_LIMIT, "writes")) await env.HB.delete("upd:" + hb.id);
    if (live) {
      return new Response(JSON.stringify(orders(flag)), {
        status: 200,
        headers: { ...SAFE_HEADERS, "Content-Type": "application/json" },
      });
    }
  }
  return text(204, "");
}

// Same live rule everywhere (heartbeat delivery, status page, merging a new button press)
function isLive(flag, fw, now) {
  return !!flag && typeof flag === "object" && flag.fw === fw && typeof flag.at === "number" && now - flag.at < UPD_MAX_MS;
}

// The reply object of one order record: only the three known keys, only 0 or 1. A record without any of them is
// one written before /install and /auto existed, which always meant "check".
function orders(flag) {
  const out = {};
  for (const k of ORDER_KEYS) if (flag[k] === 0 || flag[k] === 1) out[k] = flag[k];
  if (Object.keys(out).length === 0) out.check = 1;
  return out;
}

// The board ids the owner let in that are still within their hour, as [{id, until}]. A record of the older Worker
// ({until} only, any id) counts as an empty list, so after this change no unknown id gets in without being typed.
async function enrolList(env, now) {
  const e = await env.HB.get("enrol", "json");
  if (!e || typeof e !== "object" || !Array.isArray(e.list)) return [];
  return e.list
    .filter((x) => x && typeof x.id === "string" && ID_RE.test(x.id) && typeof x.until === "number" && x.until > now)
    .slice(0, ENROL_MAX);
}

// The owner buttons of /status (OWNER_ROUTES). Same login as /status. Because a browser sends a saved Basic login
// along by itself, any web page could otherwise post these forms in the owner's name (cross-site request forgery):
// so the Origin header must be this Worker's own origin, and a missing or other Origin is refused. Browsers send
// Origin on every POST; /status uses the referrer policy "same-origin" so that its own forms get the real origin,
// not "null" (fetch.spec.whatwg.org, "append a request Origin header"). The Origin is tested before the login: a
// cross-site post from a browser gets 403 without a login prompt. The Origin check stops browsers only: a script
// can send any Origin it likes, so against password guessing it is the per-IP rate limit (fetch) that counts, one
// shared "login:" counter for /status and all owner routes.
async function ownerPost(request, env, url, route) {
  if (request.headers.get("Origin") !== url.origin) return text(403, "forbidden");
  if (!(await statusLogin(request, env))) return loginNeeded();
  const raw = await readCapped(request, UPD_BODY);
  if (raw === null) return text(400, "bad request");
  const form = new URLSearchParams(raw);
  // The query string is still read for "id", as /update always allowed it
  const field = (name) => (form.has(name) ? form.get(name) : url.searchParams.get(name));
  const back = () => new Response(null, { status: 303, headers: { ...SAFE_HEADERS, Location: url.origin + "/status" } });
  const now = Date.now();

  // The id as typed by the owner: spaces around it and capitals do not matter (board ids are lower case)
  const typed = field("id");
  const id = typeof typed === "string" ? typed.trim().toLowerCase() : "";
  if (!ID_RE.test(id)) return text(400, "bad request");

  if (route === "en") {
    // Waiting list of new board ids, each for 1 hour. Ids already expired or already reporting are dropped from it
    // (at most ENROL_MAX reads). The same id again restarts its hour. One write.
    let list = (await enrolList(env, now)).filter((e) => e.id !== id);
    const stored = await Promise.all(list.map((e) => env.HB.get("hb:" + e.id)));
    list = list.filter((e, i) => stored[i] === null);
    if (field("cancel") !== "1") {
      if (list.length >= ENROL_MAX) return text(409, "too many waiting boards, cancel one first");
      list.push({ id, until: now + ENROL_MS });
    }
    if (!(await allowed(env.WRITE_LIMIT, "writes"))) return text(429, "slow down");
    if (list.length) await env.HB.put("enrol", JSON.stringify({ list }));
    else await env.HB.delete("enrol");
    return back();
  }

  if (route === "fg") {
    // Two steps, decided on the server (the page runs no script): a post without confirm=1 only answers a page that
    // asks again, and deletes nothing. A forgotten board that is still in use is refused until enrolment is opened,
    // so one stray click must not do it. The confirm post comes from that page, so it passes the same Origin, login
    // and per-IP checks above.
    if (field("confirm") !== "1") {
      const eid = esc(id);
      return new Response(
        `<!doctype html><html lang="en"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width">` +
          `<title>Forget board</title><style>body{font:14px system-ui,sans-serif;margin:1em}</style></head><body>` +
          `<p>Forget ${eid}? It will be refused until you allow a new board again.</p>` +
          `<form method="post" action="/forget"><input type="hidden" name="id" value="${eid}">` +
          `<input type="hidden" name="confirm" value="1"><button>Forget ${eid}</button></form>` +
          `<p><a href="/status">Cancel</a></p></body></html>`,
        { status: 200, headers: pageHeaders() },
      );
    }
    // One limiter token for the three deletes: an owner action, rare, behind the password. Deleting a key that is
    // not there is harmless, so a half-forgotten board can be forgotten again.
    if (!(await allowed(env.WRITE_LIMIT, "writes"))) return text(429, "slow down");
    // A forgotten id that is still on the enrol waiting list is taken off it too, else it could come back within
    // the hour without being typed again
    const list = await enrolList(env, now);
    const rest = list.filter((e) => e.id !== id);
    const enrolWrite =
      rest.length === list.length ? [] : [rest.length ? env.HB.put("enrol", JSON.stringify({ list: rest })) : env.HB.delete("enrol")];
    await Promise.all([env.HB.delete("hb:" + id), env.HB.delete("upd:" + id), env.HB.delete("al:" + id), ...enrolWrite]);
    return back();
  }

  let order;
  if (route === "up") order = { check: 1 };
  else if (route === "in") order = { install: 1 };
  else {
    const v = field("v");
    if (v !== "0" && v !== "1") return text(400, "bad request");
    order = { auto: Number(v) };
  }
  const last = await env.HB.get("hb:" + id, "json");
  if (!last) return text(404, "not found");
  if (!(await allowed(env.WRITE_LIMIT, "writes"))) return text(429, "slow down");
  const fw = typeof last.fw === "string" ? last.fw : "";
  // Merge with the orders still waiting for this board (a stale record is dropped, as the board would never get it).
  // The new press restarts the 6 hour window for the whole record. A later auto press replaces an earlier one.
  const prev = await env.HB.get("upd:" + id, "json");
  const merged = isLive(prev, fw, now) ? orders(prev) : {};
  await env.HB.put("upd:" + id, JSON.stringify({ ...merged, ...order, fw, at: now }));
  return back();
}

// HTTP Basic login of /status and /update: any user name, the password STATUS_PASSWORD (constant-time compare)
async function statusLogin(request, env) {
  const auth = request.headers.get("Authorization") || "";
  let pass = "";
  if (auth.startsWith("Basic ")) {
    try {
      const plain = atob(auth.slice(6).trim());
      pass = plain.slice(plain.indexOf(":") + 1);
    } catch {
      pass = "";
    }
  }
  return await sameSecret(pass, env.STATUS_PASSWORD);
}

function loginNeeded() {
  return new Response("login needed", {
    status: 401,
    headers: { ...SAFE_HEADERS, "Content-Type": "text/plain; charset=utf-8", "WWW-Authenticate": 'Basic realm="boards", charset="UTF-8"' },
  });
}

// Rough place of the caller, from what Cloudflare puts in request.cf (city, latitude, longitude, country, each
// "string | null" per developers.cloudflare.com/workers/runtime-apis/request/). request.cf can be missing (for
// example in local tests), so every field is read defensively. Nothing here is stored or logged: the answer goes
// back to the caller only.
async function where(request, env) {
  if (!(await sameSecret(request.headers.get("X-Board-Key") || "", env.BOARD_KEY))) return text(401, "unauthorized");

  const cf = request.cf && typeof request.cf === "object" ? request.cf : {};
  // Control characters out (the board draws the text), accents kept (the board folds them itself). Cut by code
  // point, not UTF-16 unit, so a cut never leaves half a character.
  const cleaned = typeof cf.city === "string" ? cf.city.replace(/\p{Cc}/gu, "").trim() : "";
  const city = Array.from(cleaned).slice(0, 40).join("").trim();
  const lat = coord(cf.latitude, 90);
  const lon = coord(cf.longitude, 180);
  // No usable guess: 204, and the board stays on its fallback place and asks again on a later Wi-Fi join
  if (!city || lat === null || lon === null) return text(204, "");
  // Same cleaning as the country in heartbeat(), then only a full two-character code is kept
  let cc = String(cf.country || "").replace(/[^A-Z0-9]/g, "").slice(0, 2);
  if (cc.length !== 2) cc = "";
  return new Response(JSON.stringify({ city, lat, lon, cc }), {
    status: 200,
    headers: { ...SAFE_HEADERS, "Content-Type": "application/json; charset=utf-8" },
  });
}

// A latitude or longitude as a number inside -max..max, rounded to 2 decimals (about 1 km: IP location is not
// more exact than that, so more digits would only suggest false precision). null = missing or not a plain number.
function coord(v, max) {
  let n;
  if (typeof v === "number") n = v;
  else if (typeof v === "string" && /^-?\d{1,3}(\.\d+)?$/.test(v.trim())) n = Number(v.trim());
  else return null;
  if (!Number.isFinite(n) || n < -max || n > max) return null;
  return Math.round(n * 100) / 100;
}

// Reads the body but stops at max bytes, so a chunked body without Content-Length cannot be large. null = too big.
async function readCapped(request, max) {
  if (!request.body) return "";
  const reader = request.body.getReader();
  const parts = [];
  let size = 0;
  for (;;) {
    const { done, value } = await reader.read();
    if (done) break;
    size += value.byteLength;
    if (size > max) {
      await reader.cancel();
      return null;
    }
    parts.push(value);
  }
  const all = new Uint8Array(size);
  let at = 0;
  for (const p of parts) {
    all.set(p, at);
    at += p.byteLength;
  }
  return new TextDecoder().decode(all);
}

// Returns a clean copy of a valid report, or null. Unknown fields, missing fields and wrong types are rejected.
function validate(b) {
  if (b === null || typeof b !== "object" || Array.isArray(b)) return null;
  for (const k of Object.keys(b)) if (!FIELDS.has(k)) return null;
  if (typeof b.id !== "string" || !ID_RE.test(b.id)) return null;
  if (typeof b.fw !== "string" || !FW_RE.test(b.fw)) return null;
  if (typeof b.reset !== "string" || !RESET_RE.test(b.reset)) return null;
  const out = { id: b.id, fw: b.fw, reset: b.reset };
  for (const [k, [lo, hi]] of Object.entries(NUMS)) {
    const v = b[k];
    if (typeof v !== "number" || !Number.isFinite(v)) return null;
    out[k] = Math.round(Math.min(hi, Math.max(lo, v)));
  }
  // Optional (older firmware does not send it). A malformed value is a 400; a well-formed public address is
  // dropped, so only an inside address can ever be stored.
  out.ip = "";
  if (b.ip !== undefined) {
    if (typeof b.ip !== "string" || b.ip.length > 15) return null;
    const m = IPV4_RE.exec(b.ip);
    if (!m) return null;
    if (isPrivateV4(Number(m[1]), Number(m[2]))) out.ip = b.ip;
  }
  // Optional (firmware before night sleep does not send it): seconds the board is about to deep sleep. A whole
  // number 0 to 86400, anything else is a 400 like a bad ip. 0 or missing = a normal report.
  out.sleep_s = 0;
  if (b.sleep_s !== undefined) {
    if (typeof b.sleep_s !== "number" || !Number.isInteger(b.sleep_s) || b.sleep_s < 0 || b.sleep_s > MAX_SLEEP_S) return null;
    out.sleep_s = b.sleep_s;
  }
  // Optional update state (firmware before the per-board update control does not send them): "auto" its own auto
  // update switch, "rb" 1 when its last update was rolled back, "bad" the version it rolled back from. auto and rb
  // must be the number 0 or 1, bad digits and dots, at most 16. auto -1 = not reported (older firmware).
  out.auto = -1;
  if (b.auto !== undefined) {
    if (b.auto !== 0 && b.auto !== 1) return null;
    out.auto = b.auto;
  }
  out.rb = 0;
  if (b.rb !== undefined) {
    if (b.rb !== 0 && b.rb !== 1) return null;
    out.rb = b.rb;
  }
  out.bad = "";
  if (b.bad !== undefined) {
    if (typeof b.bad !== "string" || !BAD_RE.test(b.bad)) return null;
    out.bad = b.bad;
  }
  return out;
}

// Quiet and asleep, one rule for the status page and the alert mails. Asleep: the board said it deep sleeps until
// sleep_until; it is not "quiet" until 2 h after that time.
function boardState(hb, now) {
  const age = now - hb.received_at;
  const asleep = typeof hb.sleep_until === "number" && hb.sleep_until > 0 && now < hb.sleep_until + QUIET_MS;
  return { age, asleep, quiet: !asleep && age > QUIET_MS };
}

// Mail settings, or null when alerts are off. ALERT_TO and ALERT_FROM are Worker secrets (never in this public
// repo), EMAIL the send_email binding. ALERT_TO must be a verified destination address of the account and
// ALERT_FROM an address on a sending domain onboarded to Cloudflare Email Service (README, "Alert mails").
// Never throws: mail is optional, so nothing about it may break /status or the cron. Any surprise in the binding
// or the settings counts as "alerts off".
function alertConfig(env) {
  try {
    const to = typeof env.ALERT_TO === "string" ? env.ALERT_TO.trim() : "";
    const from = typeof env.ALERT_FROM === "string" ? env.ALERT_FROM.trim() : "";
    const mail = env.EMAIL;
    if (!mail || typeof mail.send !== "function" || !MAIL_RE.test(to) || !MAIL_RE.test(from)) return null;
    // The Worker address is public anyway (it is in the firmware); only a plain https address is put into a mail
    const url = typeof env.STATUS_URL === "string" && /^https:\/\/[A-Za-z0-9.-]+\/status$/.test(env.STATUS_URL) ? env.STATUS_URL : "";
    return { to, from, url, mail };
  } catch {
    return null;
  }
}

// The cron job. Per board: work out its state, compare it with the state last mailed about ("al:<id>"), and only
// when it changed store the new state and then send one mail. On a day without changes it does one list and two
// reads per board per run and no write at all (free plan: 1,000 writes and 1,000 lists a day, 100,000 reads; 48 runs
// a day). Order per board: state first, mail after. A state that cannot be saved (WRITE_LIMIT refuses, or KV refuses
// the write, for example after the 1,000 writes of the day) means no mail in that run, so a full KV can never make
// the same mail go out every 30 minutes. A mail that fails after the state was saved is logged (error code only) and
// not sent again for that state. Each board runs in its own try: one board's failure never stops the others.
// Mail cap: at most one mail per board and kind (q quiet, b back again, c crash restart, r rolled back) in
// ALERT_GAP_MS (6 h), kept in the record as m = {kind: time of the last mail}. A change of a capped kind is not
// stored and not mailed; it is looked at again at each run and mailed once the 6 hours are over, if it still holds.
// So changing forged reports (crash resets, rollback versions) cannot flood the owner. Mails never hold coordinates
// or addresses: board id, what happened, when, and the status page link.
// State: q 1 = quiet; c = boot time (ms) of the last crash restart mailed about; r = version of the last rollback
// mailed about ("?" when the board did not say), "" = none. A missing record means all clear and no recent mail.
async function runAlerts(env, now) {
  const cfg = alertConfig(env);
  if (!cfg) return { sent: 0, writes: 0, failed: 0 };
  let sent = 0;
  let writes = 0;
  let failed = 0;
  const listed = await env.HB.list({ prefix: "hb:", limit: LIST_MAX });
  for (const { name } of listed.keys) {
    const id = name.slice(3);
    try {
      const hb = await env.HB.get(name, "json");
      if (!hb || typeof hb.received_at !== "number") continue;
      const stored = await env.HB.get("al:" + id, "json");
      const prev = {
        q: stored && stored.q === 1 ? 1 : 0,
        c: stored && typeof stored.c === "number" ? stored.c : 0,
        r: stored && typeof stored.r === "string" ? stored.r : "",
      };
      // Mail times still inside the cap (older ones are dropped at the next write)
      const m = {};
      const sm = stored && stored.m && typeof stored.m === "object" ? stored.m : {};
      for (const k of ["q", "b", "c", "r"]) if (typeof sm[k] === "number" && now - sm[k] < ALERT_GAP_MS) m[k] = sm[k];
      const free = (k) => !(k in m);
      const { quiet } = boardState(hb, now);
      const next = { ...prev };
      const lines = [];
      const what = [];
      const kinds = [];
      if (quiet && !prev.q) {
        if (free("q")) {
          next.q = 1;
          lines.push(`Quiet: no report since ${when(hb.received_at)}.`);
          what.push("quiet");
          kinds.push("q");
        }
      } else if (!quiet && prev.q) {
        if (free("b")) {
          next.q = 0;
          lines.push(`Back again: it reported at ${when(hb.received_at)}.`);
          what.push("back again");
          kinds.push("b");
        }
      }
      if (CRASH_RESETS.has(hb.reset) && typeof hb.up_s === "number") {
        const boot = hb.received_at - hb.up_s * 1000;
        if (Math.abs(boot - prev.c) > BOOT_SLACK_MS && free("c")) {
          next.c = boot;
          lines.push(`Restarted after a crash (${hb.reset}) at about ${when(boot)}.`);
          what.push("crash restart");
          kinds.push("c");
        }
      }
      const r = hb.rb === 1 ? hb.bad || "?" : "";
      if (r && r !== prev.r) {
        if (free("r")) {
          next.r = r;
          lines.push(`Update rolled back from version ${r}, reported at ${when(hb.received_at)}.`);
          what.push("rolled back");
          kinds.push("r");
        }
      } else if (!r && prev.r) {
        // A rollback that cleared (rb back to 0) changes the state without a mail, so a later rollback mails again
        next.r = "";
      }
      if (next.q === prev.q && next.c === prev.c && next.r === prev.r) continue;
      for (const k of kinds) m[k] = now;
      // State first. Refused or failing write: no mail this run (a KV error throws into the catch below).
      if (!(await allowed(env.WRITE_LIMIT, "writes"))) continue;
      if (next.q === 0 && next.c === 0 && next.r === "" && Object.keys(m).length === 0) await env.HB.delete("al:" + id);
      else await env.HB.put("al:" + id, JSON.stringify({ ...next, m }));
      writes++;
      if (lines.length) {
        const body =
          `Board ${id}\n\n${lines.join("\n")}\n\n` + (cfg.url ? `Status page: ${cfg.url}\n` : "") + `\nSent by the board-heartbeat monitor.\n`;
        try {
          await cfg.mail.send({ from: cfg.from, to: cfg.to, subject: `Board ${id}: ${what.join(", ")}`, text: body });
          sent++;
        } catch (err) {
          // Only the error code or type, never the message (it could name an address). Not retried for this state.
          console.error("alert mail failed", id, errName(err));
        }
      }
    } catch (err) {
      failed++;
      console.error("alert check failed", id, errName(err));
    }
  }
  return { sent, writes, failed };
}

// What went wrong, without any message text: Cloudflare's error code (for example E_RECIPIENT_PLAN_RESTRICTED) or
// the error type
function errName(err) {
  if (err && typeof err.code === "string" && /^[A-Za-z0-9_.-]{1,64}$/.test(err.code)) return err.code;
  if (err && typeof err.name === "string" && /^[A-Za-z0-9_]{1,64}$/.test(err.name)) return err.name;
  return "error";
}

function when(ms) {
  return new Date(ms).toISOString().replace("T", " ").slice(0, 16) + " UTC";
}

// 10.0.0.0/8, 172.16.0.0/12, 192.168.0.0/16 and link-local 169.254.0.0/16 only
function isPrivateV4(a, b) {
  return a === 10 || (a === 172 && b >= 16 && b <= 31) || (a === 192 && b === 168) || (a === 169 && b === 254);
}

async function status(request, env) {
  if (!(await statusLogin(request, env))) return loginNeeded();

  // One list per view (free plan: 1,000 list requests a day), one read of the enrol window, then two reads per
  // board (its report and its pending orders)
  const listed = await env.HB.list({ prefix: "hb:", limit: LIST_MAX });
  const now = Date.now();
  const waiting = await enrolList(env, now);
  const alertsOn = !!alertConfig(env);
  const rows = [];
  for (const { name } of listed.keys) {
    const id = name.slice(3);
    const hb = await env.HB.get(name, "json");
    if (!hb) continue;
    const { age, asleep, quiet } = boardState(hb, now);
    const until = asleep ? new Date(hb.sleep_until).toISOString().slice(11, 16) : "";
    const cls = quiet ? ' class="quiet"' : asleep ? ' class="asleep"' : "";
    const tag = quiet ? " <b>quiet</b>" : asleep ? ` <i>asleep until ${esc(until)} UTC</i>` : "";
    // Pending orders (same live rule as in heartbeat(), which deletes them on delivery). Each button turns into
    // the time it was asked while its order waits for the board's next stored report.
    const flag = await env.HB.get("upd:" + id, "json");
    const live = isLive(flag, hb.fw, now) ? orders(flag) : {};
    const asked = live && flag ? esc(new Date(flag.at).toISOString().slice(11, 16)) + " UTC" : "";
    const idField = `<input type="hidden" name="id" value="${esc(id)}">`;
    const upd =
      live.check === 1
        ? ` <i>update requested ${asked}</i>`
        : ` <form method="post" action="/update">${idField}<button>Update now</button></form>`;
    const rolled = hb.rb === 1 ? ` <b class="rb">rolled back from ${esc(hb.bad || "?")}</b>` : "";
    // Updates column. Install and the switch only for a board that reports "auto": firmware that does not send it
    // does not know these orders either.
    let updates = hb.auto === 1 ? "by itself" : hb.auto === 0 ? "on Install" : "-";
    if (hb.auto === 0 || hb.auto === 1) {
      updates +=
        live.auto === 0 || live.auto === 1
          ? ` <i>switching to ${live.auto === 1 ? "by itself" : "on Install"} (asked ${asked})</i>`
          : ` <form method="post" action="/auto">${idField}<input type="hidden" name="v" value="${hb.auto === 1 ? 0 : 1}">` +
            `<button>${hb.auto === 1 ? "Only when I press Install" : "By itself"}</button></form>`;
      updates +=
        live.install === 1
          ? ` <i>install requested ${asked}</i>`
          : ` <form method="post" action="/install">${idField}<button>Install</button></form>`;
    }
    const forget = `<form method="post" action="/forget">${idField}<button>Forget this board</button></form>`;
    rows.push(
      `<tr${cls}><td>${esc(id)} <a href="/history?id=${esc(encodeURIComponent(id))}">History</a>${tag}</td><td>${hb.ip ? esc(hb.ip) : "-"}</td>` +
        `<td>${esc(new Date(hb.received_at).toISOString().replace("T", " ").slice(0, 16))} UTC</td><td>${esc(ago(age))}</td>` +
        `<td>${esc(hb.fw)}${rolled}${upd}</td><td>${updates}</td><td>${esc(ago(hb.up_s * 1000))}</td><td>${esc(hb.reset)}</td>` +
        `<td>${hb.wx_fail}</td><td>${hb.pl_fail}</td><td>${hb.batt < 0 ? "-" : hb.batt + " %"}</td>` +
        `<td>${hb.rssi} dBm</td><td>${Math.round(hb.heap / 1024)} KB</td><td>${esc(hb.country)}</td><td>${forget}</td></tr>`,
    );
  }
  // Ids on the waiting list whose board has not reported yet (one that reported is in the table now)
  const known = new Set(listed.keys.map((k) => k.name.slice(3)));
  const pending = waiting.filter((e) => !known.has(e.id));
  const waitingHtml = pending
    .map(
      (e) =>
        `<br>Waiting for <b>${esc(e.id)}</b> until ${esc(new Date(e.until).toISOString().slice(11, 16))} UTC ` +
        `<form method="post" action="/enrol"><input type="hidden" name="id" value="${esc(e.id)}">` +
        `<input type="hidden" name="cancel" value="1"><button>Cancel</button></form>`,
    )
    .join("");
  const addForm =
    pending.length < ENROL_MAX
      ? `<br><form method="post" action="/enrol"><label>Board id (hold the middle key 3 s on the board to see it) ` +
        `<input name="id" required maxlength="32" placeholder="plane-board-xxxxxx" autocomplete="off"></label> ` +
        `<button>Allow this board for 1 hour</button></form>`
      : `<br>${ENROL_MAX} boards are waiting; cancel one to add another.`;
  const enrol = (pending.length ? "New boards:" : "New boards: refused unless allowed below.") + waitingHtml + addForm;
  const alerts = alertsOn ? "Alert mails: on." : "Alert mails: <b>alerts off</b> (ALERT_TO, ALERT_FROM or the EMAIL binding not set).";
  const html =
    `<!doctype html><html lang="en"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width">` +
    `<title>Boards</title><style>${PAGE_STYLE}</style>` +
    `</head><body><h1>Boards</h1><p>${enrol}</p><p>${alerts}</p>` +
    `<table><tr><th>Board</th><th>Address</th><th>Last seen</th><th>Age</th><th>Firmware</th><th>Updates</th><th>Up</th>` +
    `<th>Last reset</th><th>Weather misses</th><th>Plane misses</th><th>Battery</th><th>Wi-Fi</th><th>Free RAM</th>` +
    `<th>Country</th><th></th></tr>${rows.join("") || '<tr><td colspan="15">No board has reported yet</td></tr>'}</table>` +
    `<p>Quiet = no report for more than 2 hours. Asleep = the board said it sleeps until that time (UTC); it turns ` +
    `quiet if it has not reported 2 hours after that time. Boards report every 30 minutes while awake.</p>` +
    `<p>Update now, Install and the Updates switch are told to the board once, at its next stored report (within 30 minutes while awake, ` +
    `after its next wake when asleep). Update now = it checks for new firmware and installs it only with its auto ` +
    `update on. Install = it checks and installs the newest release even with its auto update off. Updates: by ` +
    `itself = it installs new releases on its own; on Install = only when Install is pressed. A board only ever ` +
    `installs a signed, newer release. "rolled back from" = its last update was rolled back, the board runs its earlier version again.</p>` +
    `<p>New boards: a board that has never reported is refused unless its id was typed above in the last hour. ` +
    `Forget this board deletes its row; it is then refused like a new board.</p>` +
    `<p>History shows the last ${HIST_MAX} stored reports of a board (battery, restarts, misses), about 10 days at one ` +
    `report every 30 minutes. Forget this board deletes its history too.</p></body></html>`;
  return new Response(html, { status: 200, headers: pageHeaders() });
}

// The style rules of /status, shared with /history so both pages look the same
const PAGE_STYLE =
  "body{font:14px system-ui,sans-serif;margin:1em}table{border-collapse:collapse}" +
  "td,th{border:1px solid #ccc;padding:4px 8px;text-align:left}tr.quiet td{background:#fdd}tr.quiet b{color:#b00}" +
  "tr.asleep td{background:#eef}b.rb{color:#b00}form{display:inline;margin-left:6px}";

// The history of a record, cleaned: anything that is not a list gives [], then the newest HIST_MAX entries, then
// only entries whose every value has the right type and range (the same rules validate() applies to a report).
// Used on write and on read, so a record from an older Worker (no "h") or a damaged one never breaks anything, and
// a value can only reach the page in a shape the Worker itself would have written.
function cleanHist(h) {
  if (!Array.isArray(h)) return [];
  return h.slice(-HIST_MAX).filter(histEntryOk);
}

function histEntryOk(e) {
  if (!Array.isArray(e) || e.length !== 10) return false;
  const [t, batt, up_s, reset, wx_fail, pl_fail, rssi, heap_kb, sleep_s, fw] = e;
  const num = (v, [lo, hi]) => Number.isInteger(v) && v >= lo && v <= hi;
  return (
    Number.isInteger(t) &&
    t > 0 &&
    num(batt, NUMS.batt) &&
    num(up_s, NUMS.up_s) &&
    num(wx_fail, NUMS.wx_fail) &&
    num(pl_fail, NUMS.pl_fail) &&
    num(rssi, NUMS.rssi) &&
    num(heap_kb, [0, 1e5]) &&
    num(sleep_s, [0, MAX_SLEEP_S]) &&
    typeof reset === "string" &&
    RESET_RE.test(reset) &&
    typeof fw === "string" &&
    FW_RE.test(fw)
  );
}

// GET /history?id=<id>: the kept reports of one board. Read-only: one KV read, no write. Same login and per-IP
// counter as /status. The id and the record are checked before any HTML is built. The entries are cleaned again on
// read (cleanHist()) and every value on the page is escaped anyway, even those checked when they were written.
async function history(request, env, url) {
  if (!(await statusLogin(request, env))) return loginNeeded();
  const id = url.searchParams.get("id");
  if (typeof id !== "string" || !ID_RE.test(id)) return text(404, "not found");
  const rec = await env.HB.get("hb:" + id, "json");
  if (!rec || typeof rec !== "object") return text(404, "not found");
  const h = cleanHist(rec.h);
  const fw = typeof rec.fw === "string" ? rec.fw : "";
  const country = typeof rec.country === "string" && rec.country ? rec.country : "-";
  const T = 0, BATT = 1, UP = 2, RESET = 3, WX = 4, PL = 5, RSSI = 6, HEAP = 7, SLEEP = 8, FW = 9;
  const GAP_S = 2 * 60 * 60;

  // One rule for the notes and the summary count. A new boot is told apart by the boot time (time minus uptime),
  // as the cron does: comparing uptimes alone misses a restart when the next report comes after a longer uptime
  // than the last one had. A wake from the night deep sleep (reset "DEEPSLEEP") is a new boot but not a restart.
  // "" = same boot (or the oldest entry), else "wake", "crash" or "restart".
  const bootKind = (i) => {
    if (i === 0) return "";
    const e = h[i];
    const prev = h[i - 1];
    if (e[T] - e[UP] - (prev[T] - prev[UP]) <= BOOT_SLACK_MS / 1000) return "";
    if (e[RESET] === "DEEPSLEEP") return "wake";
    return CRASH_RESETS.has(e[RESET]) ? "crash" : "restart";
  };

  // Notes per entry, each compared with the entry before it in time (the oldest has none, so only its sleep note
  // can apply). A wake inside its announced sleep plus 2 hours is not a gap: the board said it would be away.
  const notes = h.map((e, i) => {
    const out = [];
    const prev = i > 0 ? h[i - 1] : null;
    const kind = bootKind(i);
    if (kind === "wake") out.push("woke from sleep");
    else if (kind === "crash") out.push(`<b class="rb">restarted (${esc(e[RESET])})</b>`);
    else if (kind === "restart") out.push("restarted");
    if (e[SLEEP] > 0) out.push(esc(`going to sleep for ${Math.floor(e[SLEEP] / 3600)} h ${Math.floor((e[SLEEP] % 3600) / 60)} min`));
    if (prev && e[T] - prev[T] > GAP_S && !(prev[SLEEP] > 0 && e[T] <= prev[T] + prev[SLEEP] + GAP_S)) {
      out.push(esc("gap of " + ago((e[T] - prev[T]) * 1000)));
    }
    return out.join(", ");
  });

  // Summary (wakes from sleep are not counted as restarts)
  let restarts = 0;
  let crashes = 0;
  for (let i = 1; i < h.length; i++) {
    const kind = bootKind(i);
    if (kind === "crash" || kind === "restart") restarts++;
    if (kind === "crash") crashes++;
  }
  const withBatt = h.filter((e) => e[BATT] >= 0);
  const battText = withBatt.length
    ? `${withBatt[0][BATT]} % at the oldest reading, ${withBatt[withBatt.length - 1][BATT]} % at the newest`
    : "no reading";
  const summary = h.length
    ? `Reports kept: ${h.length}, since ${when(h[0][T] * 1000)}. Restarts: ${restarts} (after a crash: ${crashes}), not counting wakes from sleep. Battery: ${battText}.`
    : "No reports kept yet.";

  // Battery chart: x by time from the oldest to the newest entry, y 0 to 100 %. Only finite numbers are written.
  const X0 = 40, X1 = 590, Y0 = 10, Y1 = 130;
  const span = h.length > 1 ? Math.max(1, h[h.length - 1][T] - h[0][T]) : 1;
  const pts = [];
  for (const e of withBatt) {
    const x = X0 + ((e[T] - h[0][T]) / span) * (X1 - X0);
    const y = Y1 - (e[BATT] / 100) * (Y1 - Y0);
    if (Number.isFinite(x) && Number.isFinite(y)) pts.push(x.toFixed(1) + "," + y.toFixed(1));
  }
  let chart;
  if (pts.length < 2) chart = "<p>Not enough readings yet</p>";
  else {
    const grid = [0, 50, 100]
      .map((p) => {
        const y = (Y1 - (p / 100) * (Y1 - Y0)).toFixed(1);
        return (
          `<line x1="${X0}" y1="${y}" x2="${X1}" y2="${y}" stroke="#ddd" stroke-width="1"/>` +
          `<text x="${X0 - 4}" y="${y}" font-size="10" fill="#666" text-anchor="end" dominant-baseline="middle">${p} %</text>`
        );
      })
      .join("");
    chart =
      `<svg viewBox="0 0 600 140" width="100%" role="img" aria-label="Battery percent over time">${grid}` +
      `<polyline points="${pts.join(" ")}" fill="none" stroke="#2a6" stroke-width="1.5"/></svg>`;
  }

  // Table, newest first
  const rows = [];
  for (let i = h.length - 1; i >= 0; i--) {
    const e = h[i];
    const fwCell = esc(e[FW]) + (e[FW] !== fw ? esc(" (differs from latest)") : "");
    rows.push(
      `<tr><td>${esc(when(e[T] * 1000).slice(0, 16))}</td><td>${e[BATT] < 0 ? "-" : esc(e[BATT] + " %")}</td>` +
        `<td>${esc(ago(e[UP] * 1000))}</td><td>${esc(e[RESET])}</td><td>${fwCell}</td><td>${esc(e[WX])}</td>` +
        `<td>${esc(e[PL])}</td><td>${esc(e[RSSI] + " dBm")}</td><td>${esc(e[HEAP] + " KB")}</td><td>${notes[i]}</td></tr>`,
    );
  }

  const html =
    `<!doctype html><html lang="en"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width">` +
    `<title>History ${esc(id)}</title><style>${PAGE_STYLE}svg{max-width:600px;display:block}</style></head><body>` +
    `<h1>${esc(id)}</h1><p><a href="/status">Boards</a></p>` +
    `<p>Latest firmware ${esc(fw || "-")}, country ${esc(country)}.</p>` +
    `<p>${esc(summary)}</p>${chart}` +
    `<table><tr><th>Time (UTC)</th><th>Battery</th><th>Up</th><th>Last reset</th><th>Firmware</th>` +
    `<th>Weather misses</th><th>Plane misses</th><th>Wi-Fi</th><th>Free RAM</th><th>Note</th></tr>` +
    `${rows.join("") || '<tr><td colspan="10">No reports kept yet</td></tr>'}</table>` +
    `<p>One entry per stored report. The newest ${HIST_MAX} are kept (about 10 days at one every 30 minutes). ` +
    `Forget this board on the Boards page deletes them. Times are UTC.</p></body></html>`;
  return new Response(html, { status: 200, headers: pageHeaders() });
}

// Headers of the HTML pages (/status, /history and the Forget confirm page)
function pageHeaders() {
  return {
    ...SAFE_HEADERS,
    // same-origin, not no-referrer: with no-referrer a browser sends "Origin: null" on the form post, which the owner
    // routes must refuse. same-origin still sends nothing to any other site (the pages have no outside links).
    "Referrer-Policy": "same-origin",
    "Content-Type": "text/html; charset=utf-8",
    // The only forms post to this Worker itself; nothing else may load or run
    "Content-Security-Policy": "default-src 'none'; style-src 'unsafe-inline'; form-action 'self'; frame-ancestors 'none'",
  };
}

// No caching anywhere (the page holds board data), no sniffing, no referrer, no framing
const SAFE_HEADERS = {
  "Cache-Control": "no-store",
  "X-Content-Type-Options": "nosniff",
  "Referrer-Policy": "no-referrer",
  "X-Frame-Options": "DENY",
};

function text(code, msg) {
  return new Response(code === 204 ? null : msg, { status: code, headers: { ...SAFE_HEADERS, "Content-Type": "text/plain; charset=utf-8" } });
}

function ago(ms) {
  const m = Math.max(0, Math.floor(ms / 60000));
  if (m < 60) return m + " min";
  const h = Math.floor(m / 60);
  if (h < 48) return h + " h " + (m % 60) + " min";
  return Math.floor(h / 24) + " d " + (h % 24) + " h";
}

function esc(s) {
  return String(s).replace(/[&<>"']/g, (c) => ({ "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;", "'": "&#39;" })[c]);
}
