# EntryNav2 CarPlay Cluster

Turn-by-turn maneuver arrows from **Apple CarPlay** on the **instrument cluster** of a BMW with the EntryNav2
(EntryEvo, Cinemo) head unit — where the stock software shows nothing from CarPlay between the dials.

When you navigate with an iPhone over CarPlay (Apple Maps, Google Maps, Waze…), the next-maneuver arrow, the distance
to it and the street name appear on the cluster (DKOMBI2), live from the phone — the slot normally reserved for the
car's built-in navigation.

> Status: working on a BMW G21 (B47) with EntryNav2 + DKOMBI2 and no head-up display. Direction + distance + street,
> the "then…" arrow and lane guidance are live from the phone and persist across reboots; an iDrive page under
> **My Vehicle** switches the features on and off.

![CarPlay maneuver arrow on the EntryNav2 instrument cluster](docs/media/cluster-demo.jpg)

*A roundabout maneuver — "Съезд 2 - Центральный бул." at 150 m — on the instrument cluster, driven live from the
iPhone, with the CarPlay map on the centre screen.*

![Straight on, then turn right](docs/media/cluster-then-arrow.jpg)

*"Follow the route" 10 m, then a right turn: the secondary ("then…") arrow on the left of the maneuver box.*

| | |
|---|---|
| ![CarPlay Cluster under My Vehicle](docs/media/idrive-my-vehicle.jpg) | ![The settings page](docs/media/idrive-settings-menu.jpg) |
| *My Vehicle → CarPlay на приборке, with the live status on the right* | *The settings, applied within a second* |

## How it works

```
iPhone ──CarPlay / iAP2──▶ CARPLAY process ──▶ rgd shim (LD_PRELOAD) ──UDP 127.0.0.1:42042──▶ carplay-kombi ──SOME/IP──▶ instrument cluster
                           (stock, Cinemo)      (this repo)                                    (forwarder)              (DKOMBI2)
```

Three parts:

1. **rgd shim** (`rgd/`, this repo) — an `LD_PRELOAD` library injected into the head unit's stock `CARPLAY` process
   (Cinemo iAP2 stack). It (a) declares an iAP2 *Route Guidance Display* component so the phone starts sending
   guidance, (b) subscribes to route-guidance updates, (c) parses the iAP2 `0x52xx` messages
   (Start / Update / Maneuver / Lanes), and (d) emits a tiny UDP datagram to the forwarder. It is defensive: a bounded
   crash-counter stops it re-subscribing after repeated boot-crashes, so it can never loop the car — CarPlay keeps
   working, with or without arrows.
2. **carplay-kombi** (`kombi/`) — the forwarder that turns a datagram into SOME/IP cluster guidance. It is built on
   the cluster code of the sibling project
   **[EntryNav2-Android-Auto](https://github.com/Jiraiya43/EntryNav2-Android-Auto)**: `kombi/` holds our service and a
   patch to that project's tag `v0.12.1-rc.4` — see [`kombi/README.md`](kombi/README.md). It steps aside while BMW
   navigation is guiding, finds the cluster's port from its SOME/IP-SD announcement and writes a status line.
3. **CarPlay Cluster iDrive page** (`idrive-app/`) — settings under **My Vehicle**: arrows, "then…", lanes (+ mirror /
   reverse), exact turn angle, yield to BMW navigation. See [`idrive-app/README.md`](idrive-app/README.md).

### The datagram contract

`carplay-kombi` listens on `127.0.0.1:42042` and parses `;`-separated single-letter keys:

| key | meaning |
|---|---|
| `G` | guiding, `0`/`1` (1 = a route is active) |
| `T` | Android Auto maneuver type (the shim translates Apple `CPManeuverType` → this with `rgd_apple_to_aa_type`, since the forwarder's cluster table is Android Auto's; the forwarder then maps it to an arrow) |
| `U` | display unit (`1` = metres, `3` = km, tenths) |
| `M` | distance to the maneuver, in metres |
| `D` | distance text to display (e.g. `300`, `1.2`) |
| `R` | road / street name |
| `C` | *(optional)* cue text |
| `E` | *(optional)* roundabout exit number |
| `N` | *(optional)* the next ("then…") maneuver's Android Auto type, for the cluster's secondary arrow |
| `L` | *(optional)* lanes left → right, `,` between lanes, each lane's directions as shape digits `0`–`9`, `!` before the one to take |

Example: `G=1;T=1;U=1;M=280;D=300;R=Hauptstrasse`

See [`docs/maneuver-decode.md`](docs/maneuver-decode.md) for how the Apple maneuver types map to cluster arrows.

## Build & test

The iAP2 parser has host unit tests — no car and no cross-toolchain needed:

```sh
cd rgd && make test
```

The shim itself (`rgd_shim.c` → `carplay-shim.so`) is cross-compiled with the head unit's armhf toolchain and loaded on
the car; it is not built here:

```sh
arm-buildroot-linux-gnueabihf-gcc -shared -fPIC -O2 -Wall -march=armv7-a -mfpu=neon -mfloat-abi=hard \
    rgd/rgd_shim.c rgd/iap2_rgd.c -ldl -lpthread -o carplay-shim.so
```

`carplay-kombi`: [`kombi/README.md`](kombi/README.md). The iDrive page: [`idrive-app/README.md`](idrive-app/README.md).

## Install on the car

The head unit is reached over its ENET (OBD-to-Ethernet) cable by SSH. The root password is **never stored in this
repo** — the scripts read it from `$HU_PW` or a git-ignored `.secrets/hu-password.txt`:

```sh
export HU_HOST=169.254.1.0     # your car's ENET address
export HU_PW='…'               # the head unit root password (or put it in .secrets/hu-password.txt)
```

- **Try it (transient, auto-reverts):** `python deploy_sub.py` — uploads the shim, restarts CARPLAY under it, verifies
  it stays up, and auto-reverts to stock if anything is wrong. A reboot wipes it (tmpfs), so it can never get stuck.
- **Make it permanent (survives reboot):** see [`persist/README-persist.md`](persist/README-persist.md) — an AUFS
  update-layer that loads the shim automatically at every boot, with a one-command rollback.
- **Recover:** `python recover.py` (black-screen rescue) · `python kstock.py` (force back to stock).
- **Tune without a restart:** `python cpconf.py KEY=VALUE …` hot-reloads the shim's config (no CARPLAY restart, no
  iPhone unpair) — or use the iDrive page.
- **Watch it live, nothing written on the car:** `python cptap.py` prints what the shim receives from the phone and
  sends to the cluster (maneuvers with their exit angle, lanes, "then…"). `python video_probe.py` is a read-only probe
  of the head unit's video outputs and the SOME/IP services on the wire.

Safety baked in: graceful `SIGTERM` only (never `kill -9`), single-instance deploy, never interrupt a restart
mid-cycle, and a reboot always falls back to stock.

## Roadmap

- **Junction picture on the cluster.** BMW navigation shows a 460×237 picture of the junction on the cluster as it
  nears a turn. It is not video: the head unit sends the cluster a bitmap over the same guidance service (format in
  [`docs/someip-cluster.md`](docs/someip-cluster.md#junction-picture-bitmap)). Next: draw such a picture from the
  phone's junction angles.
- **The CarPlay map on the cluster** — an experiment on top of that: the EntryNav2 has a single video output (its own
  screen), so it would have to be frames sent as pictures.

## Security & secrets

See [`SECURITY.md`](SECURITY.md). The password is not handled by this project beyond reading it from your environment;
`tools/verify_repo.py` (wired as a pre-push hook) refuses to push any commit that contains it, a compiled binary or a
file over 1 MB. Enable the hook once:

```sh
git config core.hooksPath .githooks
```

## Disclaimer

Independent, non-commercial interoperability project. **Not affiliated with or endorsed by BMW, Apple or Cinemo.**
Reverse-engineering here is for interoperability with hardware you own. Modifying a car's head unit carries risk; use
at your own risk, with no warranty. Licensed under **PolyForm Noncommercial 1.0.0** — see [`LICENSE.md`](LICENSE.md).
