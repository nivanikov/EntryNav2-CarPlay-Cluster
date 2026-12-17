# Cluster guidance SOME/IP protocol (DKOMBI2) — reverse-engineering notes

Decoded from a factory-navigation capture (`stocknav_log.py` → `someip_decode.py`). This is what the head unit sends to
the instrument cluster to draw guidance. carplay-kombi already speaks a subset of it (`kombi_graph.cpp`); these notes
fill in what it does **not** yet do (the secondary "then…" maneuver and the lane/junction graphic).

## Transport

- Cluster guidance server: **`160.48.199.96:30502`** (TCP), SOME/IP **service `0xb006`**, instance handle **`0xC8`**.
- Service discovery / keepalive on UDP `:30490` (`svc 0xffff meth 0x8100`), magic-cookie `svc 0xffff meth 0x0000`.
- carplay-kombi connects here as a client and renders the same way (so our path is the factory path).

## Methods (what each carries)

| method | carplay-kombi name | carries |
|---|---|---|
| `0x0003` | `kTextMethod` | `ric_setResource`: TEXT model[3] — road / street name (UTF-16); IMAGE model[11] — the junction picture (below) |
| `0x0004` | | `ric_initialize`: apply what was sent (after each batch) |
| `0x0008` | | `ric_disposeResource`: `handle | resource id` (drops an old picture) |
| `0x0009` | `kRouteMethod` | DESTINATION model[17] (car position, distance counts down), STATE model[33], model[30] |
| `0x000A` | `kManeuverMethod` | the maneuver: DESCRIPTION model[15], DISTANCE model[29], geometry model[34] |
| `0x000B` | `kGuidingMethod` | model[7] — guiding/junction container |
| **`0x000C`** | **(not handled!)** | **model[32] — the MANEUVER LIST (ordered refs to the description models)** |
| `0x000E` | (not handled) | model[40] |
| `0x0010` | `kLaneMethod` | lane models (`setLaneGuidingData`) — kombi builds these, but see Lanes below |

## Model framing

Each model body starts: `handle(4=000000c8) | modelId(4) | type(1) | length(4=body after modelAt) | ... | modelAt@17:
modelId echo + type echo | fields`. (kombi_graph.cpp: `kModelIdAt=4, kModelTypeAt=8, kLengthAt=9, kModelAt=17,
kTypeEchoAt=21, kManeuverAt=23`.) The low byte of `modelId` is the **instance index** (0 = current maneuver, 1/2 = the
following ones).

## The secondary maneuver (issue #2)

The DESCRIPTION model[15] (method `0x000A`) ties a maneuver's parts together by **referencing other model ids**:
`… 27000000 22000000 07000000 1d000000` = refs to model `0x27`(method 0x000E), `0x22`=34 (geometry), `0x07`=7 (guiding),
`0x1d`=29 (distance).

The **maneuver-list model[32] (method `0x000C`)** lists the description models in order and **reorders them as you
progress**: captured instances were `[0f00,0f01,0f02] → [0f01,0f02,0f00] → [0f02,0f00,…]`. **The first entry is the
current maneuver, the second is the "then…" (secondary) maneuver the cluster previews.**

carplay-kombi keeps only maneuver index 0 (`kombi_graph.cpp:389`) and never rebuilds the `0x000C` list, so the
secondary arrow stays exactly as captured in the template → a **stale, unchanging arrow** (the reported bug).

**Fix path:** carplay-kombi must own the `0x000C` maneuver list. Minimum (blank the stale arrow): emit a list with only
the current maneuver. Full (#2): also build a maneuver index-1 (description[15] + geometry[34]) from the **next**
maneuver (the shim already parses it and logs `NEXT`), and put it second in the list. The geometry model[34] holds f64
values = the arrow shape; the description references it.

## Lanes / junction graphic

The factory can draw a full lane/junction diagram on the cluster (observed on-car). In the captured drive there was
**no LANE model** (no lane junction was driven), so the exact lane-model format is still to be captured. kombi expects
lane models on method **`0x0010`**, but the factory stream here used `0x000B`/`0x000C` for the maneuver-list/guiding —
**to confirm the lane method and format, capture a stock drive through a junction that shows lanes** (`stocknav_log.py
--capture`) and decode the `0x000B`/`0x0010` models.

## Junction picture (bitmap)

The junction "map" BMW navigation shows on the cluster as it nears a turn (grey streets, the white route with its
arrow, blue nodes, roundabouts) is **a picture the head unit renders and sends**, not video and not vector data. Six of
them are in the 2026-11-22 capture, 11–31 KB each. The order, all on `0xb006`:

1. `0x0008` disposeResource `000000c8 0b00000i` — the previous picture of that slot;
2. `0x0003` setResource, model type **11**, id `0x0B00000i` (`i` = 0 for the current maneuver, 1 for the next);
3. `0x000B` setGuidingData, model[7], whose body refers to `0b00000i` (`ffffffff` = no picture);
4. `0x0004` initialize.

Image model body: the usual framing to `modelAt@17` (id echo, type echo `0b`), then `u16 width` @22 (460),
`u16 height` @24 (237), `u32 length` @26, and from @30 the pixels, run-length coded, 4 bytes each **A, R, G, B**:

```
c = next byte
c & 0x80  ->  (c & 0x7f) copies of the next pixel
else      ->  c literal pixels follow
```

Decoding the six gives exactly 460 × 237 pixels each with every byte used. So the cluster draws any 460×237 picture it
is sent — the way to a junction picture (or more) for CarPlay. `someip_decode.py <pcap> --images <dir>` writes them
as PNG (needs Pillow).

## Display sink `0xB009`

The cluster also offers `0xB009` (DisplaySink, `:30503`); BMW navigation keeps it connected, but in the capture it
carries only SOME/IP magic cookies. On NBT Evo, NBT-AAD uses it as the control side of a cluster video picture whose
pixels travel over a second video cable; the EntryNav2 has one video output (its own screen: one DRM connector, one
LayerManager screen 1280×480, no serializer on I²C), so there is no video path to the cluster here.

## Tools

- `someip_decode.py <pcap> --to-only` — reassembles the TCP stream to the cluster and lists the models;
  `--images <dir>` also saves every junction picture as PNG.
- `python someip_decode.py <pcap> --to-only --payload | grep "svc=0xb006 meth=0x000c"` — the maneuver list over time.
