#!/usr/bin/env python3
"""武汉路线冒烟测试：拉一条 OSRM 路线，验证几何/转向指令能否转成 nav.bin。

只用标准库。这里的 OSRM 公网接口仅用于验证流程，正式离线数据要从 OSM PBF
在本地搭 OSRM/GraphHopper 生成（见 docs/map/02 第 10 节）。
"""

import argparse
import json
import math
import os
import struct
import sys
import urllib.request
import zlib

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from navbin import load_route_json, write_nav_bin  # noqa: E402  （同目录模块，格式见 docs/map/02 第 6 节）

URL = (
    "https://router.project-osrm.org/route/v1/driving/"
    "114.3050,30.5930;114.3300,30.6100"
    "?overview=full&geometries=geojson&steps=true"
)
OUT_DIR = os.path.join(os.path.dirname(__file__), "..", "docs", "map")

HINTS = {
    "depart": 0, "arrive": 1, "straight": 2, "continue": 2,
    "slight right": 3, "right": 4, "sharp right": 5, "uturn": 6,
    "slight left": 7, "left": 8, "sharp left": 9,
    "roundabout": 10, "rotary": 10, "merge": 11,
    "on ramp": 12, "off ramp": 13, "fork": 14,
    "new name": 15, "end of road": 16,
}
HINT_CN = {
    0: "出发", 1: "到达", 2: "直行", 3: "稍向右", 4: "右转", 5: "急右转",
    6: "掉头", 7: "稍向左", 8: "左转", 9: "急左转", 10: "环岛", 11: "汇入",
    12: "上匝道", 13: "下匝道", 14: "岔路", 15: "道路改名", 16: "路尽头",
}


def micro(deg):
    return int(round(deg * 1_000_000))


def fetch(url):
    req = urllib.request.Request(url, headers={"User-Agent": "OrbisMapTest/0.1"})
    with urllib.request.urlopen(req, timeout=60) as r:
        return json.loads(r.read().decode("utf-8"))


def hint_code(step):
    m = step["maneuver"]
    key = m["type"]
    if key == "turn":
        key = m.get("modifier", "straight")
    return HINTS.get(key, 2)


def main():
    ap = argparse.ArgumentParser(description="武汉路线冒烟测试")
    ap.add_argument("--url", default=URL, help="OSRM route 接口；本地 OSRM 用 http://localhost:5000/route/v1/driving/...")
    ap.add_argument("--tag", default="wuhan", help="输出文件名前缀，默认 wuhan")
    ap.add_argument("--from-json", metavar="JSON",
                    help="离线模式：读已有的 *_route.json 重生成 nav.bin 与 PNG，不联网")
    args = ap.parse_args()

    if args.from_json:
        pts, step_info = load_route_json(args.from_json)
        os.makedirs(OUT_DIR, exist_ok=True)
        bin_path = os.path.join(OUT_DIR, args.tag + "_nav.bin")
        size = write_nav_bin(bin_path, pts, step_info)
        draw_png(os.path.join(OUT_DIR, args.tag + "_route_preview.png"), pts, step_info)
        print("离线重生成: %d 点 / %d 转向 / nav.bin %d 字节 = 6 + %d×16" %
              (len(pts), len(step_info), size, len(pts)))
        print("输出:", bin_path)
        return

    data = fetch(args.url)
    if data.get("code") != "Ok" or not data.get("routes"):
        raise RuntimeError("OSRM 没返回路线: %s" % data.get("code"))
    route = data["routes"][0]
    # 多途经点会有多条 leg：steps 要拼全，只取 legs[0] 会丢后半段的转向
    steps = []
    for leg in route["legs"]:
        steps.extend(leg["steps"])

    coords = route["geometry"]["coordinates"]
    pts = [(micro(lat), micro(lon)) for lon, lat in coords]

    step_info = []
    for s in steps:
        m = s["maneuver"]
        code = hint_code(s)
        mlon, mlat = m["location"]
        # 用转向点坐标找最近的路线点，得到该提示对应的路点索引
        best = min(range(len(pts)),
                   key=lambda i: abs(pts[i][0] - micro(mlat)) + abs(pts[i][1] - micro(mlon)))
        step_info.append({
            "code": code,
            "hint": HINT_CN[code],
            "name": s.get("name", ""),
            "modifier": m.get("modifier", ""),
            "type": m["type"],
            "distance_m": round(s["distance"], 1),
            "point_index": best,
        })

    os.makedirs(OUT_DIR, exist_ok=True)
    preview = {
        "source": args.url,
        "start": [114.3050, 30.5930],
        "end": [114.3300, 30.6100],
        "distance_m": round(route["distance"], 1),
        "duration_s": round(route["duration"], 1),
        "summary": " / ".join(leg.get("summary", "") for leg in route["legs"]),
        "point_count": len(pts),
        "points_microdeg": pts,
        "steps": step_info,
    }
    json_path = os.path.join(OUT_DIR, args.tag + "_route.json")
    with open(json_path, "w", encoding="utf-8") as f:
        json.dump(preview, f, ensure_ascii=False, indent=1)

    # nav.bin：header 6B + 每点 16B（docs/map/02 第 6 节）
    bin_path = os.path.join(OUT_DIR, args.tag + "_nav.bin")
    size = write_nav_bin(bin_path, pts, step_info)

    draw_png(os.path.join(OUT_DIR, args.tag + "_route_preview.png"), pts, step_info)

    print("路线: %.1f m / %.1f s / %d 个几何点 / %d 个转向" %
          (route["distance"], route["duration"], len(pts), len(steps)))
    print("摘要:", " / ".join(leg.get("summary", "") for leg in route["legs"]))
    for s in step_info[:6]:
        print("  %-6s %-10s %8.1f m  idx=%d" %
              (s["hint"], s["name"] or "-", s["distance_m"], s["point_index"]))
    print("nav.bin: %d 字节 = 6 + %d×16" % (size, len(pts)))
    print("输出:", json_path, bin_path)


def draw_png(path, pts, step_info):
    w = h = 800
    fb = [0x0000] * (w * h)
    lats = [p[0] for p in pts]
    lons = [p[1] for p in pts]
    minlat, maxlat = min(lats), max(lats)
    minlon, maxlon = min(lons), max(lons)
    span = max(maxlat - minlat, maxlon - minlon) or 1
    scale = 700.0 / span
    cx = (minlon + maxlon) / 2
    cy = (minlat + maxlat) / 2

    def project(p):
        lat, lon = p
        x = int(400 + (lon - cx) * scale)
        y = int(400 - (lat - cy) * scale)
        return max(0, min(w - 1, x)), max(0, min(h - 1, y))

    def dot(x, y, color, r):
        for dy in range(-r, r + 1):
            for dx in range(-r, r + 1):
                if dx * dx + dy * dy <= r * r:
                    xx, yy = x + dx, y + dy
                    if 0 <= xx < w and 0 <= yy < h:
                        fb[yy * w + xx] = color

    for i in range(1, len(pts)):
        x0, y0 = project(pts[i - 1])
        x1, y1 = project(pts[i])
        steps_n = max(abs(x1 - x0), abs(y1 - y0), 1)
        for k in range(steps_n + 1):
            t = k / steps_n
            dot(int(x0 + (x1 - x0) * t), int(y0 + (y1 - y0) * t), 0x07E0, 1)

    for s in step_info:
        if s["code"] not in (0, 1):
            dot(*project(pts[s["point_index"]]), 0xF800, 4)
    dot(*project(pts[0]), 0x001F, 7)
    dot(*project(pts[-1]), 0xF800, 7)

    rows = bytearray()
    for y in range(h):
        rows.append(0)
        base = y * w
        for x in range(w):
            v = fb[base + x]
            r, g, b = (v >> 11) & 0x1F, (v >> 5) & 0x3F, v & 0x1F
            rows += bytes(((r << 3) | (r >> 2), (g << 2) | (g >> 4), (b << 3) | (b >> 2)))

    def chunk(tag, data):
        body = tag + data
        return struct.pack(">I", len(data)) + body + struct.pack(">I", zlib.crc32(body) & 0xFFFFFFFF)

    with open(path, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n")
        f.write(chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)))
        f.write(chunk(b"IDAT", zlib.compress(bytes(rows), 9)))
        f.write(chunk(b"IEND", b""))


if __name__ == "__main__":
    main()
