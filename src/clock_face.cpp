#include "clock_face.h"

#include <Arduino.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>

#include "battery.h"
#include "board_pins.h"   // SCREEN_W / SCREEN_H
#include "cjk_font.h"
#include "screen.h"
#include "ui_draw.h"

// ---------------- 几何（圆心 233,233）----------------
static const int16_t CX = SCREEN_W / 2;   // 233
static const int16_t CY = SCREEN_H / 2;   // 233

static const int16_t RIM_R      = 231;    // 最外细圈
static const int16_t RING_R_OUT = 226;    // 秒进度环外径
static const int16_t RING_R_IN  = 219;    // 秒进度环内径

static const int16_t BATT_CY     = 86;    // 顶部电量组中心
static const int16_t TIME_INK_Y  = 205;   // 主时间墨迹中心
static const int16_t DATE_INK_Y  = 340;   // 日期墨迹中心
static const int16_t STATUS_INK_Y = 392;  // 未校时提示墨迹中心

// 局部刷新脏区（四边均为偶数：CO5300 窗口只认偶数像素格，见 screen::push）
static const int16_t TIME_BOX_X0 = 40;
static const int16_t TIME_BOX_Y0 = 140;
static const int16_t TIME_BOX_W  = 388;
static const int16_t TIME_BOX_H  = 128;

static const int16_t DATE_BOX_X0 = 96;
static const int16_t DATE_BOX_Y0 = 316;
static const int16_t DATE_BOX_W  = 276;
static const int16_t DATE_BOX_H  = 48;

// 刷新节奏：秒环与媒体页进度环同款 —— 30fps 增量刷新，弧尖亚像素过渡
static const uint32_t FRAME_MS = 33;
static const float DEG2RAD_F = 0.0174532925f;
static const float RING_TIP_MARGIN_DEG = 1.0f;  // 弧尖两侧多补的角度（约 4px）
static const float RING_REDRAW_DEG = 6.0f;      // 单帧跳变超过这个角度就整屏重绘

// ---------------- 配色 ----------------
static const uint16_t COL_BG        = UI_RGB565(0, 0, 0);
static const uint16_t COL_RIM       = UI_RGB565(48, 56, 74);
static const uint16_t COL_RING_BASE = UI_RGB565(20, 24, 34);
static const uint16_t COL_ACCENT    = UI_RGB565(0, 214, 255);
static const uint16_t COL_WARN      = UI_RGB565(255, 176, 32);
static const uint16_t COL_TEXT      = UI_RGB565(232, 238, 248);
static const uint16_t COL_DIM       = UI_RGB565(176, 188, 208);

// ---------------- 小工具 ----------------

// 文字墨迹范围（相对 yTop = 0）：top 是最高点、bot 是最低点。
// 按墨迹而不是行框居中，和主页 / 媒体的对齐口径一致。
static void inkBounds(const CjkFont &font, const char *utf8, int16_t &top, int16_t &bot)
{
  bool first = true;
  top = 0;
  bot = 0;
  while (*utf8)
  {
    const CjkGlyph *g = cjkFind(font, cjkNextCodepoint(utf8));
    if (!g || !g->w)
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

// 横向居中 + 墨迹中心对齐 inkY
static void drawCenteredInk(const CjkSurface &s, const CjkFont &font, int16_t inkY,
                            uint16_t color, const char *utf8)
{
  const int w = cjkTextWidth(font, utf8);
  int16_t top, bot;
  inkBounds(font, utf8, top, bot);
  cjkDrawText(s, (s.w - w) / 2, (int16_t)(inkY - (top + bot) / 2), font, color, utf8);
}

// 当前时间（本地时区由 timeSync::begin() 里的 TZ 决定）
static void readLocal(struct tm &tm, int32_t &usec)
{
  struct timeval tv;
  gettimeofday(&tv, nullptr);
  localtime_r(&tv.tv_sec, &tm);
  usec = (int32_t)tv.tv_usec;
}

// ---------------- 秒进度环（与媒体页同一套画法）----------------

// 圆环扇区的一段（同一行只跑环带内的像素，避免整圆 bbox 全扫）
static void ringSpanC(const CjkSurface &s, int16_t y, float dy, int16_t xFrom, int16_t xTo,
                      float deg, uint16_t arcColor)
{
  for (int16_t x = xFrom; x <= xTo; x++)
  {
    const float dx = x + 0.5f - CX;
    const float dist = sqrtf(dx * dx + dy * dy);
    const uint8_t rc = ui::coverage(fminf(RING_R_OUT - dist, dist - RING_R_IN));
    if (rc == 0)
      continue;

    // 先铺底环，再把弧尖之前的部分叠成强调色
    cjkBlendPixel(s, x, y, COL_RING_BASE, rc);
    if (deg <= 0.0f)
      continue;

    // 角度自 12 点起顺时针；用弧长（像素）做覆盖率，弧尖走动才是亚像素平滑的
    float ang = atan2f(dx, -dy) * RAD_TO_DEG;
    if (ang < 0.0f)
      ang += 360.0f;
    const uint8_t ac = ui::coverage(dist * (deg - ang) * DEG2RAD_F);
    if (ac == 0)
      continue;
    const uint8_t cov = (uint8_t)(((uint16_t)rc * ac + 8) >> 4);
    if (cov)
      cjkBlendPixel(s, x, y, arcColor, cov);
  }
}

// 环形扇区的包围盒：两端点（内外半径）+ 落在区间内的正方向极值，四周留 2px 给抗锯齿
static void wedgeBBox(float a0, float a1, int16_t &bx0, int16_t &by0, int16_t &bx1, int16_t &by1)
{
  float xs[10], ys[10];
  int n = 0;
  const float radii[2] = {(float)RING_R_OUT, (float)RING_R_IN};
  for (int k = 0; k < 2; k++)
    for (int e = 0; e < 2; e++)
    {
      const float rad = (e ? a1 : a0) * DEG2RAD_F;
      xs[n] = CX + radii[k] * sinf(rad);
      ys[n] = CY - radii[k] * cosf(rad);
      n++;
    }
  for (int q = 0; q <= 4; q++)
  {
    const float a = (float)q * 90.0f;
    if (a < a0 || a > a1)
      continue;
    const float rad = a * DEG2RAD_F;
    xs[n] = CX + RING_R_OUT * sinf(rad);
    ys[n] = CY - RING_R_OUT * cosf(rad);
    n++;
  }

  float x0 = xs[0], x1 = xs[0], y0 = ys[0], y1 = ys[0];
  for (int i = 1; i < n; i++)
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

// 重绘矩形内的整条进度环（底色环 + 进度弧），弧尖在 deg 处。
// clear=true 用于局部脏矩形：先把框内环附近的像素清成底色再画。
//
// 注意不能整块 ui::fillRect：脏矩形四角可能伸到外圈细线（r=231，内侧抗锯齿边从
// r≈229.75 就开始了），整块清黑会把外圈细线啃出缺口。这里只清 r < 228 的像素：
// 足够盖住整个环带 219~226.5 的抗锯齿边，又离外圈细线留了 1.7px 余量。
static void paintRingRect(const CjkSurface &s, int16_t bx0, int16_t by0, int16_t bx1,
                          int16_t by1, float deg, uint16_t arcColor, bool clear)
{
  if (bx0 < 0)
    bx0 = 0;
  if (by0 < 0)
    by0 = 0;
  if (bx1 > SCREEN_W - 1)
    bx1 = SCREEN_W - 1;
  if (by1 > SCREEN_H - 1)
    by1 = SCREEN_H - 1;
  if (bx0 > bx1 || by0 > by1)
    return;

  if (clear)
  {
    const float clearR2 = 228.0f * 228.0f;
    for (int16_t y = by0; y <= by1; y++)
    {
      const float dy = y + 0.5f - CY;
      const float rem = clearR2 - dy * dy;
      if (rem <= 0.0f)
        continue;
      const float half = sqrtf(rem);
      const int16_t cx0 = ui::imax(bx0, (int16_t)ceilf(CX - half - 0.5f));
      const int16_t cx1 = ui::imin(bx1, (int16_t)floorf(CX + half - 0.5f));
      if (cx0 <= cx1)
        ui::fillRect(s, cx0, y, (int16_t)(cx1 - cx0 + 1), 1, COL_BG);
    }
  }

  const float ro2 = (RING_R_OUT + 0.5f) * (RING_R_OUT + 0.5f);
  const float ri2 = (RING_R_IN - 0.5f) * (RING_R_IN - 0.5f);

  for (int16_t y = by0; y <= by1; y++)
  {
    const float dy = y + 0.5f - CY;
    const float dy2 = dy * dy;
    if (dy2 > ro2)
      continue;

    const int16_t xo = (int16_t)sqrtf(ro2 - dy2);
    const int16_t xi = (dy2 < ri2) ? (int16_t)sqrtf(ri2 - dy2) : 0;
    const int16_t l0 = ui::imax(bx0, CX - xo), l1 = ui::imin(bx1, CX - xi);
    const int16_t r0 = ui::imax(bx0, CX + xi), r1 = ui::imin(bx1, CX + xo);
    if (xi > 0)
    {
      if (l0 <= l1)
        ringSpanC(s, y, dy, l0, l1, deg, arcColor);
      if (r0 <= r1)
        ringSpanC(s, y, dy, r0, r1, deg, arcColor);
    }
    else
    {
      // 内圆还没张开（环的上下两端），整行只画一次
      if (l0 <= r1)
        ringSpanC(s, y, dy, l0, r1, deg, arcColor);
    }
  }
}

// ---------------- 各项绘制 ----------------

// 主时间：小时 / 冒号 / 分钟分段画，冒号常亮青色
void ClockFace::drawTime(const struct tm &now)
{
  char hh[4], mm[4];
  snprintf(hh, sizeof(hh), "%02d", now.tm_hour);
  snprintf(mm, sizeof(mm), "%02d", now.tm_min);

  const int wHH = cjkTextWidth(FONT_CLOCK, hh);
  const int wColon = cjkTextWidth(FONT_CLOCK, ":");
  const int wMM = cjkTextWidth(FONT_CLOCK, mm);
  const int x = (SCREEN_W - (wHH + wColon + wMM)) / 2;

  // 纵向按数字墨迹居中：固定拿 "0" 来量（各数字墨迹高度差 1px，
  // 按当前字符串量的话每到整分可能上下跳 1px）；冒号跟着数字的行框走
  int16_t top, bot;
  inkBounds(FONT_CLOCK, "0", top, bot);
  const int16_t yTop = (int16_t)(TIME_INK_Y - (top + bot) / 2);

  cjkDrawText(_surf, x, yTop, FONT_CLOCK, COL_TEXT, hh);
  cjkDrawText(_surf, x + wHH, yTop, FONT_CLOCK, COL_ACCENT, ":");
  cjkDrawText(_surf, x + wHH + wColon, yTop, FONT_CLOCK, COL_TEXT, mm);
}

// 未校时占位：灰色的「--:--」，不展示 1970 年的假时间
static void drawTimePlaceholder(const CjkSurface &s)
{
  const char *hh = "--";
  const char *colon = ":";
  const char *mm = "--";
  const int wHH = cjkTextWidth(FONT_CLOCK, hh);
  const int wColon = cjkTextWidth(FONT_CLOCK, colon);
  const int wMM = cjkTextWidth(FONT_CLOCK, mm);
  const int x = (SCREEN_W - (wHH + wColon + wMM)) / 2;

  // 减号的墨迹在字身中下部（yoff 102..113），单独按它自己的墨迹居中到 TIME_INK_Y
  int16_t top, bot;
  inkBounds(FONT_CLOCK, hh, top, bot);
  const int16_t yTop = (int16_t)(TIME_INK_Y - (top + bot) / 2);

  cjkDrawText(s, x, yTop, FONT_CLOCK, COL_DIM, hh);
  cjkDrawText(s, x + wHH, yTop, FONT_CLOCK, COL_DIM, colon);
  cjkDrawText(s, x + wHH + wColon, yTop, FONT_CLOCK, COL_DIM, mm);
}

void ClockFace::drawDate(const struct tm &now)
{
  static const char *WDAY[] = {"周日", "周一", "周二", "周三", "周四", "周五", "周六"};
  char buf[32];
  snprintf(buf, sizeof(buf), "%d月%d日 %s", now.tm_mon + 1, now.tm_mday,
           WDAY[now.tm_wday % 7]);
  drawCenteredInk(_surf, FONT_TITLE, DATE_INK_Y, COL_DIM, buf);
}

// 只在未校时出现：琥珀色圆点 + 「等待校时」。校时成功后不再显示任何状态文字
// 不写死「串口」或「网络」：校时来源可以是 USB 串口、USB 网卡 NTP 或 RTC 恢复
void ClockFace::drawSyncHint()
{
  const char *label = "等待校时";
  const int w = cjkTextWidth(FONT_BODY, label);
  const int x = (SCREEN_W - w) / 2;
  int16_t top, bot;
  inkBounds(FONT_BODY, label, top, bot);
  const int16_t yTop = (int16_t)(STATUS_INK_Y - (top + bot) / 2);

  ui::fillCircleAA(_surf, (int16_t)(x - 13), STATUS_INK_Y, 4, COL_WARN);
  cjkDrawText(_surf, x, yTop, FONT_BODY, COL_WARN, label);
}

// 顶部电量：沿用主页那套图标 + 百分比（充电青色、低电琥珀、常态灰色）
static void drawBolt(const CjkSurface &s, int16_t cx, int16_t cy, uint16_t color)
{
  ui::fillTriangleAA(s, cx + 2, cy - 7, cx - 4, cy + 1, cx + 0, cy + 1, color);
  ui::fillTriangleAA(s, cx - 2, cy + 7, cx + 4, cy - 1, cx + 0, cy - 1, color);
}

void ClockFace::drawBattery()
{
  const bool present = _bat && _bat->present();
  const bool plugged = present && _bat->plugged();
  const int pct = present ? _bat->percent() : -1;

  uint16_t col = COL_DIM;
  if (!present)
    col = COL_RIM;
  else if (plugged)
    col = COL_ACCENT;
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

  const float halfW = 17.0f, halfH = 10.0f, radius = 5.0f, border = 2.0f;
  const int16_t gap = showText ? 8 : 0;
  const int16_t iconW = (int16_t)(2.0f * halfW + 3.0f);
  const int16_t left = (int16_t)(CX - (textW + gap + iconW) / 2);
  const int16_t iconCX = (int16_t)(left + textW + gap + halfW);

  ui::strokeRoundRectAA(_surf, iconCX, BATT_CY, halfW, halfH, radius, border, col);
  ui::fillRoundRectAA(_surf, iconCX + halfW + 1.5f, BATT_CY, 1.5f, 5.0f, 1.2f, col);

  const float iw = halfW - border - 2.0f;
  const float ih = halfH - border - 1.0f;
  if (plugged)
  {
    // 插着电时图标里放闪电（和主页一致）
    drawBolt(_surf, iconCX, BATT_CY, COL_TEXT);
  }
  else if (present && pct > 0)
  {
    const float full = 2.0f * iw;
    float fw = full * (float)pct / 100.0f;
    if (fw < 3.0f)
      fw = 3.0f;
    if (fw > full)
      fw = full;
    ui::fillRoundRectAA(_surf, (iconCX - iw) + fw * 0.5f, BATT_CY, fw * 0.5f, ih, 1.0f, col);
  }

  if (showText)
  {
    int16_t top, bot;
    inkBounds(FONT_BODY, buf, top, bot);
    cjkDrawText(_surf, left, (int16_t)(BATT_CY - (top + bot) / 2), FONT_BODY, col, buf);
  }
}

// ---------------- ClockFace ----------------

void ClockFace::begin(Arduino_GFX *panel, Arduino_Canvas *canvas, Battery *bat)
{
  _panel = panel;
  _canvas = canvas;
  _bat = bat;

  // 抗锯齿混合与灰阶字体要直接写像素，只有 rotation 0 的 canvas 帧缓冲才是连续 RGB565
  _surf.fb = (canvas && canvas->getRotation() == 0) ? canvas->getFramebuffer() : nullptr;
  _surf.w = SCREEN_W;
  _surf.h = SCREEN_H;
  _surf.gfx = panel;

  _synced = false;
  _forceDraw = true;
  _batRev = 0xFFFFFFFFu;
}

void ClockFace::setSynced(bool synced)
{
  if (_synced == synced)
    return;
  _synced = synced;
  _forceDraw = true;
}

void ClockFace::render()
{
  if (!_panel)
    return;

  struct tm now;
  int32_t usec;
  readLocal(now, usec);

  // 纯黑铺底：memset 比逐像素填充快得多
  if (_surf.fb)
    memset(_surf.fb, 0, (size_t)SCREEN_W * SCREEN_H * 2);
  else
    _panel->fillScreen(COL_BG);

  // 外圈细线 + 秒环（未校时只画底槽，不画进度弧）
  ui::strokeCircleAA(_surf, CX, CY, (float)RIM_R, 1.5f, COL_RIM);
  const float deg = _synced ? (now.tm_sec + usec / 1000000.0f) * 6.0f : 0.0f;
  paintRingRect(_surf, 0, 0, SCREEN_W - 1, SCREEN_H - 1, deg, COL_ACCENT, false);
  _ringDeg = deg;

  drawBattery();

  if (_synced)
  {
    drawTime(now);
    drawDate(now);
    _lastHour = (int8_t)now.tm_hour;
    _lastMin = (int8_t)now.tm_min;
    _lastWday = (int8_t)now.tm_wday;
    _lastMday = (int8_t)now.tm_mday;
  }
  else
  {
    drawTimePlaceholder(_surf);
    drawSyncHint();
    _lastHour = -1;
    _lastMin = -1;
    _lastWday = -1;
    _lastMday = -1;
  }

  if (_canvas)
    screen::pushAll();

  _forceDraw = false;
  _frameMs = millis();
  _batRev = _bat ? _bat->revision() : 0;
}

// 秒环：只补「旧弧尖 → 新弧尖」那一小块；弧尖本身按 1px 覆盖率过渡，走字连续顺滑
void ClockFace::updateRing()
{
  if (!_synced)
    return;

  struct tm tm;
  int32_t usec;
  readLocal(tm, usec);
  const float deg = (tm.tm_sec + usec / 1000000.0f) * 6.0f;

  // 分钟翻篇：整圈弧都要退回底槽。不能直接叠画底槽——底环/弧的边缘像素是
  // 按覆盖率混过的，在旧像素上再混一次会留下发青的亮边（且逐分钟累积）。
  // 统一走整屏重绘：memset 清黑后重画，连带把时间 / 日期也一次校准（一分钟一次）。
  if (deg < _ringDeg - 1.0f)
  {
    _forceDraw = true;
    return;
  }

  const float delta = fabsf(deg - _ringDeg);
  if (delta < 0.005f)
    return;

  if (delta > RING_REDRAW_DEG)
  {
    // 时间被大幅校正（重新对时）这类大跳变，整屏重绘更省更稳
    _forceDraw = true;
    return;
  }

  const float a0 = fmaxf(0.0f, fminf(deg, _ringDeg) - RING_TIP_MARGIN_DEG);
  const float a1 = fminf(360.0f, fmaxf(deg, _ringDeg) + RING_TIP_MARGIN_DEG);
  int16_t bx0, by0, bx1, by1;
  wedgeBBox(a0, a1, bx0, by0, bx1, by1);
  paintRingRect(_surf, bx0, by0, bx1, by1, deg, COL_ACCENT, true);
  screen::push(bx0, by0, (int16_t)(bx1 - bx0 + 1), (int16_t)(by1 - by0 + 1));
  _ringDeg = deg;
}

// 分钟变化才重画主时间；跨日才重画日期
void ClockFace::updateTimeText()
{
  if (!_synced)
    return;

  struct timeval tv;
  gettimeofday(&tv, nullptr);
  struct tm now;
  localtime_r(&tv.tv_sec, &now);

  const bool timeChanged = (now.tm_hour != _lastHour || now.tm_min != _lastMin);
  const bool dateChanged = (now.tm_wday != _lastWday || now.tm_mday != _lastMday);
  if (!timeChanged && !dateChanged)
    return;

  if (timeChanged)
  {
    ui::fillRect(_surf, TIME_BOX_X0, TIME_BOX_Y0, TIME_BOX_W, TIME_BOX_H, COL_BG);
    drawTime(now);
    screen::push(TIME_BOX_X0, TIME_BOX_Y0, TIME_BOX_W, TIME_BOX_H);
    _lastHour = (int8_t)now.tm_hour;
    _lastMin = (int8_t)now.tm_min;
  }

  if (dateChanged)
  {
    ui::fillRect(_surf, DATE_BOX_X0, DATE_BOX_Y0, DATE_BOX_W, DATE_BOX_H, COL_BG);
    drawDate(now);
    screen::push(DATE_BOX_X0, DATE_BOX_Y0, DATE_BOX_W, DATE_BOX_H);
    _lastWday = (int8_t)now.tm_wday;
    _lastMday = (int8_t)now.tm_mday;
  }
}

void ClockFace::tick()
{
  if (!_panel)
    return;

  const uint32_t now = millis();
  const uint32_t batRev = _bat ? _bat->revision() : 0;

  // 切页 / 唤醒 / 方向切换 / 校时状态变化 / 电量变化 → 整屏重绘
  if (_forceDraw || batRev != _batRev)
  {
    render();
    return;
  }

  if (!_synced)
    return;

  if (now - _frameMs < FRAME_MS)
    return;
  _frameMs = now;

  updateRing();
  if (_forceDraw)
    return;   // 分钟翻篇 / 大跳变：下一拍整屏重绘（时间日期也随之更新）
  updateTimeText();
}
