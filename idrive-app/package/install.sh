#!/bin/sh
# Installs the CarPlayCluster iDrive settings page (an RHMI PluginApp) on an EntryNav2 head unit.
# Usage, on the head unit: cd /tmp/CarPlayCluster && sh install.sh
#
# Required Notice: Copyright (c) 2026 cerary (https://github.com/cerary/mini-entrynav2-carplay-hud)
#   Adapted from cerary's plugin-app/package/install.sh (PolyForm Noncommercial 1.0.0).
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#
# It checks the package (FILES: sizes), asks the head unit's own loader whether every library and symbol the plugin
# needs is there (nothing is written if not), then copies the plugin with / writable only for the copy. It restarts
# nothing: iDrive loads plugins when it starts, so reboot the head unit afterwards.
APP=CarPlayCluster
LIB=lib$APP.so
DATA=/var/local/data/$APP
ROOT=${CPC_ROOT:-}
HMI=/opt/hmi
DEST=$ROOT$HMI/data/ro/Plugins/$APP

say() { echo "install: $*"; }
die() { echo "install: ERROR: $*" >&2; exit 1; }

case "$0" in */*) here=${0%/*} ;; *) here=. ;; esac
here=$(cd "$here" && pwd)
fsize() { set -- $(ls -l "$1" 2>/dev/null); echo "${5:-}"; }
rw() { mount -o remount,rw /; }
ro() { mount -o remount,ro /; }
if [ -n "$ROOT" ]; then rw() { :; }; ro() { :; }; fi

[ -d "$ROOT$HMI/lib" ] || die "$HMI/lib is missing: is this an EntryNav2 head unit?"
[ -d "$ROOT$HMI/data/ro" ] || die "$HMI/data/ro is missing: is this an EntryNav2 head unit?"
# A unit that never had a plugin has no Plugins folder (seen on firmware ID5_2403, 2026-12-17); HmiMain3D still scans
# <ro>/Plugins at start-up, so the folder is created below together with ours.
[ -d "$ROOT$HMI/data/ro/Plugins" ] || say "$HMI/data/ro/Plugins is missing: it will be created"
[ -f "$here/FILES" ] || die "$here/FILES is missing"

names=""
n=0
while read -r size name rest; do
    [ -n "$name" ] || continue
    [ -f "$here/$name" ] || die "$name is missing from the package"
    got=$(fsize "$here/$name")
    [ "$got" = "$size" ] || die "$name has $got bytes instead of $size"
    names="$names $name"
    n=$((n + 1))
done < "$here/FILES"
case " $names " in *" $LIB "*) ;; *) die "FILES does not list $LIB" ;; esac
say "package OK: $n files"

if [ -z "$ROOT" ] && [ -x /lib/ld-linux-armhf.so.3 ]; then
    missing=$(LD_TRACE_LOADED_OBJECTS=1 LD_WARN=yes LD_BIND_NOW=yes \
        LD_LIBRARY_PATH=/usr/local/lib:/opt/hmi/lib:/usr/lib:/lib \
        /lib/ld-linux-armhf.so.3 "$here/$LIB" 2>&1 | grep -E 'not found|undefined symbol')
    [ -z "$missing" ] || die "the head unit lacks what the plugin needs:
$missing"
    say "libraries and symbols OK"
fi

rw || die "cannot remount / read-write"
trap 'ro' 0
mkdir -p "$DEST" || die "cannot create $DEST"
chmod 755 "$ROOT$HMI/data/ro/Plugins" "$DEST" || die "cannot chmod the plugin folders"
rm -f "$DEST"/*
for name in $names; do
    cp "$here/$name" "$DEST/$name" || die "cannot copy $name"
done
chmod 755 "$DEST/$LIB" || die "cannot chmod $LIB"
sync
for name in $names; do
    [ "$(fsize "$DEST/$name")" = "$(fsize "$here/$name")" ] || die "$DEST/$name was not copied whole"
done
trap - 0
ro || say "WARN: could not remount / read-only; a reboot restores it"

[ -f "$ROOT$DATA/app-guard" ] && rm -f "$ROOT$DATA/app-guard" && say "crash guard reset"
[ -f "$ROOT$DATA/app.disable" ] && say "note: $DATA/app.disable exists - remove it to enable the page"
say "installed $n files into $HMI/data/ro/Plugins/$APP; reboot the head unit to load it"
