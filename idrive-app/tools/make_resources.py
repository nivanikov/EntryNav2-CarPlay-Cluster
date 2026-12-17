#!/usr/bin/env python3
"""RHMI resources of the CarPlayCluster iDrive page: manifest, screen XML, text DB (Russian for "ru", English for the
rest), image DB (the menu row icon). Ids must match src/cpc_app.cpp.

Required Notice: Copyright (c) 2026 cerary (https://github.com/cerary/mini-entrynav2-carplay-hud)
  The file layout follows cerary's plugin-app/toolchain/hud_app_resources.py (PolyForm Noncommercial 1.0.0).
SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""
import argparse
import struct
import xml.etree.ElementTree as ET
import zipfile
import zlib
from pathlib import Path

APP = "CarPlayCluster"
# Unique among the known EntryNav2 plugins: EntryAad 210/32752/200, GaugeApp 211/32751/210, CdsScan 212/32753/212,
# CarPlayHudApp 213/32754/215.
CONNECTOR_ID = 216
FOCUS_ID = 32756
WEIGHT = 220  # after the EntryNav-Apps entries (206-210)
IMAGE_ID = 58001

LANGS = ["de", "en-UK", "en-US", "es-ES", "fr-FR", "it", "pl", "pt", "ru", "tr", "uk", "zh-CN"]
LANG_NAMES = {"ru": "Russian", "uk": "Ukrainian", "de": "Deutsch", "pl": "Polski", "tr": "Turkce", "it": "Italiano",
              "pt": "Portugues", "es-ES": "Espanol", "fr-FR": "Francais", "zh-CN": "Chinese (Simplified)",
              "en-UK": "English (UK)", "en-US": "English (US)"}

# setting key, action, bool model, label text id
SETTINGS = [
    ("CP_ARROWS", 201, 301, 10),
    ("CP_THEN", 202, 302, 11),
    ("CP_LANES", 203, 303, 12),
    ("CP_LANE_MIRROR", 204, 304, 13),
    ("CP_LANE_REVERSE", 205, 305, 14),
    ("CP_EXIT_ANGLE", 206, 306, 15),
    ("CP_YIELD_BMW", 207, 307, 16),
]

TEXT_RU = {
    1: "CarPlay на приборке",
    10: "Стрелки CarPlay на приборке",
    11: "Следующий манёвр (затем...)",
    12: "Полосы движения",
    13: "Полосы: зеркально",
    14: "Полосы: обратный порядок",
    15: "Точный угол поворота",
    16: "Уступать навигации BMW",
    20: "Обновить статус",
    21: "Сбросить настройки",
    30: "Сервис: работает, стрелка на приборке",
    31: "Сервис: работает, стрелки сейчас нет",
    32: "Сервис приборки не запущен",
    33: "Стрелки выключены",
    40: "Навигация BMW ведёт: CarPlay уступает",
    41: "Навигация BMW не ведёт",
    42: "Навигация BMW: нет данных",
    43: "Уступка навигации BMW выключена",
}
TEXT_EN = {
    1: "CarPlay cluster",
    10: "CarPlay arrows on the cluster",
    11: "Next maneuver (then...)",
    12: "Lane guidance",
    13: "Lanes: mirrored",
    14: "Lanes: reversed order",
    15: "Exact turn angle",
    16: "Give way to BMW navigation",
    20: "Refresh status",
    21: "Reset settings",
    30: "Service: running, arrow on the cluster",
    31: "Service: running, no arrow now",
    32: "Cluster service not running",
    33: "Arrows switched off",
    40: "BMW navigation guiding: CarPlay gives way",
    41: "BMW navigation not guiding",
    42: "BMW navigation: no data",
    43: "Give way to BMW navigation: off",
}


def node(parent, tag, **attrs):
    return ET.SubElement(parent, tag, {k: str(v) for k, v in attrs.items()})


def manifest() -> bytes:
    return (
        '<?xml version="1.0" encoding="utf-8"?>\n<plugin>\n'
        f"\t<name>{APP}</name>\n\t<type>App</type>\n\t<file>{{pluginDir}}/{APP}</file>\n"
        "\t<config>\n\t\t<autoStart>yes</autoStart>\n\t\t<dependencies>\n\t\t\t<pluginAppConnector>\n"
        f"\t\t\t\t<type>Etch</type>\n\t\t\t\t<id>{CONNECTOR_ID}</id>\n\t\t\t\t<asyncCallbacks>yes</asyncCallbacks>\n"
        "\t\t\t</pluginAppConnector>\n\t\t</dependencies>\n\t\t<parameters>\n"
        f"\t\t\t<DescFile>{{pluginDir}}/{APP}.xml</DescFile>\n"
        f"\t\t\t<TextDBFile>{{pluginDir}}/{APP}_ALL_Texts.zip</TextDBFile>\n"
        f"\t\t\t<ImageDBFile>{{pluginDir}}/{APP}_ALL_Images.zip</ImageDBFile>\n"
        "\t\t</parameters>\n\t</config>\n</plugin>\n"
    ).encode("utf-8")


def screen_xml(app_type: str) -> bytes:
    t = TEXT_EN
    root = ET.Element("pluginApps")
    if app_type == "VehicleInformation":
        # My Vehicle: placed by weight alone, as the car-verified EntryNav-Apps (WarmDeck 206 ... BoostDeck 210) are
        app = node(root, "pluginApp", applicationType=app_type, applicationWeight=WEIGHT, text=t[1])
    else:
        app = node(root, "pluginApp", applicationType=app_type, applicationWeight=WEIGHT, entryButtonFocusID=FOCUS_ID,
                   insertAfterFocusID=2270, insertStateID=20, text=t[1])
    node(app, "comment")
    props = node(node(app, "entryButton", action=100, id=1, model=400, imageModel=4, previewModel=22), "properties")
    if app_type == "VehicleInformation":
        node(props, "property", id=23, value=2)  # as every EntryNav-Apps My Vehicle entry has

    actions = node(app, "actions")
    node(actions, "hmiAction", id=100, target=10)
    for _, action, _, _ in SETTINGS:
        node(actions, "raAction", id=action)
    node(actions, "raAction", id=241)
    node(actions, "raAction", id=243)

    models = node(app, "models")
    node(models, "imageIdModel", id=4, imageId=IMAGE_ID)
    node(models, "raPreviewModel", id=22, modelType="StatePreview", previewState=10)
    for _, _, bool_model, _ in SETTINGS:
        node(models, "raBoolModel", id=bool_model)
    text_models = [(400, 1)] + [(bm + 100, tid) for _, _, bm, tid in SETTINGS] + [(420, 20), (421, 21),
                                                                                    (510, 42), (511, 42)]
    for mid, tid in text_models:
        node(node(models, "textIdModel", id=mid, textId=tid), "synonyms")
    node(models, "raDataModel", id=501)

    states = node(app, "hmiStates")
    st = node(states, "hmiState", id=10, text=t[1], textModel=400)
    comps = node(st, "components")
    cid = 101
    for _, action, bool_model, tid in SETTINGS:
        node(comps, "checkbox", action=action, id=cid, model=bool_model, text=t[tid], textModel=bool_model + 100)
        cid += 1
    node(comps, "separator", id=120)
    node(comps, "label", id=121, model=510)
    node(comps, "label", id=122, model=511)
    node(comps, "label", id=123, model=501, text="KOMBI")
    node(comps, "separator", id=124)
    node(comps, "button", action=241, id=125, model=420, text=t[20])
    node(comps, "button", action=243, id=126, model=421, text=t[21])

    ET.indent(root, space="  ")
    return ET.tostring(root, encoding="utf-8", xml_declaration=True) + b"\n"


def png(width: int, height: int, pixel) -> bytes:
    """RGBA PNG from pixel(x, y) -> (r, g, b, a)."""
    raw = b"".join(b"\x00" + b"".join(bytes(pixel(x, y)) for x in range(width)) for y in range(height))

    def chunk(kind, data):
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data) & 0xFFFFFFFF)

    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0))
            + chunk(b"IDAT", zlib.compress(raw, 9)) + chunk(b"IEND", b""))


def icon() -> bytes:
    """63x54: a white turn arrow (up, then right) - the cluster's guidance arrow."""
    w, h = 63, 54

    def inside(x, y):
        if 18 <= x <= 28 and 16 <= y <= 50:          # stem
            return True
        if 18 <= x <= 40 and 16 <= y <= 26:          # bar to the right
            return True
        # arrow head pointing right, tip at x=52, centred on y=21
        return 38 <= x <= 52 and abs(y - 21) <= (52 - x) * 0.85
    return png(w, h, lambda x, y: (255, 255, 255, 255) if inside(x, y) else (0, 0, 0, 0))


def write_zip(path: Path, members: dict) -> None:
    with zipfile.ZipFile(path, "w") as z:
        for name in sorted(members):
            info = zipfile.ZipInfo(name)
            info.create_system = 3
            info.external_attr = 0o100644 << 16
            z.writestr(info, members[name], compress_type=zipfile.ZIP_DEFLATED)


def generate(out: Path, app_type: str = "VehicleInformation") -> None:
    out.mkdir(parents=True, exist_ok=True)
    (out / f"{APP}.manifest").write_bytes(manifest())
    (out / f"{APP}.xml").write_bytes(screen_xml(app_type))
    write_zip(out / f"{APP}_ALL_Images.zip", {f"{IMAGE_ID}.png": icon()})
    texts = {}
    for lang in LANGS:
        rows = {100000: LANG_NAMES[lang], **(TEXT_RU if lang in ("ru", "uk") else TEXT_EN)}
        texts[f"{lang}.txt"] = "".join(f"{k}={v}\n" for k, v in sorted(rows.items())).encode("utf-8")
    write_zip(out / f"{APP}_ALL_Texts.zip", texts)


if __name__ == "__main__":
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("output", type=Path)
    ap.add_argument("--menu", default="VehicleInformation", choices=["VehicleInformation", "OnlineServices", "Custom"],
                    help="VehicleInformation: My Vehicle; OnlineServices: ConnectedDrive; Custom: Media after BT audio")
    a = ap.parse_args()
    generate(a.output, a.menu)
