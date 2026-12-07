#!/usr/bin/env python3
"""nav.bin 打包 —— ESP32 运行时吃的路线表。

格式只在 `docs/map/02` 第 6 节维护一份：**6 字节头 + 每点 16 字节**。
这里被 `try_route_wuhan.py`（算路冒烟）和 `build_map.py`（出卡）共用，
两边各写一份的话，格式一改必有一边忘了跟。

纯标准库。
"""

import json
import math
import os
import struct

HEADER_SIZE = 6
POINT_SIZE = 16
NO_HINT = 255
MAX_POINTS = 8192  # 与 src/map_data.cpp loadRoute 的上限一致：超了设备整份拒载 nav.bin


def cum_dist(pts):
    """沿线累计里程（米）。1 微度纬度 ≈ 0.11132m，经度再乘 cos(lat)。"""
    cum = [0.0]
    for i in range(1, len(pts)):
        lat0, lon0 = pts[i - 1]
        lat1, lon1 = pts[i]
        dlat = (lat1 - lat0) * 0.11132 / 1000.0
        dlon = (lon1 - lon0) * 0.11132 * math.cos(math.radians(lat1 / 1e6)) / 1000.0
        cum.append(cum[-1] + math.hypot(dlat, dlon))
    return cum


def _perp_dist(px, py, ax, ay, bx, by):
    dx = bx - ax
    dy = by - ay
    if dx == 0 and dy == 0:
        return math.hypot(px - ax, py - ay)
    t = ((px - ax) * dx + (py - ay) * dy) / (dx * dx + dy * dy)
    if t < 0.0:
        t = 0.0
    elif t > 1.0:
        t = 1.0
    return math.hypot(px - ax - t * dx, py - ay - t * dy)


def simplify_indices(pts, tol_u):
    """Douglas-Peucker（迭代栈，不吃递归深度限制）。

    微度经度先乘 cos(lat) 拉平成等比平面再算垂距，tol_u 是该平面上的容差
    （微度；1 米 ≈ 9 微度纬度）。返回保留的原始下标，首尾恒留。
    """
    n = len(pts)
    coslat = math.cos(math.radians(sum(p[0] for p in pts) / n / 1e6))
    flat = [(p[1] * coslat, p[0]) for p in pts]
    keep = bytearray(n)
    keep[0] = keep[-1] = 1
    stack = [(0, n - 1)]
    while stack:
        i, j = stack.pop()
        if j - i < 2:
            continue
        ax, ay = flat[i]
        bx, by = flat[j]
        dmax = -1.0
        imax = -1
        for k in range(i + 1, j):
            d = _perp_dist(flat[k][0], flat[k][1], ax, ay, bx, by)
            if d > dmax:
                dmax = d
                imax = k
        if dmax > tol_u:
            keep[imax] = 1
            stack.append((i, imax))
            stack.append((imax, j))
    return [i for i in range(n) if keep[i]]


def write_nav_bin(path, pts, step_info):
    """写 nav.bin，返回文件字节数。

    第三字段是**保留位（恒 0）**，不是偏移量：trig 表（P4）的位置恒等于
    `6 + 16×pointCount`，存成 uint16 偏移在 4000 点以上的长路线上会溢出。
    （旧版这里写的是 `6 + 18×N` —— 点记录按 18 字节算，而 `<iiIBBH>` 实际只写
    16 字节，于是偏移比文件尾多出 296。）

    设备端 loadRoute 最多认 8192 点，超限整份拒载，页面上只剩一行
    `[MAP] no route`。所以超过 MAX_POINTS 就先 DP 简化：容差从 3m 起步逐级
    加大，压不进才报错。所有转向点强制保留 —— DP 会把「落在直线段中间」的
    转向点当噪声丢掉，之后无论怎么重映射都挂不回去；转向点本来就稀疏，
    强留零代价，还省掉了索引重映射这套复杂度。
    """
    orig = pts
    if len(orig) > 65535:
        raise ValueError("路线点超过 uint16 上限，需要升级 nav.bin 版本")

    if len(orig) > MAX_POINTS:
        step_idx = {s["point_index"] for s in step_info
                    if 0 <= s["point_index"] < len(orig)}
        tol_m = 0
        kept = None
        for tol_m in (3, 5, 8, 12, 20):
            kept = simplify_indices(orig, tol_m * 9)
            # 转向点强制保留
            kept = sorted(set(kept) | step_idx)
            if len(kept) <= MAX_POINTS:
                break
        if len(kept) > MAX_POINTS:
            raise ValueError("路线简化到 20m 容差（含 %d 个转向点）仍有 %d 点（> %d），"
                             "请手动截短或分段"
                             % (len(step_idx), len(kept), MAX_POINTS))
        print("[NAV] %d 点超设备上限 %d，按 %.0fm 容差简化到 %d 点"
              % (len(orig), MAX_POINTS, tol_m, len(kept)))
        pts = [orig[i] for i in kept]
        # nav.bin 按**简化后的新列表**写，step 的 point_index 还停在原始下标上，
        # 必须换算成新位置 —— 不然转向提示会挂到错误的点（乃至越界）上
        pos_of = {k: i for i, k in enumerate(kept)}
        last = len(pts) - 1
        for s in step_info:
            s["point_index"] = pos_of.get(s["point_index"],
                                          0 if s["point_index"] < 0 else last)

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
