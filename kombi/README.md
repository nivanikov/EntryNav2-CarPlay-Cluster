# carplay-kombi — the forwarder to the cluster

`carplay-kombi` receives the shim's datagrams on `127.0.0.1:42042` and draws them on the instrument cluster (DKOMBI2)
over SOME/IP (guidance service `0xB006`, see [`../docs/someip-cluster.md`](../docs/someip-cluster.md)).

It is built on the cluster code of **[EntryNav2-Android-Auto](https://github.com/Jiraiya43/EntryNav2-Android-Auto)** by
Jiraiya43 (`platform/`: route graph, guidance state machine, SOME/IP client). This folder holds only what is ours:

| file | what |
|---|---|
| `carplay/carplay_main.cpp` | the service: datagram parser, settings, status line, `--tap`, `--sd-list` |
| `carplay/mini_dbus.cpp/.hpp` | a minimal D-Bus client: asks iDrive whether **BMW navigation** is guiding |
| `carplay/test_mini_dbus.cpp` | its test against a real `dbus-daemon` |
| `carplay/build.sh` | static ARM (musl) build |
| `upstream-v0.12.1-rc.4.patch` | our changes to Jiraiya43's `platform/` and tests, against tag `v0.12.1-rc.4` |

The patch adds: the "then…" (secondary) arrow (`ClusterManeuver::secondDirection`, hidden when the phone sends no next
maneuver, the graph sent again when only it changes), `ClusterLink::setPort`, and `kombi_offer` / `ipv4_udp.hpp`
(read-only SOME/IP-SD reading, taken from a later EntryNav2-AA release) so the cluster port comes from its own
announcement. The lane row itself is upstream's; `carplay_main.cpp` fills it from the shim's `L=`.

## Build

```sh
git clone https://github.com/Jiraiya43/EntryNav2-Android-Auto kombi-src
cd kombi-src && git checkout v0.12.1-rc.4
git apply ../kombi/upstream-v0.12.1-rc.4.patch
cp -r ../kombi/carplay .
TC=/path/to/arm-buildroot-linux-musleabihf-g++ sh carplay/build.sh     # -> carplay/carplay-kombi
```

Host tests: the upstream `tests/test_kombi_*.cpp` (the patch extends `test_kombi_guide.cpp`) and
`carplay/test_mini_dbus.cpp` (needs `dbus-daemon`; `TEST_DBUS_SOCKET=<socket>`).

## What it does besides the arrow

- **Yields to BMW navigation.** While iDrive's own route guidance is active it stops writing to the cluster (no
  cancel, so the factory arrow stays), and takes over again when it ends. It asks iDrive over D-Bus
  (`/tmp/session_bus_socket`). `CP_YIELD_BMW=0` turns it off.
- **Cluster port from SOME/IP-SD.** It reads the cluster's offer of `0xB006` (UDP 30490, read-only) for the port; where
  reading is not permitted it keeps the default `30502` (`CP_KOMBI_PORT`).
- **Settings, live.** `/var/local/data/CarPlayCluster/menu.conf` (written by the iDrive page) then `/var/local/cpshim.conf`
  then the environment, re-read once a second: `CP_ARROWS`, `CP_LANES`, `CP_YIELD_BMW`, …
- **Status line** in `/tmp/carplay-kombi.status` (tmpfs) for the iDrive page, e.g.
  `arrows=on port=30502 bmw=idle guiding=1 shown=1`.
- **Debug without writing to disk:** `carplay-kombi --tap [raw]` prints the shim's per-message lines (UDP 42043, sent
  only while `/tmp/cpshim.tap` exists) — or run `python cptap.py` from the PC. `--sd-list [s]` lists every SOME/IP-SD
  entry on the wire.

License: PolyForm Noncommercial 1.0.0 (ours and Jiraiya43's alike); keep the copyright lines of the upstream files.
