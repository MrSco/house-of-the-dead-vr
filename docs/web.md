# The House of the Dead VR in a browser

The flat app as a web page: the same recompiled game, the same renderer and menu, built to WebAssembly with
Emscripten. It plays online with every other platform, with voice chat. It is the flat app of
[platforms.md](platforms.md) with a browser front end, as GoldenEye VR's web build is to its apps.

Like every other version, it holds none of the game. The page asks for the player's own MAME ROM set (`hotd.zip` or
`hotd.7z`, Revision A) and keeps it in that browser's storage (IndexedDB). It is never uploaded.

## Playing

`https://hotdvr.roccojuliano.com/play/` once deployed (see Deploying), or locally:

```
python scripts/build_web.py --serve      # http://localhost:8790/play/
```

| Needs | Why |
|---|---|
| Desktop Chrome or Edge 109+, Firefox 115+, Safari 16.4+; Chrome on Android; Safari on iPhone and iPad 16.4+ | WebAssembly threads, WebGL 2, AudioWorklet |
| The page served cross-origin isolated (`Cross-Origin-Opener-Policy: same-origin`, `Cross-Origin-Embedder-Policy: require-corp`) over https or from localhost | `SharedArrayBuffer`: the game, sound and online play run on their own threads |
| Memory | A few hundred MB: the module starts with 256 MB and grows as needed, up to 2 GB (the ROM set and its images are held in memory) |

The page checks for all of these first and says what's missing.

The first start asks for the ROM set (choose it, or drop it on the page). After that, **Play** starts the game, and
the page needs that click for its sound. The menu's SYSTEM tab offers CHANGE ROM SET as in the other apps. A page has
no QUIT; close the tab instead.

### Controls

The flat app's own (README, "Controls on a screen"):

| | Mouse and keyboard | Game pad | Touch |
|---|---|---|---|
| Aim | The pointer (or a light gun that acts as a mouse) | Either stick; a DualSense's gyroscope with GAME > Pad gyro aim (connect its triggers, below) | Where you tap; a phone's gyroscope with GAME > Gyro aim |
| Shoot | Left button | Right trigger or RB | Tap the picture |
| Reload | Right button, or shoot off the picture | Left trigger, LB or X / Square | A second finger, or RELOAD |
| Coins and Start | Space or Enter | A / Cross or Start | START |
| Menu | Esc | Back / Select / Share | MENU |
| Push to talk | T, held | | |
| Full screen | F11 (the browser's own F11 works too) | | |

Pads use the Gamepad API's standard layout, so Xbox, PlayStation and Switch Pro pads work in every browser that maps
them. Rumble is the Gamepad API's `dual-rumble`. An Xbox pad's trigger motors buzz where the browser has
`trigger-rumble` (Chrome and Edge on Windows). A phone vibrates while you play by touch (Android; iPhones have no
vibration API). A **DualSense** plugged in or paired shows a **Connect the DualSense's triggers** button (Chrome and
Edge: WebHID asks once). After that its adaptive triggers resist and snap as in the other apps, and its gyroscope
aims. Two players on one screen work as in the other flat apps.

## Online play: the UDP bridge

Online play is NMN2 over UDP to the lobby server (`zonesync.net`), as on every platform. A page can't send UDP, so
each of the game's sockets is a WebSocket to a **UDP bridge** that sends and receives the same datagrams for it:

```
game thread ── net.c ──> net_sock_web.c ──(main thread)──> app.js WebSocket ──> tools/web/udp_bridge.py ──UDP──> zonesync.net
```

- `src/net/net_sock.h` maps the socket calls to `net_sock_web.c` under Emscripten. Nothing else in `src/net` changes.
  One WebSocket message is one datagram both ways: `[1][port, big-endian][host length][host][datagram]`. A host name
  stands for an address of its own in `198.18.0.0/15` in the C code, so the NMN2 code compares addresses as it does
  everywhere else. The bridge resolves names and answers under the name the page sent to.
- **What the bridge allows.** Only UDP port 27750 (`--ports`) and datagrams of at most 1400 bytes. No private,
  loopback, link-local, multicast or reserved addresses (`--local` allows them, for a lobby server on your network).
  Rate limits per socket, at most 16 sockets per address and 2000 in all. Datagrams come back only from addresses the
  page sent to, as through a NAT. `--origin https://hotdvr.roccojuliano.com` takes only that site's pages. It logs
  nothing of what it carries.
- **Where it runs.** `python scripts/serve_web.py` runs one at `/udp` beside the page, which the built page uses by
  default (`config.js`: `"bridge": "same"`). A deployed page needs one on a host that can send UDP, such as a small
  VPS, behind TLS: `python tools/web/udp_bridge.py --port 8790 --origin https://...` behind a reverse proxy that
  terminates `wss://`. Build the page with `--bridge wss://bridge.example/udp`. Cloudflare Workers can't send UDP. A
  page with no bridge plays alone: the ONLINE tab can't reach the server.
- **`?bridge=wss://...`** on the page's address uses another bridge, after the player confirms it, because a bridge
  sees the player's address and carries their game and voice. `?bridge=` empty goes back to the page's own.

A browser can't host on the local network (it can't take datagrams), so the LOCAL NETWORK page offers JOIN BY IP
only. Hosting a lobby room works as in the apps. A page that hosts shows a **Room XXXX · copy invite link** button:
`/play/?join=XXXX` opens the page and joins that room.

As in the apps, online play starts and ends by starting the app again. Here that reloads the page, after its files
are saved.

**Crossplay.** WebAssembly's floating point is IEEE without fused multiply-add or relaxed instructions, and the build
uses no SIMD, no fast math and `-ffp-contract=off`, as every build does. So the page computes the same game, bit for
bit, as the PC and the Quest. Check it as for the Quest:

```
python scripts/crossplay_check.py --web
```

This runs PC x64 host to wasm32 guest and back, and save states both ways. `m2nettest` and `m2statetest` are built
for Node in the web build's folder.

## How the code splits

| Where | What |
|---|---|
| `src/flat/web/main_web.c` | The front end: the WebGL 2 canvas, `requestAnimationFrame`, mouse, keys, touch, pads, gyro; `flat_os_*` |
| `src/platform/web/platform_web.c` | `platform.h`: the log, sound out and the microphone (rings in shared memory an AudioWorklet reads and writes); files and threads are `posix.c`'s |
| `src/net/net_sock_web.c` | UDP over WebSockets (above) |
| `src/flat/web/shell/` | The page: `index.html`, `app.js` (loading, the ROM set, IndexedDB, Web Audio, WebSockets, rumble, WebHID, crash reports), `audio-worklet.js`, `style.css` |
| `cmake/flat_web.cmake` | The module: `hotdvr.js` and `hotdvr.wasm` (wasm32, threads, memory growth to 2 GB, WebGL 2, IDBFS) |
| `scripts/build_web.py`, `scripts/serve_web.py` | Build (emsdk: `EMSDK` or `~/emsdk`); serve locally with the site's `_headers` and a bridge |
| `tools/web/udp_bridge.py` | The bridge (standard library only) |

The files folder is `/data`, an IndexedDB file system. The page saves it every 5 seconds, when it is hidden and when
it closes: settings, scores, the ROM set and its images.

## Crash reports

When the module traps or aborts, the page sends a report like the other apps' (`platform: "web"`) to the site's
`/v1/reports`, if SYSTEM > Crash reports is on. The page reads that setting from the module's memory. The report holds
the trap's message, the WebAssembly stack and the log's last 200 lines. The module keeps its function names
(`--profiling-funcs`), so frames read `at hotdvr.wasm+0x1234 (function)` with no symbol files needed. The build id is
the first 32 hex digits of `hotdvr.wasm`'s SHA-256 (`build.js`). A report that couldn't be sent is sent again at the
next start.

## Deploying

```
python scripts/build_web.py --site --bridge wss://bridge.example/udp
cd tools/vr/crash-relay && npm run deploy
```

`--site` copies the build into `site/public/play/` (git-ignored). The site's Worker serves it with the `/play/*` rules
in `site/public/_headers`: cross-origin isolation, a CSP with `'wasm-unsafe-eval'` and `wss:`, and a
Permissions-Policy for the microphone, pads, WebHID and motion sensors. `hotdvr.wasm` is about 14 MB, under the
static assets' 25 MiB limit per file. `--zip` makes `HOTDVR-<version>-web.zip` for hosting anywhere else; that server
must send the same two COOP and COEP headers.
