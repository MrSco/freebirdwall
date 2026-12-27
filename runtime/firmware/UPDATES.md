# Updates and switching firmware

The owned firmware serves the owner's Wi-Fi update service on port 8787 with
the **same keyed protocol as the owner-modified stock firmware** of the
project this one grew from, so the desk (`desk/firmware_device.py`) uploads to
either one the same way (`main/owner_update.c`, `shared/owner_ota.c`).

| Route | What it does |
| --- | --- |
| `GET /v1/firmware` | running slot and image SHA-256 (whole file, as the desk computes it), boot slot, slot size, `update_busy`, `pending_confirmation`; plus `"firmware":"owned"`, `"keepable"` and `"spare_slot"`: what the slot not running holds (`vendor`, `owned`, `empty`, `other`; `busy` during an upload) |
| `PUT /v1/firmware` | upload into the other slot: binary body, `If-Match` with the running hash, `X-Firmware-SHA256` |
| `POST /v1/firmware/confirm` | keep a pending image (see below) |
| `POST /v1/firmware/switch` | owned only: boot the image in the other slot |
| `PUT /v1/firmware/spare` | owned only: the vendor firmware, unchanged, into the other slot; what starts does not change (below) |
| `GET /v1/log` | owned only: the recent status lines (`FWSTATE`, `FWMEM`), oldest first, as plain text; the last crash's `FWPANIC` line first, under `--- last crash, in boot N ---` |

Every route needs `Authorization: Bearer <device key>` — the same 32-byte key
the packer writes into the image's `FWOTA1` descriptor, so nothing new is
stored — and is refused to browser pages (any `Origin` or `Sec-Fetch-*`
header). Writes need `If-Match` with the running image's hash.

**Uploads** reuse the stock-side validator itself
(`shared/owner_ota.c`, the same code `tools/package_owned.py`
runs on the desktop): exactly one descriptor with this device's key, the
transfer SHA-256, the ESP image header; then the SDK's own image verification
(`esp_ota_end`) and a flash read-back hash. Only then is the next boot
selected, and the board restarts 0.3 s after answering. A running image that
is not confirmed yet refuses uploads (as stock does).

**Keeping an image.** Test builds (default) refuse `confirm` with 409, so an
installed test image always rolls back to the previous firmware, exactly as
before — the desk reports "unconfirmed". A build made with
`CONFIG_FW_KEEPABLE` accepts the confirmation the desk sends after an upload,
but only when it is healthy (online, panel running); a kept image no longer
restarts at the end of its view window. A keepable image also keeps itself
once it has run a minute, online, with the panel running
(`fw_owner_update_self_confirm`), so an update the wall installed by itself
(below) needs no desk; the desk's confirmation then finds it kept.

**Switching back to stock.** The stock image stays in the other slot, so no
download is needed: `py desk/firmware_cli.py switch` asks the
owned firmware to boot the other slot (refused while the owned image is still
unconfirmed — it returns by itself then). The board checks that the other slot
holds an image that has not failed before, the SDK verifies it while
selecting it, and the board restarts. The owner-modified stock firmware then
starts as a pending image and waits 60 s for a confirmation, which the desk
command sends (`firmware_device.Client.switch_slot`); without it stock
returns to the owned firmware by itself.

**Back to owned** from stock: upload the owned `candidate.bin` as usual.

**The vendor firmware in the spare slot.** A Wi-Fi update goes into the slot
that is not running, so it replaces a vendor firmware kept there (the USB
installer keeps it: it updates in place, installer/src/flow.js `targetSlot`).
`py desk/firmware_cli.py spare <vendor app .bin>` puts it back: the vendor's
application image, unchanged (for example the slot it booted from in the
installer's backup, cut to the image's length), into the slot not running.
The board refuses anything whose app description does not name the vendor's
project (`arduino-lib-builder`) before it writes, then checks the transfer
SHA-256, the SDK's image verification and a read-back, as for an upload. The
boot choice stays: the installer's **Start the vendor firmware again** (USB)
starts it. Not `switch` from the desk: the unmodified vendor firmware has no
Wi-Fi update service, so only USB brings FreeBirdWall back from it.

A running firmware cannot overwrite its own slot, so every Wi-Fi update
replaces a vendor firmware kept in the other one; `update` says when it did
(`spare_slot` was `vendor`). Put it back once, after the last update of a
session: one 1.2 MB write, instead of one after every update (or two updates
and a write to keep it in the same slot). It works the same from either slot.

**Log over Wi-Fi.** Every status line the firmware prints (`FWSTATE`,
`FWMEM`; never secrets) is also kept in a 7 KiB ring in RTC memory
(`main/wall_log.c`), which survives a crash restart (a power cut clears it);
each start adds a `--- boot N, reset reason R ---` line. The desk reads it
with `py desk/firmware_cli.py log`, so a closed-up wall needs no
USB console.

**Board check.** Before any panel pin is touched, every start checks that
this is the board the pin map was recovered for (`main/board_check.c`): the
eFuses say quad flash (not octal) and no octal PSRAM (both would own GPIO
33–37, which the panel drives), flash is 8 MB, the partition table is the
FlightWall's exactly (one of the two in `main/board_layouts.h`: newer boards
have a 4 KiB `factoryprov` partition before the vendor's asset partition), and the vendor's
stored settings name the model `mini-v1` (or none). On a mismatch the panel is
never started and the firmware runs as in safe mode; status says
`"board_ok":false` and the log has the reason. This wall: no embedded flash or
PSRAM (esptool), so the check passes.

**Safe mode.** A pending test image that crashes is rolled back by the
bootloader; a kept image is not, and crashing at every start it would never
reach the network again. So the owned firmware counts crashes in a row (panic
or watchdog resets) in RTC memory (`main/crash_guard.c`). After three it
starts in **safe mode**: Wi-Fi and this update service only — no panel, feed,
dashboard, games or stats — so the desk can still read status
(`"safe_mode":true`), upload a fix or switch to stock. Two minutes of running
without a crash clear the count; any reset that is not a crash (power cycle,
planned restart, an upload) starts it again, so a power cycle retries the
normal start. `CONFIG_FW_SAFE_MODE_TEST` builds a test image that always
starts in safe mode, to check it on the board (it still rolls back).

**Network watchdog.** A wall can go deaf without crashing: with its memory
used up, Wi-Fi and lwIP drop every frame, so nothing is ever acknowledged or
freed, and the panel keeps drawing the clock while the wall answers nothing,
not even a ping. No task starves, so the task watchdog never fires (this
happened with two phones on the dashboard and the games page at once). So
`main/net_watch.c` pings the router every 15 s and, while Wi-Fi is joined,
restarts the wall (a planned restart: the log is kept, the crash count is
not touched) when the router answered earlier and has not for 150 s, or when
free memory stays under 4 KiB for a minute. A router that never answers pings
is never held against the wall, and nothing happens while Wi-Fi is down: the
link's own rules handle that. The log gets a `heap_low` line when free memory
first falls under 10 KiB and `heap_ok` (lowest seen, how long) once it is
back over 16 KiB, and the restart a `network_watchdog` line saying why. The
rule is `main/net_watch_rule.h`, tested by `tests/test_net_watch.c`.
Free memory under 4 KiB, or no free block of 2 KiB (one Wi-Fi frame), counts
as short: the deaf wall had 6 KiB free in pieces of at most 1.3 KiB.

What keeps it from going deaf in the first place. The test: two phones, one
on the games page, the other opening the dashboard and tapping Play Pong;
and a harder one, both phones reloading the whole dashboard three times while
both play. Before, the first left about 4 KiB free (deaf) and the second went
deaf every time; now the heap's low point is about 13 KiB in both, with no
busy replies to speak of and no pause in the game (measured November 16,
2026):

- the dashboard's settings, stats and Sync replies wait at most 0.3 s for
  the shared block (none during a game, whose frames hold it), then use the
  heap if it can spare the room, else answer busy. They waited 5 s on the
  server task, which also carries the phones' game input: opening the
  dashboard during a game froze both paddles, and everything queued behind
  it until the heap ran out;
- received frames are copied out of the Wi-Fi driver's buffers
  (`CONFIG_LWIP_L2_TO_L3_COPY`), so requests waiting for the one-at-a-time
  web server no longer hold all of them;
- two TCP segments in flight per connection instead of four, and at most two
  connections waiting to be accepted;
- the pages and the preview go out gzip-compressed (a third of the bytes),
  and wait while the heap is short (DASHBOARD.md "Preview routes");
- a phone's game connection never makes room for a page connection
  (`httpd_sess_update_lru_counter`), so the dashboard opening no longer
  closes a player's game;
- the community feed takes its 8 KiB of working buffers for each step only
  (with 12 KiB more to spare, else it waits), the spare logo slot (8.7 KiB)
  goes back to the heap for a game, and the game status is queued by a timer
  instead of a task of its own: about 4 KiB more free at idle, about 12 KiB
  more during a game;
- the game status goes to the phones outside the games lock, so the panel no
  longer freezes when a send blocks.

Not yet: buttons for these in the owned dashboard (they need the key, so they
belong behind the planned authenticated settings API); a stock firmware
without the owner update service needs USB for the first owned install.

## Updates from the website

A wall updates itself from the project's website, with no desk and no key
file (`main/web_update.cpp`; the dashboard's **Device › Firmware** card).

**Publishing.** After `build_installer.py` and `publish_site.py`,
`py installer/tools/release_update.py publish` puts the same unpackaged
release image in `docs/firmware/freebirdwall-<sha12>.bin` and writes
`docs/firmware/latest.json`:

| Field | |
| --- | --- |
| `v`, `project` | `1`, `freebirdwall` |
| `version` | the image's app version (git) |
| `built` | its build time, `YYYY-MM-DDTHH:MM:SS` (from the app description) |
| `size`, `sha256` | the image file |
| `desc_at` | the empty descriptor's offset |
| `path` | the image on `mrsco.github.io`, under `/freebirdwall/firmware/` |
| `sig` | base64 DER ECDSA P-256 / SHA-256 over `freebirdwall-update-1\nversion=…\nbuilt=…\nsize=…\nsha256=…\ndesc_at=…\npath=…\n` (`shared/owner_release.c`) |

The private key is `keys/update-signing.pem` in the main checkout,
git-ignored (`release_update.py newkey` made it once); its public half is
built into the firmware (`main/update_key.h`). Without the private key no
wall takes a website update again (USB still works); with it, anyone could
sign firmware every wall installs. Back it up; never commit or share it.

**Checking.** 3 minutes after the wall is first online, then every 6 hours
(30 minutes after a failure), and when the dashboard asks: GET
`latest.json` over TLS pinned to ISRG Root X1 and Root YR (`main/pages_root.h`;
`*.github.io` chains YR2 → Root YR, cross-signed by X1; all four ISRG roots
do not fit the 48 KiB arena). The signature must verify against
`update_key.h`; the image is offered only when `built` is later than the
running image's own build time, so a newer local build is never replaced.

**Installing** (the dashboard's **Install update**, or by itself when
`owned_config.auto_update` is on, the default; an image whose install failed
is retried by itself only a day later). Needs a keyed running image (every
installer and desk install is): the wall's own key goes into the new image.

1. The slot not running is opened as for an upload (`fw_owner_update_local_begin`:
   refused while this image is unconfirmed or another write runs).
2. The image comes in 128 KiB `Range` requests (status 206; a failed range
   resumes where it stopped, four tries without progress). Each byte goes
   through `shared/owner_pack.c`, which writes version 1 and this wall's key
   into the descriptor at `desc_at` (refusing anything but the empty one
   there) and remakes the checksum byte and appended SHA-256: byte for byte
   what `tools/package_owned.py` makes (`tests/test_pack.py`).
3. The received bytes must hash to the signed `sha256`; the SDK verifies the
   written image; it is read back and must hash to the packed image's
   SHA-256. Only then is the next boot selected, and the wall restarts.
4. The new image starts pending and keeps itself after a healthy minute; a
   crash or hang first restarts it and the bootloader rolls back.

Like every Wi-Fi update it replaces a vendor firmware in the spare slot
(above). It runs on the feed task, which stops polling for the minute or
two it takes. The log records versions, stages and byte counts.

`tests/test_release.py` signs a manifest for the release image with a
throwaway key and checks it with the wall's own code on the desktop (the
signed text and the source-built TLS library's ECDSA verifier), including
that every changed field fails.

## Verification

- Desk: `desk/test_firmware_device.py` adds the switch: normal
  switch with confirmation, refusal while unconfirmed or stale, a bad receipt
  never confirmed, firmware without the route explained (13 tests).
- Board, stage A — 2026-10-19, test build `owned-skeleton-v1-95c5883876c1`
  installed from stock over Wi-Fi with the desk: the update service was up
  1.6 s after boot (running image hashed); the desk's confirmations were all
  refused ("test build"), so it reported "unconfirmed" and the image rolled
  back at the end of its window. Direct checks: status reported the exact
  installed hash in app0, pending, `firmware: owned`, not keepable; no key and
  a wrong key 401; `Origin` or `Sec-Fetch-*` 403; confirm 409; switch 409 (not
  confirmed); a stale `If-Match` 409; an upload while pending 409 with nothing
  written. No crash; stock came back confirmed on the same IP with firmware
  status, aliases and settings unchanged. Heap low-water 45 028 bytes, with the
  start-up network probe (TLS) overlapping the three servers — keepable builds
  leave the probe out (`FW_PROBE`).
- Board, stage B — 2026-10-19, keepable build
  `owned-skeleton-v1-0514eb16a4d8` (no probe) uploaded from stock with the
  desk: installed into app0 in 16 s, **confirmed by the desk** 7.9 s after
  boot (online, panel running) — the first owned image kept on this board.
  Status polls from 20:13 to 20:22 all showed it running, confirmed, in app0.
  One flaw: the main task had already decided at 5.7 s that the image was
  pending, so it still restarted at the end of the 570 s window; the image,
  now valid, simply booted again (no rollback). Fixed afterwards: the window
  ends early and the restart is skipped once the image is confirmed.
  Then `firmware_cli.py switch`: the owned firmware verified and selected
  app1, restarted, and the command confirmed stock — **stock `fb336e55529a`
  running in app1, confirmed**, on the same IP with firmware status, aliases
  and settings unchanged; the owned image stays in app0. Heap low-water mark
  without the probe: 116 800 bytes (was 45 028 with it).
- The stock image's own owner candidate
  (`analysis/route-tls/rebuild-check/owner-provider-v1-fb336e55529a/`)
  passes the desk validator, so from a kept owned image stock can also be put
  back by uploading it, if the other slot ever no longer holds it.

## Vendor images

The logos, weather icons and aircraft pictures live in the vendor's LittleFS
partition (`spiffs`), which the vendor firmware keeps current from its own
signed filesystem updates (vendor 4.2.4 `FUN_42032714`). A wall that left the
vendor firmware before 4.1 lacks the weather icons and aircraft pictures, so
`main/vendor_images.cpp` does the same check (owned_config.vendor_images,
default `auto`; `off` stops it):

- About two minutes after start, then weekly (30 minutes after a failure):
  `https://cdn.theflightwall.com/filesystem/mini-v1/manifest.json` (GTS Root
  R4 pinned). The variant by partition size (`2-5mb-fs` for the mini).
- The manifest signature, ECDSA P-256 over the vendor's canonical text
  (`type`, `device_model`, `ota_track`, `storage_security_profile`,
  `version`, `fs_size_variant`, `url`, `size`, `sha256`,
  `artifact_signature`, `artifact_signature_url`, `signature_alg`, `key_id`,
  `rollback_epoch`, one `key=value` line each), against the vendor's key
  `ota-prod-2026-03` as app 4.2.4 embeds it; checked with the source-built
  TLS library (`fw_tls_ecdsa_p256_verify`). Then mini-v1, `legacy`,
  `plain-nvs-v1`, an image under `cdn.theflightwall.com/filesystem/mini-v1/`,
  no larger than the partition.
- Installed: `/version.txt` on the partition (the vendor firmware deletes it
  once read), else what this firmware installed (`fw_owned/fs_ver`). Only a
  strictly newer version, and never a lower `rollback_epoch`; a wall with no
  version and no weather icons, or a partition that does not mount, takes it.
- The image in 128 KiB `Range` requests, each written straight into the
  partition after erasing its sectors, one request per feed-task pass, so
  flights keep updating. Stock stages in the other app slot first; the owned
  firmware never does, since that slot keeps the vendor firmware.
- Then the partition is read back and hashed: the manifest's SHA-256 and the
  vendor's signature of it must match; it must mount with the default logo.
  Only then `fw_owned/fs_ver`, `fs_epoch` are written.
- While it is rewritten, `fw_assets_hold` keeps the filesystem unmounted: the
  screens draw the owned silhouettes and weather icons. `fw_owned/fs_dirty`
  marks a run in progress, so a restart part-way keeps the partition unused
  and downloads again. The partition is never formatted. Status on the
  dashboard (Device › Logos and icons) and as `vendor_images` log lines.

## Wi-Fi: protocol fallback (vendor 4.2)

Vendor 4.2.4 joins in 802.11b/g and allows b/g/n after two attempts in a row
time out ("a Wi-Fi fix for some routers", `FUN_42023c90`, `FUN_42027edc`).
The owned firmware starts with b/g/n, as walls joining today expect, and two
timed-out attempts in a row switch between b/g/n and b/g (`main/wifi_link.c`,
RAM only; logged in `wifi_attempt` as `bg_only`).
