# ESP32 firmware (pull updates, signed)

This repo holds the ESPHome firmware for my ESP32 devices: Lighty, the room light controller (`devices/room-light.yaml`), and the plane board, an e-paper frame that shows the planes near the house and the weather (`devices/plane-board.yaml`).

No file in this repo holds a secret. There is no Wi-Fi password, no OTA password and no API key in any file. Two kinds of secret are used only at build time: the OTA signing keys (one per signing scheme) and the web page password (see "Signed updates" and "Accepted risks"). Each device gets its settings at runtime:

- Wi-Fi is entered once through a setup hotspot. The device keeps it across firmware updates.
- Device settings (for Lighty: the Hue bridge, bridge id, key and ids) are typed on the device web page. They are kept in flash.

Updates are pulled, not pushed. A GitHub release builds the firmware and puts it on GitHub Pages. Each device checks its manifest every 6 hours and installs a new build on its own.

ESPHome version: 2026.9.1, framework esp-idf.

## Layout

- `packages/pull-update.yaml`: shared. Project name and version, the "Firmware" update entity, the "Auto update" switch, the "Check for update" button, http_request and OTA by http_request only.
- `packages/runtime-wifi.yaml`: shared. Wi-Fi with no network in the file, the open `<name>-setup` hotspot, the captive portal and the web page with its login (`web_server: ota: false`, `auth:`, `local: true`). The plane board removes the login again (see "Accepted risks").
- `devices/<device>.yaml`: one file per device. The release workflow builds every `.yaml` file in this folder (not in its subfolders). Each device turns on signed updates and downgrade protection under `esp32: framework: advanced:`.
- `devices/plane-board/`: plane board only. `common.yaml` (data fetch, maths, drawing, settings), `keys.h` (the three keys) and the images it draws (`airline-logos/`, `plane-silhouettes/`, `weather-icons/`). A subfolder, so the workflow does not try to build `common.yaml` as a device. Image paths in `common.yaml` and `airline-logos/logos.yaml` are written relative to the file they are in: ESPHome 2026.9.1 first looks in the folder of the device yaml, then next to the yaml file that declares the path (`_existing_path` in `esphome/config_validation.py`). `!include` paths are always relative to the including file.
- `devices/hue_tls.h`: Lighty only. The verified Hue requests and the two Hue root certificates, included from `devices/room-light.yaml` (see "Custom code: verified Hue calls").
- `keys/signing_key.pem`: the private ecdsa_v1 OTA signing key (room light). Never in git (`keys/` and `*.pem` are ignored). Only on the build machine and in the GitHub secret `OTA_SIGNING_KEY`.
- `keys/signing_key_rsa3072.pem`: the private rsa3072 OTA signing key (plane board). Never in git. Only on the build machine and in the GitHub secret `OTA_SIGNING_KEY_RSA`.
- `ota-public-key.pub`: the public half of the ecdsa_v1 key (raw 64 bytes). Public, committed on purpose.
- `ota-public-key-rsa3072.pub`: the public half of the rsa3072 key (PEM text). Public, committed on purpose.
- `.github/workflows/release.yml`: builds, signs and publishes on each GitHub release.

## Signed updates

Every firmware is signed with a private key: the room light with `keys/signing_key.pem` (scheme `ecdsa_v1`, works on every revision of the original ESP32), the plane board with `keys/signing_key_rsa3072.pem` (scheme `rsa3072`, because the ESP32-S3 has no `ecdsa_v1`). The device holds the matching public key and installs only firmware signed with it. This also covers uploads through the setup hotspot.

No eFuse is burned. If the key is lost, flash a build with a new key once over USB (`esphome run devices/<device>.yaml`). The saved Wi-Fi and settings stay.

Create a key once:

```sh
espsecure generate-signing-key --version 1 keys/signing_key.pem
espsecure generate-signing-key --version 2 --scheme rsa3072 keys/signing_key_rsa3072.pem
```

Keep a copy somewhere safe, outside this repo. Put the full PEM text in the GitHub secret `OTA_SIGNING_KEY` (ecdsa_v1) or `OTA_SIGNING_KEY_RSA` (rsa3072).

`ota-public-key.pub` and `ota-public-key-rsa3072.pub` are the public keys the devices trust. The release workflow checks every build against the one of its scheme (a small table per device in the step "Pick the signing key for this device") and stops if the build is signed with any other key, so a wrong secret never reaches the devices. Create them from a new key:

```sh
espsecure extract-public-key --version 1 --keyfile keys/signing_key.pem ota-public-key.pub
espsecure extract-public-key --version 2 --keyfile keys/signing_key_rsa3072.pem ota-public-key-rsa3072.pub
```

Changing the key means a USB reflash of every device, because each device only accepts updates signed with the key it was built with.

After a failed or refused install (bad signature, older version) the device does not try again by itself, not even for a newer release, until it reboots or someone presses Install on the "Firmware" entity.

## Build locally

You need the device's key file (`keys/signing_key.pem` for the room light, `keys/signing_key_rsa3072.pem` for the plane board) and a web password:

```sh
esphome -s web_password 'AbCd1234AbCd1234' config devices/<device>.yaml
esphome -s web_password 'AbCd1234AbCd1234' compile devices/<device>.yaml
```

A build without `web_password` fails on purpose. A local build has version `0.0.0`, so the next release always replaces it. The password must be 16 to 64 letters or digits, nothing else.

## Add a new ESP32 device

1. Copy an existing device file to `devices/<device>.yaml`. The file name becomes the folder on GitHub Pages.
2. Set these substitutions:
   - `name`: the device name, for example `desk-sensor`.
   - `project_name`: needs a dot, for example `teknovision.desk`.
   - `update_manifest_url`: `https://teknovision.github.io/esp32-firmware/firmware/<device>/manifest.json`.
   - `verify_ssl`: leave it out (default true) unless the device talks to a local server with a private certificate.
3. Include both packages:

   ```yaml
   packages:
     pull_update: !include ../packages/pull-update.yaml
     runtime_wifi: !include ../packages/runtime-wifi.yaml
   ```

4. Add signed updates and downgrade protection, the same as in `devices/room-light.yaml`:

   ```yaml
   esp32:
     variant: esp32
     framework:
       type: esp-idf
       advanced:
         signed_ota_verification:
           signing_scheme: ecdsa_v1
           signing_key: ../keys/signing_key.pem
         enable_ota_downgrade_protection: true
   ```

   Pick the scheme by chip. Original ESP32 (`variant: esp32`): `ecdsa_v1` with `../keys/signing_key.pem`, as above (`rsa3072` would need chip revision 3.0 or newer). ESP32-S3 and the other newer chips: `signing_scheme: rsa3072` with `signing_key: ../keys/signing_key_rsa3072.pem`, as in `devices/plane-board.yaml` (ESPHome 2026.9.1 allows `ecdsa_v1` only on the original ESP32). Then add a row for the device to the step "Pick the signing key for this device" in `.github/workflows/release.yml`; without a row the release stops.
5. Do not add `ssid`, `password`, `networks`, `ota: platform: esphome` or any `!secret`. Put anything private in a template `text` entity with `restore_value: true` and `optimistic: true`. Use `mode: password` for keys.
   Do not add an `api:` block to a device that holds a password text. The native API sends text values unmasked, so any LAN client could read the key.
6. Check it: `esphome -s web_password 'AbCd1234AbCd1234' config devices/<device>.yaml`, then the same with `compile`.

## First setup of a device

1. Flash once over USB: `esphome -s web_password 'AbCd1234AbCd1234' run devices/<device>.yaml` and pick the USB port. The key file must be at the path the device yaml names (`keys/signing_key.pem` or `keys/signing_key_rsa3072.pem`) and be the same key as in the matching GitHub secret (`OTA_SIGNING_KEY` or `OTA_SIGNING_KEY_RSA`), or the device refuses the released updates. Use the same password as in the GitHub secret `WEB_PASSWORD`, so the login stays the same after the first update.
2. The device finds no Wi-Fi and opens the hotspot `<name>-setup` (no password). Join it with a phone. The setup page opens by itself, or go to http://192.168.4.1.
3. Pick your Wi-Fi and enter its password. The device saves it and joins it without a restart.
4. Open `http://<name>.local` and log in (user `admin`, the web password). Fill in the config texts in the Configuration section.
   For Lighty: "Hue bridge" (IP or host name), "Hue bridge id", "Hue key" (the Hue application key), "Hue room id" (the grouped_light id of the room), "Hue Up light id" and "Hue plug light id". "Hue bridge id" is the 16 characters shown as `bridgeid` at https://discovery.meethue.com or in the Hue app. Upper or lower case both work. Until the bridge, the bridge id and the key are filled in, Lighty sends nothing to Hue and logs one warning. Fill them in in this order: bridge, then bridge id, then key.
   Changing "Hue bridge" or "Hue bridge id" later clears "Hue key" on purpose. Enter the key again after every such change.
   Press "Test Hue link" (Diagnostic section). "Hue link" should show `ok, HTTP 200`. It sends one read-only request and switches no lamp.
5. From now on the device updates itself.

Moving Lighty from the old `home-sensors/esphome/light-sensor.yaml`: the old firmware had Wi-Fi in the file, so after the first flash of this firmware Lighty has no saved Wi-Fi. Do steps 2 to 4 once. Sliders and switches keep their values because the entity names did not change. The old file stays as the fallback.

## Release a new version

1. Commit and push the change to `main`.
2. On GitHub, create a release with a tag like `v2026.11.24-1`: `v`, the date as `year.month.day`, then optionally `-` and 1 to 3 digits. Any other tag stops the workflow, also one without the leading `v`. The firmware version comes from the tag: drop the `v`, turn `-` into `.`. So `v2026.11.24-1` becomes `2026.11.24.1`.
3. The workflow builds and signs every device, checks the signature against the public key of its scheme and publishes `firmware/<device>/manifest.json` and the `.ota.bin` next to it.
4. Devices pull it within 6 hours. To update now, press "Check for update" on the device page. "Auto update" is on by default. Anyone who can open the page (after the login on the room light, anyone on the Wi-Fi on the plane board) can turn it off or press Install on the "Firmware" entity. With "Auto update" off, the device only reports the update.

The device installs a newer version and refuses an older one (downgrade protection). The same version can be installed again. To roll back, release the old code under a new, higher tag. You can start the workflow by hand (Actions, Release firmware, Run workflow) with an existing tag. It always builds the code of that tag, never the branch, and stops with an error if the tag does not exist.

One-time GitHub setup:

- Settings, Pages, Source "GitHub Actions".
- Settings, Secrets and variables, Actions: add `OTA_SIGNING_KEY` (the PEM text of `keys/signing_key.pem`), `OTA_SIGNING_KEY_RSA` (the PEM text of `keys/signing_key_rsa3072.pem`) and `WEB_PASSWORD` (the web page password, 16 to 64 letters or digits). A device job stops if the key secret it needs is empty, and every job stops if the password is empty or has any other character.

## Plane board

Seeed TRMNL 7.5" (OG) DIY kit: 800x480 e-paper, XIAO ESP32-S3 Plus with 8 MB PSRAM, battery and three keys on top. `devices/plane-board.yaml` holds the pins, battery and keys; `devices/plane-board/common.yaml` holds the rest. Data: adsb.fi open data (adsb.lol as fallback), adsbdb for routes, Open-Meteo for the weather (MeteoSwiss model by default) and the place search. No API keys. All of them are HTTPS and checked against the certificate bundle (`verify_ssl` stays true for this board).

First setup:

1. Flash once over USB: `esphome -s web_password '<web password>' run devices/plane-board.yaml`. It needs `keys/signing_key_rsa3072.pem`, the same key as in the secret `OTA_SIGNING_KEY_RSA`. A local build has version `0.0.0`, so the next release replaces it.
2. With no Wi-Fi saved, the screen shows "Wi-Fi setup" with a QR code for the open hotspot `plane-board-setup`, the hotspot name, "No password" and http://192.168.4.1. Join it (scan the code or pick it by hand), pick the home Wi-Fi on the page and enter its password.
3. The board joins the Wi-Fi. Open http://plane-board.local (or scan the code on the screen). The plane board page has no login (owner decision 1 Dec 2026, see "Accepted risks"); the room light keeps its login.
4. In Location, type the town in "Find place (press Enter to search)", or set "Home latitude" and "Home longitude" (the place name then shows as "Home" until a town is found with Find place). Until then the board shows Pfaffhausen (village centre) as a fallback place (owner decision 2 Dec 2026): planes and weather work at once, and "Place" on the page reads "Pfaffhausen (fallback, type your town in Find place)". The public firmware names this village and its centre coordinates (47.3648, 8.6238, from Open-Meteo's geocoder), not a house; change them in the `place_name`, `home_lat` and `home_lon` substitutions of `devices/plane-board/common.yaml`. A released build also asks the monitor Worker for a rough town (`GET /where`, see "Remote monitoring") and uses it as a first guess; "Last lookup" then says "Guessed from the internet address". The guess can be several km off, so type the real town for a correct "over the house". A guessed or typed town replaces the fallback and stays. If the Worker has no guess the board keeps the fallback and asks again on the next Wi-Fi join, at most 3 tries per start or per new Wi-Fi name.
5. Moved house: when the board joins a Wi-Fi with a different name than the last one it joined (saved on the setup page, with or without a KEY1 reset first), it resets its place to the Pfaffhausen fallback and guesses its town again on the new network, exactly as in step 4: "Place" on the page shows the fallback, "Last lookup" says "New Wi-Fi: place reset to Pfaffhausen, guessing the town", and the screen shows "Wi-Fi joined" with the settings page code, then planes and weather for the fallback until the guess or a typed town arrives. The old latitude, longitude and name are overwritten, so a guest network or a second network name at the same house also loses an exact point: type it again. The same Wi-Fi name, also with a new password, keeps the place. A town typed into "Find place" afterwards wins and stays. Only a digest of the last joined Wi-Fi name is kept, in its own flash entry, never the name itself. The first start after the update that brought this only notes the name and keeps the place.

The setup screen shows whenever the setup hotspot is up, and goes away as soon as the board is on a Wi-Fi again. A set up board whose Wi-Fi is down first shows the small "No Wi-Fi" note; once the hotspot opens (`wifi_ap_timeout`, 10 min) it shows the setup screen, worded for a new Wi-Fi ("Moved house or new router? Join this Wi-Fi").

After a Wi-Fi is saved on the setup page, the frame shows a "Wi-Fi joined" screen with a QR code for its settings page, because the phone falls back to the home Wi-Fi and the setup page vanishes. It ends after 5 minutes or at any key press (that press does nothing else). It also shows on a board that only has the fallback place, since it is how a new owner finds the page to type the town.

To move the board to another Wi-Fi: hold the first button (KEY1) for 10 seconds. The screen says "Wi-Fi forgotten", the board forgets only the saved Wi-Fi (settings stay) and restarts straight into the setup hotspot. The place stays only if a Wi-Fi with the same name is saved again: a different Wi-Fi name resets the place to the fallback and the board guesses its town again (step 5 above); the same name keeps it. Or just wait: 10 minutes after the old Wi-Fi is gone the hotspot opens by itself. KEY1, not KEY3, because KEY3 sits next to the kit's RESET button. A short press of KEY1 still zooms in, so a 10 s hold also zooms in once first.

Firmware check: besides the check at boot and every 6 hours, the board looks for new firmware 15 s after Wi-Fi comes up, the first time after boot once the boot check window (60 s) is over, and after any outage of 10 minutes or more. So a board set up through the hotspot, or back from a long outage, finds an update at once. "Auto update" still decides whether it installs.

What survives an update over the air: the saved Wi-Fi and every setting on the page (place name, home latitude and longitude, radar range, over-the-house distance, screen view, auto view, screen orientation, weather source, night mode, sleep and wake times, stay awake after a button press, low battery warning, "Auto update"). They are found by entity name, so never rename an entity. The "Find place" box itself is not kept on purpose, so a restart never repeats a lookup. What does not carry over: moving from the old `home-sensors/esphome/plane-board.yaml` build, which had the Wi-Fi in the file, means the first USB flash of this firmware finds no saved Wi-Fi, so do steps 2 and 3 once. Hypothesis, not tested on the board: the page settings keep their values across that flash because the entity names did not change; check them after the flash.

Auto view (View group, on by default): while it is on and no plane in the air is inside the "Radar range", the screen shows the full weather, whatever "Screen view" says. When a plane enters the range the screen goes back to the chosen view at once (Planes or Planes and weather). Auto view never draws the empty planes view: after the last plane left, the last plane picture stays without any refresh for 2 minutes (`auto_hold_s`, 4 plane checks), so a plane at the edge of the range that drops out and comes back costs nothing, and then the weather comes straight away. A setting change during those 2 minutes ends the wait and shows the weather at once. With "Screen view" on Weather, or Auto view off, nothing changes. Auto view never changes the "Screen view" setting itself, and while it is on the weather is kept fresh every 15 minutes. A key press while Auto view shows weather (zoom in, zoom out or next view) shows the chosen planes view for those 2 minutes without an extra weather fetch, even an empty one; the first zoom press only brings the planes up, as in the Weather view. With Auto view on and "Screen view" on Weather, a zoom press still switches "Screen view" to Planes (the old key behaviour), so from then on passing planes replace the weather. A next-view press while Auto view shows weather over Planes or Planes and weather only brings that view up; it does not move "Screen view".

Screen orientation (View group): Landscape, Portrait, Landscape (upside down) or Portrait (upside down). It turns the screen at run time, including the setup, place and battery screens, and redraws at once; no new firmware needed. The `orientation` substitution in `devices/plane-board.yaml` is only the first-boot default.

Signing: the ESP32-S3 has no `ecdsa_v1`, so the plane board uses `rsa3072` with its own key, `keys/signing_key_rsa3072.pem`, in the GitHub secret `OTA_SIGNING_KEY_RSA`, and its public half `ota-public-key-rsa3072.pub`. Losing that key means one USB reflash of the plane board with a new key; the room light is not affected.

Radio: the board runs on its battery, so it keeps ESP32 light power saving and 20 dB transmit power (substitutions `wifi_power_save_mode` and `wifi_output_power`), not the shared package's `none` and 15 dB.

Credits and licences of the images in `devices/plane-board/`:

- `airline-logos/logos/`: airline logos from Soaring Symbols (soaringsymbols.org), reduced to 1-bit. The logos are trademarks of their airlines, shown only to identify the airline on a private device.
- `plane-silhouettes/`: top-down plane shapes made from the tar1090 markers by wiedehopf (github.com/wiedehopf/tar1090, `html/markers.js`), GPL v2 or later. Some shapes in that file carry their own CC BY 4.0 credit.
- `weather-icons/`: drawn for this board (`make-weather-icons.py` in the home-sensors project).

## Screen emulator (plane board)

`emulator/` renders every screen the plane board can show as PNG pictures, for judging the layout without the kit. It is a host build (ESPHome `host` platform) of the real drawing code: `emulator/plane-board-screens.yaml` includes `devices/plane-board/common.yaml` live and unchanged, so it always draws the current code. The display is ESPHome's host-only `snapshot` display, which draws into memory, so no window opens. Each redraw is saved as a picture. It runs on macOS only (it uses `DYLD_INSERT_LIBRARIES` and `sips`) and needs ESPHome 2026.9.1 or later with the `snapshot` component, plus a C compiler.

Render the standard set (34 screens, landscape and portrait, about 68 pictures in `emulator/out/`, a few minutes):

    ESPHOME=/Users/philippecoley/Development/REACTOR-Development/Personal/home-sensors/esphome/.venv/bin/esphome emulator/render-all.sh

`ESPHOME` is the esphome command to use; without it the script takes `esphome` from PATH. The list of screens, with what each shows, is `emulator/scenarios.txt`. One screen, after a full run has built the programs: `PB_T0=0 emulator/run.sh pb-shots-demo planes landscape 12 planes-over 5` keeps every redraw in `emulator/raw/pb-shots-demo/planes-over-landscape/`. Build products, frames and pictures are git-ignored.

What it covers: the planes, weather and planes and weather views in both orientations, with and without a plane, over the house, empty sky, no plane data, a dry day and an airline without a logo; the Wi-Fi setup screen (first setup and moved house wording), Choose your place, Wi-Fi joined, the calm No Wi-Fi screen, the small trouble notes, low battery, battery empty, night, Wi-Fi forgotten, Updating and Waking up. The planes and weather come from the demo data in `common.yaml` (`demo` substitution); the place is Zurich, not the fallback place. Settings are changed after boot through their own entities, the way the web page does, so the firmware's own code paths run. A small library makes the emulated `millis()` start at 0 like the chip, or at `PB_T0`, which picks where the demo planes are and lets "10 minutes after boot" states render at once.

What it does not cover: the host build has no Wi-Fi part, so the setup hotspot, the place reset on a new Wi-Fi name, the place guess, the heartbeat, real plane, route and weather fetches (and their failure texts while the Wi-Fi is up, such as "Weather is on a coffee break"), deep sleep and flash storage are not emulated. Wi-Fi up or down is a flag per screen. The keys and the battery reading of `devices/plane-board.yaml` are not included; the battery level is fed straight into `battery_update`. The calm No Wi-Fi screen needs `nowifi_screen: "true"`, which the kit build does not set.

ESPHome behaviour found while building it: a second `esphome: on_boot` in a config that includes `common.yaml` as a package replaces the common file's `on_boot` instead of adding to it, so the board never counts as booted. The emulator therefore applies its settings from a one-shot interval once `booted` is true, the same reason `devices/plane-board.yaml` has no `on_boot`.

## Remote monitoring (plane board)

The plane board sends a short heartbeat to a Cloudflare Worker (`monitor/`), so a board that went quiet shows up without walking to the wall.

What is sent, as JSON in an HTTPS POST to `/hb` (certificate checked): the board id (device name plus the last 3 bytes of its MAC address, for example `plane-board-a1b2c3`), firmware version, uptime in seconds, why it last restarted (`POWERON`, `SW`, `PANIC`, `BROWNOUT` and so on), weather and plane misses in a row, battery percent (-1 without a reading), Wi-Fi signal (dBm), free RAM and the board's address inside its home network (`ip`, for example `10.0.0.41`; owner decision 2 Dec 2026, so the owner can find the settings page). The board prints that address from its four bytes, so it only ever holds digits and dots, and leaves the field out when it has no IPv4 address. Never sent: the place, latitude or longitude, the Wi-Fi name, the public internet address. The Worker adds only the time it was received and the two-letter country Cloudflare puts in `CF-IPCountry`. It stores `ip` only when it is a private or link-local IPv4 address (10.0.0.0/8, 172.16.0.0/12, 192.168.0.0/16, 169.254.0.0/16); a public one is dropped, and the caller's public address is never stored.

When: 60 s after the first Wi-Fi connect after a start, then every 30 minutes. It waits up to 60 s for a gap right after a plane check (or a quiet board, with no plane, weather, route, place or setting request running); the same test runs again right before sending, so when no gap comes the round is skipped. It never runs during a plane or weather check. No Wi-Fi, no heartbeat.

Build: the key comes from the build like the web password (GitHub secret `HB_KEY`, plane board only, `-s hb_key ...` locally) and the address from the `hb_url` substitution in `devices/plane-board.yaml`. A build without the key sends nothing at all; there is no placeholder key. With `hb_url` empty there is no heartbeat, and with `where_url` empty there is no place guess (each address switches off only its own request).

The Worker (`monitor/src/index.js`):
- `POST /hb` checks the header `X-Board-Key` against the Worker secret `BOARD_KEY` (constant time: both sides are hashed, then `crypto.subtle.timingSafeEqual`, per developers.cloudflare.com/workers/examples/protect-against-timing-attacks/). The body must be JSON of at most 1 KB with exactly the fields above (`ip` is optional, so older firmware still reports); numbers are clamped, texts checked against short patterns, `ip` must be a strict dotted IPv4 address of at most 15 characters with no leading zeros, anything else (also an unknown field) gets 400. It keeps the latest report per board in Workers KV (binding `HB`, key `hb:<id>`), stores at most one report per board per 5 minutes (checked in KV), and accepts at most 20 different boards, counted with a KV `list()` of the stored reports. There is no shared index key: KV is eventually consistent (developers.cloudflare.com/kv/concepts/how-kv-works/), so a read-modify-write list could lose a board.
- `GET /status` is a table of all boards: address inside the home network ("Address", `-` when none is stored; open `http://<address>` on that network for the settings page), last seen, age, firmware, uptime, last restart, misses, battery, Wi-Fi signal, free RAM and country. A board with no report for more than 2 hours is marked red, "quiet". It asks for a login (HTTP Basic, any user name, the Worker secret `STATUS_PASSWORD`), is never cached and has no data in the address.
- `GET /where` answers a board that has no real place yet (only the fallback) with a rough town: `{"city","lat","lon","cc"}` from what Cloudflare derives from the caller IP (`request.cf`, developers.cloudflare.com/workers/runtime-apis/request/), latitude and longitude rounded to 2 decimals, or 204 when there is no guess. Same `X-Board-Key` check and the same 10 requests a minute per caller IP. It only ever describes the caller's own address, and stores and logs nothing (Workers Logs are switched off in `wrangler.toml`). The board asks once per Wi-Fi connect while only the fallback place is in use, at most 3 times per start or per new Wi-Fi name (`guess_place` in `devices/plane-board.yaml`, address in `where_url`, empty = off). Joining a Wi-Fi with a different name resets a saved place to the fallback, so a moved board asks again (`place_forget`).
- Everything else is 404, and there are no CORS headers.
- Rate limits, with the Workers Rate Limiting binding (developers.cloudflare.com/workers/runtime-apis/bindings/rate-limit/), set in `wrangler.toml`: 10 requests a minute per caller IP on each of `/hb`, `/status` and `/where`, counted per route (so the status password cannot be guessed fast; the IP is only a counter key, never stored), one stored report a minute per board, and 4 KV writes a minute in total. These limits count per Cloudflare location and only over 10 or 60 seconds, so they cut bursts; a strict daily cap would need a Durable Object (same page, "Strict limits"). A leaked key can therefore still use up the day's 1,000 KV writes from many locations; on the free plan that only stops the monitor until the next day. If a rate limit binding is missing, the Worker refuses requests (500) rather than running without limits.
- KV free plan: 1,000 writes, 100,000 reads and 1,000 list requests a day (developers.cloudflare.com/kv/platform/limits/, /kv/platform/pricing/). One board every 30 minutes is 48 writes a day; each `/status` view is one list plus one read per board.

Setup (done by hand, once): `cd monitor`, `npx wrangler deploy` (it creates the KV namespace and writes its id into `wrangler.toml`, developers.cloudflare.com/workers/wrangler/configuration/#automatic-provisioning), then `npx wrangler secret put BOARD_KEY` (16 to 64 letters or digits, the same rule as `HB_KEY`) and `npx wrangler secret put STATUS_PASSWORD` (at least 24 random characters, for example from a password manager; it guards the status page and is never on a board), put the same key into the GitHub secret `HB_KEY`, and set `hb_url` to `https://<worker address>/hb`. To read the status, open `https://<worker address>/status` and log in with any name and the status password.

## Accepted risks

- Heartbeat key in a public firmware. The plane board's `HB_KEY` is compiled into the public firmware file, so anyone can read it and send fake heartbeats. Besides that it only opens `/where`, which describes nothing but the caller's own internet address (what any free IP location service tells). It cannot read anything else (the status page has its own password, which is never on a board). Fakes are limited to 20 board ids and one write per id per 5 minutes; at worst a board could look alive or wrong on the status page, or fake ids could take all 20 places so a new board is refused until its old entries are deleted from KV. With the key someone can also fake the "Address" shown for any board id on the status page (only private-range values are kept), so do not trust that address blindly. The inside address of each board is visible to whoever has the status password. Change it by setting a new `BOARD_KEY` and `HB_KEY` and releasing.
- Fallback place in a public firmware. The public firmware and this repo name the village of Pfaffhausen and its centre coordinates as the fallback place (owner decision 2 Dec 2026). That ties the firmware to a small village, though not to a house.
- Open setup hotspot. The device opens `<name>-setup` with no password at once when no Wi-Fi is saved, or after the saved Wi-Fi has been down for 10 minutes (`wifi_ap_timeout`). While it is up it is open. Only the Wi-Fi setup pages (including `/wifisave`) skip the web login, so anyone nearby can join it and set a different Wi-Fi. On the plane board, joining it to a Wi-Fi with another name also resets its place to the Pfaffhausen fallback (the exact point is lost and must be typed again). A device moved to a foreign Wi-Fi sends its next Hue command there, so the Hue key can leak. Kept on purpose (owner decision 26 Nov 2026): a Wi-Fi change needs no cable. A firmware upload on the hotspot is behind the web login (not on the plane board, which has no login) and must also be signed with our key. Someone who wants to force the hotspot could jam or deauthenticate the home Wi-Fi. Turning on PMF (802.11w, protected management frames) or WPA3 on the home router makes that much harder. Since 30 Nov 2026 (owner decision) a set up plane board also puts the hotspot's QR code and "Moved house or new router? Join this Wi-Fi" on the wall once its Wi-Fi has been gone for 10 minutes, so passers-by can read how to join it. On the plane board anyone who can touch it can also open the hotspot by holding KEY1 for 10 seconds; that needs physical access, which already allows a USB reflash.
- Unverified firmware download while `verify_ssl` is false. Lighty keeps `verify_ssl` false, so the manifest and firmware download from GitHub Pages is not certificate-checked. The firmware is safe anyway: the device checks its signature and refuses older versions. A LAN attacker can hide an update or offer a file, which the device then refuses. The Hue calls do not use this switch: they are verified against the Hue root certificates and the "Hue bridge id" (see "Custom code: verified Hue calls"), so a device on the LAN that pretends to be the bridge gets a failed handshake and no Hue key.
- Web login in a public firmware. The page asks for a login (digest). The password is compiled into the firmware, and the firmware file is public, so anyone who downloads and takes it apart can read the password. Someone who can sniff the LAN can also replay a captured digest login. The login keeps out casual LAN users and websites, not a targeted attacker. Anyone with the password can read the values and change settings, including "Auto update". This entry is about the room light: the plane board has no login any more (see "No web login on the plane board" below). The "Hue key" is hidden on the web page (shown as `********`, never sent to the browser). There is no native API, so no other way to read it over the network. Pointing "Hue bridge" at another host or changing "Hue bridge id" clears the key first, so it cannot be sent there.
- No web login on the plane board (owner decision 1 Dec 2026). `devices/plane-board.yaml` removes the login that `packages/runtime-wifi.yaml` adds (`auth: !remove`), because the compiled-in password is one that a person given the board cannot know. Anyone on the same Wi-Fi can read and change its settings (place, view, radar, night, "Auto update"). Any website opened in a browser on that Wi-Fi can also READ them, including the home latitude and longitude: ESPHome 2026.9.1 serves the page's live feed (`/events`) to every origin and without its origin check, and only the login guarded it. Chrome 142 and later asks the user first (developer.chrome.com/blog/local-network-access); Safari and Firefox were not tested. A normal website cannot change settings: writes need a POST whose Origin matches the board's address (ESPHome 2026.9.1, `web_server.cpp`). A DNS rebinding attack gets around that check (the attacker's name then points at the board, so Origin and Host match) and could change the settings, switch "Auto update" off, or press "Check for update" and Install; Install still only takes a signed, newer firmware. Accepted by the owner on 1 Dec 2026. The page holds no key, has no firmware upload on the normal Wi-Fi (`ota: false`) and updates must be signed. The room light keeps its login.
- Lost signing key. Without `keys/signing_key.pem` (room light) or `keys/signing_key_rsa3072.pem` (plane board) no new firmware can be installed over the air on the devices of that scheme. Each of them then needs one USB flash with a new key. Keep a safe copy of both keys.

## Custom code: verified Hue calls

What it does: Lighty sends every Hue request (the lamp commands and the "Test Hue link" GET of `/clip/v2/resource/bridge`) through its own small helper instead of ESPHome's `http_request`. The helper uses ESP-IDF `esp_http_client` with the two Hue root certificates as `cert_pem` and the "Hue bridge id" as `common_name`. The TLS handshake therefore checks that the bridge certificate chains to a Hue root and that its name (the certificate CN) is the bridge id. Only after that handshake succeeded are the request headers, the `hue-application-key` among them, sent. If the check fails, nothing is sent and "Hue link" shows `certificate rejected`. Redirects are not followed. Why: in ESPHome 2026.9.1 `http_request` has one `verify_ssl` for the whole device and no option to check a certificate whose name differs from the URL host, and the bridge is reached by IP address while its certificate names the bridge id.

Where it is:

- `devices/hue_tls.h`: the root certificates and `hue_tls::request()`, included through `esphome: includes:`.
- `devices/room-light.yaml`: the `hue_put` script, the "Hue bridge id" text, the "Hue link" text sensor and the "Test Hue link" button.

The two roots (public certificates, both EC P-256 and self-signed):

| Subject | Valid until | SHA-256 fingerprint |
| --- | --- | --- |
| C=NL, O=Philips Hue, CN=root-bridge | 2038-01-19 | `F0:BD:8E:65:09:E8:2F:77:4D:63:BC:00:9D:53:88:C9:69:FE:3D:CF:7D:6D:54:1D:63:51:B7:2B:89:8D:8A:CF` |
| C=NL, O=Signify Hue, CN=Hue Root CA 01 | 2050-12-31 | `D8:B8:94:48:B2:AF:8E:16:76:18:5A:C0:72:19:EE:9D:CB:C8:F0:1C:12:2A:02:6A:2A:4B:7B:5C:FE:03:28:B8` |

They are copied byte for byte from `bundles/org.openhab.binding.hue/src/main/resources/huebridge_cacert.pem` in openhab/openhab-addons (commit f0d1a26ba0, March 2026), because Signify's own download is behind a developer login. Check the fingerprints again with `openssl x509 -noout -fingerprint -sha256` whenever the file is replaced. Certificate dates are not checked in this build (no clock needed), so the expiry dates do not stop the link. The other side of that: neither expiry nor revocation is checked, so if the private key of the pinned bridge ever leaks (for example from a bridge you sold), it stays usable against this device until "Hue bridge id" is changed.

What could break it ("Hue link" shows `certificate rejected` or `TLS handshake failed`, and Lighty sends nothing to Hue):

- A bridge certificate under a new root that is not in `hue_tls.h`. Add the new root after checking its fingerprint from a trusted source.
- A factory reset or a replaced bridge: new bridge id. Enter the new id, then the key again.
- The bridge moving to a certificate with SANs (subject alternative names). Then mbedTLS checks only the SANs, not the CN, so the id must be listed there.
- An ESPHome upgrade past 2026.9.1: `http_request` and the ESP-IDF version change. Check that `esp_http_client` still verifies with `cert_pem` and `common_name` and still writes nothing before the handshake, then press "Test Hue link".
- Too little free heap during the TLS handshake (the same TLS buffers `http_request` used before). It shows as `TLS handshake failed` in "Hue link" and a memory error in the log.
- Raising the ESP-IDF log level to DEBUG: `esp_http_client` then logs the request headers, Hue key included. Keep the build default (ERROR).

After the first update to this firmware Lighty sends nothing to Hue until "Hue bridge id" is filled in, and filling it in clears "Hue key", so enter the key again afterwards.

## Before upgrading ESPHome past 2027.1

Stored values are found by a key built from the entity name (texts also use min_length, max_length and pattern). ESPHome plans to change how these keys are built in 2027.1.0 (`get_preference_hash` is deprecated in `esphome/core/entity_base.h`). After upgrading past 2027.1, check on each device that sliders, switches and config texts still hold their values. Retype them if they are empty. For the same reason, never rename an entity or change a text's length limits.
