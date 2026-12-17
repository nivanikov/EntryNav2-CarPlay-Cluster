#!/bin/sh
# Build the CarPlay->cluster service as a fully static ARM musl binary for the EntryNav2 head unit.
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
set -e
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
TC="${TC:-$HOME/entrynav2/tc/musl/bin/arm-buildroot-linux-musleabihf-g++}"
cd "$ROOT"
"$TC" -std=gnu++0x -O2 -Wall -Wextra -march=armv7-a -mfpu=neon -mfloat-abi=hard \
  -Iplatform -Icarplay -Icore -Icore/include \
  -static -static-libstdc++ -static-libgcc \
  carplay/carplay_main.cpp \
  platform/kombi_phone.cpp platform/kombi_display.cpp platform/kombi_someip.cpp \
  platform/kombi_graph.cpp platform/kombi_client.cpp platform/kombi_guide.cpp \
  platform/kombi_offer.cpp carplay/mini_dbus.cpp \
  -lpthread -o carplay/carplay-kombi
file carplay/carplay-kombi
