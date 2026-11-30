#!/usr/bin/env python3
"""离线预览：不开硬件也能看主页长什么样。

和 preview_face.py 同样的思路（解析 font_*.cpp 的 2bpp 字形表 → 按 1/16 覆盖率
混合进 RGB565 帧缓冲 → 输出 PNG），区别只是这里渲染的是主页，而且不依赖
numpy / Pillow（用 zlib 手写 PNG），机器上没装 Python 图像库也能跑。

用法：
    python tools/preview_home.py                  # 输出到 .screenshots/
    python tools/preview_home.py --out docs       # 输出到 docs/（README 用图）
    python tools/preview_home.py --name home_off   # 换个输出文件名

注意：布局常量是 home_face.cpp 的一份拷贝，改布局时两边都要同步（否则预览会骗人）。
"""

import argparse
import math
import os
import re
import struct
import zlib

SCREEN_W = SCREEN_H = 466
CX = CY = 233

RING_R_OUT, RING_R_IN = 230, 224
BRAND_Y = 100
TILE_Y = 214
TILE_R = 76
TILE_GAP = 168
NAME_Y = 296
DESC_Y = 336
HINT_Y = 396

# home_face.cpp 的 APPS[]：图标类型、名字、说明、图标 scale
APPS = [
    ("note", "媒体", "音乐播放控制", 17),
    ("blob", "Bloub", "会眨眼的小墨点", 30),
]

COVERAGE_TAB = [0, 5, 11, 16]


def rgb565(r, g, b):
    return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3)


COL_BG = rgb565(0, 0, 0)
COL_RING = rgb565(38, 46, 60)
COL_TILE = rgb565(16, 22, 32)
COL_ACCENT = rgb565(0, 214, 255)
COL_TEXT = rgb565(232, 238, 248)
COL_DIM = rgb565(176, 188, 208)
COL_DIMMER = rgb565(104, 116, 136)


class Surface:
    """RGB565 帧缓冲 + cjkBlendPixel 的等价实现。"""

    def __init__(self):
        self.fb = [0] * (SCREEN_W * SCREEN_H)

    def blend(self, x, y, color, cov):
        if cov <= 0 or x < 0 or y < 0 or x >= SCREEN_W or y >= SCREEN_H:
            return
        i = y * SCREEN_W + x
        if cov >= 16:
            self.fb[i] = color
            return
        d = self.fb[i]
        inv = 16 - cov
        rb = ((color & 0xF81F) * cov + (d & 0xF81F) * inv) >> 4
        g = ((color & 0x07E0) * cov + (d & 0x07E0) * inv) >> 4
        self.fb[i] = (rb & 0xF81F) | (g & 0x07E0)

    def fill_rect(self, x, y, w, h, color):
        for yy in range(max(y, 0), min(y + h, SCREEN_H)):
            base = yy * SCREEN_W
            for xx in range(max(x, 0), min(x + w, SCREEN_W)):
                self.fb[base + xx] = color


class Font:
    def __init__(self, path):
        src = open(path, encoding="utf-8").read()
        table = src.split("static const uint8_t BITS")[0]
        self.glyphs = {}
        for m in re.finditer(r"\{0x([0-9A-F]+),(\d+),(\d+),(\d+),(-?\d+),(-?\d+),(\d+)\}", table):
            g = m.groups()
            self.glyphs[int(g[0], 16)] = tuple(int(v) for v in g[1:])
        body = src.split("static const uint8_t BITS[] = {")[1].split("};")[0]
        self.bits = bytes(int(v, 16) for v in re.findall(r"0x([0-9A-F]{2})", body))
        head, _sep, tail = src.strip().rpartition("BITS, ")
        self.count, self.line_height, self.ascent = (int(n) for n in re.findall(r"\d+", tail))

    def advance(self, cp):
        g = self.glyphs.get(cp)
        return g[5] if g else self.ascent // 2

    def width(self, text):
        return sum(self.advance(ord(c)) for c in text)

    def draw(self, surf, x, y_top, color, text):
        pen = x
        for ch in text:
            g = self.glyphs.get(ord(ch))
            if g:
                off, w, h, xoff, yoff, _adv = g
                stride = (w + 3) // 4
                for yy in range(h):
                    for xx in range(w):
                        byte = self.bits[off + yy * stride + (xx >> 2)]
                        cov = COVERAGE_TAB[(byte >> (6 - 2 * (xx & 3))) & 3]
                        if cov:
                            surf.blend(pen + xoff + xx, y_top + yoff + yy, color, cov)
            pen += self.advance(ord(ch))
        return pen - x

    def draw_centered(self, surf, y, color, text):
        self.draw(surf, (SCREEN_W - self.width(text)) // 2, y, color, text)


def coverage(d):
    if d <= -0.5:
        return 0
    if d >= 0.5:
        return 16
    return int((d + 0.5) * 16.0 + 0.5)


def fill_circle(s, cx, cy, r, color):
    r2 = (r + 0.5) ** 2
    for y in range(cy - r - 1, cy + r + 2):
        dy = y + 0.5 - cy
        for x in range(cx - r - 1, cx + r + 2):
            dx = x + 0.5 - cx
            d2 = dx * dx + dy * dy
            if d2 > r2:
                continue
            s.blend(x, y, color, coverage(r - math.sqrt(d2)))


def stroke_circle(s, cx, cy, r, width, color):
    half = width * 0.5
    ro, ri = r + half, r - half
    ro2, ri2 = (ro + 0.5) ** 2, (ri - 0.5) ** 2
    yr = int(math.ceil(ro + 0.5))
    for y in range(cy - yr, cy + yr + 1):
        dy = y + 0.5 - cy
        for x in range(cx - yr, cx + yr + 1):
            dx = x + 0.5 - cx
            d2 = dx * dx + dy * dy
            if d2 > ro2 or d2 < ri2:
                continue
            dist = math.sqrt(d2)
            s.blend(x, y, color, coverage(min(ro - dist, dist - ri)))


def edge_dist(px, py, qx, qy, tx, ty, x, y):
    ex, ey = qx - px, qy - py
    ln = math.hypot(ex, ey)
    if ln <= 0:
        return 1e9
    d = (ex * (y - py) - ey * (x - px)) / ln
    return -d if (ex * (ty - py) - ey * (tx - px)) < 0 else d


def fill_triangle(s, x0, y0, x1, y1, x2, y2, color):
    for y in range(min(y0, y1, y2), max(y0, y1, y2) + 1):
        py = y + 0.5
        for x in range(min(x0, x1, x2), max(x0, x1, x2) + 1):
            px = x + 0.5
            d = min(edge_dist(x0, y0, x1, y1, x2, y2, px, py),
                    edge_dist(x1, y1, x2, y2, x0, y0, px, py),
                    edge_dist(x2, y2, x0, y0, x1, y1, px, py))
            if d > -0.5:
                s.blend(x, y, color, coverage(d))


def draw_note_icon(s, cx, cy, scale, color):
    fill_circle(s, cx - scale, cy + scale, scale, color)
    s.fill_rect(cx - scale // 2, cy - scale * 2, scale // 2 + 1, scale * 3, color)
    fill_triangle(s, cx - scale // 2, cy - scale * 2,
                  cx - scale // 2, cy - scale,
                  cx + scale, cy - scale * 2 + scale // 2, color)


def fill_capsule(s, cx, cy, half_len, r, color):
    """竖立胶囊：两端半圆 + 中间直边，和 ui_draw.h 的 fillCapsuleAA 同一套距离判定。"""
    rr = r + 0.5
    rr2 = rr * rr
    for y in range(cy - half_len - r - 1, cy + half_len + r + 2):
        dy = abs(y + 0.5 - cy) - half_len
        ey = dy if dy > 0 else 0.0
        for x in range(cx - r - 1, cx + r + 2):
            dx = x + 0.5 - cx
            d2 = dx * dx + ey * ey
            if d2 > rr2:
                continue
            s.blend(x, y, color, coverage(r - math.sqrt(d2)))


def draw_blob_icon(s, cx, cy, r, color):
    """小墨点：浅色团块 + 两只竖瞳（用底色挖出来）。眼睛比例照 Bloub 页面的实测值缩放。"""
    fill_circle(s, cx, cy, r, color)
    eye_r = int(r * 0.093 + 0.5)       # 半宽
    eye_stem = int(r * 0.113 + 0.5)    # 直段半长
    eye_dx = int(r * 0.267 + 0.5)      # 中心距的一半
    eye_dy = -(r // 15)                # 略微偏上
    for sx in (-1, 1):
        fill_capsule(s, cx + sx * eye_dx, cy + eye_dy, eye_stem, eye_r, COL_TILE)


def tile_x(index):
    first = CX - (len(APPS) - 1) * TILE_GAP // 2
    return first + index * TILE_GAP


def save_png(path, fb):
    rows = bytearray()
    for y in range(SCREEN_H):
        rows.append(0)  # filter type 0
        base = y * SCREEN_W
        for x in range(SCREEN_W):
            v = fb[base + x]
            r, g, b = (v >> 11) & 0x1F, (v >> 5) & 0x3F, v & 0x1F
            rows += bytes(((r << 3) | (r >> 2), (g << 2) | (g >> 4), (b << 3) | (b >> 2)))

    def chunk(tag, data):
        body = tag + data
        return struct.pack(">I", len(data)) + body + struct.pack(">I", zlib.crc32(body) & 0xFFFFFFFF)

    ihdr = struct.pack(">IIBBBBB", SCREEN_W, SCREEN_H, 8, 2, 0, 0, 0)
    with open(path, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n")
        f.write(chunk(b"IHDR", ihdr))
        f.write(chunk(b"IDAT", zlib.compress(bytes(rows), 9)))
        f.write(chunk(b"IEND", b""))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", default=".screenshots")
    ap.add_argument("--name", default="media_home")
    args = ap.parse_args()

    here = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    title = Font(os.path.join(here, "src", "font_title_30.cpp"))
    body = Font(os.path.join(here, "src", "font_body_22.cpp"))
    os.makedirs(os.path.join(here, args.out), exist_ok=True)

    s = Surface()

    # 外圈（和媒体页同一圈）
    stroke_circle(s, CX, CY, (RING_R_OUT + RING_R_IN) / 2, RING_R_OUT - RING_R_IN, COL_RING)

    # 顶部品牌字（主页不显示 BLE 状态：蓝牙只在媒体页里才启动）
    body.draw_centered(s, BRAND_Y, COL_DIMMER, "Orbis")

    # 图标 + 名称 + 说明（对应 home_face.cpp 的 APPS[]）
    for i, (icon, name, desc, scale) in enumerate(APPS):
        x = tile_x(i)
        fill_circle(s, x, TILE_Y, TILE_R, COL_TILE)
        stroke_circle(s, x, TILE_Y, TILE_R, 1.0, COL_RING)
        if icon == "blob":
            draw_blob_icon(s, x, TILE_Y, scale, COL_TEXT)
        else:
            # 音符墨迹重心偏左，右移半个 scale 做视觉居中
            draw_note_icon(s, x + scale // 2, TILE_Y, scale, COL_ACCENT)

        # 文字按各自图标居中（一排多个功能时也对得上）
        title.draw(s, x - title.width(name) // 2, NAME_Y, COL_TEXT, name)
        body.draw(s, x - body.width(desc) // 2, DESC_Y, COL_DIM, desc)

    # 底部提示
    body.draw_centered(s, HINT_Y, COL_DIMMER, "轻触图标进入")

    path = os.path.join(here, args.out, args.name + ".png")
    save_png(path, s.fb)
    print(path)


if __name__ == "__main__":
    main()
