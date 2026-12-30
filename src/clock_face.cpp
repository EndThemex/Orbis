#include "clock_face.h"

#include <Arduino.h>
#include <Preferences.h>
#include <esp_heap_caps.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>

#include "battery.h"
#include "board_pins.h"
#include "screen.h"
#include "ui_draw.h"

// ============================================================
// 多风格时钟表盘：7 种风格见 clock_face.h 顶部说明
// 所有绘制都只依赖 CjkSurface（canvas 帧缓冲或面板回退），
// 因此切换动画可以把新风格先画进临时帧缓冲再横向拼接。
// ============================================================

static const int16_t CX = SCREEN_W / 2; // 233
static const int16_t CY = SCREEN_H / 2; // 233
static const float DEG2RAD_F = 0.0174532925f;
static const uint32_t RING_FRAME_MS = 33; // 霓虹 / 三环秒环 30fps

static const char *NVS_NAMESPACE = "orbis";
static const char *NVS_KEY_STYLE = "clkui";

// 滑屏关键帧：easeOutQuad 的 5 等分采样，和主页翻页同一套节奏
static const float SLIDE_POS[] = {0.36f, 0.64f, 0.84f, 0.96f, 1.0f};
static const int16_t SLIDE_STEPS = (int16_t)(sizeof(SLIDE_POS) / sizeof(SLIDE_POS[0]));

static const char *WDAY_CN_FULL[] = {"星期日", "星期一", "星期二", "星期三",
                                     "星期四", "星期五", "星期六"};
static const char *WDAY_CN_SHORT[] = {"周日", "周一", "周二", "周三",
                                      "周四", "周五", "周六"};
static const char *WDAY_EN[] = {"SUN", "MON", "TUE", "WED", "THU", "FRI", "SAT"};
static const char *MON_EN[] = {"JAN", "FEB", "MAR", "APR", "MAY", "JUN",
                               "JUL", "AUG", "SEP", "OCT", "NOV", "DEC"};

static int wdayIdx(int w)
{
  w %= 7;
  return w < 0 ? w + 7 : w;
}

// ---------------- 配色 ----------------

// 通用
static const uint16_t COL_WARN = UI_RGB565(255, 176, 32);

// 0 极简指针
static const uint16_t M_BG = UI_RGB565(10, 12, 16);
static const uint16_t M_RIM = UI_RGB565(35, 40, 51);
static const uint16_t M_TEXT = UI_RGB565(232, 238, 248);
static const uint16_t M_TICK = UI_RGB565(58, 67, 86);
static const uint16_t M_DIM = UI_RGB565(176, 188, 208);
static const uint16_t M_ACCENT = UI_RGB565(255, 122, 61);
static const uint16_t M_BRAND = UI_RGB565(104, 116, 136);

// 1 霓虹数字
static const uint16_t N_BG = UI_RGB565(5, 4, 15);
static const uint16_t N_GRID = UI_RGB565(36, 28, 92);
static const uint16_t N_RING_BASE = UI_RGB565(27, 36, 68);
static const uint16_t N_CYAN = UI_RGB565(0, 229, 255);
static const uint16_t N_PURPLE = UI_RGB565(138, 107, 255);
static const uint16_t N_MAGENTA = UI_RGB565(255, 43, 214);
static const uint16_t N_TOP = UI_RGB565(143, 159, 224);
static const uint16_t N_BOTTOM = UI_RGB565(169, 180, 232);

// 2 琥珀仪表
static const uint16_t K_BG = UI_RGB565(12, 12, 10);
static const uint16_t K_BEZEL = UI_RGB565(46, 46, 38);
static const uint16_t K_HAIR = UI_RGB565(67, 67, 47);
static const uint16_t K_TRACK = UI_RGB565(38, 38, 31);
static const uint16_t K_AMBER = UI_RGB565(255, 176, 32);
static const uint16_t K_TICKMIN = UI_RGB565(107, 106, 82);
static const uint16_t K_NUM = UI_RGB565(226, 199, 147);
static const uint16_t K_HAND = UI_RGB565(233, 228, 212);
static const uint16_t K_WIN_BG = UI_RGB565(8, 9, 10);
static const uint16_t K_WIN_LINE = UI_RGB565(58, 58, 44);
static const uint16_t K_LABEL = UI_RGB565(138, 134, 114);
static const uint16_t K_HUB_BG = UI_RGB565(28, 28, 23);

// 3 和纸留白
static const uint16_t Z_PAPER = UI_RGB565(242, 237, 224);
static const uint16_t Z_INK = UI_RGB565(28, 27, 23);
static const uint16_t Z_RIM = UI_RGB565(169, 165, 154);
static const uint16_t Z_MARK = UI_RGB565(108, 104, 93);
static const uint16_t Z_MARK_MIN = UI_RGB565(181, 176, 162);
static const uint16_t Z_TOP = UI_RGB565(122, 114, 99);
static const uint16_t Z_SUB = UI_RGB565(69, 64, 54);
static const uint16_t Z_SIDE = UI_RGB565(154, 145, 126);
static const uint16_t Z_RED = UI_RGB565(191, 59, 37);
static const uint16_t Z_SEAL_TXT = UI_RGB565(245, 239, 227);
static const uint16_t Z_RULE = UI_RGB565(179, 173, 160);

// 4 绿磷终端
static const uint16_t T_BG = UI_RGB565(4, 17, 10);
static const uint16_t T_GREEN = UI_RGB565(57, 255, 136);
static const uint16_t T_DIM = UI_RGB565(47, 155, 98);
static const uint16_t T_GHOST = UI_RGB565(14, 51, 32);
static const uint16_t T_GLOW = UI_RGB565(15, 64, 38);
static const uint16_t T_RIM = UI_RGB565(31, 107, 69);

// 5 星轨天体
static const uint16_t C_BG = UI_RGB565(7, 16, 33);
static const uint16_t C_ORBIT = UI_RGB565(28, 47, 82);
static const uint16_t C_RING_BASE = UI_RGB565(27, 44, 74);
static const uint16_t C_GOLD = UI_RGB565(255, 226, 166);
static const uint16_t C_GOLD_DIM = UI_RGB565(255, 210, 122);
static const uint16_t C_MOON = UI_RGB565(242, 234, 214);
static const uint16_t C_TEXT = UI_RGB565(242, 234, 214);
static const uint16_t C_LABEL = UI_RGB565(127, 147, 184);
static const uint16_t C_DATE = UI_RGB565(169, 184, 212);
static const uint16_t C_MOON_RING = UI_RGB565(43, 63, 102);
static const uint16_t C_STAR = UI_RGB565(223, 232, 255);

// 6 三环轨道
static const uint16_t O_RIM = UI_RGB565(48, 56, 74);
static const uint16_t O_TEXT = UI_RGB565(232, 238, 248);
static const uint16_t O_DIM = UI_RGB565(176, 188, 208);
static const uint16_t O_DIMMER = UI_RGB565(104, 116, 136);
static const uint16_t O_ACCENT = UI_RGB565(0, 214, 255);

// ---------------- 小工具 ----------------

static void readNow(ClockNow &n)
{
  struct timeval tv;
  gettimeofday(&tv, nullptr);
  n.sec = tv.tv_sec;
  n.usec = (int32_t)tv.tv_usec;
  localtime_r(&tv.tv_sec, &n.tm);
}

// 文字墨迹范围（top 最高点、bot 最低点，相对行顶）
static void inkBounds(const CjkFont &font, const char *utf8, int16_t &top, int16_t &bot)
{
  bool first = true;
  top = 0;
  bot = 0;
  const char *p = utf8;
  while (*p)
  {
    const CjkGlyph *g = cjkFind(font, cjkNextCodepoint(p));
    if (!g || !g->w || !g->h)
      continue;
    const int16_t t = g->yoff;
    const int16_t b = (int16_t)(g->yoff + g->h);
    if (first)
    {
      top = t;
      bot = b;
      first = false;
    }
    else
    {
      if (t < top)
        top = t;
      if (b > bot)
        bot = b;
    }
  }
}

// 横向居中 + 按墨迹中心对齐 inkY
static void drawCenteredInk(const CjkSurface &s, const CjkFont &font, int16_t inkY,
                            uint16_t color, const char *utf8)
{
  const int w = cjkTextWidth(font, utf8);
  int16_t top, bot;
  inkBounds(font, utf8, top, bot);
  cjkDrawText(s, (s.w - w) / 2, (int16_t)(inkY - (top + bot) / 2), font, color, utf8);
}

// 指定水平中心 cx 的墨迹居中绘制
static void drawCenteredInkAt(const CjkSurface &s, const CjkFont &font, int16_t cx, int16_t inkY,
                              uint16_t color, const char *utf8)
{
  const int w = cjkTextWidth(font, utf8);
  int16_t top, bot;
  inkBounds(font, utf8, top, bot);
  cjkDrawText(s, (int16_t)(cx - w / 2), (int16_t)(inkY - (top + bot) / 2), font, color, utf8);
}

// 数字专用：按「0-9 整体墨迹」定垂直中心，避免不同数字上下跳动（衬线体尤其明显）
static void drawCenteredInkDigits(const CjkSurface &s, const CjkFont &font, int16_t cx,
                                  int16_t inkY, uint16_t color, const char *utf8)
{
  int16_t top, bot;
  inkBounds(font, "0123456789", top, bot);
  const int w = cjkTextWidth(font, utf8);
  cjkDrawText(s, (int16_t)(cx - w / 2), (int16_t)(inkY - (top + bot) / 2), font, color, utf8);
}

// 带字距的居中拉丁标签（大写字母 / 数字 / 终端文字）
static void drawTracked(const CjkSurface &s, const CjkFont &font, int16_t centerX, int16_t inkY,
                        uint16_t color, const char *utf8, int16_t tracking)
{
  int total = 0, count = 0;
  int16_t top = 0, bot = 0;
  bool first = true;
  const char *p = utf8;
  while (*p)
  {
    const CjkGlyph *g = cjkFind(font, cjkNextCodepoint(p));
    if (!g)
      continue;
    total += g->adv;
    count++;
    if (g->w && g->h)
    {
      const int16_t t = g->yoff;
      const int16_t b = (int16_t)(g->yoff + g->h);
      if (first)
      {
        top = t;
        bot = b;
        first = false;
      }
      else
      {
        if (t < top)
          top = t;
        if (b > bot)
          bot = b;
      }
    }
  }
  if (!count)
    return;
  total += (count - 1) * tracking;
  int pen = (int)centerX - total / 2;
  const int yTop = (int)inkY - (top + bot) / 2;
  p = utf8;
  while (*p)
  {
    const CjkGlyph *g = cjkFind(font, cjkNextCodepoint(p));
    if (!g)
      continue;
    cjkDrawGlyph(s, font, g, pen, yTop, color);
    pen += g->adv + tracking;
  }
}

// 未校时：琥珀圆点 +「等待校时」
static void drawSyncHint(const CjkSurface &s, int16_t inkY, uint16_t color)
{
  const char *label = "等待校时";
  int16_t top, bot;
  inkBounds(FONT_BODY, label, top, bot);
  const int w = cjkTextWidth(FONT_BODY, label);
  const int x = CX - w / 2;
  cjkDrawText(s, x, (int16_t)(inkY - (top + bot) / 2), FONT_BODY, color, label);
  ui::fillDiscAA(s, (float)(x - 13), (float)inkY, 4.0f, color);
}

// 画一根从圆心出发的指针：tail 向反方向延伸，tip 向前延伸
static void drawHand(const CjkSurface &s, float angRad, float tail, float len, float width,
                     uint16_t color)
{
  const float sn = sinf(angRad), cs = cosf(angRad);
  ui::strokeLineAA(s, CX - sn * tail, CY + cs * tail, CX + sn * len, CY - cs * len, width,
                   color);
}

// ============================================================
// 风格 0：极简指针
// ============================================================
static void drawMinimal(const CjkSurface &s, const ClockNow &n, bool synced)
{
  ui::fillRect(s, 0, 0, s.w, s.h, M_BG);
  ui::strokeCircleAA(s, CX, CY, 226.0f, 1.5f, M_RIM);

  for (int i = 0; i < 60; i++)
  {
    const bool major = (i % 5 == 0);
    const float a = (float)i * 6.0f * DEG2RAD_F;
    const float sn = sinf(a), cs = cosf(a);
    const float r1 = major ? 186.0f : 194.0f;
    const float r2 = 204.0f;
    ui::strokeLineAA(s, CX + sn * r1, CY - cs * r1, CX + sn * r2, CY - cs * r2,
                     major ? 2.6f : 1.5f, major ? M_TEXT : M_TICK);
  }
  drawTracked(s, FONT_MONO, CX, 121, M_BRAND, "ORBIS", 5);

  if (!synced)
  {
    drawSyncHint(s, 360, COL_WARN);
    return;
  }

  const int h = n.tm.tm_hour % 12, m = n.tm.tm_min, sec = n.tm.tm_sec;
  const float ah = ((float)h + (float)m / 60.0f + (float)sec / 3600.0f) * 30.0f * DEG2RAD_F;
  const float am = ((float)m + (float)sec / 60.0f) * 6.0f * DEG2RAD_F;
  const float as = (float)sec * 6.0f * DEG2RAD_F; // 整秒跳动：石英表节奏（1Hz 整屏重绘）

  drawHand(s, ah, 12.0f, 96.0f, 7.0f, M_TEXT);
  drawHand(s, am, 22.0f, 147.0f, 4.0f, M_TEXT);
  drawHand(s, as, 39.0f, 161.0f, 1.8f, M_ACCENT);
  ui::fillDiscAA(s, CX, CY, 7.0f, M_TEXT);
  ui::fillDiscAA(s, CX, CY, 3.0f, M_ACCENT);

  char buf[48];
  snprintf(buf, sizeof(buf), "%d月%d日 %s", n.tm.tm_mon + 1, n.tm.tm_mday,
           WDAY_CN_FULL[wdayIdx(n.tm.tm_wday)]);
  drawCenteredInk(s, FONT_BODY, 360, M_DIM, buf);
}

// ============================================================
// 风格 1：霓虹数字
//
// 秒环是唯一需要平滑走动的元素：布局时刻意把底部网格限制在半径 200 以内，
// 图 210~222 的环带只属于「底色 + 底环 + 弧」，所以可以像旧表盘一样
// 只重画弧尖附近的小块（paintNeonRingBox），30fps 局部推送。
// ============================================================

static void drawNeonDigits(const CjkSurface &s, const char *txt, uint16_t c0, uint16_t c1,
                           bool glow)
{
  int16_t top, bot;
  inkBounds(FONT_NEON, "0123456789", top, bot);
  const int w = cjkTextWidth(FONT_NEON, txt);
  const int x = CX - w / 2;
  const int yTop = 232 - (top + bot) / 2;
  if (glow)
  {
    // 四个方向偏移的暗紫副本 ≈ 辉光外晕
    const uint16_t g = ui::dim565(N_PURPLE, 5);
    cjkDrawText(s, x - 2, yTop, FONT_NEON, g, txt);
    cjkDrawText(s, x + 2, yTop, FONT_NEON, g, txt);
    cjkDrawText(s, x, yTop - 2, FONT_NEON, g, txt);
    cjkDrawText(s, x, yTop + 2, FONT_NEON, g, txt);
  }
  cjkDrawTextGradient(s, x, yTop, FONT_NEON, c0, c1, txt);
}

static void drawNeon(const CjkSurface &s, const ClockNow &n, bool synced)
{
  ui::fillRect(s, 0, 0, s.w, s.h, N_BG);

  // 底部透视网格：只画在半径 200 内（留出环带，局部刷新才安全）
  for (int i = 0; i < 7; i++)
  {
    const float y = 354.0f + (float)i * (float)i * 2.4f;
    const float dy = y + 0.5f - CY;
    const float lim = 200.0f * 200.0f - dy * dy;
    if (lim <= 0.0f)
      continue;
    const float half = sqrtf(lim) - 1.5f;
    if (half <= 4.0f)
      continue;
    ui::strokeLineAA(s, CX - half, y, CX + half, y, 1.0f, N_GRID);
  }

  const float deg = synced ? ((float)n.tm.tm_sec + (float)n.usec / 1000000.0f) * 6.0f : 0.0f;
  ui::strokeCircleAA(s, CX, CY, 215.0f, 4.0f, N_RING_BASE);
  if (deg > 0.05f)
  {
    // 弧分三段取色，近似青→紫→洋红渐变
    const uint16_t cols[3] = {N_CYAN, N_PURPLE, N_MAGENTA};
    for (int k = 0; k < 3; k++)
    {
      const float a0 = (float)k * 120.0f;
      if (deg <= a0)
        break;
      const float sw = fminf(deg - a0, 120.0f);
      ui::strokeArcAA(s, CX, CY, 215.0f, 5.0f, a0, sw, cols[k]);
    }
  }

  char buf[48];
  snprintf(buf, sizeof(buf), "%s · %s %02d", WDAY_EN[wdayIdx(n.tm.tm_wday)],
           MON_EN[n.tm.tm_mon % 12], n.tm.tm_mday);
  drawTracked(s, FONT_MONO, CX, 138, N_TOP, buf, 2);

  char timeBuf[8];
  if (synced)
  {
    snprintf(timeBuf, sizeof(timeBuf), "%02d:%02d", n.tm.tm_hour, n.tm.tm_min);
    drawNeonDigits(s, timeBuf, N_CYAN, N_MAGENTA, true);
    snprintf(buf, sizeof(buf), "%04d.%02d.%02d", n.tm.tm_year + 1900, n.tm.tm_mon + 1,
             n.tm.tm_mday);
    drawTracked(s, FONT_MONO, CX, 332, N_BOTTOM, buf, 2);
  }
  else
  {
    drawNeonDigits(s, "--:--", ui::dim565(N_CYAN, 6), ui::dim565(N_MAGENTA, 6), false);
    drawSyncHint(s, 332, COL_WARN);
  }
}

// 秒环局部刷新：只合成半径 208~222 的像素（这一带没有网格 / 文字）
static void paintNeonRingBox(const CjkSurface &s, int16_t bx0, int16_t by0, int16_t bx1,
                             int16_t by1, float deg)
{
  bx0 = ui::imax(bx0, 0);
  by0 = ui::imax(by0, 0);
  bx1 = ui::imin(bx1, (int16_t)(s.w - 1));
  by1 = ui::imin(by1, (int16_t)(s.h - 1));
  if (bx0 > bx1 || by0 > by1)
    return;

  for (int16_t y = by0; y <= by1; y++)
  {
    const float dy = y + 0.5f - CY;
    for (int16_t x = bx0; x <= bx1; x++)
    {
      const float dx = x + 0.5f - CX;
      const float dist = sqrtf(dx * dx + dy * dy);
      if (dist < 207.0f || dist > 223.0f)
        continue;

      uint16_t px = N_BG;
      const uint8_t cb = ui::coverage(fminf(217.0f - dist, dist - 213.0f));
      if (cb)
        px = ui::mix565(px, N_RING_BASE, cb);

      if (deg > 0.0f)
      {
        float ang = atan2f(dx, -dy) * 57.2957795f;
        if (ang < 0.0f)
          ang += 360.0f;
        float d = fminf(215.0f + 2.5f - dist, dist - (215.0f - 2.5f));
        const float dAng = dist * (deg - ang) * DEG2RAD_F;
        if (dAng < d)
          d = dAng;
        const uint8_t ca = ui::coverage(d);
        if (ca)
        {
          uint16_t col = N_CYAN;
          if (ang >= 120.0f)
            col = (ang >= 240.0f) ? N_MAGENTA : N_PURPLE;
          px = ui::mix565(px, col, ca);
        }
      }

      if (s.fb)
        s.fb[(size_t)y * s.w + x] = px;
      else if (s.gfx)
        s.gfx->writePixel(x, y, px);
    }
  }
}

// 弧尖变化对应的包围盒（含内外半径端点与落在区间的四向极值）
static void ringWedgeBBox(float a0, float a1, int16_t &bx0, int16_t &by0, int16_t &bx1,
                          int16_t &by1)
{
  const float radii[2] = {208.0f, 222.0f};
  float xs[10], ys[10];
  int cnt = 0;
  for (int e = 0; e < 2; e++)
  {
    const float rad = (e ? a1 : a0) * DEG2RAD_F;
    for (int k = 0; k < 2; k++)
    {
      xs[cnt] = CX + radii[k] * sinf(rad);
      ys[cnt] = CY - radii[k] * cosf(rad);
      cnt++;
    }
  }
  for (int q = 0; q <= 4; q++)
  {
    const float a = (float)q * 90.0f;
    if (a < a0 || a > a1)
      continue;
    const float rad = a * DEG2RAD_F;
    xs[cnt] = CX + radii[1] * sinf(rad);
    ys[cnt] = CY - radii[1] * cosf(rad);
    cnt++;
  }
  float x0 = xs[0], x1 = xs[0], y0 = ys[0], y1 = ys[0];
  for (int i = 1; i < cnt; i++)
  {
    x0 = fminf(x0, xs[i]);
    x1 = fmaxf(x1, xs[i]);
    y0 = fminf(y0, ys[i]);
    y1 = fmaxf(y1, ys[i]);
  }
  bx0 = (int16_t)floorf(x0) - 3;
  by0 = (int16_t)floorf(y0) - 3;
  bx1 = (int16_t)ceilf(x1) + 3;
  by1 = (int16_t)ceilf(y1) + 3;
}

// ============================================================
// 风格 2：琥珀仪表（驾驶舱计时器）
// ============================================================
static void drawCockpit(const CjkSurface &s, const ClockNow &n, bool synced)
{
  ui::fillRect(s, 0, 0, s.w, s.h, K_BG);
  ui::strokeCircleAA(s, CX, CY, 223.0f, 7.0f, K_BEZEL);
  ui::strokeCircleAA(s, CX, CY, 215.0f, 1.0f, K_HAIR);
  ui::strokeCircleAA(s, CX, CY, 207.0f, 2.5f, K_TRACK);

  const int h = n.tm.tm_hour % 12, m = n.tm.tm_min, sec = n.tm.tm_sec;
  const float frac = synced
                         ? ((float)sec + (float)n.usec / 1000000.0f) / 60.0f
                         : 0.0f;
  if (frac > 0.0f)
    ui::strokeArcAA(s, CX, CY, 207.0f, 2.5f, 0.0f, frac * 360.0f, K_AMBER);

  for (int i = 0; i < 60; i++)
  {
    const bool major = (i % 5 == 0);
    const float a = (float)i * 6.0f * DEG2RAD_F;
    const float sn = sinf(a), cs = cosf(a);
    const float r1 = major ? 176.0f : 187.0f;
    const float r2 = major ? 193.0f : 195.0f;
    ui::strokeLineAA(s, CX + sn * r1, CY - cs * r1, CX + sn * r2, CY - cs * r2,
                     major ? 5.0f : 2.0f, major ? K_AMBER : K_TICKMIN);
  }

  drawCenteredInkAt(s, FONT_BODY, CX, 89, K_NUM, "12");
  drawCenteredInkAt(s, FONT_BODY, 377, CY, K_NUM, "3");
  drawCenteredInkAt(s, FONT_BODY, CX, 377, K_NUM, "6");
  drawCenteredInkAt(s, FONT_BODY, 89, CY, K_NUM, "9");

  drawTracked(s, FONT_MONO, CX, 117, K_LABEL, "ORBIS · CHRONOMETER", 1);

  if (synced)
  {
    const float ah = ((float)h + (float)m / 60.0f + (float)sec / 3600.0f) * 30.0f * DEG2RAD_F;
    const float am = ((float)m + (float)sec / 60.0f) * 6.0f * DEG2RAD_F;
    const float as = ((float)sec + (float)n.usec / 1000000.0f) * 6.0f * DEG2RAD_F;

    drawHand(s, ah, 13.0f, 101.0f, 8.0f, K_HAND);
    drawHand(s, am, 23.0f, 147.0f, 4.5f, K_HAND);
    drawHand(s, as, 45.0f, 159.0f, 2.2f, K_AMBER);
    ui::fillDiscAA(s, CX, CY, 9.0f, K_HUB_BG);
    ui::strokeCircleAA(s, CX, CY, 9.0f, 3.0f, K_HAND);
    ui::fillDiscAA(s, CX, CY, 3.0f, K_AMBER);
  }

  // 底部数字窗：始终画框，内容按时钟状态显示
  ui::fillRoundRectAA(s, (float)CX, 354.0f, 93.0f, 26.0f, 8.0f, K_WIN_BG);
  ui::strokeRoundRectAA(s, (float)CX, 354.0f, 93.0f, 26.0f, 8.0f, 2.0f, K_WIN_LINE);
  char buf[32];
  if (synced)
  {
    snprintf(buf, sizeof(buf), "%02d:%02d:%02d", n.tm.tm_hour, m, sec);
    drawCenteredInkDigits(s, FONT_TITLE, CX, 354, K_AMBER, buf);
    snprintf(buf, sizeof(buf), "%04d.%02d.%02d %s", n.tm.tm_year + 1900, n.tm.tm_mon + 1,
             n.tm.tm_mday, WDAY_EN[wdayIdx(n.tm.tm_wday)]);
    drawTracked(s, FONT_MONO, CX, 408, K_LABEL, buf, 2);
  }
  else
  {
    drawCenteredInkDigits(s, FONT_TITLE, CX, 354, K_TICKMIN, "--:--:--");
    drawSyncHint(s, 408, COL_WARN);
  }
}

// ============================================================
// 风格 3：和纸留白（米色纸底 + 衬线大字 + 朱印）
// ============================================================
static void drawZen(const CjkSurface &s, const ClockNow &n, bool synced)
{
  ui::fillRect(s, 0, 0, s.w, s.h, Z_PAPER);
  ui::strokeCircleAA(s, CX, CY, 222.0f, 1.2f, Z_RIM);

  for (int i = 0; i < 12; i++)
  {
    const float a = (float)i * 30.0f * DEG2RAD_F;
    const bool major = (i % 3 == 0);
    ui::fillDiscAA(s, CX + sinf(a) * 214.0f, CY - cosf(a) * 214.0f, major ? 2.2f : 1.2f,
                   major ? Z_MARK : Z_MARK_MIN);
  }

  // 左侧竖排「光阴」
  drawCenteredInkAt(s, FONT_TITLE, 70, 214, Z_SIDE, "光");
  drawCenteredInkAt(s, FONT_TITLE, 70, 252, Z_SIDE, "阴");

  char buf[48];
  if (synced)
    snprintf(buf, sizeof(buf), "%04d · %02d · %02d", n.tm.tm_year + 1900, n.tm.tm_mon + 1,
             n.tm.tm_mday);
  else
    snprintf(buf, sizeof(buf), "--------");
  drawTracked(s, FONT_MONO, CX, 142, Z_TOP, buf, 3);

  char timeBuf[8];
  if (synced)
    snprintf(timeBuf, sizeof(timeBuf), "%02d:%02d", n.tm.tm_hour, n.tm.tm_min);
  else
    snprintf(timeBuf, sizeof(timeBuf), "--:--");
  drawCenteredInkDigits(s, FONT_SERIF, CX, 228, synced ? Z_INK : Z_MARK, timeBuf);

  ui::strokeLineAA(s, 165.0f, 302.0f, 301.0f, 302.0f, 1.0f, Z_RULE);

  if (synced)
  {
    snprintf(buf, sizeof(buf), "%d月%d日 %s", n.tm.tm_mon + 1, n.tm.tm_mday,
             WDAY_CN_FULL[wdayIdx(n.tm.tm_wday)]);
    drawCenteredInk(s, FONT_BODY, 336, Z_SUB, buf);

    const float as = (float)n.tm.tm_sec * 6.0f * DEG2RAD_F;
    ui::fillDiscAA(s, CX + sinf(as) * 202.0f, CY - cosf(as) * 202.0f, 4.5f, Z_RED);
  }
  else
  {
    drawSyncHint(s, 336, Z_RED);
  }

  // 朱印「時」
  ui::fillRoundRectAA(s, (float)CX, 384.0f, 20.0f, 20.0f, 4.0f, Z_RED);
  drawCenteredInkAt(s, FONT_TITLE, CX, 384, Z_SEAL_TXT, "時");
}

// ============================================================
// 风格 4：绿磷终端（七段式荧光绿数字）
// ============================================================
static const char *segMap(char c)
{
  switch (c)
  {
  case '0': return "abcdef";
  case '1': return "bc";
  case '2': return "abged";
  case '3': return "abgcd";
  case '4': return "fgbc";
  case '5': return "afgcd";
  case '6': return "afgecd";
  case '7': return "abc";
  case '8': return "abcdefg";
  case '9': return "abcdfg";
  case '-': return "g";
  default: return "";
  }
}

// 一位七段数字（70×129，笔画 15，与 mockup 同几何）。on 的段先铺一圈暗绿做柔光，
// 再画亮段 / 暗段 —— 暗段也留着，像真实数码管未点亮的管芯。
static void drawSegDigit(const CjkSurface &s, char c, float ox, float oy, uint16_t lit,
                         bool halo)
{
  const float W = 70.0f, H = 129.0f, T = 15.0f, V = 42.0f;
  const float segs[7][4] = {
      {T, 0.0f, W - 2 * T, T},          // a 上
      {W - T, T, T, V},                 // b 右上
      {W - T, T + V + T, T, V},         // c 右下
      {T, H - T, W - 2 * T, T},         // d 下
      {0.0f, T + V + T, T, V},          // e 左下
      {0.0f, T, T, V},                  // f 左上
      {T, (H - T) * 0.5f, W - 2 * T, T} // g 中
  };
  static const char NAMES[8] = "abcdefg";
  const char *on = segMap(c);

  if (halo)
  {
    for (int i = 0; i < 7; i++)
    {
      if (!strchr(on, NAMES[i]))
        continue;
      const float x = segs[i][0], y = segs[i][1], w = segs[i][2], h = segs[i][3];
      ui::fillRoundRectAA(s, ox + x + w * 0.5f, oy + y + h * 0.5f, w * 0.5f + 2.5f,
                          h * 0.5f + 2.5f, 5.5f, T_GLOW);
    }
  }
  for (int i = 0; i < 7; i++)
  {
    const float x = segs[i][0], y = segs[i][1], w = segs[i][2], h = segs[i][3];
    const bool active = strchr(on, NAMES[i]) != nullptr;
    ui::fillRoundRectAA(s, ox + x + w * 0.5f, oy + y + h * 0.5f, w * 0.5f, h * 0.5f, 3.0f,
                        active ? lit : T_GHOST);
  }
}

static void drawTerminal(const CjkSurface &s, const ClockNow &n, bool synced)
{
  ui::fillRect(s, 0, 0, s.w, s.h, T_BG);

  // 外圈虚线刻度：112 段短弧
  for (int i = 0; i < 112; i++)
  {
    const float start = (float)i * (360.0f / 112.0f);
    ui::strokeArcAA(s, CX, CY, 214.0f, 1.5f, start, 1.4f, T_RIM);
  }

  char buf[48];
  drawTracked(s, FONT_MONO, CX, 122, T_DIM, "> ORBIS.SYS v1.0 _ RTC", 1);

  const uint16_t lit = synced ? T_GREEN : T_DIM;
  char dgt[4];
  if (synced)
  {
    const int hh = n.tm.tm_hour, mm = n.tm.tm_min;
    dgt[0] = (char)('0' + hh / 10);
    dgt[1] = (char)('0' + hh % 10);
    dgt[2] = (char)('0' + mm / 10);
    dgt[3] = (char)('0' + mm % 10);
  }
  else
  {
    dgt[0] = '-';
    dgt[1] = '-';
    dgt[2] = '-';
    dgt[3] = '-';
  }
  static const float SEG_X[4] = {66.0f, 146.0f, 250.0f, 330.0f};
  for (int i = 0; i < 4; i++)
    drawSegDigit(s, dgt[i], SEG_X[i], 152.0f, lit, synced);

  // 闪烁冒号：整秒亮灭交替（1Hz 整屏重绘，无需额外局部刷新）
  if (synced && (n.tm.tm_sec % 2) == 0)
  {
    ui::fillRoundRectAA(s, 233.0f, 191.0f, 9.0f, 9.0f, 3.0f, T_GREEN);
    ui::fillRoundRectAA(s, 233.0f, 239.0f, 9.0f, 9.0f, 3.0f, T_GREEN);
  }

  if (synced)
  {
    snprintf(buf, sizeof(buf), "%04d-%02d-%02d %s", n.tm.tm_year + 1900, n.tm.tm_mon + 1,
             n.tm.tm_mday, WDAY_EN[wdayIdx(n.tm.tm_wday)]);
    drawTracked(s, FONT_MONO, CX, 328, T_GREEN, buf, 2);
    snprintf(buf, sizeof(buf), "LOCAL %02d:%02d:%02d", n.tm.tm_hour, n.tm.tm_min, n.tm.tm_sec);
    drawTracked(s, FONT_MONO, CX, 358, T_DIM, buf, 1);
    // 光标用固定坐标的矩形（不拼进居中文本，避免字形宽度差导致整行漂移）
    if ((n.tm.tm_sec % 2) == 0)
      ui::fillRect(s, 318, 344, 12, 16, T_GREEN);
  }
  else
  {
    drawCenteredInk(s, FONT_MONO, 328, COL_WARN, "WAITING TIME SYNC");
    drawTracked(s, FONT_MONO, CX, 358, T_DIM, "LOCAL --:--:--", 1);
  }

  // 扫描线：每 4px 压暗 2px
  for (int16_t y = 0; y < s.h; y++)
  {
    if ((y & 3) >= 2)
      continue;
    for (int16_t x = 0; x < s.w; x++)
      cjkBlendPixel(s, x, y, 0x0000, 4);
  }
}

// ============================================================
// 风格 5：星轨天体
// ============================================================
static void drawCelestial(const CjkSurface &s, const ClockNow &n, bool synced)
{
  ui::fillRect(s, 0, 0, s.w, s.h, C_BG);

  // 星点：固定公式分布，不随机、不闪烁
  for (int i = 0; i < 90; i++)
  {
    const float x = fmodf((float)i * 137.508f + 23.0f, 466.0f);
    const float y = fmodf((float)i * 89.13f + 41.0f, 466.0f);
    const float dx = x - CX, dy = y - CY;
    const float dist = sqrtf(dx * dx + dy * dy);
    if (dist < 128.0f || dist > 224.0f)
      continue;
    const float r = 0.6f + (float)((i * 7) % 10) / 8.0f;
    const float op = 0.25f + (float)((i * 13) % 10) / 16.0f;
    uint8_t cov = (uint8_t)(op * 16.0f + 0.5f);
    if (cov > 16)
      cov = 16;
    ui::fillDiscAA(s, x, y, r, ui::mix565(C_BG, C_STAR, cov));
  }

  // 内圈虚线轨道（r=196）
  for (int i = 0; i < 90; i++)
  {
    const float start = (float)i * 4.0f;
    ui::strokeArcAA(s, CX, CY, 196.0f, 1.5f, start, 1.4f, C_ORBIT);
  }

  // 外圈星轨：底环 + 金色秒弧 + 行星点
  const float frac = synced ? ((float)n.tm.tm_sec + (float)n.usec / 1000000.0f) / 60.0f : 0.0f;
  ui::strokeCircleAA(s, CX, CY, 210.0f, 2.5f, C_RING_BASE);
  if (frac > 0.0f)
  {
    ui::strokeArcAA(s, CX, CY, 210.0f, 2.5f, 0.0f, frac * 360.0f, C_GOLD);
    const float a = frac * 360.0f * DEG2RAD_F;
    const float px = CX + sinf(a) * 210.0f, py = CY - cosf(a) * 210.0f;
    ui::fillDiscAA(s, px, py, 7.0f, ui::mix565(C_BG, C_GOLD, 5));
    ui::fillDiscAA(s, px, py, 3.6f, C_GOLD);
  }

  // 月相：以 2000-01-06 18:14 UTC 为朔，按 29.53 天周期近似；
  // 用偏移的底色圆遮掉亮面，相位越接近满月偏移越大
  const double days = (double)(n.sec - (time_t)947182440) / 86400.0;
  double ph = fmod(days, 29.53058867);
  if (ph < 0.0)
    ph += 29.53058867;
  ph /= 29.53058867;
  const double ang = ph * 6.283185307179586;
  const float off = (float)((1.0 - cos(ang)) * 0.5 * 20.0 * (sin(ang) >= 0.0 ? 1.0 : -1.0));
  ui::strokeCircleAA(s, CX, 134, 11.0f, 1.0f, C_MOON_RING);
  ui::fillDiscAA(s, CX, 134, 10.0f, C_MOON);
  ui::fillDiscAA(s, CX + off, 134, 10.0f, C_BG);

  char buf[48];
  snprintf(buf, sizeof(buf), "CELESTIAL · %s %04d", MON_EN[n.tm.tm_mon % 12],
           n.tm.tm_year + 1900);
  drawTracked(s, FONT_MONO, CX, 170, C_LABEL, buf, 2);

  char timeBuf[8];
  if (synced)
    snprintf(timeBuf, sizeof(timeBuf), "%02d:%02d", n.tm.tm_hour, n.tm.tm_min);
  else
    snprintf(timeBuf, sizeof(timeBuf), "--:--");
  drawCenteredInkDigits(s, FONT_SERIF, CX, 228, synced ? C_TEXT : C_RING_BASE, timeBuf);

  if (synced)
  {
    snprintf(buf, sizeof(buf), "%02d SEC", n.tm.tm_sec);
    drawTracked(s, FONT_MONO, CX, 298, C_GOLD_DIM, buf, 4);
    snprintf(buf, sizeof(buf), "%d月%d日 %s", n.tm.tm_mon + 1, n.tm.tm_mday,
             WDAY_CN_FULL[wdayIdx(n.tm.tm_wday)]);
    drawCenteredInk(s, FONT_BODY, 338, C_DATE, buf);
  }
  else
  {
    drawSyncHint(s, 338, COL_WARN);
  }
}

// ============================================================
// 风格 6：三环轨道（Apple Fitness 风格）
//
// 三条 18px 圆头渐变环分别表示时 / 分 / 秒，下面垫同色暗底槽与柔光。
// 秒环按毫秒连续走（30fps 局部补弧尖），分环每秒补一次弧尖，小时环随整屏重绘。
// ============================================================
struct OrbitalRing
{
  float r;
  float w;
  uint16_t cFrom;
  uint16_t cTo;
  uint16_t track;
  uint8_t glow16;
};

static const OrbitalRing ORB_RINGS[3] = {
    {198.0f, 18.0f, UI_RGB565(255, 79, 123), UI_RGB565(255, 45, 85), UI_RGB565(58, 15, 29), 2},
    {169.0f, 18.0f, UI_RGB565(198, 249, 74), UI_RGB565(111, 224, 31), UI_RGB565(29, 46, 12), 2},
    {140.0f, 18.0f, UI_RGB565(124, 245, 255), UI_RGB565(0, 184, 255), UI_RGB565(8, 43, 54), 3},
};
static const float ORB_GLOW_EXTRA = 5.0f;  // 柔光比主体每侧多出的宽度
static const float ORB_SEC_PAD_DEG = 7.0f; // 秒环弧尖脏区角度余量
static const float ORB_MIN_PAD_DEG = 6.0f; // 分环弧尖脏区角度余量
static const float ORB_REDRAW_DEG = 6.0f;  // 单帧跳变超过此角度就整屏重绘
static const int16_t ORB_BATT_CY = 150;
static const int16_t ORB_TIME_INK_Y = 230; // 82px 数字墨迹中心
static const int16_t ORB_DATE_INK_Y = 296; // 22px 日期墨迹中心
static const int16_t ORB_HINT_INK_Y = 300; // 未校时提示墨迹中心
static const int16_t ORB_HH_END = 222;
static const int16_t ORB_MM_START = 244;

struct ClockBox
{
  int16_t x0, y0, x1, y1;
};

static inline uint16_t lerp565(uint16_t a, uint16_t b, float t)
{
  const float ar = (float)(a >> 11), ag = (float)((a >> 5) & 0x3F), ab = (float)(a & 0x1F);
  const float br = (float)(b >> 11), bg = (float)((b >> 5) & 0x3F), bb = (float)(b & 0x1F);
  const uint16_t rr = (uint16_t)(ar + (br - ar) * t + 0.5f);
  const uint16_t gg = (uint16_t)(ag + (bg - ag) * t + 0.5f);
  const uint16_t bl = (uint16_t)(ab + (bb - ab) * t + 0.5f);
  return (uint16_t)((rr << 11) | (gg << 5) | bl);
}

// 像素方向是否落在 [0, sweep]（自 12 点顺时针）的扇区内。
// 只用内积 / 外积判断，避免逐像素 atan2f。
static inline bool angleInArc(float dx, float dy, float sweep, float sTrig, float cTrig)
{
  if (sweep >= 359.9f)
    return true;
  if (sweep <= 180.0f)
    return (dx >= 0.0f) && (cTrig * dx + sTrig * dy <= 0.0f);
  return !((dx < 0.0f) && (sTrig * dy + cTrig * dx > 0.0f));
}

static inline void putBlack(const CjkSurface &s, int16_t x, int16_t y)
{
  if (s.fb)
    s.fb[(size_t)y * s.w + x] = 0;
  else if (s.gfx)
    s.gfx->writePixel(x, y, 0);
}

static bool clipBox(ClockBox &b)
{
  if (b.x0 < 0)
    b.x0 = 0;
  if (b.y0 < 0)
    b.y0 = 0;
  if (b.x1 > SCREEN_W - 1)
    b.x1 = SCREEN_W - 1;
  if (b.y1 > SCREEN_H - 1)
    b.y1 = SCREEN_H - 1;
  return (b.x0 <= b.x1) && (b.y0 <= b.y1);
}

// 环形扇区（中心角 a0→a1，半径 rMin..rMax，两端各多 padDeg）的外接矩形
static void arcBandBBox(ClockBox &b, float a0, float a1, float rMin, float rMax, float padDeg)
{
  const float lo = a0 - padDeg;
  const float hi = a1 + padDeg;
  float minx = 1e9f, maxx = -1e9f, miny = 1e9f, maxy = -1e9f;
  const float radii[2] = {rMin, rMax};
  for (int e = 0; e < 2; e++)
  {
    const float rad = (e == 0 ? lo : hi) * DEG2RAD_F;
    const float sn = sinf(rad), cs = cosf(rad);
    for (int k = 0; k < 2; k++)
    {
      const float x = (float)CX + radii[k] * sn;
      const float y = (float)CY - radii[k] * cs;
      if (x < minx)
        minx = x;
      if (x > maxx)
        maxx = x;
      if (y < miny)
        miny = y;
      if (y > maxy)
        maxy = y;
    }
  }
  for (int q = 0; q < 4; q++)
  {
    float aa = (float)q * 90.0f;
    while (aa < lo)
      aa += 360.0f;
    if (aa > hi)
      continue;
    const float rad = (float)q * 90.0f * DEG2RAD_F;
    const float sn = sinf(rad), cs = cosf(rad);
    for (int k = 0; k < 2; k++)
    {
      const float x = (float)CX + radii[k] * sn;
      const float y = (float)CY - radii[k] * cs;
      if (x < minx)
        minx = x;
      if (x > maxx)
        maxx = x;
      if (y < miny)
        miny = y;
      if (y > maxy)
        maxy = y;
    }
  }
  b.x0 = (int16_t)floorf(minx) - 1;
  b.y0 = (int16_t)floorf(miny) - 1;
  b.x1 = (int16_t)ceilf(maxx) + 1;
  b.y1 = (int16_t)ceilf(maxy) + 1;
}

// 圆弧扫掠的弧段覆盖率（单位 1/16）：径向带 + 两端圆头。
static inline uint8_t arcCoverage(float dx, float dy, float dr, float halfW,
                                  float sweep, float sTrig, float cTrig,
                                  float ex, float ey, float r, bool full, bool inSpan)
{
  if (full)
    return ui::coverage(halfW - dr);
  uint8_t cov = inSpan ? ui::coverage(halfW - dr) : 0;
  const float lim = halfW + 0.5f;
  const float lim2 = lim * lim;
  // 起点圆头（12 点方向）
  float ddx = dx;
  float ddy = dy + r;
  float d2 = ddx * ddx + ddy * ddy;
  if (d2 < lim2)
  {
    const uint8_t cc = ui::coverage(halfW - sqrtf(d2));
    if (cc > cov)
      cov = cc;
  }
  // 终点圆头
  ddx = dx - ex;
  ddy = dy - ey;
  d2 = ddx * ddx + ddy * ddy;
  if (d2 < lim2)
  {
    const uint8_t cc = ui::coverage(halfW - sqrtf(d2));
    if (cc > cov)
      cov = cc;
  }
  return cov;
}

// 单条环：底槽 + 柔光 + 渐变圆头弧。全屏与局部刷新共用，
// clip 是处理范围；clearFirst=true 时先把带内像素清黑再重画。
static void paintOrbitalRing(const CjkSurface &s, const OrbitalRing &rg, float sweepDeg,
                             const ClockBox &clip, bool clearFirst)
{
  const float r = rg.r;
  const float hw = rg.w * 0.5f;
  const float glowHalf = hw + ORB_GLOW_EXTRA;
  const float rOut = r + glowHalf + 1.0f;
  const float rIn = r - glowHalf - 1.0f;
  const float rOut2 = rOut * rOut;
  const float rIn2 = rIn > 0.0f ? rIn * rIn : 0.0f;
  const bool arc = sweepDeg > 0.02f;
  const bool full = sweepDeg >= 359.9f;
  const float rad = sweepDeg * DEG2RAD_F;
  const float sTrig = sinf(rad), cTrig = cosf(rad);
  const float ex = r * sTrig, ey = -r * cTrig;

  const int16_t yA = ui::imax(clip.y0, (int16_t)floorf((float)CY - rOut));
  const int16_t yB = ui::imin(clip.y1, (int16_t)ceilf((float)CY + rOut));
  for (int16_t y = yA; y <= yB; y++)
  {
    const float dy = (float)y + 0.5f - (float)CY;
    const float dy2 = dy * dy;
    if (dy2 > rOut2)
      continue;
    const float xo = sqrtf(rOut2 - dy2);
    const float xi = (rIn > 0.0f && dy2 < rIn2) ? sqrtf(rIn2 - dy2) : 0.0f;

    float spans[4];
    const int nSpans = (xi > 0.0f) ? 2 : 1;
    if (nSpans == 2)
    {
      spans[0] = (float)CX - xo;
      spans[1] = (float)CX - xi;
      spans[2] = (float)CX + xi;
      spans[3] = (float)CX + xo;
    }
    else
    {
      spans[0] = (float)CX - xo;
      spans[1] = (float)CX + xo;
    }

    for (int sp = 0; sp < nSpans; sp++)
    {
      int16_t xa = (int16_t)ceilf(spans[sp * 2] - 0.5f);
      int16_t xb = (int16_t)floorf(spans[sp * 2 + 1] - 0.5f);
      if (xa < clip.x0)
        xa = clip.x0;
      if (xb > clip.x1)
        xb = clip.x1;
      for (int16_t x = xa; x <= xb; x++)
      {
        const float dx = (float)x + 0.5f - (float)CX;
        const float dist = sqrtf(dx * dx + dy2);
        const float dr = fabsf(dist - r);

        if (clearFirst && dr <= glowHalf + 0.6f)
          putBlack(s, x, y);

        // 同色暗底槽
        uint8_t cov = ui::coverage(hw - dr);
        if (cov)
          cjkBlendPixel(s, x, y, rg.track, cov);

        if (!arc)
          continue;

        const bool inSpan = angleInArc(dx, dy, sweepDeg, sTrig, cTrig);
        const bool nearGlow = dr <= glowHalf + 0.5f;
        const bool nearMain = dr <= hw + 0.5f;
        if (!nearGlow && !nearMain)
          continue;

        // 对角线性渐变：t = ((x + y + 1) - 146) / 640
        float t = ((float)x + (float)y + 1.0f - 146.0f) * (1.0f / 640.0f);
        if (t < 0.0f)
          t = 0.0f;
        else if (t > 1.0f)
          t = 1.0f;
        const uint16_t col = lerp565(rg.cFrom, rg.cTo, t);

        // 柔光底层
        if (nearGlow)
        {
          uint8_t gc = arcCoverage(dx, dy, dr, glowHalf, sweepDeg, sTrig, cTrig, ex, ey, r,
                                   full, inSpan);
          if (gc)
          {
            gc = (uint8_t)((gc * rg.glow16 + 8) >> 4);
            if (gc)
              cjkBlendPixel(s, x, y, col, gc);
          }
        }
        // 渐变主体（圆头端点）
        if (nearMain)
        {
          const uint8_t mc = arcCoverage(dx, dy, dr, hw, sweepDeg, sTrig, cTrig, ex, ey, r,
                                         full, inSpan);
          if (mc)
            cjkBlendPixel(s, x, y, col, mc);
        }
      }
    }
  }
}

static void drawOrbitalBolt(const CjkSurface &s, int16_t cx, int16_t cy, uint16_t color)
{
  ui::fillTriangleAA(s, cx + 2, cy - 7, cx - 4, cy + 1, cx + 0, cy + 1, color);
  ui::fillTriangleAA(s, cx - 2, cy + 7, cx + 4, cy - 1, cx + 0, cy - 1, color);
}

// 内圈电量：小号电池图标 + 百分比（充电青色、低电琥珀、常态灰色）
static void drawOrbitalBattery(const CjkSurface &s, Battery *bat, int16_t cy)
{
  const bool present = bat && bat->present();
  const bool plugged = present && bat->plugged();
  const int pct = present ? bat->percent() : -1;

  uint16_t col = O_DIM;
  if (!present)
    col = O_RIM;
  else if (plugged)
    col = O_ACCENT;
  else if (pct >= 0 && pct <= 15)
    col = COL_WARN;

  char buf[8];
  const bool showText = present && pct >= 0;
  int16_t textW = 0;
  if (showText)
  {
    snprintf(buf, sizeof(buf), "%d%%", pct);
    textW = (int16_t)cjkTextWidth(FONT_BODY, buf);
  }

  // 图标主体 30×18、圆角 4.5、描边 2；图标在左、百分比在右，整体居中
  const float halfW = 15.0f, halfH = 9.0f, radius = 4.5f, border = 2.0f;
  const float gap = showText ? 8.0f : 0.0f;
  const float iconW = 2.0f * halfW + 3.0f;
  const float left = (float)CX - (iconW + gap + (float)textW) * 0.5f;
  const float iconCX = left + halfW;

  ui::strokeRoundRectAA(s, iconCX, (float)cy, halfW, halfH, radius, border, col);
  ui::fillRoundRectAA(s, iconCX + halfW + 2.0f, (float)cy, 1.5f, 3.5f, 1.2f, col);

  const float iw = halfW * 2.0f - (border + 4.0f);
  const float ih = halfH * 2.0f - (border + 4.0f);
  if (plugged)
  {
    drawOrbitalBolt(s, (int16_t)iconCX, cy, O_TEXT);
  }
  else if (present && pct > 0)
  {
    float fw = iw * (float)pct / 100.0f;
    if (fw < 3.0f)
      fw = 3.0f;
    ui::fillRoundRectAA(s, (iconCX - halfW + border + 2.0f) + fw * 0.5f, (float)cy, fw * 0.5f,
                        ih * 0.5f, 1.5f, col);
  }

  if (showText)
  {
    int16_t top, bot;
    inkBounds(FONT_BODY, buf, top, bot);
    cjkDrawText(s, (int16_t)(left + iconW + gap), (int16_t)(cy - (top + bot) / 2), FONT_BODY,
                col, buf);
  }
}

static void orbitalProgress(const ClockNow &n, bool synced, float progs[3])
{
  if (!synced)
  {
    progs[0] = progs[1] = progs[2] = 0.0f;
    return;
  }
  const float secFloat = (float)n.tm.tm_sec + (float)n.usec / 1000000.0f;
  progs[0] = (((float)(n.tm.tm_hour % 12) + (float)n.tm.tm_min / 60.0f +
               secFloat / 3600.0f) / 12.0f) * 360.0f;
  progs[1] = (((float)n.tm.tm_min + secFloat / 60.0f) / 60.0f) * 360.0f;
  progs[2] = secFloat * 6.0f;
}

static void drawOrbital(const CjkSurface &s, const ClockNow &n, bool synced, Battery *bat)
{
  ui::fillRect(s, 0, 0, s.w, s.h, 0x0000);
  ui::strokeCircleAA(s, CX, CY, 231.0f, 1.4f, O_RIM);

  float progs[3];
  orbitalProgress(n, synced, progs);
  const ClockBox full = {0, 0, (int16_t)(SCREEN_W - 1), (int16_t)(SCREEN_H - 1)};
  for (int i = 0; i < 3; i++)
    paintOrbitalRing(s, ORB_RINGS[i], progs[i], full, false);

  drawOrbitalBattery(s, bat, ORB_BATT_CY);

  char hh[4], mm[4];
  char colon[2] = ":";
  snprintf(hh, sizeof(hh), "%02d", n.tm.tm_hour);
  snprintf(mm, sizeof(mm), "%02d", n.tm.tm_min);
  const char *hStr = synced ? hh : "--";
  const char *mStr = synced ? mm : "--";
  const uint16_t timeCol = synced ? O_TEXT : O_DIMMER;

  const int wHH = cjkTextWidth(FONT_CLOCK_S, hStr);
  const int wColon = cjkTextWidth(FONT_CLOCK_S, colon);
  int16_t top, bot;
  inkBounds(FONT_CLOCK_S, "0", top, bot);
  const int16_t yTop = (int16_t)(ORB_TIME_INK_Y - (top + bot) / 2);

  cjkDrawText(s, (int16_t)(ORB_HH_END - wHH), yTop, FONT_CLOCK_S, timeCol, hStr);
  cjkDrawText(s, (int16_t)(CX - wColon / 2), yTop, FONT_CLOCK_S, O_DIMMER, colon);
  cjkDrawText(s, ORB_MM_START, yTop, FONT_CLOCK_S, timeCol, mStr);

  if (synced)
  {
    char buf[32];
    snprintf(buf, sizeof(buf), "%d月%d日 %s", n.tm.tm_mon + 1, n.tm.tm_mday,
             WDAY_CN_SHORT[wdayIdx(n.tm.tm_wday)]);
    drawCenteredInk(s, FONT_BODY, ORB_DATE_INK_Y, O_DIM, buf);
  }
  else
  {
    drawSyncHint(s, ORB_HINT_INK_Y, COL_WARN);
  }
}

// ============================================================
// 风格调度 + ClockFace
// ============================================================
static void renderStyle(const CjkSurface &s, const ClockNow &n, uint8_t style, bool synced,
                        Battery *bat)
{
  switch (style)
  {
  case 1:
    drawNeon(s, n, synced);
    break;
  case 2:
    drawCockpit(s, n, synced);
    break;
  case 3:
    drawZen(s, n, synced);
    break;
  case 4:
    drawTerminal(s, n, synced);
    break;
  case 5:
    drawCelestial(s, n, synced);
    break;
  case 6:
    drawOrbital(s, n, synced, bat);
    break;
  case 0:
  default:
    drawMinimal(s, n, synced);
    break;
  }
}

void ClockFace::begin(Arduino_GFX *panel, Arduino_Canvas *canvas, Battery *bat)
{
  _panel = panel;
  _canvas = canvas;
  _bat = bat;

  _surf.fb = (canvas && canvas->getRotation() == 0) ? canvas->getFramebuffer() : nullptr;
  _surf.w = SCREEN_W;
  _surf.h = SCREEN_H;
  _surf.gfx = panel;

  _synced = false;
  _forceDraw = true;
  _animating = false;
  _animStep = 0;
  _ringDeg = 0.0f;
  _orbSecSweep = 0.0f;
  _orbMinSweep = 0.0f;
  _batRev = 0xFFFFFFFFu;
  _style = 0;
  _lastHour = _lastMin = _lastMday = _lastSec = -1;

  Preferences prefs;
  if (prefs.begin(NVS_NAMESPACE, true))
  {
    const uint8_t v = prefs.getUChar(NVS_KEY_STYLE, 0);
    prefs.end();
    if (v < STYLE_COUNT)
      _style = v;
  }
}

void ClockFace::saveStyle()
{
  Preferences prefs;
  if (!prefs.begin(NVS_NAMESPACE, false))
    return;
  prefs.putUChar(NVS_KEY_STYLE, _style);
  prefs.end();
}

void ClockFace::setSynced(bool synced)
{
  if (_synced == synced)
    return;
  _synced = synced;
  _forceDraw = true;
}

void ClockFace::renderAll()
{
  if (!_panel)
    return;

  ClockNow n;
  readNow(n);
  renderStyle(_surf, n, _style, _synced, _bat);
  if (_canvas)
    screen::pushAll();

  _forceDraw = false;
  _frameMs = millis();
  _lastSec = (int8_t)n.tm.tm_sec;
  _lastMin = (int8_t)n.tm.tm_min;
  _lastHour = (int8_t)n.tm.tm_hour;
  _lastMday = (int8_t)n.tm.tm_mday;
  _ringDeg = _synced ? ((float)n.tm.tm_sec + (float)n.usec / 1000000.0f) * 6.0f : 0.0f;
  float progs[3];
  orbitalProgress(n, _synced, progs);
  _orbSecSweep = progs[2];
  _orbMinSweep = progs[1];
  _batRev = _bat ? _bat->revision() : 0;
}

void ClockFace::swipe(int8_t dir)
{
  if (!_panel || _animating || dir == 0)
    return;

  const uint8_t next = (uint8_t)((_style + (dir > 0 ? 1 : STYLE_COUNT - 1)) % STYLE_COUNT);
  if (next == _style)
    return;

  // 没有画布时没法做横向拼接：直接瞬时切换
  if (!_surf.fb)
  {
    _style = next;
    saveStyle();
    _forceDraw = true;
    return;
  }

  // 懒分配两块整屏帧缓冲（PSRAM）：一块存旧帧快照，一块画新风格
  if (!_slideOld || !_slideNew)
  {
    const size_t bytes = (size_t)SCREEN_W * SCREEN_H * sizeof(uint16_t);
    if (!_slideOld)
      _slideOld = (uint16_t *)heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM);
    if (!_slideNew)
      _slideNew = (uint16_t *)heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM);
    if (!_slideOld || !_slideNew)
    {
      free(_slideOld);
      free(_slideNew);
      _slideOld = nullptr;
      _slideNew = nullptr;
      _style = next;
      saveStyle();
      _forceDraw = true;
      return;
    }
  }

  ClockNow n;
  readNow(n);
  memcpy(_slideOld, _surf.fb, (size_t)SCREEN_W * SCREEN_H * sizeof(uint16_t));
  CjkSurface tmp = {_slideNew, SCREEN_W, SCREEN_H, nullptr};
  renderStyle(tmp, n, next, _synced, _bat);

  _slideDir = dir;
  _toStyle = next;
  _animStep = 0;
  _animating = true;
  Serial.printf("[UI] clock style %u -> %u (dir %d)\n", (unsigned)_style, (unsigned)next,
                (int)dir);
}

void ClockFace::stepSlide()
{
  if (_animStep >= SLIDE_STEPS)
  {
    // 最后一帧已经把新风格整屏拼好；下一拍按新风格完整重绘一次并重置秒 / 分钟追踪
    _style = _toStyle;
    saveStyle();
    _animating = false;
    _animStep = 0;
    _forceDraw = true;
    return;
  }

  const float p = SLIDE_POS[_animStep++];
  const int16_t W = SCREEN_W;
  int16_t shift = (int16_t)(p * (float)W + 0.5f);
  if (shift < 0)
    shift = 0;
  if (shift > W)
    shift = W;

  uint16_t *fb = _surf.fb;
  if (!fb || !_slideOld || !_slideNew)
    return;

  for (int16_t y = 0; y < SCREEN_H; y++)
  {
    const uint16_t *o = _slideOld + (size_t)y * W;
    const uint16_t *nw = _slideNew + (size_t)y * W;
    uint16_t *d = fb + (size_t)y * W;
    if (_slideDir > 0)
    {
      // 旧页往左滑出，新页从右侧进入
      const int16_t cut = (int16_t)(W - shift);
      if (cut > 0)
        memcpy(d, o + shift, (size_t)cut * sizeof(uint16_t));
      if (cut < W)
        memcpy(d + cut, nw, (size_t)(W - cut) * sizeof(uint16_t));
    }
    else
    {
      // 旧页往右滑出，新页从左侧进入
      if (shift > 0)
        memcpy(d, nw + (W - shift), (size_t)shift * sizeof(uint16_t));
      if (shift < W)
        memcpy(d + shift, o, (size_t)(W - shift) * sizeof(uint16_t));
    }
  }
  screen::pushAll();
}

void ClockFace::updateNeonRing(const ClockNow &n)
{
  const float deg = ((float)n.tm.tm_sec + (float)n.usec / 1000000.0f) * 6.0f;

  // 分钟翻篇 / 大幅跳变：下一拍整屏重绘
  if (deg < _ringDeg - 1.0f)
  {
    _forceDraw = true;
    return;
  }
  const float delta = fabsf(deg - _ringDeg);
  if (delta < 0.005f)
    return;
  if (delta > 6.0f)
  {
    _forceDraw = true;
    return;
  }

  float a0 = fminf(deg, _ringDeg) - 1.0f;
  float a1 = fmaxf(deg, _ringDeg) + 1.0f;
  if (a0 < 0.0f)
    a0 = 0.0f;
  if (a1 > 360.0f)
    a1 = 360.0f;
  int16_t bx0, by0, bx1, by1;
  ringWedgeBBox(a0, a1, bx0, by0, bx1, by1);
  paintNeonRingBox(_surf, bx0, by0, bx1, by1, deg);
  screen::push(bx0, by0, (int16_t)(bx1 - bx0 + 1), (int16_t)(by1 - by0 + 1));
  _ringDeg = deg;
}

// 三环轨道：秒环 30fps 补弧尖；分环每秒补一次弧尖；小时环 / 时间文字随整屏重绘更新
void ClockFace::updateOrbital(const ClockNow &n)
{
  const float secFloat = (float)n.tm.tm_sec + (float)n.usec / 1000000.0f;
  const float sSweep = secFloat * 6.0f;
  const float mSweep = (((float)n.tm.tm_min + secFloat / 60.0f) / 60.0f) * 360.0f;

  // 分钟翻篇 / 大幅跳变：下一拍整屏重绘
  if (sSweep < _orbSecSweep - 1.0f || fabsf(sSweep - _orbSecSweep) > ORB_REDRAW_DEG)
  {
    _forceDraw = true;
    return;
  }

  // 秒环（r=140）：每帧补弧尖
  if (fabsf(sSweep - _orbSecSweep) >= 0.005f)
  {
    ClockBox box;
    arcBandBBox(box, fminf(_orbSecSweep, sSweep), fmaxf(_orbSecSweep, sSweep),
                ORB_RINGS[2].r - 15.0f, ORB_RINGS[2].r + 15.0f, ORB_SEC_PAD_DEG);
    if (clipBox(box))
    {
      paintOrbitalRing(_surf, ORB_RINGS[2], sSweep, box, true);
      screen::push(box.x0, box.y0, (int16_t)(box.x1 - box.x0 + 1),
                   (int16_t)(box.y1 - box.y0 + 1));
    }
    _orbSecSweep = sSweep;
  }

  // 分环（r=169）：每秒只推进 0.1°，整数秒变化时补一次弧尖就足够顺滑
  if (n.tm.tm_sec != _lastSec)
  {
    _lastSec = (int8_t)n.tm.tm_sec;
    if (fabsf(mSweep - _orbMinSweep) >= 0.005f)
    {
      ClockBox box;
      arcBandBBox(box, fminf(_orbMinSweep, mSweep), fmaxf(_orbMinSweep, mSweep),
                  ORB_RINGS[1].r - 15.0f, ORB_RINGS[1].r + 15.0f, ORB_MIN_PAD_DEG);
      if (clipBox(box))
      {
        paintOrbitalRing(_surf, ORB_RINGS[1], mSweep, box, true);
        screen::push(box.x0, box.y0, (int16_t)(box.x1 - box.x0 + 1),
                     (int16_t)(box.y1 - box.y0 + 1));
      }
      _orbMinSweep = mSweep;
    }
  }
}

void ClockFace::tick()
{
  if (!_panel)
    return;

  if (_animating)
  {
    stepSlide();
    return;
  }

  if (_forceDraw)
  {
    renderAll();
    return;
  }

  const uint32_t batRev = _bat ? _bat->revision() : 0;
  if (batRev != _batRev)
  {
    renderAll();
    return;
  }

  if (!_synced)
    return;

  ClockNow n;
  readNow(n);

  const bool minuteChanged = (n.tm.tm_min != _lastMin || n.tm.tm_hour != _lastHour ||
                              n.tm.tm_mday != _lastMday);

  if (_style == 1 && _surf.fb)
  {
    // 霓虹数字：分钟级变化整屏重绘，其余时间只补秒环弧尖（~30fps 局部推屏）
    if (minuteChanged)
    {
      renderAll();
      return;
    }
    const uint32_t nowMs = millis();
    if (nowMs - _frameMs < RING_FRAME_MS)
      return;
    _frameMs = nowMs;
    updateNeonRing(n);
    return;
  }

  if (_style == 6 && _surf.fb)
  {
    // 三环轨道：分钟级变化整屏重绘，其余时间局部补秒环 / 分环弧尖
    if (minuteChanged)
    {
      renderAll();
      return;
    }
    const uint32_t nowMs = millis();
    if (nowMs - _frameMs < RING_FRAME_MS)
      return;
    _frameMs = nowMs;
    updateOrbital(n);
    return;
  }

  // 其余风格（含无画布回退）：秒变化整屏重绘一次（1Hz）
  if (n.tm.tm_sec != _lastSec || minuteChanged)
    renderAll();
}
