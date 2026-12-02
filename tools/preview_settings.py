#!/usr/bin/env python3
"""离线预览：不开硬件也能看设置页长什么样。

复用 preview_home.py 的字体解析 / 抗锯齿几何 / PNG 输出（同一套算法），
只把 settings_face.cpp 的布局常量再写一份 —— 和别的预览脚本一样，
改 settings_face.cpp 的布局时这里要跟着改，否则预览会骗人。

用法：
    python tools/preview_settings.py                # 输出到 .screenshots/settings.png
    python tools/preview_settings.py --out docs     # 输出到 docs/（README 用图）
    python tools/preview_settings.py --brightness 255   # 看「最亮」那档（太阳最大最亮）
    python tools/preview_settings.py --brightness 20    # 看亮度下限（太阳最小最暗）
"""

import argparse
import math
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import preview_home as ph  # noqa: E402  （同目录的渲染原语）

CX = ph.CX
SCREEN_W, SCREEN_H = ph.SCREEN_W, ph.SCREEN_H

# ---- settings_face.cpp 的布局常量 ----
TITLE_Y = 44
VALUE_Y = 86
SUN_CY = 152
TRACK_Y = 214
TRACK_HW = 97
TRACK_HH = 5
KNOB_R = 15
TOG_Y = 288
HINT_Y = 344
BACK_Y = 386

SUN_LX = CX - TRACK_HW - 36
SUN_RX = CX + TRACK_HW + 36
SUN_LR, SUN_RR = 9.0, 13.0

# 晃动翻页开关
TOG_CX = 289
TOG_HW = 33
TOG_HH = 16
TOG_KNOB_R = 12
TOG_TRAVEL = TOG_HW - TOG_KNOB_R - 3
TOG_LABEL_GAP = 24
TOG_LABEL = "晃动翻页"
TOG_LABEL_Y = TOG_Y - 11

MIN_BRIGHT = 20
MAX_BRIGHT = 255

COL_TRACK = ph.rgb565(34, 42, 56)
COL_LINE = ph.rgb565(58, 68, 88)


def draw_sun(s, cx, cy, r, color):
    """实心圆 + 8 根三角光线（settings_face.cpp 的 drawSunShape）。"""
    ph.fill_circle(s, int(cx), int(cy), int(r * 0.55 + 0.5), color)
    inner = r * 0.70
    half = r * 0.12
    for i in range(8):
        a = i * math.pi * 0.25
        ca, sa = math.cos(a), math.sin(a)
        tip = (round(cx + ca * r), round(cy + sa * r))
        b1 = (round(cx + ca * inner - sa * half), round(cy + sa * inner + ca * half))
        b2 = (round(cx + ca * inner + sa * half), round(cy + sa * inner - ca * half))
        ph.fill_triangle(s, tip[0], tip[1], b1[0], b1[1], b2[0], b2[1], color)


def percent_of(b):
    return (b * 100 + 127) // 255


def fraction_of(b):
    return (b - MIN_BRIGHT) / float(MAX_BRIGHT - MIN_BRIGHT)


def draw_toggle(s, body, on):
    """胶囊开关（settings_face.cpp 的 drawToggle）：开=实心强调色挖洞，关=灰描边。"""
    w = body.width(TOG_LABEL)
    label_right = TOG_CX - TOG_HW - TOG_LABEL_GAP
    body.draw(s, label_right - w, TOG_LABEL_Y, ph.COL_TEXT if on else ph.COL_DIMMER, TOG_LABEL)

    if on:
        ph.fill_round_rect(s, TOG_CX, TOG_Y, TOG_HW, TOG_HH, TOG_HH, ph.COL_ACCENT)
        ph.fill_circle(s, TOG_CX + TOG_TRAVEL, TOG_Y, TOG_KNOB_R, ph.COL_BG)
    else:
        ph.stroke_round_rect(s, TOG_CX, TOG_Y, TOG_HW, TOG_HH, TOG_HH, 1.0, COL_LINE)
        ph.fill_circle(s, TOG_CX - TOG_TRAVEL, TOG_Y, TOG_KNOB_R, ph.COL_DIMMER)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", default=".screenshots")
    ap.add_argument("--name", default="settings")
    ap.add_argument("--brightness", type=int, default=170, help="0-255，会被夹到 20~255")
    ap.add_argument("--shake", choices=["on", "off"], default="on", help="晃动翻页开关的状态")
    args = ap.parse_args()

    here = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    title = ph.Font(os.path.join(here, "src", "font_title_30.cpp"))
    body = ph.Font(os.path.join(here, "src", "font_body_22.cpp"))
    os.makedirs(os.path.join(here, args.out), exist_ok=True)

    b = max(MIN_BRIGHT, min(MAX_BRIGHT, args.brightness))
    t = fraction_of(b)

    s = ph.Surface()

    title.draw_centered(s, TITLE_Y, ph.COL_TEXT, "设置")
    title.draw_centered(s, VALUE_Y, ph.COL_TEXT, "%d%%" % percent_of(b))

    # 中间的太阳：半径 15→29、颜色从深灰青到满亮度强调色
    draw_sun(s, CX, SUN_CY, 15.0 + 14.0 * t, ph.dim565(ph.COL_ACCENT, int(5.0 + 11.0 * t + 0.5)))

    # 滑块
    left = CX - TRACK_HW
    knob_x = round(left + t * 2 * TRACK_HW)
    ph.fill_round_rect(s, CX, TRACK_Y, TRACK_HW, TRACK_HH, TRACK_HH, COL_TRACK)
    if knob_x > left:
        hw = (knob_x - left) * 0.5
        ph.fill_round_rect(s, left + hw, TRACK_Y, hw, TRACK_HH, TRACK_HH, ph.COL_ACCENT)
    draw_sun(s, SUN_LX, TRACK_Y, SUN_LR, ph.COL_DIMMER)
    draw_sun(s, SUN_RX, TRACK_Y, SUN_RR, ph.COL_DIM)
    ph.fill_circle(s, knob_x, TRACK_Y, KNOB_R, ph.COL_TEXT)

    draw_toggle(s, body, args.shake == "on")

    body.draw_centered(s, HINT_Y, ph.COL_DIM, "拖动滑块调节亮度")
    body.draw_centered(s, BACK_Y, ph.COL_DIMMER, "单击 BOOT 返回")

    ph.apply_bezel(s)

    path = os.path.join(here, args.out, args.name + ".png")
    ph.save_png(path, s.fb)
    print(path)


if __name__ == "__main__":
    main()
