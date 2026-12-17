#!/bin/sh
# Builds CarPlayCluster.tar (the iDrive page package) with the head unit's armhf toolchain, and runs the host test.
# Usage: TC=<armhf g++> sh tools/build_plugin.sh [OnlineServices|Custom]
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
set -e
cd "$(dirname "$0")/.."
TC=${TC:-$HOME/entrynav2/tc/gcc/bin/arm-buildroot-linux-gnueabihf-g++}
MENU=${1:-VehicleInformation}
OUT=build
W=$OUT/work
rm -rf "$W" "$OUT/CarPlayCluster" && mkdir -p "$W" "$OUT/CarPlayCluster"

# host test (ASan/UBSan)
g++ -std=gnu++98 -O1 -g -Wall -Wextra -fsanitize=address,undefined -fno-sanitize-recover=all \
    tests/test_cpc_host.cpp -o "$W/test_host"
"$W/test_host"

ARCH="-march=armv7-a -mfpu=neon -mfloat-abi=hard"
"$TC" $ARCH -shared -fPIC -DSTUB_CORE -Wl,-soname,libCoreFramework.A.so tools/stub_framework.cpp -o "$W/libCoreFramework.A.so"
"$TC" $ARCH -shared -fPIC -Wl,-soname,libAppFramework.A.so tools/stub_framework.cpp -L"$W" -lCoreFramework.A \
    -o "$W/libAppFramework.A.so"
"$TC" $ARCH -std=gnu++98 -O2 -Wall -Wextra -Werror -fPIC -g0 -fno-exceptions -fno-rtti \
    -fvisibility=hidden -fvisibility-inlines-hidden -c src/cpc_app.cpp -o "$W/cpc_app.o"
"$TC" $ARCH -shared -Wl,-soname,libCarPlayCluster.so -Wl,-z,defs -Wl,--as-needed "$W/cpc_app.o" \
    -L"$W" -lAppFramework.A -lCoreFramework.A -ldl -lpthread -o "$OUT/CarPlayCluster/libCarPlayCluster.so"
"${TC%g++}strip" --strip-unneeded "$OUT/CarPlayCluster/libCarPlayCluster.so"

python3 tools/make_resources.py "$OUT/CarPlayCluster" --menu "$MENU"
cp package/install.sh package/uninstall.sh "$OUT/CarPlayCluster/"
( cd "$OUT/CarPlayCluster" && for f in libCarPlayCluster.so CarPlayCluster.manifest CarPlayCluster.xml \
      CarPlayCluster_ALL_Texts.zip CarPlayCluster_ALL_Images.zip; do
      echo "$(wc -c < "$f" | tr -d ' ') $f"; done > FILES )
( cd "$OUT" && tar -cf CarPlayCluster.tar CarPlayCluster )
echo "--- exports / imports / versions"
"${TC%g++}readelf" -dW "$OUT/CarPlayCluster/libCarPlayCluster.so" | grep -E 'NEEDED|SONAME'
"${TC%g++}readelf" --dyn-syms -W "$OUT/CarPlayCluster/libCarPlayCluster.so" | awk '$7!="UND" && $5=="GLOBAL"{print "export", $8}'
"${TC%g++}readelf" -VW "$OUT/CarPlayCluster/libCarPlayCluster.so" | grep -oE '(GLIBC|GLIBCXX|CXXABI|GCC)_[0-9.]+' | sort -uV
# the head unit: eglibc 2.15, libstdc++ 6.0.17 (GCC 4.7)
bad=$("${TC%g++}readelf" -VW "$OUT/CarPlayCluster/libCarPlayCluster.so" | grep -oE 'GLIBC_2\.(1[6-9]|[2-9][0-9])|GLIBCXX_3\.4\.(1[89]|[2-9][0-9])|CXXABI_1\.3\.([7-9]|1[0-9])' | sort -u)
[ -z "$bad" ] || { echo "FAIL: needs newer than the head unit has: $bad"; exit 1; }
cat "$OUT/CarPlayCluster/FILES"
md5sum "$OUT/CarPlayCluster.tar"
