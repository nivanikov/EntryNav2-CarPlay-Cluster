#!/bin/sh
# Removes the CarPlayCluster iDrive page. Settings in /var/local/data/CarPlayCluster stay unless "purge" is given
# (without menu.conf the shim and carplay-kombi fall back to cpshim.conf and their defaults).
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
APP=CarPlayCluster
DEST=${CPC_ROOT:-}/opt/hmi/data/ro/Plugins/$APP
DATA=${CPC_ROOT:-}/var/local/data/$APP
[ -d "$DEST" ] || { echo "uninstall: $DEST is not there"; exit 0; }
if [ -z "${CPC_ROOT:-}" ]; then mount -o remount,rw / || { echo "uninstall: ERROR: cannot remount / rw" >&2; exit 1; }; fi
rm -rf "$DEST"
sync
if [ -z "${CPC_ROOT:-}" ]; then mount -o remount,ro / || echo "uninstall: WARN: / stays rw until reboot"; fi
[ "${1:-}" = purge ] && rm -rf "$DATA" && echo "uninstall: settings removed"
echo "uninstall: removed $DEST; reboot the head unit"
