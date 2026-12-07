#!/usr/bin/env python3
"""nav.bin 打包 —— ESP32 运行时吃的路线表。

格式只在 `docs/map/02` 第 6 节维护一份：**6 字节头 + 每点 16 字节**。
这里被 `try_route_wuhan.py`（算路冒烟）和 `build_map.py`（出卡）共用，
两边各写一份的话，格式一改必有一边忘了跟。

纯标准库。
"""

import json
import os
import struct

HEADER_SIZE = 6
POINT_SIZE = 16
NO_HINT = 255


def cum_dist(pts):
    """沿线累计里程（米）。1 微度纬度 ≈ 0.11132m，经度再乘 cos(lat)。"""
    import math

    cum = [0.0]
    for i in range(1, len(pts)):
        lat0, lon0 = pts[i - 1]
        lat1, lon1 = pts[i]
        dlat = (lat1 - lat0) * 0.11132 / 1000.0
        dlon = (lon1 - lon0) * 0.11132 * math.cos(math.radians(lat1 / 1e6)) / 1000.0
        cum.append(cum[-1] + math.hypot(dlat, dlon))
    return cum


def write_nav_bin(path, pts, step_info):
    """写 nav.bin，返回文件字节数。

    第三字段是**保留位（恒 0）**，不是偏移量：trig 表（P4）的位置恒等于
    `6 + 16×pointCount`，存成 uint16 偏移在 4000 点以上的长路线上会溢出。
    （旧版这里写的是 `6 + 18×N` —— 点记录按 18 字节算，而 `<iiIBBH>` 实际只写
    16 字节，于是偏移比文件尾多出 296。）
    """
    if len(pts) > 65535:
        raise ValueError("路线点超过 uint16 上限，需要升级 nav.bin 版本")

    cum = cum_dist(pts)
    hint_at = {}
    for s in step_info:
        # 同一个点上有多个转向时只留第一个（出发 / 到达优先）
        hint_at.setdefault(s["point_index"], s["code"])

    with open(path, "wb") as f:
        f.write(struct.pack("<HHH", len(pts), len(step_info), 0))
        for i, (lat, lon) in enumerate(pts):
            f.write(struct.pack("<iiIBBH", lat, lon, int(round(cum[i])),
                                hint_at.get(i, NO_HINT), 0, 0))
    return os.path.getsize(path)


def load_route_json(path):
    """读 `*_route.json`，返回 (points_microdeg, steps)。

    steps 里用到的是 `point_index` / `code` / `hint` / `name` / `distance_m`，
    `build_map.py` 和 `try_route_wuhan.py --from-json` 都只吃这几个键。
    """
    with open(path, encoding="utf-8") as f:
        d = json.load(f)
    return d["points_microdeg"], d["steps"]
