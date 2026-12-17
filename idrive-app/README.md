# CarPlay Cluster — the iDrive settings page

An iDrive page (RHMI PluginApp, `libCarPlayCluster.so`, runs inside `HmiMain3D`) under **My Vehicle** that switches the
cluster arrows' features on and off, live, and shows whether the service is working.

![The settings page](../docs/media/idrive-settings-menu.jpg)

| row | key in `menu.conf` | default |
|---|---|---|
| Arrows on the cluster | `CP_ARROWS` | on |
| Next maneuver ("then…") | `CP_THEN` | on |
| Lane guidance | `CP_LANES` | on |
| Lanes: mirrored | `CP_LANE_MIRROR` | off |
| Lanes: reverse order | `CP_LANE_REVERSE` | off |
| Exact turn angle (slight / sharp from the exit angle) | `CP_EXIT_ANGLE` | on |
| Yield to BMW navigation | `CP_YIELD_BMW` | on |

The page writes `/var/local/data/CarPlayCluster/menu.conf` (`KEY=0|1`); the shim and `carplay-kombi` re-read it within a
second — no restart. Status rows come from `/tmp/carplay-kombi.status`. The page opens no sockets and polls only while
it is on screen. Texts: Russian / Ukrainian, English for every other iDrive language.

## Build and install

```sh
TC=/path/to/arm-buildroot-linux-gnueabihf-g++ sh tools/build_plugin.sh      # host test, then build/CarPlayCluster.tar
```

The plugin links against stand-ins of iDrive's `libAppFramework.A.so` / `libCoreFramework.A.so`
(`tools/stub_framework.cpp`); on the car the HMI's own libraries are used. Built with the C++98 ABI and glibc ≤ 2.15
symbols for the head unit's older runtime.

On the head unit: copy `CarPlayCluster.tar` to `/tmp`, unpack, `sh install.sh`, then reboot the head unit (iDrive
loads plugins only at start-up). `install.sh` first asks the head unit's own loader whether every library and symbol
is there and writes nothing if not; it makes `/` writable only for the copy. A unit that never had a plugin has no
`/opt/hmi/data/ro/Plugins` folder — `install.sh` creates it. Remove with `sh uninstall.sh` (`purge` also drops the
settings).

Checked on a G21 EntryNav2, firmware `EntryEvo_ID5_2403` (framework md5 `2cbd3936…` / `0d594611…`).

Based on cerary's [mini-entrynav2-carplay-hud](https://github.com/cerary/mini-entrynav2-carplay-hud) plugin app — see
the Required Notice in the source files. PolyForm Noncommercial 1.0.0.
