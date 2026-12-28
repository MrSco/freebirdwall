# Analytics — bounded, on the device

Owned on-device implementation matching Plus Analytics (5.0): aggregate on the
board in bounded RAM (~21 KiB total), stream JSON directly with zero heap,
and draw the heat map and rankings in the browser.

## What is kept (`components/fw_analytics`)

- **Sightings, not polls.** Every flight in a feed response is passed in before
  the display picks its five. A flight (by ICAO hex, else callsign, else
  registration) seen again within 30 min is the same sighting; unseen longer, it
  counts again. Deduplication is a fixed 512-entry set-associative table (64
  sets × 8 ways, least recently seen replaced), so memory never grows.
- **Per local hour (48 hours) and per local day (31 days):** sightings, minutes
  actually observed (so sleep, outages and restarts show as gaps rather than
  quiet periods), and `routes_known` (how many sightings had an origin or
  destination airport). Local time follows the board's UTC offset + DST.
- **Top airlines, aircraft types, departure & arrival airports per day:**
  space-saving top-12 airlines and top-6 aircraft types, origin airports, and
  destination airports per day across all 31 days. The dashboard aggregates
  **Today**, **This week (7 d)**, and **Last 30 days** right in the browser.
  Community routes that arrive asynchronously from `adsbdb` are backfilled once
  per sighting (`fw_an_route`).
- **Rare aircraft badges:** a flash-resident curated rarity table (~165 ICAO
  type codes in `One of a kind`, `Very rare`, and `Notable` tiers; 0 bytes of
  RAM) records the 16 most recent rare sightings with type, callsign,
  registration, airline, route and timestamp.
- **Flight-path heat map:** a 112×112 grid over the watch areas (about 300 m a
  cell for one 15 km area, 5 km for a 250 km one), fed by a 192-entry
  active-track table (8 bytes each) that Bresenham-interpolates continuous
  lines between consecutive fixes of each aircraft.
  - A cell holds a **level**, not a count: 4 bits, each level standing for 1.5
    times the flights of the one below. A flight through a cell at level *v*
    raises it with odds of 1 in 1.5^(*v* + shift); when a cell passes level 15,
    every cell goes down one and `shift` goes up. The picture therefore keeps its
    contrast however long the wall counts. (Counts that were halved now and then
    ended up at their maximum all over a busy area after some days: a white disc.)
  - With all tracks in use by aircraft still in the air, a new one is not painted
    until another leaves. Pushing out the oldest instead turned every path into
    dots as soon as there were more aircraft than tracks.
  - Aircraft on the ground are left out: parked and taxiing aircraft would paint
    the airports instead of the paths.
  - The dashboard blurs the levels a little so that cells join into lines, takes
    off most of the average level around each spot so that corridors stand out
    from the traffic all around them, and fades the edge of the watch circles.
    One circle that contains the others fills the map; nothing outside the watch
    areas is ever asked for, so there is nothing to draw there.
- **Streaming JSON export** (`fw_an_json_stream`): streams directly into HTTP
  chunks with zero heap allocation and no `fw_big` contention.
- **Checkpoint v5** (`fw_an_save` / `fw_an_load`): hours, days (airlines, types,
  airports, routes), rare sightings, heat map and totals in a versioned
  little-endian blob with CRC-32, always 15,563 bytes (backup servers take up to
  16 KiB); damaged or foreign blobs are refused and live state is kept. Blobs of
  versions 2 to 4 still load, but their heat map (a coarser grid of counts, most
  of them at their maximum on a busy wall) starts over.

## On the wall (`main/stats.c`, `main/explore.cpp`)

- **Fed by both sources.** The community feed passes every aircraft that clears
  the owner's filters (with live lat/lon for the heat map and async route
  backfill from `adsbdb`). The vendor feed passes each listed flight (at most
  five per poll), including optional `lat`/`lon` if present, plus any `adsb.fi`
  positions fetched for the progress bar (`fix_step`).
- **Explore anywhere in the world (`POST/GET /api/explore`):** on-demand
  rate-limited live airspace snapshots anywhere on Earth via `opendata.adsb.fi`
  through `feed_task` (byte-by-byte streaming scanner, 0 bytes idle RAM). The
  dashboard can search any city/airport and optionally auto-refresh every 15 s
  to build live flight-path corridors in the browser.
- **Persistence & backup (zero flash wear):**
  - Stats stay in RAM on the board so the 20 KiB NVS partition is never worn or
    overflowed.
  - **Browser download/restore:** `GET /api/stats/checkpoint` and
    `POST /api/stats/checkpoint` export/import the `.fwan` binary checkpoint.
  - **Optional LAN/NAS backup server:** configure `owned_config.stats_url` (e.g.
    `http://192.168.1.50:8090`) and run `desk/stats_server.ps1` on a Windows PC
    (it installs itself, with a tray icon) or `desk/stats_server.py` on a NAS or Pi. The wall restores its checkpoint on boot (`GET /checkpoint`)
    and backs up every 15 minutes when new sightings arrive or on demand
    (`POST /api/stats/sync` → `PUT /checkpoint`). Nothing is saved there before
    the server has answered the restore (its checkpoint, or 404 for none), so the
    counts since a restart never replace the history. After a 404 the first backup
    follows at once. Without an answer the wall
    asks again after 1, 2, 4 and 8 minutes, then every 15; the checkpoint then
    replaces what was counted meanwhile, unless the wall has counted more flights
    than it holds (another server, or one switched off for a while): then the wall
    keeps its own and saves them there. A checkpoint restored from the browser
    settles it too.

## Verification

- `tests/test_analytics.c` (via `tests/run_host_tests.py`): flight identity,
  local timezones, revisit window, 5 000-flight flood, coverage gaps, airline /
  aircraft type / airport top-K rankings, async route backfill, rarity lookup,
  heat map tracks + relocation reset, levels over 60 000 flights, more aircraft than
  tracks, JSON export, and checkpoint round-trip, older versions and corruption.
- `tests/test_stats_sync.c` (via `tests/run_host_tests.py`): `main/stats.c` against
  a simulated server and shared block: restore after a restart, retries, no
  backup before the restore is settled, and a server with older stats than the wall.
- `desk/test_stats_server.py`: the same checks against both backup servers, and
  setting up, moving and removing the Windows one.
