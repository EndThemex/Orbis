#pragma once

#include <Arduino_GFX_Library.h>
#include <math.h>
#include <string.h>

#include "cjk_font.h"

// ============================================================
// 覆盖率抗锯齿几何（主页 / 媒体页共用）
//
// Arduino_GFX 自带的 drawCircle / fillCircle / fillTriangle 都是 Bresenham 硬边，
// 466px 圆屏上台阶非常明显；自带字体也只有 ASCII。这里把「按到边缘的距离算
// 1/16 覆盖率」的几何算法集中到一处，统一用 cjkBlendPixel() 混进 canvas 的
// RGB565 帧缓冲，和 2bpp 灰阶字体共用同一套混合公式。
//
// 以前这些函数是 media_face.cpp 里的 static 拷贝，主页再抄一份迟早会走样，
// 所以改成 inline 头文件实现，两个界面共享同一份算法。
// ============================================================

#define UI_RGB565(r, g, b) ((uint16_t)(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | ((b) >> 3)))

namespace ui
{

inline int16_t imin(int16_t a, int16_t b) { return a < b ? a : b; }
inline int16_t imax(int16_t a, int16_t b) { return a > b ? a : b; }

// d = 到形状边缘的距离（像素，正值在形状内部）；返回 1/16 覆盖率
inline uint8_t coverage(float d)
{
  if (d <= -0.5f)
    return 0;
  if (d >= 0.5f)
    return 16;
  return (uint8_t)((d + 0.5f) * 16.0f + 0.5f);
}

// 两个 RGB565 颜色按 1/16 覆盖率混合（cov = 0 取 dst，16 取 src），
// 与 cjkBlendPixel 内部算法一致，供需要预混颜色 / 直接合成像素的场合使用
inline uint16_t mix565(uint16_t dst, uint16_t src, uint8_t cov)
{
  if (cov >= 16)
    return src;
  if (cov == 0)
    return dst;
  const uint32_t inv = 16u - cov;
  const uint32_t rb = ((uint32_t)(src & 0xF81F) * cov + (uint32_t)(dst & 0xF81F) * inv) >> 4;
  const uint32_t g = ((uint32_t)(src & 0x07E0) * cov + (uint32_t)(dst & 0x07E0) * inv) >> 4;
  return (uint16_t)((rb & 0xF81F) | (g & 0x07E0));
}

// 直接写 framebuffer 的实心矩形（不做混合，用于铺底色 / 图标里的横条）
inline void fillRect(const CjkSurface &s, int16_t x, int16_t y, int16_t w, int16_t h,
                     uint16_t color)
{
  if (w <= 0 || h <= 0)
    return;
  if (x < 0)
  {
    w += x;
    x = 0;
  }
  if (y < 0)
  {
    h += y;
    y = 0;
  }
  if (x + w > s.w)
    w = s.w - x;
  if (y + h > s.h)
    h = s.h - y;
  if (w <= 0 || h <= 0)
    return;
  // 没有 canvas（分配失败）时退化为面板填充，和 cjkBlendPixel 的退化路径保持一致；
  // 否则这里静默不画，整屏清底会失效、旧画面叠上去
  if (!s.fb)
  {
    if (s.gfx)
      s.gfx->fillRect(x, y, w, h, color);
    return;
  }
  // 铺底色基本都是纯黑，交给 memset 走 32bit 存储；逐像素 16bit 赋值慢一倍多，
  // 而 bloub 每帧都要擦掉上一帧的整块脏区，这点差距会直接吃掉几毫秒
  if (color == 0x0000u)
  {
    for (int16_t row = 0; row < h; row++)
      memset(s.fb + (size_t)(y + row) * s.w + x, 0, (size_t)w * 2);
    return;
  }
  for (int16_t row = 0; row < h; row++)
  {
    uint16_t *p = s.fb + (size_t)(y + row) * s.w + x;
    for (int16_t i = 0; i < w; i++)
      p[i] = color;
  }
}

inline void fillCircleAA(const CjkSurface &s, int16_t cx, int16_t cy, int16_t r, uint16_t color)
{
  const float edge = r + 0.5f;
  const float r2 = edge * edge;
  for (int16_t y = cy - r - 1; y <= cy + r + 1; y++)
  {
    const float dy = y + 0.5f - cy;
    for (int16_t x = cx - r - 1; x <= cx + r + 1; x++)
    {
      const float dx = x + 0.5f - cx;
      const float d2 = dx * dx + dy * dy;
      if (d2 > r2)
        continue;
      cjkBlendPixel(s, x, y, color, coverage(r - sqrtf(d2)));
    }
  }
}

// 竖立的胶囊：两端半圆 + 中间直边（半宽 r、直段半长 half_len）。
// 主页 Bloub 图标的「竖瞳」用它 —— 以前是拿两个小圆上下叠出来，重叠的那一段
// 会鼓出一个腰，近看像两只眼睛黏在一起；换成一段直线加两个半球就没有接缝了。
inline void fillCapsuleAA(const CjkSurface &s, int16_t cx, int16_t cy, int16_t half_len,
                          int16_t r, uint16_t color)
{
  const float edge = r + 0.5f;
  const float r2 = edge * edge;
  for (int16_t y = cy - half_len - r - 1; y <= cy + half_len + r + 1; y++)
  {
    // 竖向上超出直段的部分才计入距离，直段内的行就是一条直的竖边
    const float over = fabsf(y + 0.5f - cy) - half_len;
    const float dy = over > 0.0f ? over : 0.0f;
    for (int16_t x = cx - r - 1; x <= cx + r + 1; x++)
    {
      const float dx = x + 0.5f - cx;
      const float d2 = dx * dx + dy * dy;
      if (d2 > r2)
        continue;
      cjkBlendPixel(s, x, y, color, coverage(r - sqrtf(d2)));
    }
  }
}

// 圆角矩形的有向距离（像素中心到轮廓，内部为正）：四角按圆弧算，直边按到边界的距离算。
// 用浮点半宽 / 半高，电池图标那种 34x20 的小件也能做亚像素调整。
// 注意：常见的 SDF 写法（min(max(qx,qy),0) + length(max(q,0)) - r）是「内部为负」，
// 这里取反成内部为正，和其他 AA 函数（给的是「到边缘的距离」且正值在内部）保持一致。
inline float roundRectDist(float px, float py, float cx, float cy, float hw, float hh, float r)
{
  const float qx = fabsf(px - cx) - (hw - r);
  const float qy = fabsf(py - cy) - (hh - r);
  const float ax = qx > 0.0f ? qx : 0.0f;
  const float ay = qy > 0.0f ? qy : 0.0f;
  const float m = qx > qy ? qx : qy;
  return r - ((m > 0.0f ? 0.0f : m) + sqrtf(ax * ax + ay * ay));
}

inline void fillRoundRectAA(const CjkSurface &s, float cx, float cy, float hw, float hh, float r,
                            uint16_t color)
{
  if (r > hw)
    r = hw;
  if (r > hh)
    r = hh;
  if (r < 0.0f)
    r = 0.0f;
  const int16_t xa = (int16_t)floorf(cx - hw - 1.0f), xb = (int16_t)ceilf(cx + hw + 1.0f);
  const int16_t ya = (int16_t)floorf(cy - hh - 1.0f), yb = (int16_t)ceilf(cy + hh + 1.0f);
  for (int16_t y = ya; y <= yb; y++)
  {
    const float py = y + 0.5f;
    for (int16_t x = xa; x <= xb; x++)
    {
      const float d = roundRectDist(x + 0.5f, py, cx, cy, hw, hh, r);
      if (d <= -0.5f)
        continue;
      cjkBlendPixel(s, x, y, color, coverage(d));
    }
  }
}

// 圆角矩形描边：直接算「外轮廓 / 内轮廓」两条距离取最小值，
// 比「先填整块再拿底色掏一个洞」干净 —— 后者在四角会漏出一点描边色的毛刺。
inline void strokeRoundRectAA(const CjkSurface &s, float cx, float cy, float hw, float hh,
                              float r, float width, uint16_t color)
{
  const float half = width * 0.5f;
  const float ohw = hw + half, ohh = hh + half;
  const float ihw = hw - half, ihh = hh - half;
  if (ihw <= 0.0f || ihh <= 0.0f)
  {
    fillRoundRectAA(s, cx, cy, hw, hh, r, color);
    return;
  }
  const float ir = r - half > 0.0f ? r - half : 0.0f;
  const int16_t xa = (int16_t)floorf(cx - ohw - 1.0f), xb = (int16_t)ceilf(cx + ohw + 1.0f);
  const int16_t ya = (int16_t)floorf(cy - ohh - 1.0f), yb = (int16_t)ceilf(cy + ohh + 1.0f);
  for (int16_t y = ya; y <= yb; y++)
  {
    const float py = y + 0.5f;
    for (int16_t x = xa; x <= xb; x++)
    {
      const float px = x + 0.5f;
      const float dOut = roundRectDist(px, py, cx, cy, ohw, ohh, r + half);
      if (dOut <= -0.5f)
        continue;
      const float dIn = roundRectDist(px, py, cx, cy, ihw, ihh, ir);
      const float d = fminf(dOut, -dIn);
      if (d <= -0.5f)
        continue;
      cjkBlendPixel(s, x, y, color, coverage(d));
    }
  }
}

// 圆环描边：中心半径 r、线宽 width（width = 1.0 就是 1px 细线）
inline void strokeCircleAA(const CjkSurface &s, int16_t cx, int16_t cy, float r,
                           float width, uint16_t color)
{
  const float half = width * 0.5f;
  const float ro = r + half, ri = r - half;
  const float ro2 = (ro + 0.5f) * (ro + 0.5f);
  const float ri2 = (ri - 0.5f) * (ri - 0.5f);
  const int16_t yr = (int16_t)ceilf(ro + 0.5f);
  for (int16_t y = cy - yr; y <= cy + yr; y++)
  {
    const float dy = y + 0.5f - cy;
    for (int16_t x = cx - yr; x <= cx + yr; x++)
    {
      const float dx = x + 0.5f - cx;
      const float d2 = dx * dx + dy * dy;
      if (d2 > ro2 || d2 < ri2)
        continue;
      const float dist = sqrtf(d2);
      cjkBlendPixel(s, x, y, color, coverage(fminf(ro - dist, dist - ri)));
    }
  }
}

// 浮点半径实心圆（亚像素定位，指针轴心 / 小圆点用；整数版见 fillCircleAA）
inline void fillDiscAA(const CjkSurface &s, float cx, float cy, float r, uint16_t color)
{
  if (r <= 0.0f)
    return;
  int16_t xa = (int16_t)floorf(cx - r - 1.0f), xb = (int16_t)ceilf(cx + r + 1.0f);
  int16_t ya = (int16_t)floorf(cy - r - 1.0f), yb = (int16_t)ceilf(cy + r + 1.0f);
  xa = imax(xa, 0);
  ya = imax(ya, 0);
  xb = imin(xb, (int16_t)(s.w - 1));
  yb = imin(yb, (int16_t)(s.h - 1));
  const float edge = r + 0.5f;
  const float edge2 = edge * edge;
  for (int16_t y = ya; y <= yb; y++)
  {
    const float dy = y + 0.5f - cy;
    for (int16_t x = xa; x <= xb; x++)
    {
      const float dx = x + 0.5f - cx;
      const float d2 = dx * dx + dy * dy;
      if (d2 > edge2)
        continue;
      cjkBlendPixel(s, x, y, color, coverage(r - sqrtf(d2)));
    }
  }
}

// 任意方向圆头粗线段（胶囊形）：时钟指针 / 刻度 / 分隔线。
// (x0,y0)-(x1,y1) 是线段两端，width 是线宽（两端各多出 width/2 的圆头，与 SVG round cap 一致）
inline void strokeLineAA(const CjkSurface &s, float x0, float y0, float x1, float y1,
                         float width, uint16_t color)
{
  if (width <= 0.0f)
    return;
  const float half = width * 0.5f;
  const float pad = half + 1.0f;
  int16_t xa = (int16_t)floorf(fminf(x0, x1) - pad);
  int16_t xb = (int16_t)ceilf(fmaxf(x0, x1) + pad);
  int16_t ya = (int16_t)floorf(fminf(y0, y1) - pad);
  int16_t yb = (int16_t)ceilf(fmaxf(y0, y1) + pad);
  xa = imax(xa, 0);
  ya = imax(ya, 0);
  xb = imin(xb, (int16_t)(s.w - 1));
  yb = imin(yb, (int16_t)(s.h - 1));
  const float dx = x1 - x0, dy = y1 - y0;
  const float len2 = dx * dx + dy * dy;
  for (int16_t y = ya; y <= yb; y++)
  {
    const float py = y + 0.5f - y0;
    for (int16_t x = xa; x <= xb; x++)
    {
      const float px = x + 0.5f - x0;
      float t = (len2 > 0.0f) ? (px * dx + py * dy) / len2 : 0.0f;
      if (t < 0.0f)
        t = 0.0f;
      else if (t > 1.0f)
        t = 1.0f;
      const float ex = px - t * dx;
      const float ey = py - t * dy;
      const float d = half - sqrtf(ex * ex + ey * ey);
      if (d <= -0.5f)
        continue;
      cjkBlendPixel(s, x, y, color, coverage(d));
    }
  }
}

// 圆弧扇带：圆心 (cx,cy)、中线半径 rMid、线宽 width，从 startDeg 顺时针走 sweepDeg。
// 角度约定与表盘一致：0° 在 12 点，顺时针为正。两端是平头（不做圆头）。
// 包围盒按扇带的两端 + 落在区间内的四向极值收紧：终端 / 星轨那种 100 多段
// 短虚线的圆环，如果每段都扫整圆 bbox（432² 像素）会慢到不可用。
inline void strokeArcAA(const CjkSurface &s, float cx, float cy, float rMid, float width,
                        float startDeg, float sweepDeg, uint16_t color)
{
  if (width <= 0.0f || sweepDeg <= 0.0f)
    return;
  if (sweepDeg > 360.0f)
    sweepDeg = 360.0f;
  const float half = width * 0.5f;
  const float ro = rMid + half, ri = rMid - half;
  const bool full = sweepDeg >= 359.999f;
  float st = fmodf(startDeg, 360.0f);
  if (st < 0.0f)
    st += 360.0f;
  const float rad2deg = 57.2957795f;
  const float deg2rad = 0.0174532925f;

  float xmin, xmax, ymin, ymax;
  if (full)
  {
    xmin = cx - ro;
    xmax = cx + ro;
    ymin = cy - ro;
    ymax = cy + ro;
  }
  else
  {
    xmin = 1e9f;
    xmax = -1e9f;
    ymin = 1e9f;
    ymax = -1e9f;
    const float en = st + sweepDeg;
    const float ends[2] = {st, en};
    for (int e = 0; e < 2; e++)
    {
      const float rad = ends[e] * deg2rad;
      const float sn = sinf(rad), cs = cosf(rad);
      for (int k = 0; k < 2; k++)
      {
        const float r = (k == 0) ? ro : ri;
        const float px = cx + sn * r, py = cy - cs * r;
        if (px < xmin)
          xmin = px;
        if (px > xmax)
          xmax = px;
        if (py < ymin)
          ymin = py;
        if (py > ymax)
          ymax = py;
      }
    }
    for (int q = 0; q <= 8; q++)
    {
      const float a = (float)q * 90.0f;
      if (a < st || a > en)
        continue;
      const float rad = a * deg2rad;
      const float px = cx + sinf(rad) * ro, py = cy - cosf(rad) * ro;
      if (px < xmin)
        xmin = px;
      if (px > xmax)
        xmax = px;
      if (py < ymin)
        ymin = py;
      if (py > ymax)
        ymax = py;
    }
  }

  int16_t xa = imax((int16_t)floorf(xmin - 1.5f), 0);
  int16_t xb = imin((int16_t)ceilf(xmax + 1.5f), (int16_t)(s.w - 1));
  int16_t ya = imax((int16_t)floorf(ymin - 1.5f), 0);
  int16_t yb = imin((int16_t)ceilf(ymax + 1.5f), (int16_t)(s.h - 1));

  for (int16_t y = ya; y <= yb; y++)
  {
    const float dy = y + 0.5f - cy;
    for (int16_t x = xa; x <= xb; x++)
    {
      const float dx = x + 0.5f - cx;
      const float dist = sqrtf(dx * dx + dy * dy);
      if (dist > ro + 0.5f || dist < ri - 0.5f)
        continue;
      float d = fminf(ro - dist, dist - ri);
      if (!full && dist > 0.001f)
      {
        float ang = atan2f(dx, -dy) * rad2deg;
        if (ang < 0.0f)
          ang += 360.0f;
        float delta = ang - st;
        if (delta < 0.0f)
          delta += 360.0f;
        const float dAng = fminf(delta, sweepDeg - delta) * deg2rad * dist;
        if (dAng < d)
          d = dAng;
      }
      if (d <= -0.5f)
        continue;
      cjkBlendPixel(s, x, y, color, coverage(d));
    }
  }
}

// 点到有向边的距离；inside 表示三角形第三个顶点在边的哪一侧
inline float edgeDist(float px, float py, float qx, float qy, float tx, float ty,
                      float x, float y)
{
  const float ex = qx - px, ey = qy - py;
  const float len = sqrtf(ex * ex + ey * ey);
  if (len <= 0.0f)
    return 1e9f;
  const float d = (ex * (y - py) - ey * (x - px)) / len;
  return ((ex * (ty - py) - ey * (tx - px)) < 0.0f) ? -d : d;
}

inline void fillTriangleAA(const CjkSurface &s, int16_t x0, int16_t y0, int16_t x1, int16_t y1,
                           int16_t x2, int16_t y2, uint16_t color)
{
  const int16_t xa = imin(imin(x0, x1), x2), xb = imax(imax(x0, x1), x2);
  const int16_t ya = imin(imin(y0, y1), y2), yb = imax(imax(y0, y1), y2);
  for (int16_t y = ya; y <= yb; y++)
  {
    const float py = y + 0.5f;
    for (int16_t x = xa; x <= xb; x++)
    {
      const float px = x + 0.5f;
      const float d = fminf(edgeDist(x0, y0, x1, y1, x2, y2, px, py),
                            fminf(edgeDist(x1, y1, x2, y2, x0, y0, px, py),
                                  edgeDist(x2, y2, x0, y0, x1, y1, px, py)));
      if (d <= -0.5f)
        continue;
      cjkBlendPixel(s, x, y, color, coverage(d));
    }
  }
}

// RGB565 往黑色压暗：t=16 原色，t=8 大约是半亮（充电呼吸 / 太阳图标用）
inline uint16_t dim565(uint16_t c, uint8_t t)
{
  const uint16_t r = (uint16_t)(((c >> 11) & 0x1F) * t / 16);
  const uint16_t g = (uint16_t)(((c >> 5) & 0x3F) * t / 16);
  const uint16_t b = (uint16_t)((c & 0x1F) * t / 16);
  return (uint16_t)((r << 11) | (g << 5) | b);
}

// 齿轮（主页「设置」图标）：齿根圆 + 8 个平顶齿 + 中间挖孔，一次像素遍历算完。
// 齿的包络用 cos(8θ) 平滑映射，齿顶 / 齿根之间的斜面自带渐变，
// 径向再用覆盖率混合 —— 这个尺寸（r≈26）下不会出现台阶。
// 没有走「画一个圆再贴几条矩形齿」的路子：那需要旋转矩形，而这里只有轴向胶囊。
inline void drawGearIcon(const CjkSurface &s, int16_t cx, int16_t cy, float r, uint16_t color)
{
  const float root = r * 0.74f;
  const float hole = r * 0.32f;
  const float span = r - root;
  const int16_t ext = (int16_t)ceilf(r + 0.5f);
  for (int16_t y = cy - ext; y <= cy + ext; y++)
  {
    const float dy = y + 0.5f - cy;
    for (int16_t x = cx - ext; x <= cx + ext; x++)
    {
      const float dx = x + 0.5f - cx;
      const float d = sqrtf(dx * dx + dy * dy);
      if (d > r + 0.5f)
        continue;
      const float e = cosf(atan2f(dy, dx) * 8.0f);
      // 0.15~0.70 之间线性过渡，两边各自削平 —— 齿顶和齿根都是平的，不是花瓣
      float k = (e - 0.15f) * 1.82f;
      if (k < 0.0f)
        k = 0.0f;
      else if (k > 1.0f)
        k = 1.0f;
      const float top = root + span * k;
      if (d > top + 0.5f)
        continue;
      cjkBlendPixel(s, x, y, color, coverage(fminf(top - d, d - hole)));
    }
  }
}

// 在 surface 宽度内水平居中输出一行字，返回实际宽度
inline int drawCentered(const CjkSurface &s, const CjkFont &font, int yTop, uint16_t color,
                        const char *text)
{
  const int w = cjkTextWidth(font, text);
  return cjkDrawText(s, (s.w - w) / 2, yTop, font, color, text);
}

// 数字时钟图标（主页「时钟」功能）：圆角矩形屏框 + 中间一对冒号圆点，不画指针
inline void drawDigitalClockIcon(const CjkSurface &s, int16_t cx, int16_t cy, float r,
                                 uint16_t color)
{
  strokeRoundRectAA(s, (float)cx, (float)cy, r, r * 0.70f, r * 0.32f, 7.0f, color);
  const int16_t dotR = (int16_t)(r * 0.115f + 0.5f);
  const int16_t dotDY = (int16_t)(r * 0.27f);
  fillCircleAA(s, cx, (int16_t)(cy - dotDY), dotR, color);
  fillCircleAA(s, cx, (int16_t)(cy + dotDY), dotR, color);
}

// 简化的八分音符：符头 + 符干 + 旗（主页媒体图标 / 媒体页空状态共用）
inline void drawNoteIcon(const CjkSurface &s, int16_t cx, int16_t cy, int16_t scale,
                         uint16_t color)
{
  fillCircleAA(s, cx - scale, cy + scale, scale, color);
  fillRect(s, cx - scale / 2, cy - scale * 2, scale / 2 + 1, scale * 3, color);
  fillTriangleAA(s, cx - scale / 2, cy - scale * 2,
                 cx - scale / 2, cy - scale,
                 cx + scale, cy - scale * 2 + scale / 2, color);
}

} // namespace ui
