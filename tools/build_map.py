#!/usr/bin/env python3
"""Orbis 离线地图生成器：OSM 数据 → SD 卡 `/map/`。

    python tools/build_map.py --pbf docs/map/hubei-latest.osm.pbf \\
        --bbox 30.55,114.25,30.65,114.38 --out docs/map/sd_map \\
        --route docs/map/wuhan_local_route.json

输出结构与字段定义见 `docs/map/02` 第 4~6 节，这里只解释「为什么这么实现」：

1. **核心链路纯标准库，不用 numpy / pyosmium。**
   PBF 就是「protobuf + zlib 分块」，自己解一遍比装依赖靠谱（Windows + py3.13 上
   pyosmium 没有 wheel）。整条链路只有 zlib / struct / array；唯一的可选依赖是
   道路名称标注用的 Pillow + 系统中文字体（缺了自动跳过标注，不影响出图）。

2. **三套配色主题 + 附加要素，--theme/--no-icons/--no-labels 切换。**
   单行道箭头、POI 圆底字母图标是纯几何点阵；道路名称沿路走向旋转，先描底色晕
   再混字，压在路面上也读得清。

3. **光栅化按「行 span」填充，不逐像素写。**
   一块 466×466 是 217k 像素，逐像素 Python 赋值大概 5~10M px/s，一幅 20×20 的城区
   就有 8700 万像素，要十几分钟。改成「每行算一个 x 区间，用切片赋值」之后，
   赋值发生在 C 层（相当于 memcpy），只有区间计算留在 Python 里。

4. **AA 靠超采样再盒式降采样（`--ss 2`），不在 1× 画布上做覆盖率混合。**
   覆盖率混合要在 Python 里逐像素算 4 个权值，比超采样还慢。降采样用切片 +
   RGB565 无串扰混合公式（`_halve`），比逐像素循环快一个量级，大范围也能开
   ss=2；ss=4 是连续两次 2:1，ss=3 非 2 的幂走慢路径。ss=1 零抗锯齿。

5. **按行分带渲染，不拼整张大图。**
   20×20 格拼起来是 9320×9320×2 = 174MB，纯 Python 数组扛不住。但所有坐标都先在
   「全局像素坐标」里算好、再减去带偏移，跟拼大图后切片是等价的 —— 相邻块不会错 1px
   （`02` 第 7 节第 4 条的要求）。带上下各留 8px 余量（盖过最宽道路的半宽）再裁掉，
   跨带的线也不会裂。

6. **header.bin 永远最后写。** 中途失败不能留下「header 说有数据、文件却不全」的卡。
   出卡前也会先清掉输出目录里的旧 row/header/nav，避免残留上一套 bbox 的东西。
"""

import argparse
import array
import json
import math
import os
import struct
import sys
import time
import zlib
from collections import Counter

TILE = 466
RECORD = TILE * TILE * 2          # 434312
BLOCKS_PER_FILE = 32
MAGIC = b"ORBISM01"
VERSION = 1
BAND_MARGIN = 8                   # 分带上下余量（设备像素）。必须盖过最宽道路的半宽
                                  # （motorway 14m / 1.19m每px / 2 ≈ 6px），不然贴着带边的
                                  # 主干道在接缝处会缺一条细边

assert sys.byteorder == "little", "RGB565 按小端落盘，这个工具只在大端机器以外跑"


# ============================================================
# 配色与道路样式
#
# 深色底：AMOLED 上纯黑省电，也贴 Orbis 现有的黑底 UI。道路按等级给宽度和亮度，
# 亮 = 等级高，是导航图最省事的视觉层次（不需要描边也不需要文字）。
# 宽度按「实际米数 ÷ 每像素米数」，1.19m/px 时主干道约 8~12px，和真机观感一致。
# ============================================================
# ============================================================
# 配色主题（--theme 切换）
#
#   night    深夜黑 —— AMOLED 省电，道路越亮等级越高（默认，贴 Orbis 黑底 UI）
#   day      日间亮 —— 灰底白路，户外强光下可读性好
#   contrast 高对比 —— 纯黑底 + 拉大相邻等级的亮度差，阳光直射屏时用
#
# 道路亮度差是唯一的视觉层次（不描边不画符号），改色时保持
# 「相邻两个 road_* 的亮度差 ≥ 10」这个经验值，否则等级分不开。
# ============================================================
THEMES = {
    "night": {
        "bg":        (10, 11, 14),
        "water":     (18, 50, 74),
        "green":     (16, 42, 26),
        "landuse":   (22, 22, 26),
        "waterline": (26, 74, 104),
        "rail":      (84, 72, 52),
        "road_major":     (206, 206, 216),
        "road_primary":   (176, 176, 188),
        "road_secondary": (146, 146, 158),
        "road_tertiary":  (118, 118, 130),
        "road_res":       (92, 92, 102),
        "road_service":   (72, 72, 82),
        "road_path":      (58, 58, 68),
        "oneway":  (40, 42, 52),       # 单行道箭头：比路面深一档，不抢视线
        "label":   (215, 215, 225),    # 道路名称文字（描边用 bg）
        "poi_parking":  (58, 110, 225),
        "poi_hospital": (225, 70, 70),
        "poi_fuel":     (235, 130, 35),
        "poi_charge":   (55, 175, 110),
        "poi_toll":     (240, 190, 55),
        "poi_rest":     (110, 160, 85),
    },
    "day": {
        "bg":        (208, 210, 216),
        "water":     (167, 203, 226),
        "green":     (194, 227, 180),
        "landuse":   (216, 217, 222),
        "waterline": (130, 175, 205),
        "rail":      (180, 180, 190),
        "road_major":     (255, 176, 96),
        "road_primary":   (255, 255, 255),
        "road_secondary": (246, 246, 250),
        "road_tertiary":  (234, 234, 240),
        "road_res":       (222, 222, 228),
        "road_service":   (212, 212, 219),
        "road_path":      (202, 202, 210),
        "oneway":  (110, 110, 120),
        "label":   (55, 55, 68),
        "poi_parking":  (58, 110, 225),
        "poi_hospital": (225, 70, 70),
        "poi_fuel":     (235, 130, 35),
        "poi_charge":   (55, 175, 110),
        "poi_toll":     (240, 190, 55),
        "poi_rest":     (110, 160, 85),
    },
    "contrast": {
        "bg":        (0, 0, 0),
        "water":     (15, 45, 85),
        "green":     (8, 40, 18),
        "landuse":   (10, 10, 10),
        "waterline": (30, 90, 140),
        "rail":      (80, 70, 50),
        "road_major":     (255, 255, 255),
        "road_primary":   (230, 230, 238),
        "road_secondary": (198, 198, 210),
        "road_tertiary":  (163, 163, 178),
        "road_res":       (132, 132, 148),
        "road_service":   (100, 100, 114),
        "road_path":      (70, 70, 84),
        "oneway":  (255, 210, 0),
        "label":   (255, 255, 255),
        "poi_parking":  (58, 110, 225),
        "poi_hospital": (225, 70, 70),
        "poi_fuel":     (235, 130, 35),
        "poi_charge":   (55, 175, 110),
        "poi_toll":     (240, 190, 55),
        "poi_rest":     (110, 160, 85),
    },
}

ROAD_STYLE = {
    "motorway":      (14.0, "road_major"),
    "motorway_link": (7.5, "road_major"),
    "trunk":         (12.0, "road_major"),
    "trunk_link":    (7.0, "road_major"),
    "primary":       (10.0, "road_primary"),
    "primary_link":  (6.5, "road_primary"),
    "secondary":     (8.0, "road_secondary"),
    "secondary_link": (6.0, "road_secondary"),
    "tertiary":      (6.5, "road_tertiary"),
    "tertiary_link": (5.5, "road_tertiary"),
    "residential":   (5.5, "road_res"),
    "unclassified":  (5.0, "road_res"),
    "living_street": (5.0, "road_res"),
    "service":       (3.0, "road_service"),
    "pedestrian":    (3.0, "road_path"),
    "track":         (2.5, "road_path"),
    "footway":       (2.0, "road_path"),
    "cycleway":      (2.0, "road_path"),
    "path":          (2.0, "road_path"),
    "steps":         (2.0, "road_path"),
}

GREEN_KEYS = {"park", "garden", "forest", "grass", "meadow", "village_green",
              "recreation_ground", "cemetery", "pitch", "wood"}
WATER_LANDUSE = {"reservoir", "basin"}
RAIL_VALUES = {"rail", "light_rail", "subway", "tram", "narrow_gauge"}

# 多边形按这个顺序铺：地类 → 绿地 → 水面，水面压在绿地上面（公园里的湖要看得见），
# 全部在道路之下。负数保证它们排在所有线要素前面。
POLY_ORDER = {"landuse": -3, "green": -2, "water": -1}


# ---- 单行道箭头 / 道路名称标注 / POI 图标 ----
ONEWAY_YES = {"yes", "1", "true"}
# 匝道/连接线在现实里几乎全是单行，OSM 也常漏标 oneway，直接按单行画箭头
LINK_CLASSES = {"motorway_link", "trunk_link", "primary_link",
                "secondary_link", "tertiary_link"}
LABEL_CLASSES = {"motorway", "trunk", "primary", "secondary"}
LABEL_MAX_CHARS = 12          # 超长路名不标 —— 导航图不是路牌，一行小字放不下

# POI：彩色圆底 + 5x7 手写点阵字母。字母比抽象图形好认，也省得引字体库。
# charge 用 E（Electric）；rest 是服务区/休息区。
POI_RULES = {
    ("amenity", "parking"): "parking",
    ("amenity", "hospital"): "hospital",
    ("amenity", "fuel"): "fuel",
    ("amenity", "charging_station"): "charge",
    ("barrier", "toll_booth"): "toll",
    ("highway", "toll_gantry"): "toll",
    ("highway", "rest_area"): "rest",
    ("highway", "services"): "rest",
}
POI_TEXT = (255, 255, 255)    # 字母统一白：彩色圆底上白字各种底色都认得出
ICON_GLYPHS = {
    "parking":  (".###.", "#...#", "#...#", ".###.", "#....", "#....", "#...."),
    "hospital": ("#...#", "#...#", "#...#", "#####", "#...#", "#...#", "#...#"),
    "fuel":     ("#####", "#....", "#....", "####.", "#....", "#....", "#...."),
    "charge":   ("#####", "#....", "#....", "####.", "#....", "#....", "#####"),
    "toll":     ("#####", "..#..", "..#..", "..#..", "..#..", "..#..", "..#.."),
    "rest":     ("####.", "#...#", "#...#", "####.", "#.#..", "#..#.", "#...#"),
}


def classify_poi(tags):
    for (k, v), ptype in POI_RULES.items():
        if tags.get(k) == v:
            return ptype
    return None


def _c(rgb):
    r, g, b = rgb
    return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3)


# 默认主题（main 里按 --theme 重设）；PALETTE 是 565，THEME_888 留一份原值
# 给道路名称的 alpha 混合用 —— 565 上直接混会出色带
PALETTE = {k: _c(v) for k, v in THEMES["night"].items()}
THEME_888 = THEMES["night"]
POI_TEXT_565 = _c(POI_TEXT)


# ============================================================
# PBF 读取（protobuf 最小实现）
# ============================================================

def _varint(buf, i):
    out = 0
    shift = 0
    while True:
        b = buf[i]
        i += 1
        out |= (b & 0x7F) << shift
        if b < 0x80:
            return out, i
        shift += 7
        if shift > 63:
            raise ValueError("varint 过长，文件不是 OSM PBF？")


def _zig(v):
    """zigzag 解码：sint64。"""
    return (v >> 1) ^ -(v & 1)


def _signed(v):
    """int64（非 zigzag）解码，补符号。"""
    return v - (1 << 64) if v >= (1 << 63) else v


def _fields(buf):
    """逐字段产出 (field_no, wire_type, value)。bytes 字段给切片，其余给整数。"""
    i = 0
    n = len(buf)
    while i < n:
        key, i = _varint(buf, i)
        fno = key >> 3
        wt = key & 7
        if wt == 0:
            v, i = _varint(buf, i)
            yield fno, wt, v
        elif wt == 2:
            ln, i = _varint(buf, i)
            yield fno, wt, buf[i:i + ln]
            i += ln
        elif wt == 5:
            yield fno, wt, int.from_bytes(buf[i:i + 4], "little")
            i += 4
        elif wt == 1:
            yield fno, wt, int.from_bytes(buf[i:i + 8], "little")
            i += 8
        else:
            raise ValueError("未知 wire type %d" % wt)


def _packed(buf):
    """packed repeated varint → list。"""
    out = []
    i = 0
    n = len(buf)
    while i < n:
        v, i = _varint(buf, i)
        out.append(v)
    return out


def _blocks(path):
    """按 PBF 分块产出 (type, 解压后的 payload)。"""
    with open(path, "rb") as f:
        while True:
            head = f.read(4)
            if len(head) < 4:
                return
            hdr_len = int.from_bytes(head, "big")
            if hdr_len <= 0 or hdr_len > 64 * 1024:
                raise ValueError("BlobHeader 长度异常：%d" % hdr_len)
            btype = None
            datasize = None
            for fno, wt, val in _fields(f.read(hdr_len)):
                if fno == 1 and wt == 2:
                    btype = val.decode("utf-8", "replace")
                elif fno == 3 and wt == 0:
                    datasize = val
            if datasize is None:
                raise ValueError("BlobHeader 缺 datasize")
            blob = f.read(datasize)
            raw = None
            for fno, wt, val in _fields(blob):
                if fno == 1 and wt == 2:        # raw
                    raw = val
                elif fno == 3 and wt == 2:      # zlib_data
                    raw = zlib.decompress(val)
            if raw is not None:
                yield btype, raw


def _string_table(buf):
    st = []
    for fno, wt, val in _fields(buf):
        if fno == 1 and wt == 2:
            st.append(val.decode("utf-8", "replace"))
    return st


def _parse_block(raw):
    """PrimitiveBlock → (stringtable, granularity, lat_offset, lon_offset, [group...])"""
    st = []
    gran = 100
    lat_off = 0
    lon_off = 0
    groups = []
    for fno, wt, val in _fields(raw):
        if fno == 1 and wt == 2:
            st = _string_table(val)
        elif fno == 2 and wt == 2:
            groups.append(val)
        elif fno == 17 and wt == 0:
            gran = val
        elif fno == 19 and wt == 0:
            lat_off = _signed(val)
        elif fno == 20 and wt == 0:
            lon_off = _signed(val)
    return st, gran, lat_off, lon_off, groups


def _nano_to_micro(v):
    """纳度 → 微度，四舍五入。"""
    return (v + 500) // 1000 if v >= 0 else -((-v + 500) // 1000)


def iter_dense(val, st, gran, lat_off, lon_off):
    ids = []
    lats = []
    lons = []
    kv = []
    for fno, wt, v in _fields(val):
        if wt != 2:
            continue
        if fno == 1:
            ids = _packed(v)
        elif fno == 8:
            lats = _packed(v)
        elif fno == 9:
            lons = _packed(v)
        elif fno == 10:
            kv = _packed(v)   # keys_vals：每节点的标签索引，0 结尾；POI 就在这里
    nid = 0
    nlat = 0
    nlon = 0
    k = 0                     # kv 游标，跟着节点序列走
    for i in range(len(ids)):
        nid += _zig(ids[i])
        nlat += _zig(lats[i])
        nlon += _zig(lons[i])
        tags = None
        while k < len(kv) and kv[k] != 0:
            ki, vi = kv[k], kv[k + 1]
            if ki < len(st) and vi < len(st):
                tags = tags or {}
                tags[st[ki]] = st[vi]
            k += 2
        k += 1                # 跳过每节点结尾的 0 分隔符
        yield nid, _nano_to_micro(nlat * gran + lat_off), _nano_to_micro(nlon * gran + lon_off), tags


def iter_node(val, st, gran, lat_off, lon_off):
    """普通 Node 消息。POI（加油站/停车场/医院……）只存在于这种节点里，
    不解析的话一个都拿不到 —— 顺带也补上了这些节点的坐标缺口。"""
    nid = lat = lon = 0
    keys = []
    vals = []
    for fno, wt, v in _fields(val):
        if wt == 0:
            if fno == 1:
                nid = v
            elif fno == 8:
                lat = _zig(v)
            elif fno == 9:
                lon = _zig(v)
        elif wt == 2:
            if fno == 2:
                keys = _packed(v)
            elif fno == 3:
                vals = _packed(v)
    tags = {}
    for k, v in zip(keys, vals):
        if k < len(st) and v < len(st):
            tags[st[k]] = st[v]
    yield (nid, _nano_to_micro(lat * gran + lat_off),
           _nano_to_micro(lon * gran + lon_off), tags or None)


def iter_way(val, st):
    """Way → (id, refs, tags)。refs 是节点 id 列表（已解 delta）。"""
    wid = 0
    refs = []
    keys = []
    vals = []
    for fno, wt, v in _fields(val):
        if wt != 2:
            continue
        if fno == 8:
            refs = _packed(v)
        elif fno == 2:
            keys = _packed(v)
        elif fno == 3:
            vals = _packed(v)
    for fno, wt, v in _fields(val):
        if fno == 1 and wt == 0:
            wid = _signed(v)
    out = []
    nid = 0
    for r in refs:
        nid += _zig(r)
        out.append(nid)
    tags = {}
    for k, v in zip(keys, vals):
        if k < len(st) and v < len(st):
            tags[st[k]] = st[v]
    return wid, out, tags


def iter_relation(val, st):
    """Relation → (tags, [(成员类型, id, role)])。类型 0=node 1=way 2=relation。

    只用来拼 multipolygon（大湖、长江、大片公园都是关系不是闭合 way），
    其它关系类型（route / boundary / site）一律丢掉。
    """
    keys = []
    vals = []
    roles = []
    memids = []
    types = []
    for fno, wt, v in _fields(val):
        if wt != 2:
            continue
        if fno == 2:
            keys = _packed(v)
        elif fno == 3:
            vals = _packed(v)
        elif fno == 8:
            roles = _packed(v)
        elif fno == 9:
            memids = _packed(v)
        elif fno == 10:
            types = _packed(v)
    tags = {}
    for k, v in zip(keys, vals):
        if k < len(st) and v < len(st):
            tags[st[k]] = st[v]
    members = []
    mid = 0
    for i in range(len(memids)):
        mid += _zig(memids[i])
        t = types[i] if i < len(types) else 1
        role = st[roles[i]] if i < len(roles) and roles[i] < len(st) else ""
        members.append((t, mid, role))
    return tags, members


def scan_pbf(path, want):
    """流式扫一遍 PBF。want 是 {'nodes','ways','relations'} 的子集。

    产出 ('nodes', iterator) / ('way', id, refs, tags) / ('relation', tags, members)。
    节点和 way 在同一个 block 里的顺序不定，所以要分几遍扫。
    """
    for btype, raw in _blocks(path):
        if btype != "OSMData":
            continue
        st, gran, lat_off, lon_off, groups = _parse_block(raw)
        for g in groups:
            for fno, wt, val in _fields(g):
                if wt != 2:
                    continue
                if fno == 2 and "nodes" in want:
                    yield "nodes", iter_dense(val, st, gran, lat_off, lon_off)
                elif fno == 1 and "nodes" in want:
                    # 普通节点（fno=1）和 dense 节点（fno=8）都产出
                    # (id, lat, lon, tags) 四元组，dense 的 tags 恒 None
                    yield "nodes", iter_node(val, st, gran, lat_off, lon_off)
                elif fno == 3 and "ways" in want:
                    wid, refs, tags = iter_way(val, st)
                    if refs:
                        yield "way", wid, refs, tags
                elif fno == 4 and "relations" in want:
                    yield "relation", *iter_relation(val, st)


# ============================================================
# 要素分类
# ============================================================

def classify(tags):
    """OSM 标签 → (图层, 样式键)。不认识就 None（绝大多数 way 会走这里）。

    只挑导航底图上看得见的东西。建筑不画：1.19m/px 下一栋房子不到 20px，
    铺满之后只会把道路糊掉，还多占一倍渲染时间。
    """
    hw = tags.get("highway")
    if hw and hw in ROAD_STYLE:
        return "road", hw
    ww = tags.get("waterway")
    if ww in ("river", "canal", "stream"):
        return "waterline", ww
    if tags.get("natural") == "water" or tags.get("landuse") in WATER_LANDUSE:
        return "water", None
    if tags.get("natural") == "wood" or tags.get("leisure") in GREEN_KEYS \
            or tags.get("landuse") in GREEN_KEYS:
        return "green", None
    if tags.get("railway") in RAIL_VALUES:
        return "rail", None
    return None


# ============================================================
# 光栅化
# ============================================================

class Raster:
    """按行 span 填充的 1:1 RGB565 画布。坐标是「全局缩放像素」，带偏移由调用方给。"""

    _cache = {}

    def __init__(self, width, height, ss, bg):
        self.w = width
        self.h = height
        self.canvas = array.array("H", [bg]) * (width * height)
        self.dy = 0.0          # 全局 y → 画布 y 的偏移

    def _fill(self, color, n):
        key = (color, n)
        blk = self._cache.get(key)
        if blk is None:
            blk = array.array("H", [color]) * n
            if len(self._cache) < 8192:
                self._cache[key] = blk
        return blk

    def span(self, y, x0, x1, color):
        if y < 0 or y >= self.h:
            return
        if x0 < 0:
            x0 = 0
        if x1 > self.w - 1:
            x1 = self.w - 1
        if x1 < x0:
            return
        base = y * self.w
        self.canvas[base + x0:base + x1 + 1] = self._fill(color, x1 - x0 + 1)

    def poly(self, pts, color):
        self.polys([pts], color)

    def polys(self, rings, color):
        """偶奇规则扫描线填充，多个环一起算 —— 内环自然就成了洞。

        兼容横向边：y0==y1 的边直接跳过，靠两条竖直边配对，所以一个水平的矩形
        （粗线段就是这种）也能正确填出来。
        """
        edges = []
        ymin = 1e30
        ymax = -1e30
        for pts in rings:
            n = len(pts)
            if n < 3:
                continue
            for i in range(n):
                x0, y0 = pts[i]
                x1, y1 = pts[(i + 1) % n]
                ymin = min(ymin, y0)
                ymax = max(ymax, y0)
                if y0 != y1:
                    edges.append((x0, y0, x1, y1))
        if not edges:
            return
        y0i = max(0, int(math.floor(ymin)))
        y1i = min(self.h - 1, int(math.ceil(ymax)))
        for y in range(y0i, y1i + 1):
            yc = y + 0.5
            xs = []
            for (ex0, ey0, ex1, ey1) in edges:
                if ey0 <= yc < ey1 or ey1 <= yc < ey0:
                    xs.append(ex0 + (yc - ey0) * (ex1 - ex0) / (ey1 - ey0))
            if len(xs) < 2:
                continue
            xs.sort()
            for i in range(0, len(xs) - 1, 2):
                a = int(math.floor(xs[i]))
                b = int(math.ceil(xs[i + 1])) - 1
                if b >= a:
                    self.span(y, a, b, color)

    def disc(self, cx, cy, r, color):
        """圆点填充，用来补折线拐角的缺口（比算 miter join 便宜得多）。"""
        if r < 0.5:
            r = 0.5
        r2 = r * r
        ri = int(math.ceil(r))
        y0 = int(math.floor(cy - r))
        y1 = int(math.ceil(cy + r))
        for y in range(y0, y1 + 1):
            dy = y + 0.5 - cy
            if dy * dy > r2:
                continue
            dx = math.sqrt(r2 - dy * dy)
            self.span(y, int(math.floor(cx - dx)), int(math.ceil(cx + dx)) - 1, color)

    def stroke(self, pts, width, color):
        """粗折线：每段一个旋转矩形 + 每个顶点一个圆盘（圆角连接）。"""
        if len(pts) < 2:
            return
        half = width * 0.5
        for i in range(len(pts) - 1):
            x0, y0 = pts[i]
            x1, y1 = pts[i + 1]
            dx = x1 - x0
            dy = y1 - y0
            ln = math.hypot(dx, dy)
            if ln < 1e-6:
                continue
            nx = -dy / ln * half
            ny = dx / ln * half
            self.poly([(x0 + nx, y0 + ny), (x1 + nx, y1 + ny),
                       (x1 - nx, y1 - ny), (x0 - nx, y0 - ny)], color)
        if half >= 0.9:
            for (x, y) in pts:
                self.disc(x, y, half, color)


# ============================================================
# 网格与投影
# ============================================================

def _micro(deg):
    return int(round(deg * 1_000_000))


def grid_from_bbox(bbox, dlat, dlon):
    """网格参数。全用整数取整除法，别让 30.65*1e6 = 30650000.000000004 这种浮点尾巴
    把格子算多一格。"""
    lat_min, lon_min, lat_max, lon_max = bbox
    if dlon is None:
        # 经度步长要「放大」1/cos(lat) 倍：同样 0.005°，在北纬 30° 只有 481m 而不是 557m，
        # 两个方向都铺满 466px 的话地图横向会被拉长 15%。除以 cos 之后格子在地面上才是正方形。
        cos_lat = math.cos(math.radians((lat_min + lat_max) * 0.5))
        dlon = int(round(dlat / cos_lat))
    lat_max_u = _micro(lat_max)
    lat_min_u = _micro(lat_min)
    lon_min_u = _micro(lon_min)
    lon_max_u = _micro(lon_max)
    # 顶边向上取整、左边向下取整：格子永远落在 dLat/dLon 的整数倍上
    lat0 = -(-lat_max_u // dlat) * dlat
    lon0 = (lon_min_u // dlon) * dlon
    cols = -(-(lon_max_u - lon0) // dlon)
    rows = -(-(lat0 - lat_min_u) // dlat)
    return lat0, lon0, dlat, dlon, max(1, cols), max(1, rows)


# ============================================================
# 主流程
# ============================================================

POLY_LAYERS = ("water", "green", "landuse")


def _assemble_rings(segs):
    """把首尾相接的 way 段串成闭合环。串不上的（缺节点、断链）直接丢掉。

    成员数一般只有几条到几十条，O(n²) 够用；真遇到几百条的大关系也能跑完。
    """
    rings = []
    segs = [list(s) for s in segs if len(s) >= 2]
    while segs:
        cur = segs.pop(0)
        changed = True
        while changed:
            changed = False
            for i, s in enumerate(segs):
                if s[0] == cur[-1]:
                    cur.extend(s[1:])
                elif s[-1] == cur[-1]:
                    cur.extend(reversed(s[:-1]))
                elif s[-1] == cur[0]:
                    cur[:0] = s[:-1]
                elif s[0] == cur[0]:
                    cur[:0] = list(reversed(s[1:]))
                else:
                    continue
                segs.pop(i)
                changed = True
                break
        if len(cur) >= 4 and cur[0] == cur[-1]:
            rings.append(cur)
    return rings


def _label_point(pts, name):
    """路名标注落点：折线中点 + 中点处的走向（换算成 PIL 的旋转角）。

    PIL 的 rotate 逆时针为正，而这里坐标 y 向下，所以先取负；再归一到 ±90°
    并压到 ±60° 以内 —— 竖着的路名在导航图上没人读得过来。
    """
    total = 0.0
    lens = []
    for i in range(len(pts) - 1):
        L = math.hypot(pts[i + 1][0] - pts[i][0], pts[i + 1][1] - pts[i][1])
        lens.append(L)
        total += L
    if total < 1e-6:
        return None
    half = total * 0.5
    acc = 0.0
    for i, L in enumerate(lens):
        if acc + L >= half:
            t = (half - acc) / L
            x = pts[i][0] + t * (pts[i + 1][0] - pts[i][0])
            y = pts[i][1] + t * (pts[i + 1][1] - pts[i][1])
            ux = (pts[i + 1][0] - pts[i][0]) / L
            uy = (pts[i + 1][1] - pts[i][1]) / L
            ang = -math.degrees(math.atan2(uy, ux))
            if ang > 90.0:
                ang -= 180.0
            elif ang < -90.0:
                ang += 180.0
            ang = max(-60.0, min(60.0, ang))
            return (name, x, y, ang)
        acc += L
    return None


def _label_dup(seen_grid, lab, cell):
    """同名路 300 设备像素内只标一处。九宫格哈希避免 O(n²) 全表扫。"""
    name, x, y, _ang = lab
    gx, gy = int(x // cell), int(y // cell)
    for dx in (-1, 0, 1):
        for dy in (-1, 0, 1):
            for (n, lx, ly) in seen_grid.get((gx + dx, gy + dy), ()):
                if n == name and abs(lx - x) < cell and abs(ly - y) < cell:
                    return True
    seen_grid.setdefault((gx, gy), []).append((name, x, y))
    return False


def collect_features(path, bbox, expand_deg, grid, ss, meters_per_px, log):
    """扫 PBF，产出可渲染的要素。

    顺序有讲究：关系要先扫，因为关系成员 way 可能自己没有任何标签（大湖、长江、
    大片公园在 OSM 里是 multipolygon 关系，外环 way 常常是裸的），光按标签挑会
    整片漏掉 —— 武汉地图上最容易认出来的地物恰恰是这些。

    要素结构：(排序键, 图层, 样式键, [路径...], 全局像素 bbox, 线宽)
    线要素只有一条路径；多边形可以有多个环（外环 + 内环就是洞，偶奇规则自动处理）。
    """
    lat0, lon0, dlat, dlon, cols, rows = grid
    lat_min, lon_min, lat_max, lon_max = bbox
    e = int(expand_deg * 1e6)
    box = (int(lat_min * 1e6) - e, int(lon_min * 1e6) - e,
           int(lat_max * 1e6) + e, int(lon_max * 1e6) + e)

    # ---- 1) 关系 ----
    rels = []
    member_ids = set()
    t0 = time.time()
    for item in scan_pbf(path, {"relations"}):
        _, tags, members = item
        if tags.get("type") != "multipolygon":
            continue
        cls = classify(tags)
        if cls is None or cls[0] not in POLY_LAYERS:
            continue
        outer = [mid for (t, mid, role) in members if t == 1 and role in ("outer", "")]
        inner = [mid for (t, mid, role) in members if t == 1 and role == "inner"]
        if not outer:
            continue
        rels.append((cls[0], cls[0], outer, inner))   # 多边形用图层名当样式键
        member_ids.update(outer)
        member_ids.update(inner)
    log("multipolygon: %d 个，成员 way %d 条，%.1fs"
        % (len(rels), len(member_ids), time.time() - t0))

    # ---- 2) 节点（扩边范围内；带标签的节点顺带挑出 POI）----
    coords = {}
    pois = []
    t0 = time.time()
    for item in scan_pbf(path, {"nodes"}):
        for nid, nlat, nlon, ntags in item[1]:
            if box[0] <= nlat <= box[2] and box[1] <= nlon <= box[3]:
                coords[nid] = (nlat, nlon)
                if ntags:
                    pt = classify_poi(ntags)
                    if pt:
                        pois.append((pt, nid))
    log("节点: %d 个（扩边 %.3f° 内），POI %d 个，%.1fs"
        % (len(coords), expand_deg, len(pois), time.time() - t0))
    if len(coords) > 6_000_000:
        raise SystemExit("扩边范围内节点太多（%d），缩小 --bbox 或调小 --expand-deg" % len(coords))

    # ---- 3) way：自带标签的要素 + 关系成员 ----
    # 关系成员先只记 refs。相关性（这条关系到底碰不碰我们的 bbox）要等看到坐标才知道：
    # 一条成员 way 有节点落在扩边内，才算这条关系「相关」，剩下几百条全城的湖
    # 就不会被拖下来 —— 之前不做这个过滤，一次补了 128 万个界外节点。
    way_to_rel = {}
    for ri, (_l, _k, outer, inner) in enumerate(rels):
        for wid in outer + inner:
            way_to_rel.setdefault(wid, []).append(ri)

    ways = []
    member_refs = {}
    rel_rel = set()
    need = set()
    t0 = time.time()
    for item in scan_pbf(path, {"ways"}):
        _, wid, refs, tags = item
        cls = classify(tags)
        is_member = wid in way_to_rel
        hit = False
        for r in refs:
            if r in coords:
                hit = True
                break
        if is_member:
            member_refs[wid] = refs
            if hit:
                rel_rel.update(way_to_rel[wid])
        if hit and cls is not None:
            layer, key = cls
            if layer in ("water", "green") and not (len(refs) >= 4 and refs[0] == refs[-1]):
                pass      # 没闭合的「水面」是线，别当多边形填
            else:
                ways.append((layer, key, refs, tags))
                for r in refs:
                    if r not in coords:
                        need.add(r)
    log("way: 自带标签 %d 条；关系 %d/%d 相关，%.1fs"
        % (len(ways), len(rel_rel), len(rels), time.time() - t0))

    for ri in rel_rel:
        layer, key, outer, inner = rels[ri]
        for wid in outer + inner:
            refs = member_refs.get(wid)
            if refs:
                for r in refs:
                    if r not in coords:
                        need.add(r)

    # ---- 4) 补节点（跨扩边界的长 way / 相关关系的外环）----
    if need:
        t0 = time.time()
        got = 0
        for item in scan_pbf(path, {"nodes"}):
            for nid, nlat, nlon, _ntags in item[1]:
                if nid in need:
                    coords[nid] = (nlat, nlon)
                    got += 1
        log("补节点: %d / %d，%.1fs" % (got, len(need), time.time() - t0))

    # ---- 5) 投影 ----
    S = ss
    gx_scale = TILE * S / dlon
    gy_scale = TILE * S / dlat

    def proj(lon, lat):
        return ((lon - lon0) * gx_scale, (lat0 - lat) * gy_scale)

    feats = []

    def add(layer, key, paths, width):
        xs = [p[0] for path in paths for p in path]
        ys = [p[1] for path in paths for p in path]
        if not xs:
            return
        feats.append((POLY_ORDER.get(layer, 0), layer, key, paths,
                      (min(xs), min(ys), max(xs), max(ys)), width))

    missing = 0
    oneways = []
    labels = []
    seen_grid = {}
    cell = 300 * S
    for layer, key, refs, wtags in ways:
        pts = []
        for r in refs:
            c = coords.get(r)
            if c is not None:
                pts.append(proj(c[1], c[0]))
        if len(pts) < 2:
            missing += 1
            continue
        if layer == "road":
            wm, ckey = ROAD_STYLE[key]
            add(layer, ckey, [pts], max(1.0 * S, wm / meters_per_px * S))
            # 单行道箭头。oneway=-1 表示方向与 way 顺序相反，把路径反过来再画
            ow = wtags.get("oneway")
            if ow == "-1":
                oneways.append(list(reversed(pts)))
            elif ow in ONEWAY_YES or key in LINK_CLASSES:
                oneways.append(pts)
            # 道路名称：折线中点 + 该处走向，同名且 300px 内只标一处
            name = wtags.get("name")
            if name and key in LABEL_CLASSES and len(name) <= LABEL_MAX_CHARS:
                lab = _label_point(pts, name)
                if lab and not _label_dup(seen_grid, lab, cell):
                    labels.append(lab)
        elif layer == "rail":
            add(layer, "rail", [pts], max(1.0 * S, 2.0 / meters_per_px * S))
        elif layer == "waterline":
            wm = 6.0 if key == "river" else 2.0
            add(layer, "waterline", [pts], max(1.0 * S, wm / meters_per_px * S))
        else:
            add(layer, layer, [pts], 0.0)

    for ri in sorted(rel_rel):
        layer, key, outer, inner = rels[ri]
        rings = []
        for ids in (outer, inner):
            segs = [member_refs[w] for w in ids if w in member_refs and len(member_refs[w]) >= 2]
            for ring in _assemble_rings(segs):
                pts = [proj(coords[r][1], coords[r][0]) for r in ring if r in coords]
                if len(pts) >= 4:
                    rings.append(pts)
            # 内环和外环一起喂给偶奇填充，洞就自动出来了
        if rings:
            add(layer, key, rings, 0.0)
        else:
            missing += 1

    if missing:
        log("跳过 %d 条要素（坐标缺失或环没闭合）" % missing)

    # POI 节点 → 全局像素坐标（POI 一定是带标签的普通节点，第二步已收）
    poi_pts = []
    for ptype, nid in pois:
        c = coords.get(nid)
        if c is not None:
            poi_pts.append((ptype, proj(c[1], c[0])))

    # 多边形先铺（地类 → 绿地 → 水面），再按线宽从细到粗画线，主干道自然压在支路上面
    feats.sort(key=lambda f: (f[0], f[5]))
    log("附加要素: 单行道 %d 条 / POI %d 个 / 名称标注 %d 处"
        % (len(oneways), len(poi_pts), len(labels)))
    extras = {"oneways": oneways, "pois": poi_pts, "labels": labels}
    return feats, extras


# ============================================================
# 附加要素绘制（单行道箭头 / POI 图标 / 道路名称）
#
# 全部画在道路层之上。三种都按「全局像素坐标」落笔，带偏移只在画的时候减 ——
# 和要素同一套约定，跨带的对象两带各画各的可见部分，拼接后无缝。
# ============================================================

def _draw_oneway(ras, paths, S, y_lo, y_hi, off_y):
    spacing = 40 * S          # 每隔 40 设备像素一个箭头，密而不乱
    color = PALETTE["oneway"]
    for pts in paths:
        target = spacing
        acc = 0.0
        for i in range(len(pts) - 1):
            (x0, y0), (x1, y1) = pts[i], pts[i + 1]
            L = math.hypot(x1 - x0, y1 - y0)
            if L < 1e-6:
                continue
            ux = (x1 - x0) / L
            uy = (y1 - y0) / L
            while target <= acc + L:
                t = (target - acc) / L
                x = x0 + t * (x1 - x0)
                y = y0 + t * (y1 - y0)
                if y_lo <= y <= y_hi:
                    _draw_arrow(ras, x, y - off_y, ux, uy, S, color)
                target += spacing
            acc += L


def _draw_arrow(ras, x, y, ux, uy, S, color):
    """尖朝行进方向的小三角：长约 5、宽约 4.4 设备像素，绕过弯道时够醒目。"""
    tip = (x + ux * 3.5 * S, y + uy * 3.5 * S)
    bx = x - ux * 1.5 * S
    by = y - uy * 1.5 * S
    nx, ny = -uy, ux
    w2 = 2.2 * S
    ras.poly([tip, (bx + nx * w2, by + ny * w2), (bx - nx * w2, by - ny * w2)], color)


def _draw_pois(ras, pois, S, y_lo, y_hi, off_y):
    r = 7.0 * S
    for ptype, (gx, gy) in pois:
        if gy + r < y_lo or gy - r > y_hi:
            continue
        key = "poi_" + ptype
        if key not in PALETTE:
            continue
        ras.disc(gx, gy - off_y, r, PALETTE[key])
        _stamp_glyph(ras, gx, gy - off_y, ICON_GLYPHS[ptype], POI_TEXT_565, S)


def _stamp_glyph(ras, cx, cy, rows, color, S):
    """5x7 点阵字母按 S 倍整格铺。用 span 逐行填，走的是现成的裁剪逻辑。"""
    h = len(rows)
    w = len(rows[0])
    x0 = int(round(cx - w * S / 2.0))
    y0 = int(round(cy - h * S / 2.0))
    for j, row in enumerate(rows):
        run = None
        for i in range(w + 1):
            on = i < w and row[i] == "#"
            if on and run is None:
                run = i
            elif not on and run is not None:
                ras.span(y0 + j * S, x0 + run * S, x0 + (i - 1) * S + S - 1, color)
                run = None


def _load_label_ctx(font_path, S, log):
    """道路名称标注需要 Pillow + 一个中文字体，缺哪个都返回 None、标注跳过，
    底图照常出 —— 不能因为标注把整张图卡死。字号 12 设备像素，按 S 放大。"""
    try:
        from PIL import Image, ImageDraw, ImageFilter  # noqa: F401
    except ImportError:
        log("Pillow 未安装，跳过道路名称标注（pip install pillow 后重跑）")
        return None
    from PIL import ImageFont
    size = 12 * S
    cands = [font_path] if font_path else []
    cands += [
        r"C:\Windows\Fonts\msyh.ttc",
        r"C:\Windows\Fonts\simhei.ttf",
        "/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc",
        "/System/Library/Fonts/PingFang.ttc",
    ]
    for p in cands:
        try:
            font = ImageFont.truetype(p, size)
            log("名称标注字体: %s（%dpx）" % (p, size))
            return {"Image": Image, "ImageDraw": ImageDraw,
                    "ImageFilter": ImageFilter, "font": font, "masks": {}}
        except Exception:
            continue
    log("找不到中文字体（--font / msyh.ttc / simhei.ttf / Noto CJK 都没成），跳过名称标注")
    return None


def _blend_mask(ras, fx, fy, img, rgb888):
    """Pillow 的 L 模文字蒙版按 alpha 混进 RGB565 画布。逐像素在 888 域混合再
    压回 565 —— 直接在 565 上混，灰阶文字会出一圈色带。"""
    lut = _rgb_lut()
    px = img.load()
    w, h = img.size
    x0 = int(round(fx))
    y0 = int(round(fy))
    r0, g0, b0 = rgb888
    for yy in range(h):
        py = y0 + yy
        if py < 0 or py >= ras.h:
            continue
        base = py * ras.w
        for xx in range(w):
            a = px[xx, yy]
            if a == 0:
                continue
            x = x0 + xx
            if x < 0 or x >= ras.w:
                continue
            v = ras.canvas[base + x]
            br, bg, bb = lut[v]
            if a == 255:
                nr, ng, nb = r0, g0, b0
            else:
                nr = br + (r0 - br) * a // 255
                ng = bg + (g0 - bg) * a // 255
                nb = bb + (b0 - bb) * a // 255
            ras.canvas[base + x] = ((nr >> 3) << 11) | ((ng >> 2) << 5) | (nb >> 3)


def _draw_labels(ras, labels, S, y_lo, y_hi, off_y, ctx):
    for (name, gx, gy, ang) in labels:
        if gy + 24 * S < y_lo or gy - 24 * S > y_hi:
            continue
        _draw_label(ras, gx, gy - off_y, name, ang, ctx, S)


def _draw_label(ras, cx, cy, name, ang, ctx, S):
    Image, ImageDraw = ctx["Image"], ctx["ImageDraw"]
    ImageFilter = ctx["ImageFilter"]
    mask = ctx["masks"].get(name)
    if mask is None:
        bbox = ctx["font"].getbbox(name)
        img = Image.new("L", (bbox[2] - bbox[0] + 2, bbox[3] - bbox[1] + 2), 0)
        ImageDraw.Draw(img).text((-bbox[0] + 1, -bbox[1] + 1), name, fill=255,
                                 font=ctx["font"])
        mask = img
        ctx["masks"][name] = mask
    if abs(ang) > 0.5:
        mask = mask.rotate(ang, expand=True, resample=Image.BICUBIC)
    # 先描一圈底色晕（比文字大一圈），文字压在路面上才读得清
    halo = mask.filter(ImageFilter.MaxFilter(2 * S + 1))
    _blend_mask(ras, cx - halo.size[0] / 2.0, cy - halo.size[1] / 2.0,
                halo, THEME_888["bg"])
    _blend_mask(ras, cx - mask.size[0] / 2.0, cy - mask.size[1] / 2.0,
                mask, THEME_888["label"])


def render_band(feats, extras, band_row, cols, ss, label_ctx=None, icons=True):
    S = ss
    h = (TILE + 2 * BAND_MARGIN) * S
    w = cols * TILE * S
    ras = Raster(w, h, S, PALETTE["bg"])
    # 全局 y → 画布 y：带顶边对应全局 y = band_row*TILE*S - MARGIN*S
    off_y = (band_row * TILE - BAND_MARGIN) * S
    y_lo = off_y
    y_hi = off_y + h
    drawn = 0
    for (_order, layer, key, paths, (bx0, by0, bx1, by1), width) in feats:
        if by1 < y_lo or by0 > y_hi or bx1 < 0 or bx0 > w:
            continue
        # 只平移 y，x 出界由 Raster.span 裁剪；坐标本身还是全局算出来的，
        # 所以相邻带/相邻块在边界上用的是同一套浮点值，不会错 1px
        if layer in POLY_LAYERS:
            ras.polys([[(x, y - off_y) for (x, y) in p] for p in paths], PALETTE[key])
        else:
            for p in paths:
                ras.stroke([(x, y - off_y) for (x, y) in p], width, PALETTE[key])
        drawn += 1
    if icons:
        _draw_oneway(ras, extras["oneways"], S, y_lo, y_hi, off_y)
        _draw_pois(ras, extras["pois"], S, y_lo, y_hi, off_y)
    if label_ctx:
        _draw_labels(ras, extras["labels"], S, y_lo, y_hi, off_y, label_ctx)
    return ras, drawn


def _blend565(a, b):
    """两个 RGB565 逐通道取平均，无串扰。

    (a&b) + ((a^b)&0xF7DE)>>1：掩码先把每个通道的 LSB 清掉再右移，防止
    高位通道的 LSB 挪进低位通道的 MSB（r→g、g→b 各差 5 位，串一次就是色边）。
    与逐像素通道平均等价，舍入差 ±1 LSB，肉眼看不出。
    """
    return (a & b) + (((a ^ b) & 0xF7DE) >> 1)


def _halve(src, w, h):
    """整幅 2:1 盒式降采样。w/h 必须是偶数。

    行、列方向的采样都用 array 切片（C 层 memcpy），每输出像素只剩
    三次混合公式的 Python 开销 —— 比旧的逐像素四重循环快一个量级，
    这是「大范围也敢开 ss=2 抗锯齿」的前提。
    """
    ow, oh = w // 2, h // 2
    out = array.array("H", bytes(ow * oh * 2))
    for oy in range(oh):
        r0 = oy * 2 * w
        r1 = r0 + w
        top = zip(src[r0:r0 + w:2], src[r0 + 1:r0 + w:2])
        bot = zip(src[r1:r1 + w:2], src[r1 + 1:r1 + w:2])
        row = array.array("H", [
            _blend565(_blend565(p, q), _blend565(r, s))
            for (p, q), (r, s) in zip(top, bot)])
        out[oy * ow:(oy + 1) * ow] = row
    return out, ow, oh


def band_tiles(ras, ss):
    """整带降采样**一次**，再逐列裁成 466×466。返回按列序的 tile 列表。

    降采样是整带操作（_halve 也是），如果按列做会重复算 cols 遍 ——
    所以这里一次算完再切片。ss=2/4 走切片+混合公式快路径；ss=3 非 2 的幂
    没法级联混合，退回逐像素循环；ss=1 零抗锯齿直接拷贝。
    """
    S = ss
    tw = TILE
    cols = ras.w // (tw * S)
    src = ras.canvas

    if S in (2, 4):
        assert ras.w % 2 == 0 and ras.h % 2 == 0
        img, w, h = src, ras.w, ras.h
        for _ in range(S.bit_length() - 1):
            img, w, h = _halve(img, w, h)
        tiles = []
        for col in range(cols):
            out = array.array("H", bytes(RECORD))
            x0 = col * tw
            for y in range(tw):
                base = (BAND_MARGIN + y) * w + x0
                out[y * tw:(y + 1) * tw] = img[base:base + tw]
            tiles.append(out)
        return tiles

    tiles = []
    for col in range(cols):
        out = array.array("H", bytes(RECORD))
        if S == 1:
            x0 = col * tw
            for y in range(tw):
                src_base = (BAND_MARGIN + y) * ras.w + x0
                out[y * tw:(y + 1) * tw] = src[src_base:src_base + tw]
        else:
            wsrc = ras.w
            inv = 1.0 / (S * S)
            for oy in range(tw):
                rows = [((BAND_MARGIN + oy) * S + dy) * wsrc for dy in range(S)]
                obase = oy * tw
                for ox in range(tw):
                    sx = (col * tw + ox) * S
                    r = g = b = 0
                    for rb in rows:
                        for dx in range(S):
                            v = src[rb + sx + dx]
                            r += (v >> 11) & 0x1F
                            g += (v >> 5) & 0x3F
                            b += v & 0x1F
                    r = int(r * inv + 0.5)
                    g = int(g * inv + 0.5)
                    b = int(b * inv + 0.5)
                    out[obase + ox] = (r << 11) | (g << 5) | b
        tiles.append(out)
    return tiles


def write_header(out_dir, grid):
    lat0, lon0, dlat, dlon, cols, rows = grid
    body = struct.pack("<8sHBBiiiiHHHHII", MAGIC, VERSION, 0, 0,
                       lat0, lon0, dlat, dlon,
                       cols, rows, TILE, TILE, RECORD, BLOCKS_PER_FILE)
    assert len(body) == 44, len(body)
    crc = zlib.crc32(body) & 0xFFFFFFFF
    with open(os.path.join(out_dir, "header.bin"), "wb") as f:
        f.write(body + struct.pack("<I", crc))
    return crc


_LUT = None


def _rgb_lut():
    """RGB565 → RGB888 的 65536 项查表。逐像素算位移在整幅拼接时会慢到没法忍。"""
    global _LUT
    if _LUT is None:
        t = []
        for v in range(65536):
            r = (v >> 11) & 0x1F
            g = (v >> 5) & 0x3F
            b = v & 0x1F
            t.append(bytes((((r << 3) | (r >> 2)),
                            ((g << 2) | (g >> 4)),
                            ((b << 3) | (b >> 2)))))
        _LUT = t
    return _LUT


def write_png(path, w, h, rgb565):
    """把一整块 RGB565 存成 PNG，用来肉眼验收（纯 zlib，不需要 Pillow）。"""
    lut = _rgb_lut()
    raw = bytearray()
    for y in range(h):
        raw.append(0)
        base = y * w
        raw += b"".join(lut[v] for v in rgb565[base:base + w])

    def chunk(tag, data):
        return (struct.pack(">I", len(data)) + tag + data
                + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF))

    with open(path, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n")
        f.write(chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)))
        f.write(chunk(b"IDAT", zlib.compress(bytes(raw), 6)))
        f.write(chunk(b"IEND", b""))


def stipple_mosaic(out_dir, cols, rows):
    """把落盘的 row_*.bin 读回来拼成整图。

    这不只是「看效果」：它走的是 ESP32 端完全一样的路径（按卷名 + 固定偏移取块），
    拼出来对得上，说明卡上的字节和渲染时想的是一回事；顺便也暴露块间有没有缝。
    """
    S = TILE
    W = cols * S
    img = array.array("H", bytes(W * rows * S * 2))
    for row in range(rows):
        groups = (cols + BLOCKS_PER_FILE - 1) // BLOCKS_PER_FILE
        blob = bytearray()
        for g in range(groups):
            path = os.path.join(out_dir, "row_%03d_g%02d.bin" % (row, g))
            with open(path, "rb") as f:
                blob += f.read()
        arr = array.array("H")
        arr.frombytes(bytes(blob[:cols * RECORD]))
        for col in range(cols):
            base = col * S * S
            for y in range(S):
                dst = (row * S + y) * W + col * S
                img[dst:dst + S] = arr[base + y * S: base + (y + 1) * S]
    path = os.path.join(out_dir, "mosaic.png")
    write_png(path, W, rows * S, img)
    return path


def main():
    ap = argparse.ArgumentParser(
        description="OSM PBF/GeoJSON → SD 卡 /map/（header.bin + row_*.bin + nav.bin）")
    src = ap.add_mutually_exclusive_group(required=True)
    src.add_argument("--pbf", help="*.osm.pbf（自带 protobuf 解析，不需要 osmium）")
    src.add_argument("--geojson", help="GeoJSON（osmium export / Overpass 导出），备用通道")
    ap.add_argument("--bbox", required=True,
                    help="latMin,lonMin,latMax,lonMax（十进制度，左下右上）")
    ap.add_argument("--out", default="map", help="输出目录（直接拷进 SD 卡根）")
    ap.add_argument("--dlat", type=int, default=5000, help="纬度步长，微度，默认 5000 (0.005°)")
    ap.add_argument("--dlon", type=int, default=None,
                    help="经度步长，微度；默认按中心纬度算 dLat/cos(lat)")
    ap.add_argument("--route", help="*_route.json，同时生成 nav.bin")
    ap.add_argument("--ss", type=int, default=2, choices=(1, 2, 3, 4),
                    help="超采样倍数：2 抗锯齿（默认，降采样已优化，大范围也能跑）；"
                         "4 更细腻更慢；1 零抗锯齿（出图最快）")
    ap.add_argument("--theme", default="night", choices=tuple(THEMES),
                    help="配色主题：night 深夜黑 / day 日间亮 / contrast 高对比，默认 night")
    ap.add_argument("--no-icons", action="store_true",
                    help="不画单行道箭头 / POI 图标")
    ap.add_argument("--no-labels", action="store_true",
                    help="不画道路名称标注（需要 Pillow + 中文字体）")
    ap.add_argument("--font", help="道路名称标注字体文件路径（默认自动找微软雅黑/黑体/Noto CJK）")
    ap.add_argument("--expand-deg", type=float, default=0.02,
                    help="抓节点的扩边（度）。跨边界的路要靠它拿到界外端点，默认 0.02°≈2km")
    ap.add_argument("--png-tile", help="顺带导出指定格为 PNG 方便验收，格式 row,col[;row,col...]")
    ap.add_argument("--png-mosaic", action="store_true",
                    help="回读所有 row_*.bin 拼成 mosaic.png（顺带验证块间无缝）")
    ap.add_argument("--dry-run", action="store_true", help="只统计要素、不渲染不落盘")
    args = ap.parse_args()

    log = lambda s: print("[MAP] " + s, flush=True)

    # 主题先定：PALETTE（565）给光栅化，THEME_888 给名称标注的 alpha 混合
    global PALETTE, THEME_888
    THEME_888 = THEMES[args.theme]
    PALETTE = {k: _c(v) for k, v in THEME_888.items()}

    label_ctx = None
    if not args.no_labels:
        label_ctx = _load_label_ctx(args.font, args.ss, log)
    log("主题: %s | 图标 %s | 名称标注 %s"
        % (args.theme, "开" if not args.no_icons else "关",
           "开" if label_ctx is not None else "关"))

    lat_min, lon_min, lat_max, lon_max = [float(x) for x in args.bbox.split(",")]
    if not (lat_min < lat_max and lon_min < lon_max):
        raise SystemExit("--bbox 要按 latMin,lonMin,latMax,lonMax 给，且 min < max")

    grid = grid_from_bbox((lat_min, lon_min, lat_max, lon_max), args.dlat, args.dlon)
    lat0, lon0, dlat, dlon, cols, rows = grid
    meters_per_px = dlat * 1e-6 * 111320.0 / TILE
    log("网格: lat0=%d lon0=%d dLat=%d dLon=%d → %d×%d 格（%d 块）"
        % (lat0, lon0, dlat, dlon, cols, rows, cols * rows))
    log("比例尺: %.3f m/px，视野 %.0f×%.0f m/格"
        % (meters_per_px, dlat * 1e-6 * 111320, dlon * 1e-6 * 111320 * math.cos(math.radians((lat_min + lat_max) / 2))))
    total = cols * rows * RECORD
    log("预计占用: %.1f MB（%.1f MiB）" % (total / 1e6, total / 1048576))
    if cols * rows > 4000 and args.ss > 1 and not args.dry_run:
        log("提示: %d 格配 --ss %d 渲染偏慢； ss=1 最快但零抗锯齿，出预览图再考虑"
            % (cols * rows, args.ss))

    if args.pbf:
        feats, extras = collect_features(args.pbf, (lat_min, lon_min, lat_max, lon_max),
                                         args.expand_deg, grid, args.ss, meters_per_px, log)
    else:
        feats, extras = load_geojson(args.geojson, grid, args.ss, meters_per_px, log)

    cnt = Counter(f[1] for f in feats)
    log("要素: " + " / ".join("%s %d" % (k, v) for k, v in sorted(cnt.items())))

    if args.dry_run:
        return

    os.makedirs(args.out, exist_ok=True)
    # 先清掉旧的产物，避免换 bbox / 不带 --route 之后残留上一套的格子和路线
    # （nav.bin 不清的话，这次没给路线，拷卡后设备会把旧路线画在新地图上）
    for name in os.listdir(args.out):
        if name.startswith("row_") and name.endswith(".bin"):
            os.remove(os.path.join(args.out, name))
    for name in ("header.bin", "nav.bin"):
        p = os.path.join(args.out, name)
        if os.path.exists(p):
            os.remove(p)

    want_png = set()
    if args.png_tile:
        for spec in args.png_tile.split(";"):
            spec = spec.strip()
            if not spec:
                continue
            pr, pc = [int(x) for x in spec.split(",")]
            want_png.add((pr, pc))

    t_all = time.time()
    written = 0
    for row in range(rows):
        t0 = time.time()
        ras, drawn = render_band(feats, extras, row, cols, args.ss,
                                 label_ctx, icons=not args.no_icons)
        tiles = band_tiles(ras, args.ss)
        fh = None
        group = -1
        for col in range(cols):
            g = col // BLOCKS_PER_FILE
            if g != group:
                if fh:
                    fh.close()
                fh = open(os.path.join(args.out, "row_%03d_g%02d.bin" % (row, g)), "wb")
                group = g
            tile = tiles[col]
            fh.write(tile.tobytes())
            written += RECORD
            if (row, col) in want_png:
                write_png(os.path.join(args.out, "tile_%03d_%03d.png" % (row, col)),
                          TILE, TILE, tile)
                log("导出 PNG: %s" % os.path.join(args.out, "tile_%03d_%03d.png" % (row, col)))
        if fh:
            fh.close()
        log("row %d/%d 完成（%d 要素，%.1fs）" % (row + 1, rows, drawn, time.time() - t0))

    crc = write_header(args.out, grid)
    log("header.bin: %d 字节，crc32=0x%08X" % (48, crc))
    log("地图数据: %.1f MB，用时 %.1fs" % (written / 1e6, time.time() - t_all))

    if args.png_mosaic:
        t0 = time.time()
        path = stipple_mosaic(args.out, cols, rows)
        log("mosaic: %s（%d×%d，%.1fs）" % (path, cols * TILE, rows * TILE, time.time() - t0))

    if args.route:
        sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
        from navbin import load_route_json, write_nav_bin
        pts, steps = load_route_json(args.route)
        bad = [p for p in pts if not (lat_min <= p[0] / 1e6 <= lat_max and lon_min <= p[1] / 1e6 <= lon_max)]
        if bad:
            log("警告: 路线有 %d 个点落在 bbox 外（%d/%d），设备上会显示「区域外」"
                % (len(bad), len(bad), len(pts)))
        size = write_nav_bin(os.path.join(args.out, "nav.bin"), pts, steps)
        log("nav.bin: %d 字节 = 6 + %d×16" % (size, len(pts)))

    manifest = os.path.join(args.out, "manifest.txt")
    with open(manifest, "w", encoding="utf-8") as f:
        f.write("Orbis offline map\n")
        f.write("lat0=%d lon0=%d dLat=%d dLon=%d cols=%d rows=%d tile=%d ss=%d\n"
                % (lat0, lon0, dlat, dlon, cols, rows, TILE, args.ss))
        f.write("bbox=%.6f,%.6f,%.6f,%.6f\n" % (lat_min, lon_min, lat_max, lon_max))
        f.write("theme=%s icons=%s labels=%s\n"
                % (args.theme, "off" if args.no_icons else "on",
                   "off" if label_ctx is None else "on"))
        f.write("recordSize=%d blocksPerFile=%d\n" % (RECORD, BLOCKS_PER_FILE))
        for row in (0, rows - 1):
            f.write("row %d: lat %.6f ~ %.6f\n"
                    % (row, (lat0 - (row + 1) * dlat) / 1e6, (lat0 - row * dlat) / 1e6))
        for col in (0, cols - 1):
            f.write("col %d: lon %.6f ~ %.6f\n"
                    % (col, (lon0 + col * dlon) / 1e6, (lon0 + (col + 1) * dlon) / 1e6))
    log("manifest: %s" % manifest)
    log("拷卡：把 %s 整个目录放到 SD 卡根并改名 map/（FAT32，不要 exFAT）" % args.out)


def load_geojson(path, grid, ss, meters_per_px, log):
    """备用通道：先把 OSM 转成 GeoJSON（osmium export / Overpass），再走同一套渲染。

    几何是 [lon, lat] 十进制度；属性沿用 OSM 标签（osmium export 会把标签摊平）。
    """
    lat0, lon0, dlat, dlon, cols, rows = grid
    S = ss
    with open(path, encoding="utf-8") as f:
        d = json.load(f)
    items = d.get("features") if isinstance(d, dict) else d
    if not items:
        raise SystemExit("GeoJSON 里没有 features")

    def proj(lon, lat):
        return (((lon * 1e6 - lon0) * TILE * S / dlon),
                ((lat0 - lat * 1e6) * TILE * S / dlat))

    feats = []
    oneways = []
    pois = []
    labels = []
    seen_grid = {}
    cell = 300 * S
    for it in items:
        geom = it.get("geometry") or {}
        tags = {k: v for k, v in (it.get("properties") or {}).items() if isinstance(v, str)}
        gtype = geom.get("type")

        # POI 点要素（amenity 等挂在 Point 上）
        if gtype == "Point":
            pt = classify_poi(tags)
            if pt:
                lon, lat = geom["coordinates"]
                pois.append((pt, proj(lon, lat)))
            continue

        cls = classify(tags)
        if cls is None:
            continue
        layer, key = cls
        parts = []
        if gtype == "LineString":
            parts = [geom["coordinates"]]
        elif gtype == "MultiLineString":
            parts = geom["coordinates"]
        elif gtype == "Polygon":
            parts = geom["coordinates"]
        elif gtype == "MultiPolygon":
            parts = [ring for poly in geom["coordinates"] for ring in poly]
        else:
            continue
        paths = []
        for part in parts:
            pts = [proj(x, y) for x, y in part]
            if len(pts) >= 2:
                paths.append(pts)
        if not paths:
            continue
        xs = [p[0] for path in paths for p in path]
        ys = [p[1] for path in paths for p in path]
        bb = (min(xs), min(ys), max(xs), max(ys))
        if layer in POLY_LAYERS:
            feats.append((POLY_ORDER.get(layer, 0), layer, layer, paths, bb, 0.0))
        elif layer == "road":
            wm, ckey = ROAD_STYLE[key]
            feats.append((0, layer, ckey, paths, bb, max(1.0 * S, wm / meters_per_px * S)))
            ow = tags.get("oneway")
            for p in paths:
                if ow == "-1":
                    oneways.append(list(reversed(p)))
                elif ow in ONEWAY_YES or key in LINK_CLASSES:
                    oneways.append(p)
            name = tags.get("name")
            if name and key in LABEL_CLASSES and len(name) <= LABEL_MAX_CHARS:
                for p in paths:
                    lab = _label_point(p, name)
                    if lab and not _label_dup(seen_grid, lab, cell):
                        labels.append(lab)
        elif layer == "rail":
            feats.append((0, layer, "rail", paths, bb, max(1.0 * S, 2.0 / meters_per_px * S)))
        else:
            feats.append((0, layer, "waterline", paths, bb,
                          max(1.0 * S, (6.0 if key == "river" else 2.0) / meters_per_px * S)))
    feats.sort(key=lambda f: (f[0], f[5]))
    log("GeoJSON: %d 个要素可用；单行道 %d / POI %d / 名称标注 %d"
        % (len(feats), len(oneways), len(pois), len(labels)))
    return feats, {"oneways": oneways, "pois": pois, "labels": labels}


if __name__ == "__main__":
    main()
