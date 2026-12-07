#!/usr/bin/env python3
"""为武汉路线预览下载少量本地瓦片 + Leaflet 资源。

只取路线包围盒附近 z14~z16 的百来块瓦片，用于离线预览；
图源 OpenStreetMap France，署名 © OpenStreetMap contributors, tiles © OpenStreetMap France。
不做大范围批量下载。
"""

import json
import math
import os
import urllib.request

DIR = os.path.join(os.path.dirname(__file__), "..", "docs", "map")
TILE_DIR = os.path.join(DIR, "preview_tiles")
ASSET_DIR = os.path.join(DIR, "preview_assets")
TILE_URL = "https://a.tile.openstreetmap.fr/osmfr/{z}/{x}/{y}.png"
ZOOMS = (14, 15, 16)
UA = {"User-Agent": "OrbisMapPreview/0.1 (local preview tiles)"}


def tile(lat, lon, z):
    n = 2 ** z
    x = int((lon + 180.0) / 360.0 * n)
    latr = math.radians(lat)
    y = int((1.0 - math.asinh(math.tan(latr)) / math.pi) / 2.0 * n)
    return x, y


def bbox():
    lo_lat, hi_lat, lo_lon, hi_lon = 90, -90, 180, -180
    for name in ("wuhan_local_route.json", "wuhan_route.json"):
        with open(os.path.join(DIR, name), encoding="utf-8") as f:
            d = json.load(f)
        for lat_micro, lon_micro in d["points_microdeg"]:
            lat, lon = lat_micro / 1e6, lon_micro / 1e6
            lo_lat, hi_lat = min(lo_lat, lat), max(hi_lat, lat)
            lo_lon, hi_lon = min(lo_lon, lon), max(hi_lon, lon)
    return lo_lat, lo_lon, hi_lat, hi_lon


def get(url, path):
    if os.path.exists(path) and os.path.getsize(path) > 0:
        return False
    req = urllib.request.Request(url, headers=UA)
    with urllib.request.urlopen(req, timeout=25) as r:
        data = r.read()
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "wb") as f:
        f.write(data)
    return True


def main():
    for url, name in (
        ("https://unpkg.com/leaflet@1.9.4/dist/leaflet.js", "leaflet.js"),
        ("https://unpkg.com/leaflet@1.9.4/dist/leaflet.css", "leaflet.css"),
    ):
        get(url, os.path.join(ASSET_DIR, name))

    lo_lat, lo_lon, hi_lat, hi_lon = bbox()
    total = 0
    for z in ZOOMS:
        x0, y0 = tile(hi_lat, lo_lon, z)
        x1, y1 = tile(lo_lat, hi_lon, z)
        for x in range(x0, x1 + 1):
            for y in range(y0, y1 + 1):
                path = os.path.join(TILE_DIR, str(z), str(x), str(y) + ".png")
                if get(TILE_URL.format(z=z, x=x, y=y), path):
                    total += 1
    print("新下载瓦片:", total)
    print("瓦片目录:", TILE_DIR)
    print("资源目录:", ASSET_DIR)


if __name__ == "__main__":
    main()
