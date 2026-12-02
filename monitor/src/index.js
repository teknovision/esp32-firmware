// Heartbeat monitor for the boards. Four routes, everything else is 404, no CORS headers at all.
//   POST /hb      a board reports how it is (header X-Board-Key, JSON body, at most 1 KB). Answers 200 {"check":1}
//                 once when the owner asked that board for a firmware check ("Update now"), else 204 (202 when not
//                 stored)
//   GET  /status  HTML table of the boards (HTTP Basic auth, any user name, password STATUS_PASSWORD)
//   POST /update  the "Update now" button of /status (same-origin only, then the same login): flags one board, whose
//                 next stored heartbeat then gets "check now" once. It only makes the board look for a signed newer
//                 release.
//   GET  /where   a board still on its fallback place asks roughly where it is (header X-Board-Key). Answers the
//                 town and the rough latitude and longitude Cloudflare derives from the caller IP (request.cf), so the board
//                 has a first guess for weather and planes. Stores nothing (no KV) and logs nothing about the
//                 caller or the place.
// Storage: Workers KV, binding HB. "hb:<id>" holds the latest report of one board; the board list is a KV list()
// of that prefix (no shared index key: KV is eventually consistent, developers.cloudflare.com/kv/concepts/how-kv-works/,
// so a read-modify-write index could lose a board).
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
const UPD_BODY = 256; // the /update form body is "id=<id>", far below this
const ID_RE = /^[a-z0-9-]{1,32}$/;
const FW_RE = /^[0-9A-Za-z.+_-]{1,32}$/;
const RESET_RE = /^[A-Za-z_]{1,24}$/;

// The fields a board may send, with the allowed range. A number outside it is clamped; anything else is a 400.
const NUMS = {
  up_s: [0, 1e9],
  wx_fail: [0, 1e6],
  pl_fail: [0, 1e6],
  batt: [-1, 100], // -1 = no reading
  rssi: [-127, 0],
  heap: [0, 1e8],
};
const FIELDS = new Set(["id", "fw", "reset", "ip", "sleep_s", ...Object.keys(NUMS)]);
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
      const route =
        url.pathname === "/hb" && request.method === "POST"
          ? "hb"
          : url.pathname === "/status" && request.method === "GET"
            ? "st"
            : url.pathname === "/where" && request.method === "GET"
              ? "wh"
              : url.pathname === "/update" && request.method === "POST"
                ? "up"
                : "";
      if (!route) return text(404, "not found");
      // Per caller IP first, before any secret is compared or KV is touched. The IP is only a counter key here,
      // never stored.
      const ip = request.headers.get("CF-Connecting-IP") || "unknown";
      if (!(await allowed(env.IP_LIMIT, route + ":" + ip))) return text(429, "slow down");
      if (route === "hb") return await heartbeat(request, env);
      if (route === "wh") return await where(request, env);
      if (route === "up") return await updateNow(request, env, url);
      return await status(request, env);
    } catch (err) {
      // Never echo details to the caller; the log keeps them
      console.error("request failed", url.pathname, err && err.stack ? err.stack : String(err));
      return text(500, "error");
    }
    return text(404, "not found");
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
  await env.HB.put(key, JSON.stringify({ ...hb, received_at: now, country, sleep_until, sleep_at }));
  // "Update now" (owner, status page): the board is told once, at its next stored report (never on the 202 paths
  // above). A live flag (the board still runs the firmware it had when the owner pressed the button, set less than
  // 6 hours ago) is answered with {"check":1} and deleted in the same request. A stale flag (another firmware, so it
  // updated, or older than 6 hours) is deleted and the answer is 204. A delete is a write: when the write limit
  // refuses it, the flag stays, so a refused delete can at worst cause one more delivery (or one more try at a stale
  // one). Older firmware ignores the body. A leaked board key can only clear a flag (by faking a different fw or by
  // reporting), never set one: setting needs the status password and a same-origin form post (updateNow).
  const flag = await env.HB.get("upd:" + hb.id, "json");
  if (flag) {
    const live = flag.fw === hb.fw && typeof flag.at === "number" && now - flag.at < UPD_MAX_MS;
    if (await allowed(env.WRITE_LIMIT, "writes")) await env.HB.delete("upd:" + hb.id);
    if (live) {
      return new Response(JSON.stringify({ check: 1 }), {
        status: 200,
        headers: { ...SAFE_HEADERS, "Content-Type": "application/json" },
      });
    }
  }
  return text(204, "");
}

// The "Update now" button of /status. Same login as /status. Because a browser sends a saved Basic login along by
// itself, any web page could otherwise post this form in the owner's name (cross-site request forgery): so the
// Origin header must be this Worker's own origin, and a missing or other Origin is refused. Browsers send Origin on
// every POST; /status uses the referrer policy "same-origin" so that its own form gets the real origin, not "null"
// (fetch.spec.whatwg.org, "append a request Origin header"). The Origin is tested before the login: a cross-site
// post gets 403 without a login prompt, and this route cannot be used to guess the status password from elsewhere.
async function updateNow(request, env, url) {
  if (request.headers.get("Origin") !== url.origin) return text(403, "forbidden");
  if (!(await statusLogin(request, env))) return loginNeeded();
  let id = url.searchParams.get("id");
  if (id === null) {
    const raw = await readCapped(request, UPD_BODY);
    if (raw === null) return text(400, "bad request");
    id = new URLSearchParams(raw).get("id");
  }
  if (typeof id !== "string" || !ID_RE.test(id)) return text(400, "bad request");
  const last = await env.HB.get("hb:" + id, "json");
  if (!last) return text(404, "not found");
  if (!(await allowed(env.WRITE_LIMIT, "writes"))) return text(429, "slow down");
  const fw = typeof last.fw === "string" ? last.fw : "";
  await env.HB.put("upd:" + id, JSON.stringify({ fw, at: Date.now() }));
  return new Response(null, { status: 303, headers: { ...SAFE_HEADERS, Location: url.origin + "/status" } });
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
  return out;
}

// 10.0.0.0/8, 172.16.0.0/12, 192.168.0.0/16 and link-local 169.254.0.0/16 only
function isPrivateV4(a, b) {
  return a === 10 || (a === 172 && b >= 16 && b <= 31) || (a === 192 && b === 168) || (a === 169 && b === 254);
}

async function status(request, env) {
  if (!(await statusLogin(request, env))) return loginNeeded();

  // One list per view (free plan: 1,000 list requests a day), then two reads per board (its report and its
  // "Update now" flag)
  const listed = await env.HB.list({ prefix: "hb:", limit: LIST_MAX });
  const now = Date.now();
  const rows = [];
  for (const { name } of listed.keys) {
    const id = name.slice(3);
    const hb = await env.HB.get(name, "json");
    if (!hb) continue;
    const age = now - hb.received_at;
    // Asleep: the board said it deep sleeps until sleep_until; it is not "quiet" until 2 h after that time
    const asleep = typeof hb.sleep_until === "number" && hb.sleep_until > 0 && now < hb.sleep_until + QUIET_MS;
    const quiet = !asleep && age > QUIET_MS;
    const until = asleep ? new Date(hb.sleep_until).toISOString().slice(11, 16) : "";
    const cls = quiet ? ' class="quiet"' : asleep ? ' class="asleep"' : "";
    const tag = quiet ? " <b>quiet</b>" : asleep ? ` <i>asleep until ${esc(until)} UTC</i>` : "";
    // "Update now": a button in the Firmware cell (no extra column), or the time it was asked while the flag waits
    // for the board's next stored report (same live rule as in heartbeat(), which deletes it on delivery)
    const flag = await env.HB.get("upd:" + id, "json");
    const live = flag && flag.fw === hb.fw && typeof flag.at === "number" && now - flag.at < UPD_MAX_MS;
    const upd = live
      ? ` <i>update requested ${esc(new Date(flag.at).toISOString().slice(11, 16))} UTC</i>`
      : ` <form method="post" action="/update"><input type="hidden" name="id" value="${esc(id)}"><button>Update now</button></form>`;
    rows.push(
      `<tr${cls}><td>${esc(id)}${tag}</td><td>${hb.ip ? esc(hb.ip) : "-"}</td>` +
        `<td>${esc(new Date(hb.received_at).toISOString().replace("T", " ").slice(0, 16))} UTC</td><td>${esc(ago(age))}</td>` +
        `<td>${esc(hb.fw)}${upd}</td><td>${esc(ago(hb.up_s * 1000))}</td><td>${esc(hb.reset)}</td>` +
        `<td>${hb.wx_fail}</td><td>${hb.pl_fail}</td><td>${hb.batt < 0 ? "-" : hb.batt + " %"}</td>` +
        `<td>${hb.rssi} dBm</td><td>${Math.round(hb.heap / 1024)} KB</td><td>${esc(hb.country)}</td></tr>`,
    );
  }
  const html =
    `<!doctype html><html lang="en"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width">` +
    `<title>Boards</title><style>body{font:14px system-ui,sans-serif;margin:1em}table{border-collapse:collapse}` +
    `td,th{border:1px solid #ccc;padding:4px 8px;text-align:left}tr.quiet td{background:#fdd}tr.quiet b{color:#b00}tr.asleep td{background:#eef}form{display:inline;margin-left:6px}</style>` +
    `</head><body><h1>Boards</h1><table><tr><th>Board</th><th>Address</th><th>Last seen</th><th>Age</th><th>Firmware</th><th>Up</th>` +
    `<th>Last reset</th><th>Weather misses</th><th>Plane misses</th><th>Battery</th><th>Wi-Fi</th><th>Free RAM</th>` +
    `<th>Country</th></tr>${rows.join("") || '<tr><td colspan="13">No board has reported yet</td></tr>'}</table>` +
    `<p>Quiet = no report for more than 2 hours. Asleep = the board said it sleeps until that time (UTC); it turns ` +
    `quiet if it has not reported 2 hours after that time. Boards report every 30 minutes while awake.</p>` +
    `<p>Update now = the board is told once, at its next stored report (within 30 minutes while awake, after its next ` +
    `wake when asleep), to check for new firmware. It installs only a signed, newer release, and only with "Auto update" ` +
    `on.</p></body></html>`;
  return new Response(html, {
    status: 200,
    headers: {
      ...SAFE_HEADERS,
      // same-origin, not no-referrer: with no-referrer a browser sends "Origin: null" on the form post, which
      // /update must refuse. same-origin still sends nothing to any other site (the page has no outside links).
      "Referrer-Policy": "same-origin",
      "Content-Type": "text/html; charset=utf-8",
      // The only form posts to this Worker itself; nothing else may load or run
      "Content-Security-Policy": "default-src 'none'; style-src 'unsafe-inline'; form-action 'self'; frame-ancestors 'none'",
    },
  });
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
