#!/usr/bin/env python3
"""READ-ONLY probe for the car: can the EntryNav2 head unit send a picture (a map) to the cluster at all?

Answers, without changing anything on the head unit:
  1. video outputs Linux sees: DRM connectors (status/modes/enabled), framebuffers, APIX/FPD-link devices;
  2. the startup manager's flags (/tmp/startup-mgr: APIX2 ...), LayerManager screens/layers if the tool exists;
  3. which SOME/IP services the cluster announces (carplay-kombi --sd-list): 0xB009 would be the display sink NBT-AAD
     streams its map to on NBT Evo; on EntryNav2 nobody has seen it yet;
  4. which libraries/processes on the unit mention a cluster video path.
Output goes to the screen and to video_probe-<time>.log here on the PC. Run: python video_probe.py
"""
import datetime
import os
import sys

import paramiko

REPO = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, REPO)
from huauth import hu_password  # noqa: E402

HOST = os.environ.get("HU_HOST", "169.254.1.0")
KOMBI = "/opt/app/cisu/cpshim/carplay-kombi"
log_lines = []


def out(s=""):
    print(s)
    log_lines.append(s)


def main():
    c = paramiko.SSHClient()
    c.set_missing_host_key_policy(paramiko.AutoAddPolicy())
    c.connect(HOST, 22, "root", hu_password(), timeout=12, allow_agent=False, look_for_keys=False, banner_timeout=16)

    def run(title, cmd, t=60):
        out(f"\n===== {title}")
        _, o, e = c.exec_command(cmd, timeout=t)
        txt = (o.read() + e.read()).decode("utf-8", "replace").rstrip()
        out(txt if txt else "(nothing)")

    run("DRM connectors", "for d in /sys/class/drm/card*-*; do [ -d \"$d\" ] || continue; "
        "echo \"$d status=$(cat $d/status 2>/dev/null) enabled=$(cat $d/enabled 2>/dev/null) "
        "modes=$(cat $d/modes 2>/dev/null | tr '\\n' ' ')\"; done; ls /sys/class/drm 2>&1")
    run("framebuffers", "for f in /sys/class/graphics/fb*; do echo \"$f name=$(cat $f/name 2>/dev/null) "
        "size=$(cat $f/virtual_size 2>/dev/null) mode=$(cat $f/modes 2>/dev/null | head -n 1)\"; done")
    run("omapdss / displays", "ls /sys/devices/platform/omapdss 2>/dev/null; for d in /sys/devices/platform/omapdss/display*; do "
        "[ -d \"$d\" ] && echo \"$d name=$(cat $d/name 2>/dev/null) enabled=$(cat $d/enabled 2>/dev/null) "
        "timings=$(cat $d/timings 2>/dev/null)\"; done; "
        "for m in /sys/devices/platform/omapdss/manager*; do [ -d \"$m\" ] && echo \"$m name=$(cat $m/name 2>/dev/null) "
        "display=$(cat $m/display 2>/dev/null)\"; done")
    run("video-ish devices", "ls -l /dev | grep -iE 'fb|apix|video|dri|gmsl|fpd|lvds|inic|serdes' | cut -c1-120")
    run("i2c devices (serializers show up here)", "for d in /sys/bus/i2c/devices/*; do n=$(cat $d/name 2>/dev/null); "
        "[ -n \"$n\" ] && echo \"$d $n\"; done 2>/dev/null | head -n 60")
    run("startup-manager flags", "ls -la /tmp/startup-mgr 2>&1 | head -n 60")
    run("LayerManager", "for t in LayerManagerControl ilmControl; do command -v $t; done; "
        "LayerManagerControl get screens 2>&1 | head -n 20; LayerManagerControl get layers 2>&1 | head -n 40")
    run("processes: video/display/cluster", "ps w | grep -iE 'kombi|cluster|display|weston|layer|video|pip|apix|ivi' "
        "| grep -v grep | cut -c1-160")
    run("kernel messages about displays/APIX", "dmesg 2>/dev/null | grep -iE 'apix|inap|omapdss|dss|hdmi|lvds|fpd|"
        "serdes|display' | tail -40")
    run("files named like a cluster video path", "find /opt /etc /usr/lib /lib -maxdepth 5 \\( -iname '*apix*' "
        "-o -iname '*kombi*' -o -iname '*cluster*' -o -iname '*pip*' -o -iname '*displaysink*' \\) 2>/dev/null | head -n 60",
        t=200)
    run("SOME/IP services on the wire (30 s, read-only; needs the new carplay-kombi)",
        f"[ -x {KOMBI} ] || {{ echo 'no carplay-kombi'; exit 0; }}; ln -sf {KOMBI} /tmp/cpsd && "
        f"/tmp/cpsd --sd-list 30; rm -f /tmp/cpsd", t=60)
    c.close()

    stamp = datetime.datetime.now().strftime("%Y%m%d-%H%M%S")
    path = os.path.join(REPO, f"video_probe-{stamp}.log")
    with open(path, "w", encoding="utf-8") as f:
        f.write("\n".join(log_lines) + "\n")
    out(f"\nsaved {path}")
    out("Also ask in the car: does the BMW navigation itself ever show a MAP on the cluster (not only arrows)?")


if __name__ == "__main__":
    main()
