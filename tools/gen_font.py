#!/usr/bin/env python3
"""生成 2bpp 灰阶点阵 CJK 字体（C++ 源文件）。

用途：Arduino_GFX 自带字体只有 ASCII，歌名/歌手中日文需要自带点阵。
输出为「字形索引表 + 位图数据」两段，渲染时二分查找 + 逐像素 alpha 混合。

为什么是 2bpp：1-bit 阈值会把 FreeType 的灰阶边缘一刀切掉，中文小字号的细笔画
中段直接消失，看起来发虚、断笔；存成 4 级覆盖度（0/1/2/3）后绘制端按覆盖率
与背景混合，笔画连续、边缘不再是台阶。2bpp 的位图是 1-bit 的 2 倍大小，
刚好还塞得进 6.4MB 的 app 分区；4bpp 会超。

用法：
    python tools/gen_font.py                      # 生成 30px 标题 + 22px 正文 + 52px 配对码数字
    python tools/gen_font.py --limit 800          # 只取前 800 个字，用于快速迭代
"""

import argparse
import os

import numpy as np
from PIL import Image, ImageDraw, ImageFont
from fontTools.ttLib import TTCollection, TTFont

# 候选字体：中文优先微软雅黑，日文补充 Yu Gothic / MS Gothic
FONT_CANDIDATES = [
    (r"C:\Windows\Fonts\msyh.ttc", 0),
    (r"C:\Windows\Fonts\YuGothM.ttc", 0),
    (r"C:\Windows\Fonts\msgothic.ttc", 0),
    (r"C:\Windows\Fonts\simhei.ttf", 0),
]

EXTRA_SYMBOLS = "…—–·•♪♫→←↑↓●○■□★☆×÷°±©®™「」『』【】〈〉《》、。，．！？：；"

# 配对码只用数字和空格，单独出一套大字号，避免 5x7 内置字体放大 6 倍的方块锯齿
NUM_CHARS = "0123456789 "
# 表盘主时间：数字 + 冒号 + 减号（未校时占位 "--:--"）
CLOCK_CHARS = "0123456789:- "
# 多风格表盘用的小字库（各自指定字体）：
#   衬线数字：和纸留白 / 星轨天体主时间
#   等宽拉丁：绿磷终端 / 各风格的小标签（含中点 ·）
#   粗体数字：霓虹数字主时间
#   毛笔书法：和纸留白背景水印「光阴」（见下方 BRUSH_CHARS）
SERIF_CHARS = CLOCK_CHARS
MONO_CHARS = "".join(chr(c) for c in range(0x20, 0x7F)) + "·"
NEON_CHARS = CLOCK_CHARS

FORCED_FONTS = {
    "FONT_SERIF": (r"C:\Windows\Fonts\georgia.ttf", 0),
    "FONT_MONO": (r"C:\Windows\Fonts\consola.ttf", 0),
    "FONT_NEON": (r"C:\Windows\Fonts\segoeuib.ttf", 0),
    "FONT_EVA_TINY": (r"C:\Windows\Fonts\consola.ttf", 0),
    "FONT_AC_BOLD": (r"C:\Windows\Fonts\msyhbd.ttc", 0),
}

# 动森小岛（雅黑粗体近似模拟页的圆体/雅黑粗体）与包豪斯日期牌用的小字库
AC_BODY_CHARS = "0123456789 月日周一二三四五六"
AC_SMALL_CHARS = "0123456789%"
EVA_TINY_CHARS = "ABCDEFGHIJKLMNOPQRSTUVWXYZ. "
BH_LABEL_CHARS = "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789 ·%:-"

# 表盘数字用 Bahnschrift（Windows 自带的 DIN 风格可变字体），wght=500 给三环轨道。
# 字体文件缺失时退回微软雅黑（只是少一点 DIN 味，不会影响生成）。
BAHNSCHRIFT = r"C:\Windows\Fonts\bahnschrift.ttf"
DIGIT_FALLBACK = (r"C:\Windows\Fonts\msyh.ttc", 0, 0)

# 和纸留白背景「光阴」：毛笔书法体。优先仓库内自带的开源毛笔楷书 Ma Shan Zheng（OFL），
# 缺失时退回 Windows 自带的楷体 KaiTi（同样有毛笔笔意）。
BRUSH_CHARS = "光阴"
BRUSH_CANDIDATES = [
    os.path.join(os.path.dirname(os.path.abspath(__file__)), "fonts", "MaShanZheng-Regular.ttf"),
    r"C:\Windows\Fonts\simkai.ttf",
]


def brush_font():
    """返回毛笔字用的 (path, index)；都缺失时直接报错（该字库必须存在才能生成）。"""
    for p in BRUSH_CANDIDATES:
        if os.path.exists(p):
            return (p, 0)
    raise SystemExit(f"未找到毛笔字体，候选：{BRUSH_CANDIDATES}")


def digit_font(wght):
    """返回表盘数字用的 (path, index, wght)；Bahnschrift 不存在时退回雅黑常规。"""
    if os.path.exists(BAHNSCHRIFT):
        return (BAHNSCHRIFT, 0, wght)
    print(f"未找到 {BAHNSCHRIFT}，表盘数字退回微软雅黑")
    return DIGIT_FALLBACK


def build_charset():
    """GB2312 全集 + JIS X 0208（含假名/日文汉字）+ 拉丁 + 常用符号。"""
    cs = set(chr(c) for c in range(0x20, 0x7F))
    cs.update(chr(c) for c in range(0xA0, 0x100))
    cs.update(chr(c) for c in range(0x3000, 0x3040))   # CJK 标点
    cs.update(chr(c) for c in range(0x3041, 0x30FF))   # 假名
    cs.update(chr(c) for c in range(0xFF01, 0xFF60))   # 全角符号
    cs.update(EXTRA_SYMBOLS)

    # GB2312：中文歌名/歌手的主要来源
    for hi in range(0xA1, 0xF8):
        for lo in range(0xA1, 0xFF):
            try:
                cs.add(bytes([hi, lo]).decode("gb2312"))
            except UnicodeDecodeError:
                pass

    # EUC-JP（JIS X 0208）：日文汉字
    for hi in range(0xA1, 0xFF):
        for lo in range(0xA1, 0xFF):
            try:
                ch = bytes([hi, lo]).decode("euc_jp")
            except UnicodeDecodeError:
                continue
            if 0x3000 <= ord(ch) <= 0x9FFF:
                cs.add(ch)
    return cs


def load_cmaps():
    """返回若干 (path, index, cmap) —— 用来过滤字体里没有的码位。"""
    out = []
    for path, index in FONT_CANDIDATES:
        if not os.path.exists(path):
            continue
        try:
            if path.lower().endswith(".ttc"):
                fonts = TTCollection(path).fonts
                cmap = set(fonts[index].getBestCmap().keys())
            else:
                cmap = set(TTFont(path).getBestCmap().keys())
            out.append((path, index, cmap))
        except Exception as exc:  # 字体损坏/权限问题就跳过
            print(f"跳过 {path}: {exc}")
    return out


def quantize(crop):
    """8-bit 灰度 → 2bpp（4 级覆盖度），行按字节对齐，4 像素/字节，MSB 在左。"""
    w, h = crop.size
    stride = (w + 3) // 4
    gray = np.asarray(crop, dtype=np.uint16)
    level = ((gray * 3 + 127) // 255).astype(np.uint8)   # 0..3

    padded = np.zeros((h, stride * 4), dtype=np.uint8)
    padded[:, :w] = level
    packed = ((padded[:, 0::4] << 6) | (padded[:, 1::4] << 4) |
              (padded[:, 2::4] << 2) | padded[:, 3::4])
    return packed.tobytes()


def load_font(path, index, size, wght=0):
    """带缓存的 ImageFont 加载；wght > 0 时按可变字体的 wght 轴设字重。"""
    key = (path, index, size, wght)
    if key not in FONT_CACHE:
        font = ImageFont.truetype(path, size, index=index)
        if wght:
            try:
                font.set_variation_by_axes([wght])
            except Exception as exc:
                print(f"字体 {path} 不支持可变字重 {wght}: {exc}")
        FONT_CACHE[key] = font
    return FONT_CACHE[key]


def render_glyph(ch, size, cache, forced=None):
    """返回 (w, h, xoff, yoff, adv, bytes) —— 以行顶为原点。"""
    cp = ord(ch)
    if cp in cache:
        return cache[cp]

    path, index, wght = None, 0, 0
    if forced is not None:
        path, index = forced[0], forced[1]
        if len(forced) > 2:
            wght = forced[2]
    else:
        # 逐字选择字体：优先雅黑，缺字再退到日文字体
        for p, i, cmap in CMAPS:
            if cp in cmap:
                path, index = p, i
                break

    if path is None:
        cache[cp] = None
        return None

    font = load_font(path, index, size, wght)

    canvas = Image.new("L", (size * 2, size * 2), 0)
    ImageDraw.Draw(canvas).text((size // 2, size // 2), ch, font=font, fill=255)

    bbox = canvas.getbbox()
    adv = int(round(font.getlength(ch)))
    if bbox is None:  # 空格等无墨迹字符
        cache[cp] = (0, 0, 0, 0, max(adv, 1), b"")
        return cache[cp]

    x0, y0, x1, y1 = bbox
    w, h = x1 - x0, y1 - y0
    crop = canvas.crop(bbox)

    result = (w, h, x0 - size // 2, y0 - size // 2, max(adv, 1), quantize(crop))
    cache[cp] = result
    return result


def emit(font_symbol, name, size, chars, out_path, forced=None):
    if forced is not None:
        metric_path, metric_index = forced[0], forced[1]
        metric_wght = forced[2] if len(forced) > 2 else 0
        ascent, descent = load_font(metric_path, metric_index, size, metric_wght).getmetrics()
    else:
        metric_path, metric_index = (CMAPS[0][0], CMAPS[0][1]) if CMAPS else ("", 0)
        ascent, descent = ImageFont.truetype(metric_path, size, index=metric_index).getmetrics()
    glyphs = []
    blob = bytearray()
    cache = {}

    for ch in sorted(chars):
        g = render_glyph(ch, size, cache, forced)
        if g is None:
            continue
        w, h, xoff, yoff, adv, data = g
        glyphs.append((ord(ch), len(blob), w, h, xoff, yoff, min(adv, 255)))
        blob += data

    lines = []
    lines.append("// 由 tools/gen_font.py 生成，请勿手工修改")
    lines.append(f'#include "cjk_font.h"')
    lines.append("")
    lines.append(f"// {name}: {size}px/2bpp, {len(glyphs)} 字形, 位图 {len(blob)} 字节")
    lines.append("static const CjkGlyph GLYPHS[] = {")
    for cp, off, w, h, xoff, yoff, adv in glyphs:
        lines.append(f"{{0x{cp:05X},{off},{w},{h},{xoff},{yoff},{adv}}},")
    lines.append("};")
    lines.append("")
    lines.append("static const uint8_t BITS[] = {")
    for i in range(0, len(blob), 24):
        lines.append(",".join(f"0x{b:02X}" for b in blob[i:i + 24]) + ",")
    lines.append("};")
    lines.append("")
    lines.append(f"const CjkFont {font_symbol} = {{GLYPHS, BITS, {len(glyphs)}, "
                 f"{ascent + descent}, {ascent}}};")
    lines.append("")

    with open(out_path, "w", encoding="utf-8") as fp:
        fp.write("\n".join(lines))
    return len(glyphs), len(blob)


CMAPS = load_cmaps()
FONT_CACHE = {}


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out-dir", default="src")
    ap.add_argument("--limit", type=int, default=0)
    ap.add_argument("--only", default="", help="只生成指定字库（符号名或文件名），如 FONT_CLOCK_S")
    args = ap.parse_args()

    # 全字库只有 CJK 那几套需要，数字字库用固定小字符集 —— 只生成数字字库时
    # 不必去构造 GB2312 / 假名全集，几毫秒就完事
    jobs = [
        ("FONT_TITLE", "font_title_30", 30, "font_title_30.cpp", "full", None),
        ("FONT_BODY", "font_body_22", 22, "font_body_22.cpp", "full", None),
        ("FONT_NUM", "font_num_52", 52, "font_num_52.cpp", set(NUM_CHARS), None),
        ("FONT_CLOCK_S", "font_clock_82", 82, "font_clock_82.cpp", set(CLOCK_CHARS),
         digit_font(500)),
        ("FONT_SERIF", "font_serif_128", 128, "font_serif_128.cpp", set(SERIF_CHARS),
         FORCED_FONTS["FONT_SERIF"]),
        ("FONT_MONO", "font_mono_18", 18, "font_mono_18.cpp", set(MONO_CHARS),
         FORCED_FONTS["FONT_MONO"]),
        ("FONT_NEON", "font_neon_124", 124, "font_neon_124.cpp", set(NEON_CHARS),
         FORCED_FONTS["FONT_NEON"]),
        ("FONT_BRUSH", "font_brush_150", 150, "font_brush_150.cpp", set(BRUSH_CHARS),
         brush_font()),
        # 新增表盘（动森小岛 / EVA 终端 / 复古翻页钟 / 包豪斯几何）
        ("FONT_AC_TIME", "font_ac_88", 88, "font_ac_88.cpp", set(CLOCK_CHARS),
         FORCED_FONTS["FONT_AC_BOLD"]),
        ("FONT_AC_BODY", "font_ac_22", 22, "font_ac_22.cpp", set(AC_BODY_CHARS),
         FORCED_FONTS["FONT_AC_BOLD"]),
        ("FONT_AC_SMALL", "font_ac_17", 17, "font_ac_17.cpp", set(AC_SMALL_CHARS),
         FORCED_FONTS["FONT_AC_BOLD"]),
        ("FONT_EVA", "font_eva_110", 110, "font_eva_110.cpp", set(CLOCK_CHARS),
         digit_font(700)),
        ("FONT_EVA_TINY", "font_eva_tiny_13", 13, "font_eva_tiny_13.cpp",
         set(EVA_TINY_CHARS), FORCED_FONTS["FONT_EVA_TINY"]),
        ("FONT_DIN_112", "font_din_112", 112, "font_din_112.cpp", set(CLOCK_CHARS),
         digit_font(700)),
        ("FONT_DIN_30", "font_din_30", 30, "font_din_30.cpp", set(CLOCK_CHARS),
         digit_font(700)),
        ("FONT_BH_LABEL", "font_bh_17", 17, "font_bh_17.cpp", set(BH_LABEL_CHARS),
         digit_font(700)),
    ]
    if args.only:
        jobs = [j for j in jobs if args.only in (j[0], j[1])]
        if not jobs:
            raise SystemExit(f"没有匹配的字库: {args.only}")

    chars = None
    if any(j[4] == "full" for j in jobs):
        chars = build_charset()
        if args.limit:
            chars = set(sorted(chars)[:args.limit])

    for symbol, name, size, filename, charset, forced in jobs:
        if charset == "full":
            charset = chars
        count, nbytes = emit(symbol, name, size, charset, os.path.join(args.out_dir, filename),
                             forced)
        print(f"{filename}: {count} 字形, {nbytes / 1024:.0f} KB 位图")


if __name__ == "__main__":
    main()
