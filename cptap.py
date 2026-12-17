#!/usr/bin/env python3
"""Live debug of the CarPlay arrows with NOTHING written on the head unit.

Runs `carplay-kombi --tap` on the head unit (as /tmp/cptap, so the wrapper's `pidof carplay-kombi` never mistakes it for
the service). While it runs, /tmp/cpshim.tap (tmpfs) exists and the shim sends its per-message lines -- maneuvers with
their exit angle, lanes, "then...", the feed to the cluster -- as UDP to 127.0.0.1:42043; the tap prints them, plus
carplay-kombi's status line when it changes. Everything is saved here on the PC: cptap-<time>.log.

    python cptap.py          decoded lines
    python cptap.py raw      + every TLV of 0x5201/0x5202/0x5204 in hex

Ctrl-C ends it; the SSH pty closing sends SIGHUP, the tap removes the marker and the shim goes quiet again.
"""
import datetime
import os
import sys
import time

import paramiko

REPO = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, REPO)
from huauth import hu_password  # noqa: E402

HOST = os.environ.get("HU_HOST", "169.254.1.0")
KOMBI = "/opt/app/cisu/cpshim/carplay-kombi"


def main():
    raw = len(sys.argv) > 1 and sys.argv[1] == "raw"
    c = paramiko.SSHClient()
    c.set_missing_host_key_policy(paramiko.AutoAddPolicy())
    c.connect(HOST, 22, "root", hu_password(), timeout=12, allow_agent=False, look_for_keys=False, banner_timeout=16)
    ch = c.get_transport().open_session()
    ch.get_pty()
    ch.exec_command(f"ln -sf {KOMBI} /tmp/cptap && exec /tmp/cptap{' raw' if raw else ''}")
    path = os.path.join(REPO, f"cptap-{datetime.datetime.now():%Y%m%d-%H%M%S}.log")
    print(f"tap on {HOST}, saving to {path}; Ctrl-C to stop")
    buf = b""
    with open(path, "w", encoding="utf-8") as f:
        try:
            while not ch.exit_status_ready() or ch.recv_ready():
                if ch.recv_ready():
                    buf += ch.recv(65536)
                    *lines, buf = buf.split(b"\n")
                    for ln in lines:
                        s = ln.decode("utf-8", "replace").rstrip("\r")
                        print(s)
                        f.write(s + "\n")
                    f.flush()
                else:
                    time.sleep(0.05)
        except KeyboardInterrupt:
            print("\nstopping")
        finally:
            ch.close()
            # belt and braces: the marker must not outlive the tap
            try:
                _, o, _ = c.exec_command("rm -f /tmp/cpshim.tap /tmp/cptap; echo ok", timeout=10)
                o.read()
            except Exception:
                pass
            c.close()
    print(f"saved {path}")


if __name__ == "__main__":
    main()
