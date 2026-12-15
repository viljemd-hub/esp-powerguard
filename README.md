# ESP-PowerGuard

*([Slovenian user instructions](NAVODILA.md) also available.)*

A cheap repurposed Chinese WiFi smart plug (ESP8266/ESP8285 inside) that
watches whether a target host (a domain or local IP) is reachable, and —
if it stays unreachable for too long — power-cycles whatever is plugged
into it: a hard off/pause/on, exactly as if someone had physically pulled
the plug and pushed it back in.

Built for the case a UPS doesn't solve: a home server, camera, or router
that goes unreachable after a network blip and doesn't recover on its own,
with nobody around to walk over and restart it by hand.

## Why no central server, no app to install

Early designs for this put a small dashboard on an existing home server.
That's backwards: the whole point is being independent of that very
server's uptime. So instead:

- Each device is fully self-sufficient — own config, own event log, own
  local HTTP API (`/status`, `/reset`), announces itself via mDNS.
- The "app" is a single static page (`app/index.html`) you add to your
  phone's home screen as a PWA — no store, no install, no backend. It
  talks directly to each device over your local network and keeps the
  list of devices you've added in the browser's own local storage.
- Nothing is ever sent to the cloud. Nothing is shared between devices
  unless you explicitly set up the optional DNS-failover extension below.

## Hardware

- A cheap Sonoff Classic/Basic-compatible WiFi smart plug (ESP8285 chip,
  flash integrated — `board = esp8285` in `platformio.ini` sets the only
  flash mode that works safely on this chip).
- **Pin mapping is a known pattern, not confirmed for your exact unit** —
  verify with a multimeter/silkscreen before the first time you connect a
  real relay to mains. A `d1_mini_dev` PlatformIO environment is included
  for bench-testing the logic on a plain Wemos D1 mini first, without a
  real relay anywhere near mains power.

## Building and flashing

```
pio run -e d1_mini_dev    # bench test, no relay/mains involved
pio run -e sonoff_classic  # real hardware
pio run -e sonoff_classic -t upload
```

Requires [PlatformIO](https://platformio.org/). Dependencies
(WiFiManager, ArduinoJson, ESP8266Ping) are pulled automatically via
`lib_deps`.

## First-time setup

1. Plug the device in (without the thing you want to protect attached
   yet, for the first test).
2. On your phone/computer, connect to the WiFi network it broadcasts:
   **`ESP-PowerGuard-Setup`** (password: `nastavitev`).
3. A config page opens automatically (or manually at `192.168.4.1`). Fill
   in: your home WiFi credentials, the target to ping, a short device
   name (also used as its mDNS name, e.g. `guard_1.local`), an API key
   (don't leave it blank — an empty key means anyone on your network can
   trigger a remote reset), and the three timing values (how long the
   target must be unreachable before a power-cycle, how long power stays
   off, and how long to wait after power-on before judging again — give
   this enough time for whatever you're protecting to actually finish
   booting).
4. Save. It connects to your home network and starts watching.

To reopen the config portal later: unplug, then hold the physical button
within the first 5 seconds after plugging back in (the LED blinks fast as
the signal that this is the moment).

## The phone "app"

Open `app/index.html` in a browser on the same WiFi network as your
devices, add it to your home screen, then add each device by its mDNS
name (`<name>.local` — if that doesn't resolve, which is common on
iPhone, use the device's IP instead) and the API key you set during
setup. Each device card shows live status (OK / mid-power-cycle /
booting / unreachable) and has a manual reset button.

## Optional: DNS-failover extension

If you're using this to watch over a server reachable through your own
domain (not just a local device), `main.cpp` has an additional block of
`#define`s (`CF_ZONE_ID`, `CF_RECORD_ID`, `CF_RECORD_NAME`,
`HOME_CHECK_URL`, `MIRROR_CNAME_TARGET`, `HOME_FAILBACK_IP`) plus a
Cloudflare API token field (set via the config portal, never hardcoded)
that let a unit sitting at a genuinely separate location detect a
sustained home outage and flip a Cloudflare DNS record to point at a
standby/mirror server instead. If you don't set the Cloudflare token,
this entire code path is a no-op — you don't need to touch the defines
at all for plain local watchdog use. If you do use it, **replace every
placeholder value in that block with your own** before building; they're
specific to one real deployment and shouldn't be reused as-is.

### Setting this up for a CM Relay-style mirror

This is exactly the pattern used to protect a real
[CM Relay](https://github.com/viljemd-hub/cm-relay-repo) deployment: a
primary server at home, a warm-standby mirror at a genuinely separate
location (different power, different ISP), and this ESP physically
sitting at the mirror's location deciding when to cut over.

1. **DNS**: your domain needs to be on Cloudflare (free tier is enough),
   proxied. Get your Zone ID from the Cloudflare dashboard's domain
   overview page, and the specific DNS record's ID via the API
   (`GET /zones/{zone_id}/dns_records`) or by inspecting it in the
   dashboard's network tab.
2. **API token**: create a Cloudflare API token scoped to *only* `Zone →
   DNS → Edit` for that one zone — not a global/account-wide token. Enter
   it via the config portal's Cloudflare field; it's never written into
   the firmware source.
3. **Edit the `#define` block** in `main.cpp` with your real zone id,
   record id, the hostname clients actually connect to
   (`CF_RECORD_NAME`/`HOME_CHECK_URL`), the mirror's own hostname
   (`MIRROR_CNAME_TARGET`), and your home server's real public IP
   (`HOME_FAILBACK_IP`, used to fail back once home is reachable again).
4. **The mirror side**: the mirror server needs its own way to "wake up"
   once the ESP decides to fail over — in the CM Relay case, a small
   secret-gated HTTP endpoint (`mirror_toggle.php`) that flips a flag file
   gating the mirror's own background workers, so they stay dormant
   (never duplicating the primary's work) until actually needed. The
   ESP's `mirror57Secret` field authenticates to that endpoint; adapt the
   endpoint path/logic to whatever your own mirror needs to activate.
5. **Tune `homeFailoverTimeoutMin`/`homeRecoveryTimeoutMin`** (config
   portal) to whatever false-positive tolerance makes sense for your own
   connection — long enough that a brief blip at either end doesn't
   trigger a real cutover, short enough that a genuine outage gets a real
   response.

Fail-back (switching DNS back to home once it's reachable again) is
automatic here, gated by `homeRecoveryTimeoutMin` the same way failover
is — if you'd rather keep that step manual (to avoid flapping during a
flaky recovery), that's a one-line change: skip the automatic
`cloudflarePatchDns("A", HOME_FAILBACK_IP)` call and trigger it by hand
instead.

## Troubleshooting

- **App shows "unreachable" even though the device is powered on** —
  confirm your phone is on the same WiFi network, try the device's IP
  instead of its `.local` name.
- **Device keeps cycling on and off repeatedly** — the configured target
  probably isn't actually reachable (wrong domain/IP), or the post-power-on
  grace period is too short for whatever you're protecting to finish
  booting.
- **Holding the reset button doesn't open the config portal** — it only
  works in the first 5 seconds after plugging in, not at any other time.

## Part of a bigger project

This grew out of the same "don't depend on a platform you don't control"
philosophy behind [CM Free](https://apartmamatevz.si/cmfree) (a
self-hosted, no-subscription booking/calendar tool for small
accommodation hosts) and [CM Relay](https://github.com/viljemd-hub/cm-relay-repo)
(an open-source OTA connectivity hub for connecting your own PMS to
Booking.com/Airbnb without losing ownership of your own data). If this
watchdog is useful to you, those might be too.
