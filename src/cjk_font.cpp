#include "cjk_font.h"

#include <math.h>

// UTF-8 解码：只处理到 4 字节，非法序列按单字节跳过
uint32_t cjkNextCodepoint(const char *&s)
{
  const uint8_t c = (uint8_t)*s;
  if (c < 0x80)
  {
    s++;
    return c;
  }

  int extra;
  uint32_t cp;
  if ((c & 0xE0) == 0xC0)
  {
    extra = 1;
    cp = c & 0x1F;
  }
  else if ((c & 0xF0) == 0xE0)
  {
    extra = 2;
    cp = c & 0x0F;
  }
  else if ((c & 0xF8) == 0xF0)
  {
    extra = 3;
    cp = c & 0x07;
  }
  else
  {
    s++;
    return '?';
  }

  for (int i = 1; i <= extra; i++)
  {
    const uint8_t n = (uint8_t)s[i];
    if ((n & 0xC0) != 0x80)
    {
      s += i;   // 序列被截断，吞掉已经读过的字节
      return '?';
    }
    cp = (cp << 6) | (n & 0x3F);
  }
  s += extra + 1;
  return cp;
}

const CjkGlyph *cjkFind(const CjkFont &font, uint32_t cp)
{
  int lo = 0, hi = (int)font.count - 1;
  while (lo <= hi)
  {
    const int mid = (lo + hi) >> 1;
    const uint32_t v = font.glyphs[mid].cp;
    if (v == cp)
      return &font.glyphs[mid];
    if (v < cp)
      lo = mid + 1;
    else
      hi = mid - 1;
  }
  return nullptr;
}

// 找不到的字形按半字宽占位，避免文字挤在一起
static inline int glyphAdvance(const CjkFont &font, const CjkGlyph *g)
{
  return g ? g->adv : (font.ascent / 2);
}

// 追加到缓冲的 UTF-8 省略号
static const char ELLIPSIS[] = "\xE2\x80\xA6";

int cjkTextWidth(const CjkFont &font, const char *utf8)
{
  int w = 0;
  while (*utf8)
    w += glyphAdvance(font, cjkFind(font, cjkNextCodepoint(utf8)));
  return w;
}

// 2bpp 覆盖度 → 1/16 覆盖率（0, 1/3, 2/3, 1 近似为 0, 5/16, 11/16, 1）
static const uint8_t COVERAGE[4] = {0, 5, 11, 16};

// RGB565 双通道并行混合：cov 以 1/16 为单位，乘 16 后按字段对齐右移 4 位，
// 5/6/5 各字段之间有足够空位，不会互相进位。
static inline uint16_t blend565(uint16_t dst, uint16_t src, uint8_t cov)
{
  const uint32_t inv = 16u - cov;
  const uint32_t rb = ((uint32_t)(src & 0xF81F) * cov + (uint32_t)(dst & 0xF81F) * inv) >> 4;
  const uint32_t g = ((uint32_t)(src & 0x07E0) * cov + (uint32_t)(dst & 0x07E0) * inv) >> 4;
  return (uint16_t)((rb & 0xF81F) | (g & 0x07E0));
}

void cjkBlendPixel(const CjkSurface &surf, int16_t x, int16_t y, uint16_t color, uint8_t cov)
{
  if (cov == 0 || x < 0 || y < 0 || x >= surf.w || y >= surf.h)
    return;

  if (surf.fb)
  {
    uint16_t *p = surf.fb + (size_t)y * surf.w + x;
    *p = (cov >= 16) ? color : blend565(*p, color, cov);
  }
  else if (surf.gfx)
  {
    // 退化路径：拿不到 framebuffer，只能按黑底混合后逐像素写面板
    surf.gfx->writePixel(x, y, (cov >= 16) ? color : blend565(0, color, cov));
  }
}

static void drawGlyph(const CjkSurface &surf, int x, int yTop, const CjkFont &font,
                      uint16_t color, const CjkGlyph *g)
{
  if (!g || g->w == 0 || g->h == 0)
    return;

  const int gx = x + g->xoff;
  const int gy = yTop + g->yoff;
  const int stride = (g->w + 3) >> 2;

  int x0 = 0, x1 = g->w;
  if (gx < 0)
    x0 = -gx;
  if (gx + g->w > surf.w)
    x1 = surf.w - gx;
  int y0 = 0, y1 = g->h;
  if (gy < 0)
    y0 = -gy;
  if (gy + g->h > surf.h)
    y1 = surf.h - gy;

  for (int yy = y0; yy < y1; yy++)
  {
    const uint8_t *src = font.bits + g->off + (size_t)yy * stride;
    const int py = gy + yy;
    for (int xx = x0; xx < x1; xx++)
    {
      const uint8_t cov = COVERAGE[(src[xx >> 2] >> (6 - 2 * (xx & 3))) & 0x03];
      if (cov)
        cjkBlendPixel(surf, gx + xx, py, color, cov);
    }
  }
}

void cjkDrawGlyph(const CjkSurface &surf, const CjkFont &font, const CjkGlyph *glyph,
                  int penX, int yTop, uint16_t color)
{
  drawGlyph(surf, penX, yTop, font, color, glyph);
}

// 取一行内某 x 的覆盖率（不做越界检查，调用方保证在字形内）
static inline float covRaw(const uint8_t *row, int x)
{
  const uint8_t b = row[x >> 2];
  return (float)COVERAGE[(b >> (6 - 2 * (x & 3))) & 0x03];
}

// 取字形位图某点的覆盖率（越界按 0），旋转绘制做双线性采样用
static float covAt(const uint8_t *bits, int stride, const CjkGlyph *g, int x, int y)
{
  if (x < 0 || y < 0 || x >= g->w || y >= g->h)
    return 0.0f;
  return covRaw(bits + (size_t)y * stride, x);
}

// 旋转 + 缩放绘制：逐目标像素做「屏 → 字形局部」的逆变换，再双线性采样覆盖率。
// 为什么不在源位图上转：2bpp 只有 4 级灰阶（0/5/11/16），转一次就掉一级、
// 笔画边缘起台阶；一次逆变换里同时算旋转和缩放，只重采样一次，
// 顺带解决了「放大字号」——不必为 40px 再存一套点阵（app 分区只剩 2.7MB）。
void cjkDrawGlyphRotated(const CjkSurface &surf, const CjkFont &font, const CjkGlyph *g,
                         float cx, float cy, float angleRad, float scale, uint16_t color)
{
  if (!g || g->w == 0 || g->h == 0 || scale <= 0.0f)
    return;

  const float ca = cosf(angleRad);
  const float sa = sinf(angleRad);
  const float hw = (float)g->w * scale * 0.5f;
  const float hh = (float)g->h * scale * 0.5f;
  // 旋转后的外接矩形（半宽 / 半高）
  const float ex = fabsf(ca) * hw + fabsf(sa) * hh;
  const float ey = fabsf(sa) * hw + fabsf(ca) * hh;

  int x0 = (int)floorf(cx - ex);
  int x1 = (int)ceilf(cx + ex);
  int y0 = (int)floorf(cy - ey);
  int y1 = (int)ceilf(cy + ey);
  if (x0 < 0)
    x0 = 0;
  if (y0 < 0)
    y0 = 0;
  if (x1 > surf.w - 1)
    x1 = surf.w - 1;
  if (y1 > surf.h - 1)
    y1 = surf.h - 1;

  const int stride = (g->w + 3) >> 2;
  const uint8_t *bits = font.bits + g->off;
  const float inv = 1.0f / scale;
  const float w2 = (float)g->w * 0.5f;
  const float h2 = (float)g->h * 0.5f;

  for (int py = y0; py <= y1; py++)
  {
    const float dy = (float)py + 0.5f - cy;
    for (int px = x0; px <= x1; px++)
    {
      const float dx = (float)px + 0.5f - cx;
      // R(-a) 再除以 scale：屏幕偏移 → 源位图坐标（原点在墨迹中心）
      const float lx = (ca * dx + sa * dy) * inv + w2;
      const float ly = (-sa * dx + ca * dy) * inv + h2;
      if (lx < 0.0f || ly < 0.0f || lx >= (float)g->w || ly >= (float)g->h)
        continue;

      const int ix = (int)lx;
      const int iy = (int)ly;
      const float fx = lx - (float)ix;
      const float fy = ly - (float)iy;
      float c00, c10, c01, c11;
      if (ix >= 0 && iy >= 0 && ix + 1 < g->w && iy + 1 < g->h)
      {
        // 四邻域全在字形内：免掉逐次越界判断。整帧 95% 以上的采样点走这条路
        const uint8_t *r0 = bits + (size_t)iy * stride;
        const uint8_t *r1 = r0 + stride;
        c00 = covRaw(r0, ix);
        c10 = covRaw(r0, ix + 1);
        c01 = covRaw(r1, ix);
        c11 = covRaw(r1, ix + 1);
      }
      else
      {
        // 边缘上的点：四邻域可能越界，按 0 处理
        c00 = covAt(bits, stride, g, ix, iy);
        c10 = covAt(bits, stride, g, ix + 1, iy);
        c01 = covAt(bits, stride, g, ix, iy + 1);
        c11 = covAt(bits, stride, g, ix + 1, iy + 1);
      }
      const float top = c00 + (c10 - c00) * fx;
      const float bot = c01 + (c11 - c01) * fx;
      const uint8_t cov = (uint8_t)(top + (bot - top) * fy + 0.5f);
      if (cov)
        cjkBlendPixel(surf, (int16_t)px, (int16_t)py, color, cov);
    }
  }
}

int cjkDrawText(const CjkSurface &surf, int x, int yTop, const CjkFont &font,
                uint16_t color, const char *utf8)
{
  int pen = x;
  while (*utf8)
  {
    const CjkGlyph *g = cjkFind(font, cjkNextCodepoint(utf8));
    drawGlyph(surf, pen, yTop, font, color, g);
    pen += glyphAdvance(font, g);
  }
  return pen - x;
}

// 两个 RGB565 颜色按 t/255 线性混合（渐变文字逐列取色用）
static inline uint16_t lerp565(uint16_t a, uint16_t b, uint32_t t)
{
  if (t >= 255u)
    return b;
  const uint32_t inv = 255u - t;
  const uint32_t ar = (a >> 11) & 0x1F, ag = (a >> 5) & 0x3F, ab = a & 0x1F;
  const uint32_t br = (b >> 11) & 0x1F, bg = (b >> 5) & 0x3F, bb = b & 0x1F;
  const uint32_t r = (ar * inv + br * t) / 255u;
  const uint32_t g = (ag * inv + bg * t) / 255u;
  const uint32_t bl = (ab * inv + bb * t) / 255u;
  return (uint16_t)((r << 11) | (g << 5) | bl);
}

int cjkDrawTextGradient(const CjkSurface &surf, int x, int yTop, const CjkFont &font,
                        uint16_t leftColor, uint16_t rightColor, const char *utf8)
{
  const int total = cjkTextWidth(font, utf8);
  int pen = x;
  while (*utf8)
  {
    const CjkGlyph *g = cjkFind(font, cjkNextCodepoint(utf8));
    if (g && g->w && g->h)
    {
      const int gx = pen + g->xoff;
      const int gy = yTop + g->yoff;
      const int stride = (g->w + 3) >> 2;

      int x0 = 0, x1 = g->w;
      if (gx < 0)
        x0 = -gx;
      if (gx + g->w > surf.w)
        x1 = surf.w - gx;
      int y0 = 0, y1 = g->h;
      if (gy < 0)
        y0 = -gy;
      if (gy + g->h > surf.h)
        y1 = surf.h - gy;

      for (int yy = y0; yy < y1; yy++)
      {
        const uint8_t *src = font.bits + g->off + (size_t)yy * stride;
        const int py = gy + yy;
        for (int xx = x0; xx < x1; xx++)
        {
          const uint8_t cov = COVERAGE[(src[xx >> 2] >> (6 - 2 * (xx & 3))) & 0x03];
          if (!cov)
            continue;
          int t = 0;
          if (total > 0)
          {
            t = ((gx + xx - x) * 255) / total;
            if (t < 0)
              t = 0;
            else if (t > 255)
              t = 255;
          }
          cjkBlendPixel(surf, gx + xx, py, lerp565(leftColor, rightColor, (uint32_t)t), cov);
        }
      }
    }
    pen += glyphAdvance(font, g);
  }
  return pen - x;
}

// 带亚像素横向偏移的字形：把每列覆盖率按 1/16 权重摊到相邻两列后再混合一次，
// 这样滚动位置可以落在像素之间，视觉上才是匀速滑动。
static void drawGlyphSubpixel(const CjkSurface &surf, int x, int yTop, const CjkFont &font,
                             uint16_t color, const CjkGlyph *g, uint8_t frac)
{
  if (!g || g->w == 0 || g->h == 0 || frac == 0)
  {
    drawGlyph(surf, x, yTop, font, color, g);
    return;
  }

  const int gx = x + g->xoff;
  const int gy = yTop + g->yoff;
  const int stride = (g->w + 3) >> 2;
  // 一列最多同时收到左右两列字形的贡献，最多 16 + 16，用 uint8 累加不会溢出
  uint8_t acc[64];
  const int cols = g->w < (int)sizeof(acc) - 1 ? g->w : (int)sizeof(acc) - 1;
  const uint8_t inv = (uint8_t)(16 - frac);

  for (int yy = 0; yy < g->h; yy++)
  {
    const int py = gy + yy;
    if (py < 0 || py >= surf.h)
      continue;

    memset(acc, 0, (size_t)cols + 1);
    const uint8_t *src = font.bits + g->off + (size_t)yy * stride;
    for (int xx = 0; xx < cols; xx++)
    {
      const uint8_t c = COVERAGE[(src[xx >> 2] >> (6 - 2 * (xx & 3))) & 0x03];
      if (!c)
        continue;
      acc[xx] += (uint8_t)((c * inv + 8) >> 4);
      acc[xx + 1] += (uint8_t)((c * frac + 8) >> 4);
    }

    for (int xx = 0; xx <= cols; xx++)
    {
      uint8_t cov = acc[xx];
      if (!cov)
        continue;
      if (cov > 16)
        cov = 16;
      cjkBlendPixel(surf, gx + xx, py, color, cov);
    }
  }
}

int cjkDrawTextSubpixel(const CjkSurface &surf, int x, int yTop, const CjkFont &font,
                        uint16_t color, const char *utf8, uint8_t subpx)
{
  const uint8_t frac = subpx >> 4;   // 0..15，1/16 像素
  int pen = x;
  while (*utf8)
  {
    const CjkGlyph *g = cjkFind(font, cjkNextCodepoint(utf8));
    drawGlyphSubpixel(surf, pen, yTop, font, color, g, frac);
    pen += glyphAdvance(font, g);
  }
  return pen - x;
}

int cjkDrawTextClipped(const CjkSurface &surf, int x, int yTop, const CjkFont &font,
                       uint16_t color, const char *utf8, int maxWidth, bool ellipsis)
{
  const CjkGlyph *dots = cjkFind(font, 0x2026);
  const int dotsAdv = dots ? dots->adv : font.ascent / 2;

  int pen = x;
  while (*utf8)
  {
    const CjkGlyph *g = cjkFind(font, cjkNextCodepoint(utf8));
    const int adv = glyphAdvance(font, g);

    if (pen - x + adv > maxWidth)
    {
      if (ellipsis && dots && pen - x + dotsAdv <= maxWidth)
      {
        drawGlyph(surf, pen, yTop, font, color, dots);
        pen += dotsAdv;
      }
      break;
    }

    drawGlyph(surf, pen, yTop, font, color, g);
    pen += adv;
  }
  return pen - x;
}

int cjkWrapText(const CjkFont &font, const char *utf8, int maxWidth, int maxLines,
                char *out, int stride)
{
  int line = 0;
  const char *p = utf8;
  const CjkGlyph *dots = cjkFind(font, 0x2026);
  const int dotsAdv = dots ? dots->adv : font.ascent / 2;

  while (*p == '\n')
    p++;

  while (*p && line < maxLines)
  {
    int width = 0, bytes = 0;
    const char *cursor = p;
    const char *lastSpace = nullptr;
    bool any = false, overflow = false;

    while (*cursor)
    {
      const char *before = cursor;
      const uint32_t cp = cjkNextCodepoint(cursor);
      if (cp == '\n')
        break;

      const int adv = glyphAdvance(font, cjkFind(font, cp));
      if (any && width + adv > maxWidth)
      {
        cursor = before;   // 这一行到此为止
        overflow = true;
        break;
      }

      width += adv;
      bytes = (int)(cursor - p);
      any = true;
      if (cp == ' ')
        lastSpace = cursor;
    }

    // 拉丁文优先在空格处断行（空格前必须有内容）
    if (overflow && lastSpace && lastSpace > p)
    {
      cursor = lastSpace;
      bytes = (int)(cursor - p);
    }

    // 去掉行尾空格
    while (bytes > 0 && (p[bytes - 1] == ' ' || p[bytes - 1] == '\r'))
      bytes--;

    if (bytes > stride - 1)
      bytes = stride - 1;
    while (bytes > 0 && ((uint8_t)p[bytes] & 0xC0) == 0x80)   // 别切断 UTF-8
      bytes--;

    char *dst = out + (size_t)line * stride;
    memcpy(dst, p, bytes);
    dst[bytes] = 0;

    const bool more = (*cursor != 0);
    if (more && line == maxLines - 1 && bytes + 3 < stride)
    {
      // 最后一行还有剩余内容：能放下就补省略号
      const int used = cjkTextWidth(font, dst);
      if (used + dotsAdv <= maxWidth)
      {
        memcpy(dst + bytes, ELLIPSIS, 3);
        dst[bytes + 3] = 0;
      }
    }

    line++;
    p = cursor;
    while (*p == ' ' || *p == '\r')
      p++;
    if (*p == '\n')
      p++;
  }

  if (line == 0)
  {
    out[0] = 0;   // 空串也占一行
    return 1;
  }
  return line;
}
