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

// 直接写 framebuffer 的实心矩形（不做混合，用于铺底色 / 图标里的横条）
inline void fillRect(const CjkSurface &s, int16_t x, int16_t y, int16_t w, int16_t h,
                     uint16_t color)
{
  if (!s.fb || w <= 0 || h <= 0)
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

// 在 surface 宽度内水平居中输出一行字，返回实际宽度
inline int drawCentered(const CjkSurface &s, const CjkFont &font, int yTop, uint16_t color,
                        const char *text)
{
  const int w = cjkTextWidth(font, text);
  return cjkDrawText(s, (s.w - w) / 2, yTop, font, color, text);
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
