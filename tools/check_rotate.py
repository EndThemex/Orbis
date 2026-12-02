#!/usr/bin/env python3
"""对拍：src/screen.cpp 的 push() 到底有没有把画面「转对」。

背景：270° 那一路曾经写成「整行倒序 memcpy」——那是上下翻转，不是旋转。
90° 和 180° 都对，所以只看设置页（竖直方向差不多对称）根本看不出问题，
直到上板才发现是镜像。这个脚本就是为这类错误准备的：

  A. 把 screen.cpp 里 push() 的裁剪 / 矩形映射 / 偶数对齐 / 反算 / 四支搬运
     一字不差地照抄成 Python；
  B. 拿 preview_home.rotate_fb()（整帧整体旋转的定义）当标准答案；
  C. 断言「push 推出去的那一块，必须和整帧旋转后的同一块逐像素相等」。

因为真实调用是「按脏区一块块推」，所以除了整屏，还要随机抽一堆小矩形来比 ——
只比整屏的话，分块边界上的行列搞反了照样能蒙混过关。

用法：python tools/check_rotate.py
"""

import os
import random
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import preview_home as ph  # noqa: E402

S = ph.SCREEN_W


# ---------------- screen.cpp 的等价实现 ----------------

def map_rect(x, y, w, h, rot):
    """逻辑矩形 → 面板矩形（顺时针 rot）。对应 push() 的第 1 步。"""
    if rot == 90:
        return S - (y + h), x, h, w
    if rot == 180:
        return S - (x + w), S - (y + h), w, h
    if rot == 270:
        return y, S - (x + w), h, w
    return x, y, w, h


def align_even(px, py, pw, ph):
    """面板窗口四边扩到偶数（alignEven）。"""
    x1 = min((px + pw - 1) | 1, S - 1)
    y1 = min((py + ph - 1) | 1, S - 1)
    px &= ~1
    py &= ~1
    return px, py, x1 - px + 1, y1 - py + 1


def inv_map(px, py, pw, ph, rot):
    """面板矩形 → 逻辑矩形（反算回来取像素）。对应 push() 的第 3 步。"""
    if rot == 90:
        return py, S - (px + pw), ph, pw
    if rot == 180:
        return S - (px + pw), S - (py + ph), pw, ph
    if rot == 270:
        return S - (py + ph), px, ph, pw
    return px, py, pw, ph


def gather(fb, lx, ly, lw, lh, rot, pw, ph):
    """把逻辑区搬成面板序的暂存（dst[j*pw+i] = 面板 (px+i, py+j)）。"""
    dst = [0] * (pw * ph)
    if rot == 90:
        for j in range(ph):
            base = (ly + lh - 1) * S + (lx + j)
            for i in range(pw):
                dst[j * pw + i] = fb[base - i * S]
    elif rot == 270:
        for j in range(ph):
            base = ly * S + (lx + lw - 1 - j)
            for i in range(pw):
                dst[j * pw + i] = fb[base + i * S]
    elif rot == 180:
        for j in range(ph):
            base = (ly + lh - 1 - j) * S + (lx + lw - 1)
            for i in range(pw):
                dst[j * pw + i] = fb[base - i]
    else:
        for j in range(ph):
            base = (ly + j) * S + lx
            for i in range(pw):
                dst[j * pw + i] = fb[base + i]
    return dst


def push(fb, x, y, w, h, rot):
    """完整走一遍 push()，返回 (px, py, pw, ph, stage)。"""
    if x < 0:
        w += x
        x = 0
    if y < 0:
        h += y
        y = 0
    if x + w > S:
        w = S - x
    if y + h > S:
        h = S - y
    assert w > 0 and h > 0

    px, py, pw, ph = map_rect(x, y, w, h, rot)
    px, py, pw, ph = align_even(px, py, pw, ph)
    lx, ly, lw, lh = inv_map(px, py, pw, ph, rot)
    assert 0 <= lx and lx + lw <= S and 0 <= ly and ly + lh <= S, \
        "反算出来的逻辑矩形越界了：%s" % ((lx, ly, lw, lh),)
    return px, py, pw, ph, gather(fb, lx, ly, lw, lh, rot, pw, ph)


# ---------------- 比对 ----------------

def check(fb, rects, rot, label):
    want = ph.rotate_fb(fb, rot)
    for (x, y, w, h) in rects:
        px, py, pw, ph_, stage = push(fb, x, y, w, h, rot)
        for j in range(ph_):
            for i in range(pw):
                got = stage[j * pw + i]
                exp = want[(py + j) * S + px + i]
                if got != exp:
                    print("FAIL  rot=%d %s rect=(%d,%d,%d,%d) 面板(%d,%d) 第一处不符 (%d,%d)"
                          % (rot, label, x, y, w, h, px, py, i, j))
                    print("      push=%04X  期望=%04X" % (got, exp))
                    return False
    return True


def ascii_demo(s=12):
    """小尺寸上画一个「L」再转四档，人眼复核（数字对拍之外的第二道保险）。"""
    size = s
    g = [0] * (size * size)
    for y in range(2, size - 2):      # 竖边
        g[y * size + 2] = 0xF800
    for x in range(2, size - 2):      # 横边
        g[(size - 3) * size + x] = 0xF800
    g[2 * size + 2] = 0x07E0          # 左上角点一个绿点，专门看镜像

    def show(fb, rot):
        out = []
        for y in range(size):
            out.append("".join("#" if fb[y * size + x] == 0xF800 else
                               ("o" if fb[y * size + x] == 0x07E0 else ".")
                               for x in range(size)))
        return out

    imgs = {r: show(ph.rotate_fb(g, r, size), r) for r in (0, 90, 180, 270)}
    print("\n0°            90°           180°          270°   （o = 左上角绿点）")
    for row in range(size):
        print("  ".join(imgs[r][row] for r in (0, 90, 180, 270)))


def main():
    random.seed(20261202)

    # 有纹理的测试图：纯色图看不出行列搞反，必须让每个像素都不同
    fb = [(random.randrange(0, 0x10000)) for _ in range(S * S)]

    rects = [(0, 0, S, S)]                      # 整屏（切页 / 息屏唤醒）
    rects += [(0, y, S, h) for y, h in ((0, 466), (120, 200), (231, 63))]  # Bloub 整行带（含奇数）
    rects += [(100, 200, 50, 20), (3, 7, 17, 91), (399, 12, 66, 48),
              (186, 70, 96, 37), (0, 0, 1, 1), (465, 465, 1, 1)]
    for _ in range(60):                          # 随机脏区（各页面实际就是这么推的）
        w = random.randint(1, 200)
        h = random.randint(1, 200)
        x = random.randint(0, S - w)
        y = random.randint(0, S - h)
        rects.append((x, y, w, h))

    ok = True
    for rot in (0, 90, 180, 270):
        ok &= check(fb, rects, rot, "整屏+%d个脏区" % len(rects))
        print("rot %3d  %s（%d 个矩形逐像素比对）" % (rot, "OK" if ok else "FAIL", len(rects)))
        if not ok:
            break

    ascii_demo()

    print("\n结论：%s" % ("四个角度与整帧旋转完全一致" if ok else "有角度没转对，见上面的 FAIL"))
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
