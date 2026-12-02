#!/usr/bin/env python3
"""离线预览：不开硬件也能看设置页长什么样。

复用 preview_home.py 的字体解析 / 抗锯齿几何 / PNG 输出（同一套算法），
只把 settings_face.cpp 的布局常量再写一份 —— 和别的预览脚本一样，
改 settings_face.cpp 的布局时这里要跟着改，否则预览会骗人。

**这个脚本必须按 C++ 的绘制顺序来**（先铺脏区底色、再画内容）：设置页
之前的「文字底部缺一条」就是脏区底色擦了邻居的墨迹，预览不铺底色就永远
发现不了。

用法：
    python tools/preview_settings.py                # 输出到 .screenshots/settings.png
    python tools/preview_settings.py --out docs     # 输出到 docs/（README 用图）
    python tools/preview_settings.py --brightness 255   # 看「最亮」那档（太阳最大最亮）
    python tools/preview_settings.py --brightness 20    # 看亮度下限（太阳最小最暗）
    python tools/preview_settings.py --drag         # 看「按住滑块」时旋钮放大那一下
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
# 纵向按「墨迹中心」排：标题 66 / 数值 100 / 太阳 148 / 滑块 210 / 卡片 246~362 / 提示 384
TITLE_Y = 41          # 「设置」行顶（22px 字，墨迹 47~69）
VALUE_Y = 78          # 百分比行顶（30px 字，墨迹 89~111）
SUN_CY = 148          # 中间那颗随亮度变大的太阳（半径 15~29 → 墨迹 119~177）
TRACK_Y = 210         # 滑块轨道
TRACK_HW = 97         # 轨道半宽 → x 136~330
TRACK_HH = 5
KNOB_R = 15
KNOB_R_DRAG = 17      # 拖动时旋钮放大：手指按下去要有「抓住了」的反馈
CARD_Y = 246          # 两行设置共用一张卡片
CARD_H = 116
CARD_HW = 141
CARD_HH = 58
CARD_R = 26
HINT_Y = 374          # 「单击 BOOT 返回」行顶

# 轨道两端的小太阳：左边小且暗、右边大且亮，指一下「往右更亮」。
SUN_LX = CX - TRACK_HW - 36
SUN_RX = CX + TRACK_HW + 36
SUN_LR, SUN_RR = 9.0, 13.0

# 卡片里的两行：标签左对齐，控件右对齐（设置列表的通用语言）
PAD_L = 114
PAD_R = 352
ROW1_CY = CARD_Y + 29      # 屏幕方向
ROW2_CY = CARD_Y + 87      # 晃动翻页
DIV_Y = CARD_Y + 58
LABEL_DY = -17             # 22px 中文墨迹中心在行顶 +17 处

DIR_HW = 33
DIR_HH = 16
DIR_CX = PAD_R - DIR_HW

TOG_HW = 33
TOG_HH = 16
TOG_KNOB_R = 12
TOG_TRAVEL = TOG_HW - TOG_KNOB_R - 3
TOG_CX = PAD_R - TOG_HW

MIN_BRIGHT = 20
MAX_BRIGHT = 255

COL_TRACK = ph.rgb565(34, 42, 56)
COL_LINE = ph.rgb565(58, 68, 88)
COL_SWITCH = ph.rgb565(84, 96, 118)
COL_TILE = ph.rgb565(16, 22, 32)
COL_PRESS = ph.rgb565(26, 34, 46)

# ---- 脏区（和 C++ 一字不差；四边偶数，互不重叠，擦底不吃邻居墨迹）----
VALUE_X0, VALUE_Y0, VALUE_X1, VALUE_Y1 = 180, 84, 286, 112
SUN_X0, SUN_Y0, SUN_X1, SUN_Y1 = 196, 116, 270, 180
TRACK_X0, TRACK_Y0, TRACK_X1, TRACK_Y1 = 86, 190, 382, 230
ROW_X0, ROW_X1 = 108, 358
DIRR_Y0, DIRR_Y1 = 252, 298
TOGR_Y0, TOGR_Y1 = 308, 356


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


def draw_value(s, title, b):
    s.fill_rect(VALUE_X0, VALUE_Y0, VALUE_X1 - VALUE_X0 + 1, VALUE_Y1 - VALUE_Y0 + 1, ph.COL_BG)
    title.draw_centered(s, VALUE_Y, ph.COL_TEXT, "%d%%" % percent_of(b))


def draw_sun_big(s, b):
    s.fill_rect(SUN_X0, SUN_Y0, SUN_X1 - SUN_X0 + 1, SUN_Y1 - SUN_Y0 + 1, ph.COL_BG)
    t = fraction_of(b)
    draw_sun(s, CX, SUN_CY, 15.0 + 14.0 * t, ph.dim565(ph.COL_ACCENT, int(5.0 + 11.0 * t + 0.5)))


def draw_track(s, b, dragging=False):
    s.fill_rect(TRACK_X0, TRACK_Y0, TRACK_X1 - TRACK_X0 + 1, TRACK_Y1 - TRACK_Y0 + 1, ph.COL_BG)

    t = fraction_of(b)
    left = CX - TRACK_HW
    knob_x = round(left + t * 2 * TRACK_HW)

    ph.fill_round_rect(s, CX, TRACK_Y, TRACK_HW, TRACK_HH, TRACK_HH, COL_TRACK)
    if knob_x > left:
        hw = (knob_x - left) * 0.5
        ph.fill_round_rect(s, left + hw, TRACK_Y, hw, TRACK_HH, TRACK_HH, ph.COL_ACCENT)

    draw_sun(s, SUN_LX, TRACK_Y, SUN_LR, ph.COL_DIMMER)
    draw_sun(s, SUN_RX, TRACK_Y, SUN_RR, ph.COL_DIM)

    r = KNOB_R_DRAG if dragging else KNOB_R
    ph.fill_circle(s, knob_x, TRACK_Y, r, ph.COL_TEXT)


def draw_row_dir(s, body, deg):
    """卡片上半行（settings_face.cpp 的 drawRowDir）：只擦行内一块，不碰卡片圆角。"""
    s.fill_rect(ROW_X0, DIRR_Y0, ROW_X1 - ROW_X0 + 1, DIRR_Y1 - DIRR_Y0 + 1, COL_TILE)

    body.draw(s, PAD_L, ROW1_CY + LABEL_DY, ph.COL_TEXT, "屏幕方向")
    ph.fill_round_rect(s, DIR_CX, ROW1_CY, DIR_HW, DIR_HH, DIR_HH, ph.COL_ACCENT)
    txt = "%d\u00b0" % deg
    body.draw(s, DIR_CX - body.width(txt) // 2, ROW1_CY + LABEL_DY, ph.COL_BG, txt)


def draw_row_toggle(s, body, shake_on, knob):
    """卡片下半行（settings_face.cpp 的 drawRowToggle）：旋钮位置由 knob(0~1) 给。"""
    s.fill_rect(ROW_X0, TOGR_Y0, ROW_X1 - ROW_X0 + 1, TOGR_Y1 - TOGR_Y0 + 1, COL_TILE)

    body.draw(s, PAD_L, ROW2_CY + LABEL_DY,
              ph.COL_TEXT if shake_on else ph.COL_DIM, "晃动翻页")

    kx = round(TOG_CX - TOG_TRAVEL + knob * 2 * TOG_TRAVEL)
    if shake_on:
        ph.fill_round_rect(s, TOG_CX, ROW2_CY, TOG_HW, TOG_HH, TOG_HH, ph.COL_ACCENT)
        ph.fill_circle(s, kx, ROW2_CY, TOG_KNOB_R, COL_TILE)
    else:
        ph.stroke_round_rect(s, TOG_CX, ROW2_CY, TOG_HW, TOG_HH, TOG_HH, 1.0, COL_SWITCH)
        ph.fill_circle(s, kx, ROW2_CY, TOG_KNOB_R, ph.COL_DIMMER)


def draw_card(s, body, deg, shake_on, knob):
    """两行设置共用一张圆角卡片：左标签、右控件，中间一道分割线。"""
    ph.fill_round_rect(s, CX, CARD_Y + CARD_H // 2, CARD_HW, CARD_HH, CARD_R, COL_TILE)
    s.fill_rect(PAD_L, DIV_Y, PAD_R - PAD_L + 1, 1, COL_LINE)
    draw_row_dir(s, body, deg)
    draw_row_toggle(s, body, shake_on, knob)


def render(s, title, body, b, deg, shake_on, knob, dragging=False):
    # 顺序和 C++ 的 render() 一致
    s.fill_rect(VALUE_X0, VALUE_Y0, VALUE_X1 - VALUE_X0 + 1, VALUE_Y1 - VALUE_Y0 + 1, ph.COL_BG)
    body.draw_centered(s, TITLE_Y, ph.COL_DIM, "设置")
    draw_value(s, title, b)
    draw_sun_big(s, b)
    draw_track(s, b, dragging)
    draw_card(s, body, deg, shake_on, knob)
    body.draw_centered(s, HINT_Y, ph.COL_DIMMER, "单击 BOOT 返回")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", default=".screenshots")
    ap.add_argument("--name", default="settings")
    ap.add_argument("--brightness", type=int, default=170, help="0-255，会被夹到 20~255")
    ap.add_argument("--shake", choices=["on", "off"], default="on", help="晃动翻页开关的状态")
    ap.add_argument("--rot", type=int, choices=[0, 90, 180, 270], default=0,
                    help="屏幕方向（按 screen.cpp 的映射把整帧转一遍）")
    ap.add_argument("--drag", action="store_true", help="按住滑块的状态（旋钮放大到 r17）")
    args = ap.parse_args()

    here = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    title = ph.Font(os.path.join(here, "src", "font_title_30.cpp"))
    body = ph.Font(os.path.join(here, "src", "font_body_22.cpp"))
    os.makedirs(os.path.join(here, args.out), exist_ok=True)

    b = max(MIN_BRIGHT, min(MAX_BRIGHT, args.brightness))
    s = ph.Surface()
    render(s, title, body, b, args.rot,
           args.shake == "on", 1.0 if args.shake == "on" else 0.0, args.drag)

    ph.apply_bezel(s)

    path = os.path.join(here, args.out, args.name + ".png")
    ph.save_png(path, ph.rotate_fb(s.fb, args.rot))
    print(path)


if __name__ == "__main__":
    main()
