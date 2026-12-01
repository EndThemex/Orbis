#!/usr/bin/env python3
"""离线预览：bloub 小墨点在 466 圆屏上的样子。

这是 `src/bloub_face.cpp` 的**参考实现**：同一套轮廓采样、同一套眼睛投影、
同一套扫描线填充。改完 bloub_face.cpp 的常量先跑这个脚本看效果，比烧板子快。

和 preview_face.py / preview_home.py 一样只用标准库（zlib 手写 PNG），
轮廓与轨道环数据从 `src/bloub_data.h` 解析 —— 只有一份数据，预览不会和固件走样。

用法：
    python tools/preview_bloub.py                     # 九宫格总览 → .screenshots/
    python tools/preview_bloub.py --state orbit --t 1.2   # 单帧大图
    python tools/preview_bloub.py --out docs          # 输出到 docs/（README 用图）

数据来源：https://github.com/jeremy-prt/bloub （MIT）
"""

import argparse
import math
import os
import re
import struct
import zlib

# ---------------- 屏幕与布局（和 bloub_face.cpp 顶部一一对应）----------------
SCREEN_W = SCREEN_H = 466
CX = CY = 233

BODY_R = 233.0      # 球半径 = 屏幕半径：团块占满整屏，边缘就是屏幕边缘
ARC_R = 148.0       # 轨道环的参考半径（跟着 233 会整个跑出屏幕）
NOTIF_K = 0.82      # 通知点往内收，否则 1.003 倍半径正好落在屏幕外

SAMPLE_SUB = 4                     # 每条扫描线 4 个子采样（纵向 4 级覆盖率）

# ---------------- 配色 ----------------
def rgb565(r, g, b):
    return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3)


COL_BG = rgb565(0, 0, 0)          # 纯黑：AMOLED 逐像素自发光，写 0 就是不发光
COL_INK = rgb565(0, 0, 0)          # 团块也给 0 = 身体不发光，只剩眼睛在亮
BODY_VISIBLE = COL_INK != COL_BG   # 想看轮廓就把它改成 rgb565(10, 10, 12)
COL_EYE = rgb565(255, 255, 255)    # 眼睛：白
COL_NOTIF = rgb565(0x24, 0x96, 0xe8)  # 原版量出来的蓝

# ---------------- 眼睛与脸（face.ts）----------------
EYE_SPLIT = 15.46
EYE_W = 0.186
EYE_H = 0.412
REST_GAZE = (28.49, 28.62, -13.0)

# ---------------- 装饰（decor.ts）----------------
DOT_X = (-0.557, -0.013, 0.532)
DOT_R = 0.165
DOT_PEAK = 1.25

NOTIF_ANGLE = -42.0
NOTIF_DIST = 1.003
NOTIF_R = 0.15
NOTIF_POP = 1.14
NOTIF_MARGIN = 0.054

TAU = math.pi * 2


def clamp(v, lo=0.0, hi=1.0):
    return lo if v < lo else hi if v > hi else v


def loop_noise(t, period, seed=0.0):
    """原版同款：几条正弦叠出来的无缝周期噪声，用来做视线漂移。"""
    p = (t / period) * TAU
    return (0.55 * math.sin(p + seed)
            + 0.3 * math.sin(2 * p + seed * 1.7 + 1.1)
            + 0.15 * math.sin(3 * p + seed * 2.3 + 2.4))


def ease_out_cubic(t):
    return 1 - (1 - t) ** 3


def ease_in_out_cubic(t):
    return 4 * t ** 3 if t < 0.5 else 1 - (-2 * t + 2) ** 3 / 2


def ease_out_quint(t):
    return 1 - (1 - t) ** 5


# ---------------- 数据（唯一一份：src/bloub_data.h）----------------
def load_data(path):
    src = open(path, encoding="utf-8").read()
    profiles = {}
    for m in re.finditer(r"BLOUB_PROFILE_(\w+)\[\w+\]\s*=\s*\{([^}]*)\}", src):
        vals = [v.rstrip("f") for v in re.findall(r"-?\d+\.\d+f?", m.group(2))]
        profiles[m.group(1).lower()] = [float(v) for v in vals]
    rings = []
    body = src.split("BLOUB_RINGS[6] = {", 1)[1].split("};", 1)[0]
    for line in body.splitlines():
        nums = [n.rstrip("f") for n in re.findall(r"-?\d+\.\d+f?", line)]
        if len(nums) == 11:
            rings.append(tuple(float(n) for n in nums))

    # 表情表：一行一张，{ "id", yaw, pitch, roll, split, w0,h0,t0,o0, w1,h1,t1,o1 }
    exprs = []
    for m in re.finditer(r'\{"(\w+)",([^}]*)\}', src):
        nums = [float(n.rstrip("f")) for n in re.findall(r"-?\d+\.\d+f?", m.group(2))]
        if len(nums) == 12:
            exprs.append((m.group(1),) + tuple(nums))
    return profiles, rings, exprs


# ---------------- 帧缓冲 ----------------
class Surface:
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

    def fill(self, color):
        for i in range(len(self.fb)):
            self.fb[i] = color


def coverage(d):
    if d <= -0.5:
        return 0
    if d >= 0.5:
        return 16
    return int((d + 0.5) * 16.0 + 0.5)


def stroke_circle(s, cx, cy, r, width, color):
    half = width * 0.5
    ro, ri = r + half, r - half
    ro2, ri2 = (ro + 0.5) ** 2, (ri - 0.5) ** 2
    yr = int(math.ceil(ro + 0.5))
    for y in range(int(cy) - yr, int(cy) + yr + 1):
        dy = y + 0.5 - cy
        for x in range(int(cx) - yr, int(cx) + yr + 1):
            dx = x + 0.5 - cx
            d2 = dx * dx + dy * dy
            if d2 > ro2 or d2 < ri2:
                continue
            dist = math.sqrt(d2)
            s.blend(x, y, color, coverage(min(ro - dist, dist - ri)))


# ---------------- 轮廓：64 点 → 平滑多边形 ----------------
def silhouette_points(radii, rot, cx, cy, scale, sub=4):
    """把 64 个半径按同角度投影成点，再用 Catmull-Rom（tension 1/6）细化。

    原版 SVG 走的是同一条曲线：closedPath() 把 64 个采样点转成三次贝塞尔。
    这里直接按同样的控制点采样成密集多边形，交给扫描线填充。
    """
    n = len(radii)
    cr, sr = math.cos(rot), math.sin(rot)
    pts = []
    for i in range(n):
        th = (i / n) * TAU
        r = radii[i]
        x, y = r * math.cos(th), r * math.sin(th)
        pts.append((x * cr - y * sr + cx, x * sr + y * cr + cy))

    tension = 1.0 / 6.0
    out = []
    for i in range(n):
        p0 = pts[(i - 1) % n]
        p1 = pts[i]
        p2 = pts[(i + 1) % n]
        p3 = pts[(i + 2) % n]
        c1 = (p1[0] + (p2[0] - p0[0]) * tension, p1[1] + (p2[1] - p0[1]) * tension)
        c2 = (p2[0] - (p3[0] - p1[0]) * tension, p2[1] - (p3[1] - p1[1]) * tension)
        for k in range(sub):
            t = k / sub
            mt = 1 - t
            bx = (mt ** 3 * p1[0] + 3 * mt * mt * t * c1[0] + 3 * mt * t * t * c2[0] + t ** 3 * p2[0])
            by = (mt ** 3 * p1[1] + 3 * mt * mt * t * c1[1] + 3 * mt * t * t * c2[1] + t ** 3 * p2[1])
            out.append((bx * scale + CX, by * scale + CY))
    return out


ROW_X0 = [SCREEN_W] * SCREEN_H
ROW_X1 = [-1] * SCREEN_H


def fill_polygon(s, pts, color, alpha=1.0):
    """扫描线填充：每条像素行取 4 条子采样线，纵向 4 级、横向解析覆盖率。

    覆盖率按 1/16 量化后再 alpha 混合，和项目里其它几何（ui_draw.h）同一套口径。
    """
    ys = [p[1] for p in pts]
    y0 = max(0, int(math.floor(min(ys))) - 1)
    y1 = min(SCREEN_H - 1, int(math.ceil(max(ys))) + 1)
    edges = []
    n = len(pts)
    for i in range(n):
        ax, ay = pts[i]
        bx, by = pts[(i + 1) % n]
        if ay == by:
            continue
        edges.append((ax, ay, bx, by))

    row = [0.0] * (SCREEN_W + 2)
    for y in range(y0, y1 + 1):
        xmin, xmax = SCREEN_W, -1
        for sub in range(SAMPLE_SUB):
            py = y + (sub + 0.5) / SAMPLE_SUB
            xs = []
            for ax, ay, bx, by in edges:
                if (ay <= py < by) or (by <= py < ay):
                    xs.append(ax + (py - ay) * (bx - ax) / (by - ay))
            if len(xs) < 2:
                continue
            xs.sort()
            for i in range(0, len(xs) - 1, 2):
                xa, xb = xs[i], xs[i + 1]
                if xb - xa <= 0:
                    continue
                ia = int(math.floor(xa))
                ib = int(math.floor(xb))
                if ib < 0 or ia > SCREEN_W - 1:
                    continue
                ia = max(0, ia)
                ib = min(SCREEN_W - 1, ib)
                if ia == ib:
                    row[ia] += (xb - xa) / SAMPLE_SUB
                else:
                    row[ia] += (ia + 1 - xa) / SAMPLE_SUB
                    for xi in range(ia + 1, ib):
                        row[xi] += 1.0 / SAMPLE_SUB
                    row[ib] += (xb - ib) / SAMPLE_SUB
                xmin = min(xmin, ia)
                xmax = max(xmax, ib)
        if xmax < 0:
            ROW_X0[y] = SCREEN_W
            ROW_X1[y] = -1
            continue
        xmin = max(0, xmin)
        xmax = min(SCREEN_W - 1, xmax)
        ROW_X0[y] = xmin
        ROW_X1[y] = xmax
        for xi in range(xmin, xmax + 1):
            cov = int(row[xi] * 16.0 * alpha + 0.5)
            if cov:
                s.blend(xi, y, color, min(16, cov))
            row[xi] = 0.0


# ---------------- 眼睛：球面切平面上的椭圆 = 洞 ----------------
def spin(u, v, angle):
    c, s = math.cos(angle), math.sin(angle)
    return ((u[0] * c + v[0] * s, u[1] * c + v[1] * s, u[2] * c + v[2] * s),
            (v[0] * c - u[0] * s, v[1] * c - u[1] * s, v[2] * c - u[2] * s))


def eye_frames(gaze, split, tilts=(0.0, 0.0)):
    """原版 face.ts 的 eyePoses()：头转到哪，两只眼就跟着在球面上转。

    tilts 是**每只眼自己的**倾斜（度，正 = 胶囊上端向右）。它作用在切平面
    *之后*：绕视线轴把 (er, down) 这对基向量转一下。没有它，两只眼只能被头的
    roll 甩向同一侧，愤怒（上端收拢）和悲伤（上端撇开）就做不出来。
    """
    yaw, pitch, roll = (math.radians(a) for a in gaze)
    f, right, down = (0.0, 0.0, 1.0), (1.0, 0.0, 0.0), (0.0, 1.0, 0.0)
    f, right = spin(f, right, yaw)
    down, f = spin(down, f, pitch)
    right, down = spin(right, down, roll)

    out = []
    for idx, side in enumerate((-1, 1)):
        ef, er = spin(f, right, math.radians(split * side))
        er, dn = spin(er, down, math.radians(tilts[idx]))
        out.append({
            "x": ef[0], "y": ef[1],
            "a": er[0], "b": er[1],
            "c": dn[0], "d": dn[1],
            "depth": ef[2],
        })
    return out


def draw_eye(s, frame, w, h, lid, color, alpha=1.0):
    """在身体上画一只白眼睛：球面切平面上的椭圆投影，按覆盖率抗锯齿。

    原版眼睛是黑身体上挖出来的洞（洞里透出纸色）；这里身体是黑的、背景也是黑的，
    所以直接把眼睛画成白色 —— 看上去一样，而且不依赖 mask。
    """
    k = 0.06 + 0.94 * clamp(lid)          # 眨眼 = 屏幕纵向压扁
    hw, hh = w * 0.5, h * 0.5
    ex = CX + frame["x"] * BODY_R
    ey = CY + frame["y"] * BODY_R
    # 切平面两轴（已换算到像素）：u 沿眼宽、v 沿眼高
    ax, bx = frame["a"] * BODY_R, frame["b"] * BODY_R
    cx_, dx_ = frame["c"] * BODY_R, frame["d"] * BODY_R
    det = ax * dx_ - cx_ * bx
    if abs(det) < 1e-6:
        return

    rx = math.hypot(ax * hw, cx_ * hh) + 1.5
    ry = math.hypot(bx * hw, dx_ * hh) * k + 1.5
    rmin = min(hw, hh) * BODY_R

    for py in range(int(ey - ry), int(ey + ry) + 1):
        dy = (py + 0.5 - ey) / k
        for px in range(int(ex - rx), int(ex + rx) + 1):
            dx = px + 0.5 - ex
            u = (dx_ * dx - cx_ * dy) / det
            v = (-bx * dx + ax * dy) / det
            q = (u / hw) ** 2 + (v / hh) ** 2
            if q > 1.0:
                continue
            if py < 0 or py >= SCREEN_H:
                continue
            if BODY_VISIBLE and (px < ROW_X0[py] or px > ROW_X1[py]):
                continue
            dist = (1.0 - math.sqrt(q)) * rmin
            s.blend(px, py, color, coverage(dist * alpha if alpha < 1 else dist))


def fill_disc(s, cx, cy, r, color, alpha=1.0):
    r2 = (r + 0.5) ** 2
    for y in range(int(cy - r - 1), int(cy + r) + 2):
        dy = y + 0.5 - cy
        for x in range(int(cx - r - 1), int(cx + r) + 2):
            dx = x + 0.5 - cx
            d2 = dx * dx + dy * dy
            if d2 > r2:
                continue
            cov = int(coverage(r - math.sqrt(d2)) * alpha + 0.5)
            if cov:
                s.blend(x, y, color, cov)


def stroke_seg(s, x0, y0, x1, y1, w, color, alpha=1.0):
    half = w * 0.5
    ex, ey = x1 - x0, y1 - y0
    ln2 = ex * ex + ey * ey
    if ln2 < 1e-9:
        return
    xa = int(min(x0, x1) - half - 1)
    xb = int(max(x0, x1) + half + 2)
    ya = int(min(y0, y1) - half - 1)
    yb = int(max(y0, y1) + half + 2)
    for py in range(ya, yb):
        for px in range(xa, xb):
            pxc, pyc = px + 0.5, py + 0.5
            t = clamp(((pxc - x0) * ex + (pyc - y0) * ey) / ln2)
            dx = pxc - (x0 + t * ex)
            dy = pyc - (y0 + t * ey)
            dist = math.sqrt(dx * dx + dy * dy)
            cov = int(coverage(half - dist) * alpha + 0.5)
            if cov:
                s.blend(px, py, color, cov)


def hsl565(hue, sat=0.55, light=0.62):
    """原版轨道环的颜色：固定亮度转一圈色相（wheel()）。"""
    h = hue % 360
    c = (1 - abs(2 * light - 1)) * sat
    x = c * (1 - abs(((h / 60) % 2) - 1))
    m = light - c / 2
    if h < 60:
        r, g, b = c, x, 0
    elif h < 120:
        r, g, b = x, c, 0
    elif h < 180:
        r, g, b = 0, c, x
    elif h < 240:
        r, g, b = 0, x, c
    elif h < 300:
        r, g, b = x, 0, c
    else:
        r, g, b = c, 0, x
    return rgb565(int((r + m) * 255), int((g + m) * 255), int((b + m) * 255))


# ---------------- 状态 ----------------
def circle(radius, cx=0.0, cy=0.0, rot=0.0):
    return {"radii": [radius] * 64, "rot": rot, "cx": cx, "cy": cy}


def profile(profiles, name, rot=0.0, cx=0.0, cy=0.0):
    return {"radii": list(profiles[name]), "rot": rot, "cx": cx, "cy": cy}


def base(profiles, **over):
    pose = {
        "sil": circle(1.0),
        "gaze": REST_GAZE,
        "split": EYE_SPLIT,
        "eyes": [(EYE_W, EYE_H, 1.0), (EYE_W, EYE_H, 1.0)],
        "eye_alpha": 1.0,
        "dots": [],
        "notif": None,
        "arcs": [],
        "base_face": False,
    }
    pose.update(over)
    return pose


def dot_pulse(t, index):
    p = (((t - index * 0.5) / 1.5) % 1.0 + 1.0) % 1.0
    k = 0.5 - 0.5 * math.cos(p * TAU) if p < 0.5 else 0.0
    return clamp(k * 2)


IDLE_YAW, IDLE_PITCH, IDLE_ROLL = 0.0, 4.0, 0.0

# 当前表情下标（由 --expr 指定）。表情**只动眼睛**：头朝向 / 间距 / 宽高 /
# 每只眼的倾斜 / 睁开程度，一个像素的轮廓都不碰。
EXPRESSIONS = []
EXPR = 0


def pose_idle(profiles, rings, t):
    # 待机 = 一张表情。球看不见了，所以正对镜头：yaw/roll 0、pitch +4°
    # （抬到中线以上，正好落在圆心会显得呆）
    (_id, yaw, pitch, roll, split,
     w0, h0, t0, o0, w1, h1, t1, o1) = EXPRESSIONS[EXPR]
    return base(profiles, gaze=(yaw, pitch, roll), split=split,
                eyes=[(w0, h0, o0, t0), (w1, h1, o1, t1)], base_face=True)


def pose_wink(profiles, rings, t):
    return base(profiles,
                gaze=(-5.37, 4.55, 6.7), split=16.25,
                eyes=[(0.236, 0.464, 1.0), (0.447, 0.089, 1.0)])


def pose_wide(profiles, rings, t):
    return base(profiles,
                gaze=(6.92, -21.96, 11.6), split=18.43,
                eyes=[(0.356, 0.875, 1.0)] * 2)


def pose_thinking(profiles, rings, t):
    mid = dot_pulse(t, 1)
    emerge = 0.3 + 0.7 * ease_out_cubic(clamp(t / 0.3))
    dots = []
    for i in (0, 2):
        k = dot_pulse(t, i)
        dots.append((DOT_X[i] * emerge, 0.0,
                     DOT_R * (1 + (DOT_PEAK - 1) * k), 0.55 + 0.45 * k))
    return base(profiles,
                sil=circle(DOT_R * (1 + (DOT_PEAK - 1) * mid), cx=DOT_X[1]),
                eye_alpha=0.0, dots=dots)


def pose_notify(profiles, rings, t):
    p = clamp(t / 0.45)
    pop = 1 + (NOTIF_POP - 1) * math.sin(p * math.pi) * (1 - p * 0.35)
    r = NOTIF_R * (pop if p < 1 else 1.0)
    a = math.radians(NOTIF_ANGLE)
    return base(profiles,
                gaze=(-21.94, -5.82, -12.2), split=18.89,
                eyes=[(0.505, 0.498, 1.0)] * 2,
                notif=(math.cos(a) * NOTIF_DIST, math.sin(a) * NOTIF_DIST,
                       r, r + NOTIF_MARGIN))


def pose_egg(profiles, rings, t):
    return base(profiles,
                sil=profile(profiles, "egg"),
                gaze=(19.97, 26.01, -17.1), split=11.07,
                eyes=[(0.164, 0.385, 1.0)] * 2)


def pose_hexagon(profiles, rings, t):
    return base(profiles,
                sil=profile(profiles, "hexagon"),
                gaze=(23.11, 24.42, -13.3), split=13.37,
                eyes=[(0.177, 0.411, 1.0)] * 2)


def pose_sleep(profiles, rings, t):
    return base(profiles,
                sil=circle(0.1585, cy=0.11 + math.sin(t * (TAU / 0.6)) * 0.19),
                eye_alpha=0.0)


def pose_look(profiles, rings, t):
    """只有眼睛时，视线就是全部的表情：先右、再左、回来。"""
    k = clamp(t / 2.2)
    sn = math.sin(k * math.pi * 2)
    return base(profiles,
                gaze=(IDLE_YAW + sn * 42.0, IDLE_PITCH - 8.0 * math.sin(k * math.pi * 3),
                      REST_GAZE[2]),
                split=EYE_SPLIT + 2.0 * sn,
                eyes=[(0.2, 0.44, 1.0)] * 2)


TRI_ORBIT = 0.213


def spinning_triangle(profiles, rot):
    return profile(profiles, "triangle", rot=rot,
                   cx=-TRI_ORBIT * math.sin(rot), cy=TRI_ORBIT * math.cos(rot))


def pose_orbit(profiles, rings, t):
    ramp = ease_in_out_cubic(clamp(t / 0.35))
    rot = -TAU * 1.25 * t * ramp
    back = ease_in_out_cubic(clamp((t - 1.6) / 0.9))
    tri = spinning_triangle(profiles, rot)
    radii = [r + (1.0 - r) * back for r in tri["radii"]]
    sil = {"radii": radii, "rot": rot,
           "cx": tri["cx"] * (1 - back), "cy": tri["cy"] * (1 - back)}
    fade = clamp(t / 0.8) * clamp((3.6 - t) / 0.9)
    arcs = [(rings[i], fade * clamp((t - i * 0.13) / 0.3)) for i in range(len(rings))]
    return base(profiles,
                sil=sil,
                gaze=(IDLE_YAW + math.sin(t * 6.5) * 24 * (1 - back),
                      -4 + back * 32, -13),
                split=EYE_SPLIT,
                eyes=[(0.18, 0.34 + back * 0.07, 1.0)] * 2,
                arcs=arcs)


STATES = {
    # name: (时长, 进入形变时长, 是否被眨眼遮住, pose)
    "idle": (1e9, 0.45, False, pose_idle),
    "look": (2.4, 0.45, False, pose_look),
    "wink": (1.3, 0.30, True, pose_wink),
    "wide": (1.4, 0.45, True, pose_wide),
    "thinking": (2.2, 0.35, True, pose_thinking),
    "notify": (1.8, 0.45, True, pose_notify),
    "egg": (1.5, 0.35, True, pose_egg),
    "hexagon": (1.3, 0.35, True, pose_hexagon),
    "sleep": (2.2, 0.45, False, pose_sleep),
    "orbit": (3.4, 0.55, False, pose_orbit),
}

# 设备上单击循环这套顺序（固定顺序，不用随机，行为可复现）
REACTIONS = ["wink", "wide", "thinking", "notify", "egg", "hexagon", "sleep", "orbit"]


def eye4(e):
    """眼睛统一成 (宽, 高, 睁开, 倾斜)：动画只给前三项，表情给全四项。"""
    return (e[0], e[1], e[2], e[3] if len(e) > 3 else 0.0)


def blend_pose(a, b, t):
    radii = [x + (y - x) * t for x, y in zip(a["sil"]["radii"], b["sil"]["radii"])]
    drot = b["sil"]["rot"] - a["sil"]["rot"]
    while drot > math.pi:
        drot -= TAU
    while drot < -math.pi:
        drot += TAU
    sil = {"radii": radii,
           "rot": a["sil"]["rot"] + drot * t,
           "cx": a["sil"]["cx"] + (b["sil"]["cx"] - a["sil"]["cx"]) * t,
           "cy": a["sil"]["cy"] + (b["sil"]["cy"] - a["sil"]["cy"]) * t}
    gaze = tuple(x + (y - x) * t for x, y in zip(a["gaze"], b["gaze"]))
    eyes = [tuple(x + (y - x) * t for x, y in zip(eye4(aa), eye4(bb)))
            for aa, bb in zip(a["eyes"], b["eyes"])]
    return {
        "sil": sil,
        "gaze": gaze,
        "split": a["split"] + (b["split"] - a["split"]) * t,
        "eyes": eyes,
        "eye_alpha": a["eye_alpha"] + (b["eye_alpha"] - a["eye_alpha"]) * t,
        "dots": b["dots"] if t > 0.5 else a["dots"],
        "notif": b["notif"] if t > 0.5 else a["notif"],
        "arcs": [(r, op * t) for r, op in b["arcs"]],
        "base_face": True,
    }


def liveliness(t):
    return {
        "d_yaw": (loop_noise(t, 11.3, 0.4) * 5.5 + loop_noise(t, 3.7, 2.1) * 1.6),
        "d_pitch": (loop_noise(t, 9.1, 1.3) * 4.2 + loop_noise(t, 4.3, 0.7) * 1.3),
        "d_roll": loop_noise(t, 13.7, 3.2) * 2.2,
        "lid": blink_lid(t),
        "breath": 1 + math.sin((t / 3.4) * TAU) * 0.005,
    }


# 预抽好的眨眼时间表：1.9~4.6s 一次，偶尔补一下双眨眼（原版用固定种子抽的）
BLINK_GAPS = [2.4, 3.7, 1.9, 4.6, 2.9, 3.1, 4.2, 2.2, 3.8, 2.6, 4.4, 3.3,
              2.0, 3.5, 4.1, 2.8, 3.9, 2.3, 4.5, 3.0, 2.7, 4.0, 3.6, 2.1]
BLINK_DUR = 0.18


def build_blinks():
    """把眨眼时刻表提前算出来：确定的时间点，没有任何运行期状态。"""
    out = []
    t = 1.4
    i = 0
    while t < 3600:
        out.append(t)
        gap = BLINK_GAPS[i % len(BLINK_GAPS)]
        t += gap
        if i % 5 == 3:      # 每五轮补一个紧跟着的第二下
            out.append(t)
            t += 0.24
        i += 1
    return out


BLINKS = build_blinks()


def blink_lid(t):
    """闭合快、睁开略慢，一次 0.18s（原版量的是 10fps 下 1~2 帧）。"""
    for start in BLINKS:
        if t < start:
            break
        k = (t - start) / BLINK_DUR
        if 0.0 <= k <= 1.0:
            return 1 - k / 0.45 if k < 0.45 else (k - 0.45) / 0.55
    return 1.0


# ---------------- 渲染一帧 ----------------
def render_frame(s, state, t, profiles, rings):
    s.fill(COL_BG)

    pose = STATES[state][3](profiles, rings, t)
    live = liveliness(t)
    yaw = pose["gaze"][0] + live["d_yaw"]
    pitch = pose["gaze"][1] + live["d_pitch"]
    roll = pose["gaze"][2] + live["d_roll"]
    # 安全半径：视线甩太狠时整张脸等比收回，否则眼睛会被屏幕边缘切出白边
    for _ in range(2):
        fr = eye_frames((yaw, pitch, roll), pose["split"])
        rmax = max(math.hypot(f["x"], f["y"]) for f in fr)
        if rmax <= 0.62:
            break
        kk = 0.62 / rmax
        yaw *= kk
        pitch *= kk
    gaze = (yaw, pitch, roll)
    lid = live["lid"]

    scale = BODY_R
    sil = pose["sil"]
    pts = silhouette_points(sil["radii"], sil["rot"], sil["cx"], sil["cy"], scale)

    # 轨道环的后半圈先画，身体会挡住它 —— 真实深度排序让它像「绕着转」
    if pose["arcs"]:
        for seed, op in pose["arcs"]:
            draw_arc(s, seed, t, op, front=False)

    if BODY_VISIBLE:
        fill_polygon(s, pts, COL_INK)

    if pose["arcs"]:
        for seed, op in pose["arcs"]:
            draw_arc(s, seed, t, op, front=True)

    # 点状状态的点和身体同色；身体已经很黑，再按 opacity 混就看不见了，所以画满
    for x, y, r, alpha in pose["dots"]:
        fill_disc(s, CX + x * scale, CY + y * scale, r * scale, COL_INK, 1.0)

    if pose["notif"]:
        nx, ny, nr, notch = pose["notif"]
        px, py = CX + nx * scale * NOTIF_K, CY + ny * scale * NOTIF_K
        fill_disc(s, px, py, notch * scale, COL_BG)     # 挖掉身体一角
        fill_disc(s, px, py, nr * scale, COL_NOTIF)     # 蓝点

    if pose["eye_alpha"] > 0.02:
        eyes = [eye4(e) for e in pose["eyes"]]
        frames = eye_frames(gaze, pose["split"], [e[3] for e in eyes])
        for fr, (w, h, op, _tl) in zip(frames, eyes):
            draw_eye(s, fr, w, h, lid * op, COL_EYE, pose["eye_alpha"])
    return pose


def draw_arc(s, seed, t, opacity, front):
    if opacity <= 0.01:
        return
    a, k, tilt, speed, phase, sweep, hue, hue_span, width, cx, cy = seed
    spin_t = phase + t * speed * TAU
    cu, su = math.cos(tilt), math.sin(tilt)
    kz = math.sqrt(max(0.0, 1 - k * k))
    n = 48
    span = sweep * TAU
    prev = None
    for i in range(n + 1):
        th = spin_t + (i / n) * span
        ct, st = math.cos(th), math.sin(th)
        x = a * (ct * cu + st * -su * k) + cx
        y = a * (ct * su + st * cu * k) + cy
        z = a * st * kz
        p = (CX + x * ARC_R, CY + y * ARC_R)
        if prev is not None:
            behind = prev[2] < 0
            if behind == (not front):
                col = hsl565(hue + hue_span * (i / n))
                stroke_seg(s, prev[0], prev[1], p[0], p[1],
                           max(1.0, width * ARC_R), col, opacity)
        prev = (p[0], p[1], z)


# ---------------- PNG ----------------
def save_png(path, w, h, pixels):
    rows = bytearray()
    for y in range(h):
        rows.append(0)
        base = y * w
        for x in range(w):
            v = pixels[base + x]
            r, g, b = (v >> 11) & 0x1F, (v >> 5) & 0x3F, v & 0x1F
            rows += bytes(((r << 3) | (r >> 2), (g << 2) | (g >> 4), (b << 3) | (b >> 2)))

    def chunk(tag, data):
        body = tag + data
        return struct.pack(">I", len(data)) + body + struct.pack(">I", zlib.crc32(body) & 0xFFFFFFFF)

    ihdr = struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)
    with open(path, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n")
        f.write(chunk(b"IHDR", ihdr))
        f.write(chunk(b"IDAT", zlib.compress(bytes(rows), 9)))
        f.write(chunk(b"IEND", b""))


def downsample(fb, factor=2):
    w = SCREEN_W // factor
    out = [0] * (w * w)
    for y in range(w):
        for x in range(w):
            rs = gs = bs = 0
            for dy in range(factor):
                for dx in range(factor):
                    v = fb[(y * factor + dy) * SCREEN_W + x * factor + dx]
                    rs += (v >> 11) & 0x1F
                    gs += (v >> 5) & 0x3F
                    bs += v & 0x1F
            n = factor * factor
            out[y * w + x] = ((rs // n) << 11) | ((gs // n) << 5) | (bs // n)
    return out, w


VIEWS = [("idle", 1.0), ("look", 0.9), ("wink", 0.8),
         ("wide", 0.8), ("notify", 0.9), ("orbit", 1.2)]


def expr_index(name):
    """--expr 既收名字也收下标。"""
    if name.lstrip("-").isdigit():
        return int(name) % len(EXPRESSIONS)
    for i, e in enumerate(EXPRESSIONS):
        if e[0] == name:
            return i
    raise SystemExit("没有这个表情：%s（可选：%s）"
                     % (name, ", ".join(e[0] for e in EXPRESSIONS)))


def grid(cells, cols, out_path):
    """把若干张 466x466 缩成 233x233 拼成一张板。"""
    cell, gap = SCREEN_W // 2, 2
    rows = (len(cells) + cols - 1) // cols
    W = cols * cell + (cols + 1) * gap
    H = rows * cell + (rows + 1) * gap
    sheet = [rgb565(24, 28, 34)] * (W * H)
    for idx, fb in enumerate(cells):
        small, sw = downsample(fb, 2)
        ox = gap + (idx % cols) * (cell + gap)
        oy = gap + (idx // cols) * (cell + gap)
        for y in range(sw):
            row = (oy + y) * W + ox
            sheet[row:row + sw] = small[y * sw:(y + 1) * sw]
    save_png(out_path, W, H, sheet)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", default=".screenshots")
    ap.add_argument("--name", default="bloub_board")
    ap.add_argument("--state", default=None, help="只渲染一个状态（大图）")
    ap.add_argument("--expr", default="neutre", help="表情名或下标（作用于 idle）")
    ap.add_argument("--t", type=float, default=1.0)
    ap.add_argument("--board", default="mix", choices=["mix", "expr"],
                    help="混排总览 / 16 张表情总览")
    args = ap.parse_args()

    global EXPRESSIONS, EXPR
    here = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    profiles, rings, EXPRESSIONS = load_data(os.path.join(here, "src", "bloub_data.h"))
    EXPR = expr_index(args.expr)
    os.makedirs(os.path.join(here, args.out), exist_ok=True)

    if args.state:
        s = Surface()
        render_frame(s, args.state, args.t, profiles, rings)
        path = os.path.join(here, args.out, "%s.png" % args.name)
        save_png(path, SCREEN_W, SCREEN_H, s.fb)
        print(path)
        return

    if args.board == "expr":
        cells = []
        for i in range(len(EXPRESSIONS)):
            EXPR = i
            s = Surface()
            render_frame(s, "idle", 1.0, profiles, rings)
            cells.append(s.fb)
        path = os.path.join(here, args.out, args.name + ".png")
        grid(cells, 4, path)
        print(path)
        return

    EXPR = expr_index(args.expr)
    cells = []
    for state, t in VIEWS:
        s = Surface()
        render_frame(s, state, t, profiles, rings)
        cells.append(s.fb)
    path = os.path.join(here, args.out, args.name + ".png")
    grid(cells, 3, path)
    print(path)


if __name__ == "__main__":
    main()
