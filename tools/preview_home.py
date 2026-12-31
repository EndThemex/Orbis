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
    python tools/preview_home.py --page 1          # 第 1 个功能页（媒体），存成 home_app1.png
    python tools/preview_home.py --page info       # 主页（默认页，2×2 读数 + 侧边页名），存成 home_info.png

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
HINT_Y = 396

# 主页（第 0 页）的 4 个读数排成 2×2 圆角卡片网格：标签在上、数值在下
# （home_face.cpp 的 INFO_COL_X / INFO_ROW_Y / INFO_LABEL_DY / INFO_VALUE_DY / INFO_CARD_*）
INFO_COL_X = (153, 313)
INFO_ROW_Y = (206, 318)
INFO_LABEL_DY = -24
INFO_VALUE_DY = 18
INFO_CARD_W = 150
INFO_CARD_H = 100
INFO_CARD_R = 20.0

# 演示读数：固件里是 AXP2101 电压 / millis() / temperatureRead() / getFreeHeap()
INFO_DEMO = [
    ("电池", "4.02 V"),
    ("运行", "02:34:11"),
    ("温度", "42 C"),
    ("内存", "128 KB"),
]

# 功能页：图标居中，标题/说明沿圆边排、每个字按切线旋转（home_face.cpp 的同名常量）
BIG_TILE_Y = 233
TILE_SPRITE_W = 120
APP_HINT_Y = 356
ARC_EDGE_R = 214.0     # 字底所在的圆（屏半径 233，留 19px）
TITLE_SCALE = 1.35     # 30px 字形 → 约 40px
DESC_SCALE = 1.00      # 30px 原尺寸（原来是 22px）
ARC_GAP_DEG = 6.0      # 相邻两字之间的圆心角
ARC_SWEEP_DEG = 30.0   # 翻页时文字从本侧下方转进来走的角

# 分页圆点（home_face.cpp 的 DOT_Y / DOT_GAP）
DOT_Y = 438
DOT_GAP = 22

# 顶部电池指示（home_face.cpp 的 BATT_* 常量）
BATT_CY = 72
BATT_HW, BATT_HH = 17.0, 10.0
BATT_R, BATT_BORDER = 5.0, 2.0
BATT_TEXT_GAP = 8
LOW_BATT_PCT = 15

# home_face.cpp 的 APPS[]：图标类型、名字、说明、图标 scale
# scale 按「墨迹高度 110 左右」配：时钟 50、音符 28 → 84×112，Bloub 52 → 白团 104，
# 齿轮 55 → 外径 110
APPS = [
    ("clock", "时钟", "数字表盘", 50),
    ("note", "媒体", "播放控制", 28),
    ("blob", "Bloub", "眨眼小墨点", 52),
    ("gear", "设置", "屏幕亮度", 55),
]

# 分页总数 = 信息页 1 页 + 每个功能 1 页
PAGE_COUNT = 1 + len(APPS)

COVERAGE_TAB = [0, 5, 11, 16]


def rgb565(r, g, b):
    return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3)


COL_BG = rgb565(0, 0, 0)
COL_CARD = rgb565(12, 17, 25)
COL_CARD_EDGE = rgb565(36, 46, 62)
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
            self.draw_glyph(surf, pen, y_top, color, ch)
            pen += self.advance(ord(ch))
        return pen - x

    def draw_glyph(self, surf, pen_x, y_top, color, ch):
        """单字绘制（对应 cjk_font.h 的 cjkDrawGlyph）：pen_x 是笔位，字落在 pen_x + xoff。"""
        g = self.glyphs.get(ord(ch))
        if not g:
            return
        off, w, h, xoff, yoff, _adv = g
        stride = (w + 3) // 4
        for yy in range(h):
            for xx in range(w):
                byte = self.bits[off + yy * stride + (xx >> 2)]
                cov = COVERAGE_TAB[(byte >> (6 - 2 * (xx & 3))) & 3]
                if cov:
                    surf.blend(pen_x + xoff + xx, y_top + yoff + yy, color, cov)

    def draw_glyph_rotated(self, surf, cx, cy, angle, scale, color, ch):
        """旋转 + 缩放绘制单字，对应 cjk_font.cpp 的 cjkDrawGlyphRotated。

        逐目标像素做「屏 → 字形局部」的逆变换，覆盖率双线性采样：
        2bpp 只有 4 级灰阶，最近邻在斜边上会有明显台阶。
        """
        g = self.glyphs.get(ord(ch))
        if not g:
            return
        off, w, h, _xoff, _yoff, _adv = g
        if w == 0 or h == 0:
            return
        ca, sa = math.cos(angle), math.sin(angle)
        hw, hh = w * scale * 0.5, h * scale * 0.5
        ex = abs(ca) * hw + abs(sa) * hh
        ey = abs(sa) * hw + abs(ca) * hh
        x0 = max(0, int(math.floor(cx - ex)))
        x1 = min(SCREEN_W - 1, int(math.ceil(cx + ex)))
        y0 = max(0, int(math.floor(cy - ey)))
        y1 = min(SCREEN_H - 1, int(math.ceil(cy + ey)))
        stride = (w + 3) // 4
        inv = 1.0 / scale
        w2, h2 = w * 0.5, h * 0.5

        def cov(xx, yy):
            if xx < 0 or yy < 0 or xx >= w or yy >= h:
                return 0.0
            byte = self.bits[off + yy * stride + (xx >> 2)]
            return float(COVERAGE_TAB[(byte >> (6 - 2 * (xx & 3))) & 3])

        for py in range(y0, y1 + 1):
            dy = py + 0.5 - cy
            for px in range(x0, x1 + 1):
                dx = px + 0.5 - cx
                lx = (ca * dx + sa * dy) * inv + w2
                ly = (-sa * dx + ca * dy) * inv + h2
                if lx < 0 or ly < 0 or lx >= w or ly >= h:
                    continue
                ix, iy = int(lx), int(ly)
                fx, fy = lx - ix, ly - iy
                c00, c10 = cov(ix, iy), cov(ix + 1, iy)
                c01, c11 = cov(ix, iy + 1), cov(ix + 1, iy + 1)
                top = c00 + (c10 - c00) * fx
                bot = c01 + (c11 - c01) * fx
                c = int(top + (bot - top) * fy + 0.5)
                if c:
                    surf.blend(px, py, color, min(c, 16))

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


def draw_clock_icon(s, cx, cy, r, color):
    """数字表盘图标：圆角方框 + 中间两个冒号点，和 ui_draw.h 的 drawDigitalClockIcon 一致。"""
    stroke_round_rect(s, cx, cy, r, r * 0.70, r * 0.32, 7.0, color)
    dot_r = int(r * 0.115 + 0.5)
    dot_dy = int(r * 0.27)
    fill_circle(s, cx, cy - dot_dy, dot_r, color)
    fill_circle(s, cx, cy + dot_dy, dot_r, color)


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


def draw_info_cell(s, col, row, label, value, value_col, body, title, dy=0):
    """一格读数：先铺圆角卡（深色卡底 + 1px 描边），再排标签（22px 灰）在上、
    数值（30px）在下，各自按字宽在卡片中心居中。

    和 home_face.cpp 的 drawInfoCell 同一口径 —— 用 ascent/2 对齐的话
    22px 和 30px 的字基线不一致，看着会一高一低。
    """
    cx = INFO_COL_X[col]
    cy = INFO_ROW_Y[row] + dy
    fill_round_rect(s, cx, cy, INFO_CARD_W * 0.5, INFO_CARD_H * 0.5, INFO_CARD_R, COL_CARD)
    stroke_round_rect(s, cx, cy, INFO_CARD_W * 0.5, INFO_CARD_H * 0.5, INFO_CARD_R, 1.0,
                      COL_CARD_EDGE)
    body.draw(s, cx - body.width(label) // 2, cy + INFO_LABEL_DY - body.ink_mid(label),
              COL_DIM, label)
    title.draw(s, cx - title.width(value) // 2, cy + INFO_VALUE_DY - title.ink_mid(value),
               value_col, value)


def draw_info_page(s, body, title, dy=0, sweep=0.0, labels=True):
    """第 0 页（默认）：品牌字 + 2×2 读数网格 + 两侧页名 + 滑动提示。

    dy / sweep 是翻页中间帧（对应 home_face.cpp 的 drawInfoPage）：
    品牌字和读数跟着 dy 竖着滑，两侧页名按 sweep 沿圆边转进来。
    """
    body.draw_centered(s, BRAND_Y + dy, COL_DIMMER, "Orbis")
    for i, (label, value) in enumerate(INFO_DEMO):
        draw_info_cell(s, i % 2, i // 2, label, value, COL_TEXT, body, title, dy)

    if not labels:
        return
    t = 16
    if sweep != 0.0:
        t = int(2.0 + 14.0 * max(0.0, 1.0 - abs(sweep) / ARC_SWEEP_DEG))
    draw_arc_text(s, title, "主页", 180.0, TITLE_SCALE, sweep,
                  COL_TEXT if t >= 16 else dim565(COL_TEXT, t))
    draw_arc_text(s, title, "HOME", 0.0, DESC_SCALE, -sweep,
                  COL_DIM if t >= 16 else dim565(COL_DIM, t))
    if dy == 0:
        body.draw_centered(s, HINT_Y, COL_DIMMER, "滑动切换")


def draw_arc_text(s, font, text, center_deg, scale, sweep_deg, color):
    """沿圆边排字（对应 home_face.cpp 的 drawArcText）。

    字底落在 ARC_EDGE_R 这条弧上、每个字按切线旋转；左列中心 180°（从上往下读）、
    右列中心 0°（从下往上读），两边的字底都朝外。间距全用圆心角表示。
    """
    rad = 0.0174532925
    r_ref = ARC_EDGE_R - 20.0
    gap = ARC_GAP_DEG * rad
    chars = [c for c in text if font.glyphs.get(ord(c)) and font.glyphs[ord(c)][1]]
    n = len(chars)
    if not n:
        return
    total = sum(font.glyphs[ord(c)][5] * scale / r_ref for c in chars) + (n - 1) * gap

    theta = (center_deg + sweep_deg) * rad + total * 0.5
    acc = 0.0
    for ch in chars:
        _o, _w, h, _xoff, _yoff, adv = font.glyphs[ord(ch)]
        span = adv * scale / r_ref
        tc = theta - acc - span * 0.5
        r_ink = ARC_EDGE_R - h * scale * 0.5
        px = CX + r_ink * math.cos(tc)
        py = CY + r_ink * math.sin(tc)
        font.draw_glyph_rotated(s, px, py, tc - 1.5707963, scale, color, ch)
        acc += span + gap


def draw_app_page(s, body, title, idx, dy=0, sweep=0.0, labels=True):
    """第 1 页起：图标在正中，标题/说明沿圆边排。

    dy != 0 时是翻页中间帧：图标整体上下偏移，文字按 sweep 偏角沿圆边转到半路。
    """
    icon, label, desc, scale = APPS[idx]
    cy = BIG_TILE_Y + dy

    # 图标直接以墨迹落在纯黑页面上，不再带圆底/描边（对应 home_face.cpp 的 drawAppPage）
    if cy + TILE_SPRITE_W // 2 > 0 and cy - TILE_SPRITE_W // 2 < SCREEN_H:
        if icon == "clock":
            draw_clock_icon(s, CX, cy, scale, COL_ACCENT)
        elif icon == "blob":
            draw_blob_icon(s, CX, cy, scale, COL_TEXT)
        elif icon == "gear":
            draw_gear(s, CX, cy, scale, COL_ACCENT)
        else:
            # 音符墨迹重心偏左，右移半个 scale 做视觉居中
            draw_note_icon(s, CX + scale // 2, cy, scale, COL_ACCENT)

    if labels:
        # 边转边从黑里亮起来（对应 home_face.cpp 的 t）：起点几乎全黑，
        # 这样旧页文字被直接丢掉那一下看不出来
        t = 16
        if sweep != 0.0:
            p = max(0.0, 1.0 - abs(sweep) / ARC_SWEEP_DEG)
            t = int(2.0 + 14.0 * p)
        name_col = COL_TEXT if t >= 16 else dim565(COL_TEXT, t)
        desc_col = COL_DIM if t >= 16 else dim565(COL_DIM, t)
        draw_arc_text(s, title, label, 180.0, TITLE_SCALE, sweep, name_col)
        draw_arc_text(s, title, desc, 0.0, DESC_SCALE, -sweep, desc_col)
        if dy == 0:
            body.draw_centered(s, APP_HINT_Y, COL_DIMMER, "轻触进入")


def draw_dots(s, active):
    """分页圆点：当前页一个实心大点、其余小点（不属于任何一页，固定不动）。"""
    for i in range(PAGE_COUNT):
        x = CX + i * DOT_GAP - (PAGE_COUNT - 1) * DOT_GAP // 2
        if i == active:
            fill_circle(s, x, DOT_Y, 4, COL_TEXT)
        else:
            fill_circle(s, x, DOT_Y, 3, COL_DIM)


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


def rotate_fb(fb, deg, s=None):
    """把「逻辑序」帧缓冲转成「面板序」——和 src/screen.cpp 的 push() 同一套映射。

    deg 是「内容顺时针转多少」，只支持 0/90/180/270：面板的 MADCTL 没有 MV 位，
    90/270 只能这样在软件层转。预览脚本带上它，不烧板子也能验收方向。
    s 只是为了 tools/check_rotate.py 能在小尺寸上画示意图，正常留空。
    """
    if deg == 0:
        return fb
    s = s or SCREEN_W
    out = [0] * (s * s)
    for y in range(s):
        base = y * s
        for x in range(s):
            v = fb[base + x]
            if deg == 90:
                out[x * s + (s - 1 - y)] = v
            elif deg == 180:
                out[(s - 1 - y) * s + (s - 1 - x)] = v
            else:  # 270
                out[(s - 1 - x) * s + y] = v
    return out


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
    ap.add_argument("--name", default=None, help="输出文件名（默认按页名取）")
    ap.add_argument("--page", default="info",
                    help="info（默认，信息页）/ 1~N（第几个功能页，对应 APPS[] 的顺序）")
    ap.add_argument("--batt", default="84",
                    help="电量指示：84 / 84:chg（充电中）/ 8（低电量）/ off（没插电池）")
    ap.add_argument("--dy", type=int, default=0,
                    help="翻页中间帧：图标整体纵向偏移（负=已经往上走，正=还在下面）")
    ap.add_argument("--sweep", type=float, default=0.0,
                    help="翻页中间帧：文字沿圆边偏离最终位置的圆心角（-38 = 还在本侧下方，+38 = 上方）")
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

    # 顶部电量指示：每一页都有，所以和页内容分开画（对应 home_face.cpp 的 drawPage）
    draw_battery(s, body, pct, charging, present, plugged)

    if args.page == "info":
        draw_info_page(s, body, title, dy=args.dy, sweep=args.sweep)
        active = 0
    else:
        try:
            idx = int(args.page) - 1
        except ValueError:
            ap.error("--page 只能是 info 或 1~%d" % len(APPS))
        if idx < 0 or idx >= len(APPS):
            ap.error("--page 只能是 info 或 1~%d" % len(APPS))
        draw_app_page(s, body, title, idx, dy=args.dy, sweep=args.sweep)
        active = idx + 1

    draw_dots(s, active)

    # 圆屏外的部分填成深灰，纯粹为了在预览图里看出「这是块圆屏」——
    # 主页自己已经不画任何边界了，设备上那里就是不发光。
    apply_bezel(s)

    name = args.name or ("home_info" if args.page == "info" else "home_app%d" % active)
    path = os.path.join(here, args.out, name + ".png")
    save_png(path, s.fb)
    print(path)


if __name__ == "__main__":
    main()
