#!/usr/bin/env python3
"""离线预览：不开硬件也能看主页长什么样。

和 preview_face.py 同样的思路（解析 font_*.cpp 的 2bpp 字形表 → 按 1/16 覆盖率
混合进 RGB565 帧缓冲 → 输出 PNG），区别只是这里渲染的是主页，而且不依赖
numpy / Pillow（用 zlib 手写 PNG），机器上没装 Python 图像库也能跑。

用法：
    python tools/preview_home.py                  # 输出到 .screenshots/
    python tools/preview_home.py --out docs       # 输出到 docs/（README 用图）
    python tools/preview_home.py --name home_off   # 换个输出文件名
    python tools/preview_home.py --batt 46:chg     # 顶部画成「充电中 46%」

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
SCREEN_R = 233
BRAND_Y = 100
TILE_Y = 214
NAME_Y = 296
DESC_Y = 336
HINT_Y = 396

# 顶部电池指示（home_face.cpp 的 BATT_* 常量）
BATT_CY = 72
BATT_HW, BATT_HH = 17.0, 10.0
BATT_R, BATT_BORDER = 5.0, 2.0
BATT_TEXT_GAP = 8
LOW_BATT_PCT = 15

# home_face.cpp 的 APPS[]：图标类型、名字、说明、图标 scale
APPS = [
    ("note", "媒体", "播放控制", 13),
    ("blob", "Bloub", "眨眼小墨点", 23),
    ("gear", "设置", "屏幕亮度", 26),
]

# 一排图标的尺寸随条数收放（home_face.cpp 的 TILE_R / TILE_GAP 同一条公式）
TILE_R = 76 if len(APPS) <= 2 else 58
TILE_GAP = 168 if len(APPS) <= 2 else 134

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
COL_WARN = rgb565(255, 176, 32)
# 预览专用：圆屏外那一圈（设备上没有这个颜色，是不发光的黑）
COL_BEZEL = rgb565(20, 22, 27)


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

    def ink_mid(self, text):
        """墨迹的垂直中心（相对行顶），和 home_face.cpp 的 textInkMid 同一口径。

        数字墨迹只占行顶下方 7..24 那 17px，用 lineHeight/ascent 居中会偏低 4px。
        """
        tops, bottoms = [], []
        for ch in text:
            g = self.glyphs.get(ord(ch))
            if not g:
                continue
            tops.append(g[4])
            bottoms.append(g[4] + g[2])
        if not tops:
            return self.ascent // 2
        return (min(tops) + max(bottoms)) // 2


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


def round_rect_dist(px, py, cx, cy, hw, hh, r):
    """ui_draw.h 的 roundRectDist：内部为正，四角圆弧 + 直边距离。"""
    qx = abs(px - cx) - (hw - r)
    qy = abs(py - cy) - (hh - r)
    ax = qx if qx > 0 else 0.0
    ay = qy if qy > 0 else 0.0
    m = qx if qx > qy else qy
    return r - ((0.0 if m > 0 else m) + math.sqrt(ax * ax + ay * ay))


def fill_round_rect(s, cx, cy, hw, hh, r, color):
    r = min(r, hw, hh)
    for y in range(int(math.floor(cy - hh - 1)), int(math.ceil(cy + hh + 1)) + 1):
        for x in range(int(math.floor(cx - hw - 1)), int(math.ceil(cx + hw + 1)) + 1):
            d = round_rect_dist(x + 0.5, y + 0.5, cx, cy, hw, hh, r)
            if d > -0.5:
                s.blend(x, y, color, coverage(d))


def stroke_round_rect(s, cx, cy, hw, hh, r, width, color):
    half = width * 0.5
    ohw, ohh = hw + half, hh + half
    ihw, ihh = hw - half, hh - half
    ir = max(r - half, 0.0)
    for y in range(int(math.floor(cy - ohh - 1)), int(math.ceil(cy + ohh + 1)) + 1):
        for x in range(int(math.floor(cx - ohw - 1)), int(math.ceil(cx + ohw + 1)) + 1):
            d_out = round_rect_dist(x + 0.5, y + 0.5, cx, cy, ohw, ohh, r + half)
            if d_out <= -0.5:
                continue
            d_in = round_rect_dist(x + 0.5, y + 0.5, cx, cy, ihw, ihh, ir)
            d = min(d_out, -d_in)
            if d > -0.5:
                s.blend(x, y, color, coverage(d))


def dim565(c, t):
    """RGB565 往黑色压暗：t=16 原色。"""
    r, g, b = (c >> 11) & 0x1F, (c >> 5) & 0x3F, c & 0x1F
    return ((r * t // 16) << 11) | ((g * t // 16) << 5) | (b * t // 16)


def draw_bolt(s, cx, cy, color):
    fill_triangle(s, cx + 2, cy - 7, cx - 4, cy + 1, cx + 0, cy + 1, color)
    fill_triangle(s, cx - 2, cy + 7, cx + 4, cy - 1, cx + 0, cy - 1, color)


def draw_battery(s, body, pct=None, charging=False, present=True, plugged=None):
    """顶部电量指示：描边 + 正极凸点 + 电量条 / 闪电 + 左侧百分比，整组在 CX 居中。

    plugged 不传就跟 charging 一致；单独传 True 表示「插着电但已充满」（闪电常亮、不再呼吸）。
    """
    if plugged is None:
        plugged = charging

    col = COL_DIMMER
    text_col = COL_DIMMER
    if not present:
        col = text_col = COL_RING
    elif plugged:
        col = dim565(COL_ACCENT, 16) if charging else COL_ACCENT  # 预览取呼吸最亮的一帧
        text_col = COL_ACCENT
    elif pct is not None and pct <= LOW_BATT_PCT:
        col = text_col = COL_WARN

    # 百分比宽度随位数变（33 / 46 / 59），按实际字宽把「文字 + 图标」一起居中
    show_text = present and pct is not None
    text = "%d%%" % pct if show_text else ""
    text_w = body.width(text) if show_text else 0
    gap = BATT_TEXT_GAP if show_text else 0
    icon_w = int(2 * BATT_HW + 3)
    left = int(CX - (text_w + gap + icon_w) // 2)
    icon_cx = int(left + text_w + gap + BATT_HW)

    stroke_round_rect(s, icon_cx, BATT_CY, BATT_HW, BATT_HH, BATT_R, BATT_BORDER, col)
    fill_round_rect(s, icon_cx + BATT_HW + 1.5, BATT_CY, 1.5, 5.0, 1.2, col)

    iw = BATT_HW - BATT_BORDER - 2.0
    ih = BATT_HH - BATT_BORDER - 1.0

    if plugged:
        draw_bolt(s, icon_cx, BATT_CY, COL_TEXT)
    elif present and pct:
        full = 2.0 * iw
        fw = max(full * pct / 100.0, 3.0)
        fw = min(fw, full)
        fill_round_rect(s, (icon_cx - iw) + fw * 0.5, BATT_CY, fw * 0.5, ih, 1.0, col)

    if show_text:
        body.draw(s, left, BATT_CY - body.ink_mid(text), text_col, text)


def draw_blob_icon(s, cx, cy, r, color):
    """小墨点：浅色团块 + 两只竖瞳（用底色挖出来）。眼睛比例照 Bloub 页面的实测值缩放。"""
    fill_circle(s, cx, cy, r, color)
    eye_r = int(r * 0.093 + 0.5)       # 半宽
    eye_stem = int(r * 0.113 + 0.5)    # 直段半长
    eye_dx = int(r * 0.267 + 0.5)      # 中心距的一半
    eye_dy = -(r // 15)                # 略微偏上
    for sx in (-1, 1):
        fill_capsule(s, cx + sx * eye_dx, cy + eye_dy, eye_stem, eye_r, COL_TILE)


def draw_gear(s, cx, cy, r, color):
    """齿轮：齿根圆 + 8 个平顶齿 + 中间挖孔，和 ui_draw.h 的 drawGearIcon 同一套包络。"""
    root = r * 0.74
    hole = r * 0.32
    span = r - root
    ext = int(math.ceil(r + 0.5))
    for y in range(cy - ext, cy + ext + 1):
        dy = y + 0.5 - cy
        for x in range(cx - ext, cx + ext + 1):
            dx = x + 0.5 - cx
            d = math.hypot(dx, dy)
            if d > r + 0.5:
                continue
            e = math.cos(math.atan2(dy, dx) * 8.0)
            k = min(max((e - 0.15) * 1.82, 0.0), 1.0)
            top = root + span * k
            if d > top + 0.5:
                continue
            s.blend(x, y, color, coverage(min(top - d, d - hole)))


def tile_x(index):
    first = CX - (len(APPS) - 1) * TILE_GAP // 2
    return first + index * TILE_GAP


def apply_bezel(s, color=None, r=SCREEN_R):
    """把圆屏外的像素涂成面板底色（仅预览用，设备上那圈就是不发光）。

    边缘按 1/16 覆盖率混合，和屏内元素的抗锯齿是同一套口径，圆边不会有锯齿。
    """
    if color is None:
        color = COL_BEZEL
    for y in range(SCREEN_H):
        for x in range(SCREEN_W):
            d = r - math.hypot(x + 0.5 - CX, y + 0.5 - CY)  # 正 = 屏内
            if d >= 0.5:
                continue
            cov = coverage(-d)
            if cov:
                s.blend(x, y, color, cov)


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
    ap.add_argument("--batt", default="84",
                    help="电量指示：84 / 84:chg（充电中）/ 8（低电量）/ off（没插电池）")
    args = ap.parse_args()

    here = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    title = Font(os.path.join(here, "src", "font_title_30.cpp"))
    body = Font(os.path.join(here, "src", "font_body_22.cpp"))
    os.makedirs(os.path.join(here, args.out), exist_ok=True)

    pct, charging, present = 84, False, True
    plugged = None
    if args.batt == "off":
        pct, present = None, False
    else:
        head, _, tail = args.batt.partition(":")
        pct = int(head)
        charging = tail == "chg"
        plugged = charging or tail == "full"

    s = Surface()

    # 主页不画外圈（AMOLED 黑底不发光，边界就是屏幕的物理圆边）

    # 顶部品牌字（主页不显示 BLE 状态：蓝牙只在媒体页里才启动）
    body.draw_centered(s, BRAND_Y, COL_DIMMER, "Orbis")

    # 顶部电量指示
    draw_battery(s, body, pct, charging, present, plugged)

    # 图标 + 名称 + 说明（对应 home_face.cpp 的 APPS[]）
    for i, (icon, name, desc, scale) in enumerate(APPS):
        x = tile_x(i)
        fill_circle(s, x, TILE_Y, TILE_R, COL_TILE)
        stroke_circle(s, x, TILE_Y, TILE_R, 1.0, COL_RING)
        if icon == "blob":
            draw_blob_icon(s, x, TILE_Y, scale, COL_TEXT)
        elif icon == "gear":
            draw_gear(s, x, TILE_Y, scale, COL_ACCENT)
        else:
            # 音符墨迹重心偏左，右移半个 scale 做视觉居中
            draw_note_icon(s, x + scale // 2, TILE_Y, scale, COL_ACCENT)

        # 文字按各自图标居中（一排多个功能时也对得上）
        title.draw(s, x - title.width(name) // 2, NAME_Y, COL_TEXT, name)
        body.draw(s, x - body.width(desc) // 2, DESC_Y, COL_DIM, desc)

    # 底部提示
    body.draw_centered(s, HINT_Y, COL_DIMMER, "轻触图标进入")

    # 圆屏外的部分填成深灰，纯粹为了在预览图里看出「这是块圆屏」——
    # 主页自己已经不画任何边界了，设备上那里就是不发光。
    apply_bezel(s)

    path = os.path.join(here, args.out, args.name + ".png")
    save_png(path, s.fb)
    print(path)


if __name__ == "__main__":
    main()
