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
// 多风格时钟表盘：11 种风格见 clock_face.h 顶部说明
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
static const uint16_t Z_WATER = UI_RGB565(214, 207, 187); // 背景毛笔水印「光阴」（淡墨）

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

// 7 动森小岛
static const uint16_t AC_SKY_TOP = UI_RGB565(126, 206, 242);
static const uint16_t AC_SKY_BOT = UI_RGB565(216, 244, 232);
static const uint16_t AC_CLOUD = UI_RGB565(255, 255, 255);
static const uint16_t AC_SUN = UI_RGB565(255, 214, 98);
static const uint16_t AC_SUN_LIGHT = UI_RGB565(255, 238, 170);
static const uint16_t AC_SUN_FACE = UI_RGB565(140, 92, 54);
static const uint16_t AC_BLUSH = UI_RGB565(255, 168, 156);
static const uint16_t AC_HILL = UI_RGB565(126, 204, 102);
static const uint16_t AC_HILL_DARK = UI_RGB565(84, 168, 82);
static const uint16_t AC_HILL_LIGHT = UI_RGB565(164, 228, 130);
static const uint16_t AC_WOOD = UI_RGB565(184, 130, 84);
static const uint16_t AC_WOOD_DARK = UI_RGB565(120, 78, 48);
static const uint16_t AC_CREAM = UI_RGB565(252, 244, 222);
static const uint16_t AC_CREAM_DARK = UI_RGB565(230, 212, 176);
static const uint16_t AC_BROWN = UI_RGB565(96, 64, 42);
static const uint16_t AC_BROWN_DIM = UI_RGB565(154, 120, 92);
static const uint16_t AC_LEAF = UI_RGB565(96, 190, 96);
static const uint16_t AC_LEAF_DARK = UI_RGB565(56, 138, 70);
static const uint16_t AC_PINK = UI_RGB565(255, 158, 178);
static const uint16_t AC_YELLOW = UI_RGB565(255, 212, 92);
static const uint16_t AC_ORANGE = UI_RGB565(245, 146, 72);
static const uint16_t AC_RED = UI_RGB565(232, 96, 88);
static const uint16_t AC_HOUSE = UI_RGB565(255, 248, 232);
static const uint16_t AC_ROOF = UI_RGB565(238, 122, 100);
static const uint16_t AC_ROOF_LIGHT = UI_RGB565(255, 172, 138);
static const uint16_t AC_ROOF_DARK = UI_RGB565(198, 92, 78);
static const uint16_t AC_SHADOW = UI_RGB565(60, 45, 30);

// 8 EVA 终端
static const uint16_t E_BG = UI_RGB565(8, 8, 6);
static const uint16_t E_PANEL = UI_RGB565(20, 17, 12);
static const uint16_t E_LINE = UI_RGB565(104, 70, 28);
static const uint16_t E_HEX = UI_RGB565(36, 30, 20);
static const uint16_t E_ORANGE = UI_RGB565(255, 106, 0);
static const uint16_t E_AMBER = UI_RGB565(255, 176, 32);
static const uint16_t E_YELLOW = UI_RGB565(255, 214, 64);
static const uint16_t E_RED = UI_RGB565(216, 34, 40);
static const uint16_t E_GREEN = UI_RGB565(126, 255, 126);
static const uint16_t E_TEXT = UI_RGB565(255, 232, 190);
static const uint16_t E_DIM = UI_RGB565(150, 104, 52);
static const uint16_t E_STRIPE_DARK = UI_RGB565(26, 22, 14);

// 9 复古翻页钟
static const uint16_t FLIP_BG = UI_RGB565(13, 12, 10);
static const uint16_t FLIP_RIM = UI_RGB565(46, 40, 32);
static const uint16_t FLIP_CARD_TOP = UI_RGB565(40, 36, 30);
static const uint16_t FLIP_CARD_BOT = UI_RGB565(24, 21, 17);
static const uint16_t FLIP_LINE = UI_RGB565(78, 69, 54);
static const uint16_t FLIP_SEAM = UI_RGB565(7, 6, 5);
static const uint16_t FLIP_HINGE = UI_RGB565(118, 102, 78);
static const uint16_t FLIP_TEXT = UI_RGB565(244, 236, 218);
static const uint16_t FLIP_DIM = UI_RGB565(156, 143, 122);
static const uint16_t FLIP_AMBER = UI_RGB565(255, 176, 32);
static const uint16_t FLIP_BRAND = UI_RGB565(92, 82, 66);

// 10 包豪斯几何
static const uint16_t BH_BG = UI_RGB565(243, 239, 229);
static const uint16_t BH_INK = UI_RGB565(26, 25, 23);
static const uint16_t BH_DIM = UI_RGB565(154, 148, 136);
static const uint16_t BH_TRACK = UI_RGB565(184, 177, 163);
static const uint16_t BH_RED = UI_RGB565(214, 48, 40);
static const uint16_t BH_YELLOW = UI_RGB565(246, 190, 40);
static const uint16_t BH_BLUE = UI_RGB565(30, 86, 168);

static const float CLK_PI = 3.14159265f;

// 新风格平滑动画共用一块 PSRAM 背景快照：整屏重绘时在「静态背景画完、动态元素画前」
// 捕获，局部刷新时只把动态元素的旧 / 新包围盒从快照拷回来再画，避免留下拖影。
static uint16_t *sSnap = nullptr;
static bool sSnapValid = false;

static bool ensureSnap()
{
  if (sSnap)
    return true;
  sSnap = (uint16_t *)heap_caps_malloc((size_t)SCREEN_W * SCREEN_H * sizeof(uint16_t),
                                       MALLOC_CAP_SPIRAM);
  return sSnap != nullptr;
}

static void captureSnap(const CjkSurface &s)
{
  if (!s.fb || !ensureSnap())
  {
    sSnapValid = false;
    return;
  }
  memcpy(sSnap, s.fb, (size_t)SCREEN_W * SCREEN_H * sizeof(uint16_t));
  sSnapValid = true;
}

// 把矩形区域从背景快照恢复回 framebuffer（自动裁剪到屏内）
static void restoreSnapBox(const CjkSurface &s, int16_t x0, int16_t y0, int16_t x1, int16_t y1)
{
  if (!sSnapValid || !s.fb || !sSnap)
    return;
  x0 = ui::imax(x0, 0);
  y0 = ui::imax(y0, 0);
  x1 = ui::imin(x1, (int16_t)(s.w - 1));
  y1 = ui::imin(y1, (int16_t)(s.h - 1));
  if (x0 > x1 || y0 > y1)
    return;
  const size_t bytes = (size_t)(x1 - x0 + 1) * sizeof(uint16_t);
  for (int16_t y = y0; y <= y1; y++)
    memcpy(s.fb + (size_t)y * s.w + x0, sSnap + (size_t)y * s.w + x0, bytes);
}

// 直接写一个像素（无混合，用于不透明几何 / 无 AA 的底纹）
static inline void putPixelRaw(const CjkSurface &s, int16_t x, int16_t y, uint16_t color)
{
  if (x < 0 || y < 0 || x >= s.w || y >= s.h)
    return;
  if (s.fb)
    s.fb[(size_t)y * s.w + x] = color;
  else if (s.gfx)
    s.gfx->writePixel(x, y, color);
}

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

// 带字距文本的总宽度（count 个字形 + count-1 个字距）
static int16_t trackedWidth(const CjkFont &font, const char *utf8, int16_t tracking)
{
  int total = 0, count = 0;
  const char *p = utf8;
  while (*p)
  {
    const CjkGlyph *g = cjkFind(font, cjkNextCodepoint(p));
    if (!g)
      continue;
    total += g->adv;
    count++;
  }
  if (!count)
    return 0;
  return (int16_t)(total + (count - 1) * tracking);
}

// 按统一 yTop 逐字画（带字距）：多色拼行时保持同一基线
static void drawGlyphsAt(const CjkSurface &s, const CjkFont &font, int16_t x, int16_t yTop,
                         uint16_t color, const char *utf8, int16_t tracking)
{
  int pen = x;
  const char *p = utf8;
  while (*p)
  {
    const CjkGlyph *g = cjkFind(font, cjkNextCodepoint(p));
    if (!g)
      continue;
    cjkDrawGlyph(s, font, g, pen, yTop, color);
    pen += g->adv + tracking;
  }
}

// 带字距拉丁标签：从左端 xLeft 起画，inkY 为整串墨迹中心
static void drawTrackedLeft(const CjkSurface &s, const CjkFont &font, int16_t xLeft, int16_t inkY,
                            uint16_t color, const char *utf8, int16_t tracking)
{
  int16_t top = 0, bot = 0;
  bool first = true;
  const char *p = utf8;
  while (*p)
  {
    const CjkGlyph *g = cjkFind(font, cjkNextCodepoint(p));
    if (!g)
      continue;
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
  if (first)
    return;
  const int yTop = (int)inkY - (top + bot) / 2;
  drawGlyphsAt(s, font, xLeft, (int16_t)yTop, color, utf8, tracking);
}

// 带字距的居中拉丁标签（大写字母 / 数字 / 终端文字）
static void drawTracked(const CjkSurface &s, const CjkFont &font, int16_t centerX, int16_t inkY,
                        uint16_t color, const char *utf8, int16_t tracking)
{
  const int16_t total = trackedWidth(font, utf8, tracking);
  drawTrackedLeft(s, font, (int16_t)(centerX - total / 2), inkY, color, utf8, tracking);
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

// 两个 RGB565 颜色按 t（0..1）线性混合（渐变取色用）
static inline uint16_t lerp565(uint16_t a, uint16_t b, float t)
{
  const float ar = (float)(a >> 11), ag = (float)((a >> 5) & 0x3F), ab = (float)(a & 0x1F);
  const float br = (float)(b >> 11), bg = (float)((b >> 5) & 0x3F), bb = (float)(b & 0x1F);
  const uint16_t rr = (uint16_t)(ar + (br - ar) * t + 0.5f);
  const uint16_t gg = (uint16_t)(ag + (bg - ag) * t + 0.5f);
  const uint16_t bl = (uint16_t)(ab + (bb - ab) * t + 0.5f);
  return (uint16_t)((rr << 11) | (gg << 5) | bl);
}

// ============================================================
// 电量显示（11 种风格共用）
//
// 电池状态统一从 Battery 读一次；各风格只决定位置 / 字号 / 配色：
//   常态 = 风格主文字色，充电 = 风格强调色 + 闪电，低电（<=15%）= COL_WARN，
//   无电池 = 只画暗色描边图标（不显示百分比）。
// ============================================================
struct BattInfo
{
  bool present;
  bool plugged;
  int pct;
};

static BattInfo readBatt(Battery *bat)
{
  BattInfo b;
  b.present = bat && bat->present();
  b.plugged = b.present && bat->plugged();
  b.pct = b.present ? bat->percent() : -1;
  return b;
}

static uint16_t battColor(const BattInfo &b, uint16_t normal, uint16_t charging, uint16_t low,
                          uint16_t absent)
{
  if (!b.present)
    return absent;
  if (b.plugged)
    return charging;
  if (b.pct >= 0 && b.pct <= 15)
    return low;
  return normal;
}

// 充电闪电（两枚三角拼成，k 为缩放系数；原始高 14 / 宽 8）
static void drawBattBolt(const CjkSurface &s, float cx, float cy, float k, uint16_t color)
{
  const int16_t xm = (int16_t)cx;
  const int16_t yT = (int16_t)(cy - 7.0f * k);
  const int16_t yHi = (int16_t)(cy - 1.0f * k);
  const int16_t yLo = (int16_t)(cy + 1.0f * k);
  const int16_t yB = (int16_t)(cy + 7.0f * k);
  ui::fillTriangleAA(s, (int16_t)(cx + 2.0f * k), yT, (int16_t)(cx - 4.0f * k), yLo, xm, yLo,
                     color);
  ui::fillTriangleAA(s, (int16_t)(cx - 2.0f * k), yB, (int16_t)(cx + 4.0f * k), yHi, xm, yHi,
                     color);
}

// 小号电池图标：主体 2*hw × 2*hh、圆角 radius、描边 border，右侧正极凸点；
// 内部按 pct 填充，充电时改画闪电（boltCol）
static void drawBattGlyph(const CjkSurface &s, float cx, float cy, float hw, float hh,
                          float radius, float border, uint16_t col, bool plugged, int pct,
                          float boltK, uint16_t boltCol)
{
  ui::strokeRoundRectAA(s, cx, cy, hw, hh, radius, border, col);
  ui::fillRoundRectAA(s, cx + hw + 2.0f, cy, 1.5f, 3.5f, 1.2f, col);

  const float iw = hw * 2.0f - (border + 4.0f);
  const float ih = hh * 2.0f - (border + 4.0f);
  if (plugged)
  {
    drawBattBolt(s, cx, cy, boltK, boltCol);
  }
  else if (pct > 0)
  {
    float fw = iw * (float)pct / 100.0f;
    if (fw < 3.0f)
      fw = 3.0f;
    ui::fillRoundRectAA(s, (cx - hw + border + 2.0f) + fw * 0.5f, cy, fw * 0.5f, ih * 0.5f, 1.5f,
                        col);
  }
}

// 电池图标 + 等宽百分比（FONT_MONO），整体在 cx 水平居中、墨迹中心对齐 inkY
static void drawBattRowMono(const CjkSurface &s, const BattInfo &b, int16_t cx, int16_t inkY,
                            float hw, float hh, float radius, float border, float boltK,
                            uint16_t col, uint16_t boltCol, int16_t tracking)
{
  char buf[8];
  const bool showText = b.present && b.pct >= 0;
  int16_t textW = 0;
  if (showText)
  {
    snprintf(buf, sizeof(buf), "%d%%", b.pct);
    textW = trackedWidth(FONT_MONO, buf, tracking);
  }
  const float gap = showText ? 8.0f : 0.0f;
  const float iconW = hw * 2.0f + 3.0f;
  const float left = (float)cx - (iconW + gap + (float)textW) * 0.5f;

  drawBattGlyph(s, left + hw, (float)inkY, hw, hh, radius, border, col, b.plugged, b.pct, boltK,
                boltCol);
  if (showText)
    drawTrackedLeft(s, FONT_MONO, (int16_t)(left + iconW + gap), inkY, col, buf, tracking);
}

// ============================================================
// 风格 0：极简指针
// ============================================================

// 顶部电量（ORBIS 下方）：细描边图标 + 等宽百分比（常态灰 / 充电橙 / 低电琥珀）
static void drawMinimalBattery(const CjkSurface &s, Battery *bat)
{
  const BattInfo b = readBatt(bat);
  const uint16_t col = battColor(b, M_DIM, M_ACCENT, COL_WARN, M_TICK);
  drawBattRowMono(s, b, CX, 150, 14.0f, 8.0f, 4.0f, 1.8f, 0.8f, col, M_TEXT, 1);
}

static void drawMinimal(const CjkSurface &s, const ClockNow &n, bool synced, Battery *bat)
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
  drawMinimalBattery(s, bat);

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

// 顶部电量：霓虹描边 + 四向暗色副本辉光（与主时间同一套发光手法）
static void drawNeonBattery(const CjkSurface &s, Battery *bat)
{
  const BattInfo b = readBatt(bat);
  const uint16_t col = battColor(b, N_TOP, N_CYAN, COL_WARN, N_RING_BASE);
  const uint16_t glow = ui::dim565(col, 5);
  static const int8_t OX[4] = {-2, 2, 0, 0};
  static const int8_t OY[4] = {0, 0, -2, 2};
  for (int k = 0; k < 4; k++)
    drawBattRowMono(s, b, (int16_t)(CX + OX[k]), (int16_t)(100 + OY[k]), 15.0f, 9.0f, 4.5f, 2.0f,
                    0.8f, glow, glow, 2);
  drawBattRowMono(s, b, CX, 100, 15.0f, 9.0f, 4.5f, 2.0f, 0.8f, col, N_MAGENTA, 2);
}

// 霓虹秒环渐变：沿角度连续取色，0° 青 → 120° 紫 → 240° 洋红 → 360° 回到青
// （首尾闭合，整圈走满时颜色也是连续的）
static uint16_t neonRingColor(float angDeg)
{
  float a = fmodf(angDeg, 360.0f);
  if (a < 0.0f)
    a += 360.0f;
  if (a < 120.0f)
    return lerp565(N_CYAN, N_PURPLE, a * (1.0f / 120.0f));
  if (a < 240.0f)
    return lerp565(N_PURPLE, N_MAGENTA, (a - 120.0f) * (1.0f / 120.0f));
  return lerp565(N_MAGENTA, N_CYAN, (a - 240.0f) * (1.0f / 120.0f));
}

// 霓虹底部透视网格：逐像素画，带两重渐变
//   - 纵向：由远（上）到近（下）颜色 N_GRID → N_PURPLE，亮度 0.28 → 0.55 递增
//   - 横向：中间满亮，两端外侧 45% 用 smoothstep 淡出（不再硬截断）
// 只画在半径 200 内，留出 210~222 的秒环带（局部刷新才安全）。
static void paintNeonGrid(const CjkSurface &s)
{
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

    float v = (float)i / 5.0f; // 0 = 最远（上）.. 1 = 最近（下）
    if (v > 1.0f)
      v = 1.0f;
    const uint16_t col = lerp565(N_GRID, N_PURPLE, v);
    const float strength = 0.28f + 0.27f * v;

    const int16_t xa = (int16_t)floorf((float)CX - half);
    const int16_t xb = (int16_t)ceilf((float)CX + half);
    const int16_t ya = (int16_t)floorf(y - 1.0f);
    const int16_t yb = (int16_t)ceilf(y + 1.0f);
    for (int16_t py = ya; py <= yb; py++)
    {
      // 1px 水平线的纵向覆盖率（与 strokeLineAA 同公式）
      const uint8_t cov = ui::coverage(0.5f - fabsf((float)py + 0.5f - y));
      if (!cov)
        continue;
      for (int16_t x = xa; x <= xb; x++)
      {
        const float ax = fabsf((float)x + 0.5f - (float)CX) / half;
        if (ax >= 1.0f)
          continue;
        float f = (1.0f - ax) * (1.0f / 0.45f);
        if (f > 1.0f)
          f = 1.0f;
        f = f * f * (3.0f - 2.0f * f); // smoothstep
        const uint8_t a = (uint8_t)((float)cov * strength * f + 0.5f);
        if (a)
          cjkBlendPixel(s, x, py, col, a);
      }
    }
  }
}

static void drawNeon(const CjkSurface &s, const ClockNow &n, bool synced, Battery *bat)
{
  ui::fillRect(s, 0, 0, s.w, s.h, N_BG);

  paintNeonGrid(s);

  const float deg = synced ? ((float)n.tm.tm_sec + (float)n.usec / 1000000.0f) * 6.0f : 0.0f;
  ui::strokeCircleAA(s, CX, CY, 215.0f, 4.0f, N_RING_BASE);
  if (deg > 0.05f)
  {
    // 弧沿角度连续渐变：每 3° 一段取色，段间重叠 0.5° 盖住平头接缝，弧尖停在 deg
    const float step = 3.0f, ov = 0.5f;
    for (float a0 = 0.0f; a0 < deg; a0 += step)
    {
      const float a1 = fminf(a0 + step, deg);
      const float st = a0 > 0.0f ? a0 - ov : 0.0f;
      ui::strokeArcAA(s, CX, CY, 215.0f, 5.0f, st, a1 - st, neonRingColor((a0 + a1) * 0.5f));
    }
  }

  drawNeonBattery(s, bat);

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
          px = ui::mix565(px, neonRingColor(ang), ca);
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

// 数字窗与日期上移，避开 6 点刻度数字（墨迹 369~386）和底部刻度环（内沿 y=409）：
//   数字窗 282~334 → 日期 346~357（未校时提示 340~363）→ 数字 6 369~386 → 6 点主刻度 409~426
static const int16_t K_WIN_CY = 308;     // 数字窗中心
static const int16_t K_DATE_INK_Y = 351; // 日期 / 未校时提示的墨迹中心

// 顶部小仪表窗：与底部数字窗同套描边，内嵌电池图标 + 百分比
static void drawCockpitBattery(const CjkSurface &s, Battery *bat)
{
  const BattInfo b = readBatt(bat);
  const uint16_t col = battColor(b, K_NUM, K_AMBER, COL_WARN, K_TICKMIN);
  ui::fillRoundRectAA(s, (float)CX, 147.0f, 44.0f, 13.0f, 6.0f, K_WIN_BG);
  ui::strokeRoundRectAA(s, (float)CX, 147.0f, 44.0f, 13.0f, 6.0f, 1.5f, K_WIN_LINE);
  drawBattRowMono(s, b, CX, 147, 13.0f, 8.0f, 4.0f, 1.8f, 0.8f, col, K_HAND, 1);
}

static void drawCockpit(const CjkSurface &s, const ClockNow &n, bool synced, Battery *bat)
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

  drawCockpitBattery(s, bat);

  // 数字窗：始终画框，内容按时钟状态显示（上移避开 6 点刻度数字）
  ui::fillRoundRectAA(s, (float)CX, (float)K_WIN_CY, 93.0f, 26.0f, 8.0f, K_WIN_BG);
  ui::strokeRoundRectAA(s, (float)CX, (float)K_WIN_CY, 93.0f, 26.0f, 8.0f, 2.0f, K_WIN_LINE);
  char buf[32];
  if (synced)
  {
    snprintf(buf, sizeof(buf), "%02d:%02d:%02d", n.tm.tm_hour, m, sec);
    drawCenteredInkDigits(s, FONT_TITLE, CX, K_WIN_CY, K_AMBER, buf);
    snprintf(buf, sizeof(buf), "%04d.%02d.%02d %s", n.tm.tm_year + 1900, n.tm.tm_mon + 1,
             n.tm.tm_mday, WDAY_EN[wdayIdx(n.tm.tm_wday)]);
    drawTracked(s, FONT_MONO, CX, K_DATE_INK_Y, K_LABEL, buf, 2);
  }
  else
  {
    drawCenteredInkDigits(s, FONT_TITLE, CX, K_WIN_CY, K_TICKMIN, "--:--:--");
    drawSyncHint(s, K_DATE_INK_Y, COL_WARN);
  }
}

// ============================================================
// 风格 3：和纸留白（米色纸底 + 衬线大字 + 朱印）
// ============================================================

// 底部电量（朱印下方）：淡墨描边图标 + 等宽百分比（充电 / 低电走朱红）
static void drawZenBattery(const CjkSurface &s, Battery *bat)
{
  const BattInfo b = readBatt(bat);
  const uint16_t col = battColor(b, Z_SIDE, Z_RED, Z_RED, Z_MARK_MIN);
  drawBattRowMono(s, b, CX, 419, 14.0f, 8.0f, 4.0f, 1.8f, 0.8f, col, Z_SEAL_TXT, 1);
}

// ---------- 墨滴晕染动画 ----------
// 12s 一个循环：0~4.2s 墨滴落下并向四周晕开（半径 2→46px，颜色被纸纤维稀释），
// 4.2~5.2s 停住，5.2~8.8s 慢慢淡去，之后留白等下一个循环。落点按循环序号伪随机挑。
static const uint32_t ZEN_DROP_PERIOD_MS = 12000;
static const uint32_t ZEN_DROP_SPREAD_MS = 4200;
static const uint32_t ZEN_DROP_HOLD_MS = 5200;
static const uint32_t ZEN_DROP_FADE_MS = 3600; // 淡出区间 5200 ~ 8800
static const uint32_t ZEN_DROP_FRAME_MS = 60;  // 动画帧间隔（~16fps）
static const float ZEN_DROP_RMAX = 46.0f;

// 落点（8 个）：都满足「落点距圆心 + 墨斑半径 ≤ 表盘内沿」，墨迹碰不到 r=214 的刻度点
static const int16_t ZEN_DROP_SPOTS[][2] = {
    {233, 80},  {140, 136}, {326, 136}, {112, 233},
    {354, 233}, {233, 378}, {150, 345}, {316, 345},
};

static inline uint32_t hash32(uint32_t x)
{
  x ^= x >> 16;
  x *= 0x7feb352du;
  x ^= x >> 15;
  x *= 0x846ca68bu;
  x ^= x >> 16;
  return x;
}

struct ZenDrop
{
  int16_t cx, cy; // 落点
  uint32_t t;     // 本循环内已过毫秒
  uint32_t seed;  // 本循环的伪随机种子（触须方向 / 长度用）
};

// 由 millis() 决定当前循环的落点和相位：整屏重绘和局部帧拿到的是同一滴墨
static ZenDrop zenDropAt(uint32_t ms)
{
  const uint32_t cycle = ms / ZEN_DROP_PERIOD_MS;
  const uint32_t seed = hash32(cycle * 2654435761u + 0x9E3779B9u);
  const uint32_t n = (uint32_t)(sizeof(ZEN_DROP_SPOTS) / sizeof(ZEN_DROP_SPOTS[0]));
  const uint32_t idx = (seed >> 8) % n;
  ZenDrop d;
  d.cx = ZEN_DROP_SPOTS[idx][0];
  d.cy = ZEN_DROP_SPOTS[idx][1];
  d.t = ms % ZEN_DROP_PERIOD_MS;
  d.seed = seed;
  return d;
}

static inline uint32_t zenDropLifeMs()
{
  return ZEN_DROP_HOLD_MS + ZEN_DROP_FADE_MS;
}

static inline float zsmooth(float a, float b, float x)
{
  float t = (x - a) / (b - a);
  if (t <= 0.0f)
    return 0.0f;
  if (t >= 1.0f)
    return 1.0f;
  return t * t * (3.0f - 2.0f * t);
}

// 在纸底上画当前墨滴：主墨斑 + 3 条随晕开伸出的「渗开」触须，边缘 smoothstep 柔和过渡，
// 再叠一点纸纤维噪点，模拟水墨在宣纸上晕染。墨色用 Z_INK，按墨量混到纸底上。
static void drawZenDrop(const CjkSurface &s, uint32_t ms)
{
  const ZenDrop d = zenDropAt(ms);
  if (d.t >= zenDropLifeMs())
    return;

  // 半径：前 4.2s 快速落下并摊开（easeOutCubic：墨滴一碰纸就迅速铺开，越往后越慢）
  float k = (float)d.t / (float)ZEN_DROP_SPREAD_MS;
  if (k > 1.0f)
    k = 1.0f;
  const float inv = 1.0f - k;
  const float rMain = 2.0f + (ZEN_DROP_RMAX - 2.0f) * (1.0f - inv * inv * inv);
  // 墨量：晕开时被纸纤维稀释（1 → 0.62），停住后整体淡出到 0
  float dens = 1.0f - 0.38f * k;
  dens *= 1.0f - zsmooth(0.0f, 1.0f,
                         ((float)d.t - (float)ZEN_DROP_HOLD_MS) / (float)ZEN_DROP_FADE_MS);
  if (dens <= 0.004f)
    return;

  // 触须：方向、长度由 seed 决定，随 k 长出来，伸出后仍落在 rMain 范围内
  float tdx[3], tdy[3], tr[3];
  for (int i = 0; i < 3; i++)
  {
    const uint32_t h = hash32(d.seed + (uint32_t)i * 0x9E3779B1u);
    const float ang = (float)(h & 0xFFu) * (6.2831853f / 256.0f);
    const float dist = rMain * (0.50f + 0.22f * (float)((h >> 8) & 0xFFu) / 255.0f);
    tdx[i] = sinf(ang) * dist;
    tdy[i] = -cosf(ang) * dist;
    tr[i] = rMain * (0.20f + 0.06f * (float)((h >> 16) & 0xFFu) / 255.0f) * k;
  }

  const int16_t pad = (int16_t)(ZEN_DROP_RMAX + 2.0f);
  int16_t x0 = (int16_t)(d.cx - pad), x1 = (int16_t)(d.cx + pad);
  int16_t y0 = (int16_t)(d.cy - pad), y1 = (int16_t)(d.cy + pad);
  if (x0 < 0)
    x0 = 0;
  if (y0 < 0)
    y0 = 0;
  if (x1 > (int16_t)(s.w - 1))
    x1 = (int16_t)(s.w - 1);
  if (y1 > (int16_t)(s.h - 1))
    y1 = (int16_t)(s.h - 1);

  for (int16_t py = y0; py <= y1; py++)
  {
    const float dy = (float)py + 0.5f - (float)d.cy;
    for (int16_t px = x0; px <= x1; px++)
    {
      const float dx = (float)px + 0.5f - (float)d.cx;
      // 主墨斑：中心实、边缘柔和
      float cov = 0.0f;
      const float sm = sqrtf(dx * dx + dy * dy) / rMain;
      if (sm < 1.0f)
        cov = 1.0f - zsmooth(0.30f, 1.0f, sm);
      // 触须：比主墨斑淡一点
      for (int i = 0; i < 3; i++)
      {
        if (tr[i] <= 0.5f)
          continue;
        const float tx = dx - tdx[i], ty = dy - tdy[i];
        const float ss = sqrtf(tx * tx + ty * ty) / tr[i];
        if (ss < 1.0f)
        {
          const float c2 = 0.72f * (1.0f - zsmooth(0.25f, 1.0f, ss));
          if (c2 > cov)
            cov = c2;
        }
      }
      if (cov <= 0.0f)
        continue;
      // 纸纤维噪点：让墨迹边缘带一点不规则的晕染感
      const uint32_t h2 = hash32((uint32_t)px * 73856093u ^ (uint32_t)py * 19349663u);
      const float fiber = 0.84f + 0.16f * (float)(h2 & 0xFFu) / 255.0f;
      const uint8_t a = (uint8_t)(cov * dens * fiber * 16.0f + 0.5f);
      if (a)
        cjkBlendPixel(s, px, py, Z_INK, a);
    }
  }
}

static void drawZenDate(const CjkSurface &s, const ClockNow &n, bool synced)
{
  if (synced)
  {
    char buf[48];
    snprintf(buf, sizeof(buf), "%d月%d日 %s", n.tm.tm_mon + 1, n.tm.tm_mday,
             WDAY_CN_FULL[wdayIdx(n.tm.tm_wday)]);
    drawCenteredInk(s, FONT_BODY, 142, Z_SUB, buf);
  }
  else
  {
    drawSyncHint(s, 142, Z_RED);
  }
}

static void drawZenTime(const CjkSurface &s, const ClockNow &n, bool synced)
{
  char buf[8];
  if (synced)
    snprintf(buf, sizeof(buf), "%02d:%02d", n.tm.tm_hour, n.tm.tm_min);
  else
    snprintf(buf, sizeof(buf), "--:--");
  drawCenteredInkDigits(s, FONT_SERIF, CX, 228, synced ? Z_INK : Z_MARK, buf);
}

static void drawZenSecDot(const CjkSurface &s, const ClockNow &n, bool synced)
{
  if (!synced)
    return;
  // 朱红秒点
  const float as = (float)n.tm.tm_sec * 6.0f * DEG2RAD_F;
  ui::fillDiscAA(s, CX + sinf(as) * 202.0f, CY - cosf(as) * 202.0f, 4.5f, Z_RED);
}

static void drawZenSeal(const CjkSurface &s)
{
  // 朱印「時」
  ui::fillRoundRectAA(s, (float)CX, 384.0f, 20.0f, 20.0f, 4.0f, Z_RED);
  drawCenteredInkAt(s, FONT_TITLE, CX, 384, Z_SEAL_TXT, "時");
}

static inline bool rectHit(int16_t x0, int16_t y0, int16_t x1, int16_t y1, int16_t ax0,
                           int16_t ay0, int16_t ax1, int16_t ay1)
{
  return !(x1 < ax0 || x0 > ax1 || y1 < ay0 || y0 > ay1);
}

// 墨滴区局部重绘：铺回纸底 → 画墨滴 → 把与这块区域相交的前景元素整幅重画一遍。
// 元素不裁剪，画到区域外的像素与原来完全一致，所以只需要推这块区域。
static void redrawZenDropRegion(const CjkSurface &s, const ClockNow &n, bool synced, Battery *bat,
                                int16_t x0, int16_t y0, int16_t x1, int16_t y1, uint32_t ms)
{
  ui::fillRect(s, x0, y0, (int16_t)(x1 - x0 + 1), (int16_t)(y1 - y0 + 1), Z_PAPER);
  if (synced)
    drawZenDrop(s, ms);

  // 毛笔水印「光阴」（光 170~296 × 94~230、阴 182~284 × 244~372）
  if (rectHit(x0, y0, x1, y1, 166, 90, 300, 232))
    drawCenteredInkAt(s, FONT_BRUSH, CX, 162, Z_WATER, "光");
  if (rectHit(x0, y0, x1, y1, 178, 242, 288, 376))
    drawCenteredInkAt(s, FONT_BRUSH, CX, 308, Z_WATER, "阴");
  // 顶部中文日期 / 等待校时
  if (rectHit(x0, y0, x1, y1, 120, 126, 346, 158))
    drawZenDate(s, n, synced);
  // 衬线大字时间
  if (rectHit(x0, y0, x1, y1, 70, 178, 396, 278))
    drawZenTime(s, n, synced);
  // 分隔线
  if (rectHit(x0, y0, x1, y1, 160, 299, 306, 305))
    ui::strokeLineAA(s, 165.0f, 302.0f, 301.0f, 302.0f, 1.0f, Z_RULE);
  // 朱红秒点（按当前秒重画）
  if (synced)
  {
    const float as = (float)n.tm.tm_sec * 6.0f * DEG2RAD_F;
    const float fdx = (float)CX + sinf(as) * 202.0f;
    const float fdy = (float)CY - cosf(as) * 202.0f;
    if (rectHit(x0, y0, x1, y1, (int16_t)(fdx - 7), (int16_t)(fdy - 7), (int16_t)(fdx + 7),
                (int16_t)(fdy + 7)))
      ui::fillDiscAA(s, fdx, fdy, 4.5f, Z_RED);
  }
  // 朱印「時」
  if (rectHit(x0, y0, x1, y1, 210, 361, 256, 407))
    drawZenSeal(s);
  // 电量
  if (rectHit(x0, y0, x1, y1, 170, 406, 296, 432))
    drawZenBattery(s, bat);
}

static void drawZen(const CjkSurface &s, const ClockNow &n, bool synced, Battery *bat)
{
  ui::fillRect(s, 0, 0, s.w, s.h, Z_PAPER);

  // 墨滴晕染动画：画在纸底上、垫在所有前景之下（未校时不画）
  if (synced)
    drawZenDrop(s, millis());

  ui::strokeCircleAA(s, CX, CY, 222.0f, 1.2f, Z_RIM);

  for (int i = 0; i < 12; i++)
  {
    const float a = (float)i * 30.0f * DEG2RAD_F;
    const bool major = (i % 3 == 0);
    ui::fillDiscAA(s, CX + sinf(a) * 214.0f, CY - cosf(a) * 214.0f, major ? 2.2f : 1.2f,
                   major ? Z_MARK : Z_MARK_MIN);
  }

  // 背景水印：毛笔书法「光阴」竖排居中（淡墨，垫在日期 / 时间之下）
  //   光 墨迹 94~230、阴 墨迹 244~372，两字整体以表盘中心 (CX, CY) 居中
  drawCenteredInkAt(s, FONT_BRUSH, CX, 162, Z_WATER, "光");
  drawCenteredInkAt(s, FONT_BRUSH, CX, 308, Z_WATER, "阴");

  drawZenDate(s, n, synced);
  drawZenTime(s, n, synced);
  ui::strokeLineAA(s, 165.0f, 302.0f, 301.0f, 302.0f, 1.0f, Z_RULE);
  drawZenSecDot(s, n, synced);
  drawZenSeal(s);
  drawZenBattery(s, bat);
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

// 底部电量：BAT [#####-----] 76%（终端风格的文本条，不用图形图标）
static void drawTerminalBattery(const CjkSurface &s, Battery *bat)
{
  const BattInfo b = readBatt(bat);
  const bool low = b.present && b.pct >= 0 && b.pct <= 15;
  const uint16_t lit = b.present ? (low ? COL_WARN : T_GREEN) : T_DIM;
  const uint16_t dim = T_DIM;

  int filled = 0;
  if (b.present && b.pct > 0)
    filled = (b.pct + 5) / 10;
  if (filled > 10)
    filled = 10;

  char pctBuf[8];
  if (b.present && b.pct >= 0)
    snprintf(pctBuf, sizeof(pctBuf), "%d%%", b.pct);
  else
    snprintf(pctBuf, sizeof(pctBuf), "--%%");

  const char *label = b.plugged ? "CHG" : "BAT";
  const int16_t gap = 6;
  const int16_t adv = (int16_t)cjkTextWidth(FONT_MONO, "0"); // 等宽字体：所有 ASCII 同宽
  const int16_t wLabel = trackedWidth(FONT_MONO, label, 1);
  const int16_t wPct = trackedWidth(FONT_MONO, pctBuf, 1);
  const int16_t wOpen = (int16_t)cjkTextWidth(FONT_MONO, "[");
  const int16_t wClose = (int16_t)cjkTextWidth(FONT_MONO, "]");
  const int16_t wBar = adv * 10;
  const int16_t total = wLabel + gap + wOpen + wBar + wClose + gap + wPct;
  int pen = CX - total / 2;

  // 统一墨迹行顶（样本覆盖标签 / 括号 / 填充格 / 数字 / 百分号的全部高度）
  int16_t top, bot;
  inkBounds(FONT_MONO, "BAT[#-] 0123456789%", top, bot);
  const int16_t yTop = (int16_t)(396 - (top + bot) / 2);

  drawGlyphsAt(s, FONT_MONO, (int16_t)pen, yTop, b.plugged ? lit : dim, label, 1);
  pen += wLabel + gap;
  drawGlyphsAt(s, FONT_MONO, (int16_t)pen, yTop, dim, "[", 1);
  pen += wOpen;
  for (int i = 0; i < 10; i++)
  {
    const CjkGlyph *g = cjkFind(FONT_MONO, (uint32_t)(i < filled ? '#' : '-'));
    if (!g)
      continue;
    cjkDrawGlyph(s, FONT_MONO, g, pen, yTop, i < filled ? lit : T_RIM);
    pen += g->adv;
  }
  drawGlyphsAt(s, FONT_MONO, (int16_t)pen, yTop, dim, "]", 1);
  pen += wClose + gap;
  drawGlyphsAt(s, FONT_MONO, (int16_t)pen, yTop, lit, pctBuf, 1);
}

static void drawTerminal(const CjkSurface &s, const ClockNow &n, bool synced, Battery *bat)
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
    // 光标：按整行墨迹宽度 / 高度定位在文本右侧，与文字垂直居中对齐
    if ((n.tm.tm_sec % 2) == 0)
    {
      const int16_t wLocal = trackedWidth(FONT_MONO, buf, 1);
      int16_t top, bot;
      inkBounds(FONT_MONO, buf, top, bot);
      const int16_t yTop = (int16_t)(358 - (top + bot) / 2);
      const int16_t cx0 = (int16_t)(CX + wLocal / 2 + 4);
      ui::fillRect(s, cx0, (int16_t)(yTop + top), 5, (int16_t)(bot - top), T_GREEN);
    }
  }
  else
  {
    drawCenteredInk(s, FONT_MONO, 328, COL_WARN, "WAITING TIME SYNC");
    drawTracked(s, FONT_MONO, CX, 358, T_DIM, "LOCAL --:--:--", 1);
  }

  drawTerminalBattery(s, bat);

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

// 星点闪烁：位置 / 半径 / 基础不透明度沿用固定公式（不随机），
// 每颗星叠加各自的初相与角速度做正弦明暗呼吸。整屏重绘时先把星点所在
// 小方块的「底色 + 前景」快照下来，再只叠在仍为底色的像素上（保持星星在
// 轨道 / 文字 / 电量后面的层次）；两次整屏之间按帧恢复快照 → 重画星星 →
// 只推小方块，实现局部刷新。
static const uint32_t CELESTIAL_FRAME_MS = 80; // 星星闪烁帧间隔（~12fps）
static const int CEL_STAR_MAX = 64;
static const int CEL_STAR_BOX_W = 8; // 单颗星最大脏区 8x8

struct CelestialStar
{
  float x, y, r, op;
  float phase;
  float speed;
  float amp;
  int16_t x0, y0;
  uint8_t w, h;
  bool snapValid;
};

static CelestialStar sCelStars[CEL_STAR_MAX];
static uint16_t sCelSnap[CEL_STAR_MAX][CEL_STAR_BOX_W * CEL_STAR_BOX_W];
static uint8_t sCelLastCov[CEL_STAR_MAX];
static int sCelStarCount = -1; // -1 未初始化

static void initCelestialStars()
{
  if (sCelStarCount >= 0)
    return;
  int n = 0;
  for (int i = 0; i < 90 && n < CEL_STAR_MAX; i++)
  {
    const float x = fmodf((float)i * 137.508f + 23.0f, 466.0f);
    const float y = fmodf((float)i * 89.13f + 41.0f, 466.0f);
    const float dx = x - CX, dy = y - CY;
    const float dist = sqrtf(dx * dx + dy * dy);
    if (dist < 128.0f || dist > 224.0f)
      continue;
    CelestialStar &st = sCelStars[n];
    st.x = x;
    st.y = y;
    st.r = 0.6f + (float)((i * 7) % 10) / 8.0f;
    st.op = 0.25f + (float)((i * 13) % 10) / 16.0f;
    st.phase = (float)i * 2.39996323f;                // 黄金角分散初相
    st.speed = 0.9f + (float)((i * 11) % 10) * 0.16f; // 0.90 ~ 2.34 rad/s
    st.amp = 0.40f + (float)((i * 17) % 10) * 0.045f; // 0.40 ~ 0.80 明暗幅度
    st.x0 = (int16_t)floorf(x - st.r - 1.0f);
    st.y0 = (int16_t)floorf(y - st.r - 1.0f);
    st.w = (uint8_t)((int16_t)ceilf(x + st.r + 1.0f) - st.x0 + 1);
    st.h = (uint8_t)((int16_t)ceilf(y + st.r + 1.0f) - st.y0 + 1);
    st.snapValid = false;
    n++;
  }
  sCelStarCount = n;
}

// 当前时刻该星的 1/16 不透明度：基础值按正弦在 (1 - amp) ~ (1 + 0.4*amp) 间呼吸
static uint8_t celestialStarCov(const CelestialStar &st, uint32_t ms)
{
  const float t = (float)ms * 0.001f;
  const float k = 0.5f + 0.5f * sinf(t * st.speed + st.phase);
  float op = st.op * (1.0f - st.amp + st.amp * 1.4f * k);
  if (op > 1.0f)
    op = 1.0f;
  else if (op < 0.0f)
    op = 0.0f;
  uint8_t cov = (uint8_t)(op * 16.0f + 0.5f);
  if (cov > 16)
    cov = 16;
  return cov;
}

// 快照星点方块的当前像素（整屏重绘时，前景已经画完、星点还没画）
static void captureCelestialStar(const CjkSurface &s, const CelestialStar &st, int idx)
{
  uint16_t *snap = sCelSnap[idx];
  for (uint8_t row = 0; row < st.h; row++)
  {
    const int16_t py = (int16_t)(st.y0 + row);
    for (uint8_t col = 0; col < st.w; col++)
    {
      const int16_t px = (int16_t)(st.x0 + col);
      uint16_t v = C_BG;
      if (s.fb && px >= 0 && py >= 0 && px < s.w && py < s.h)
        v = s.fb[(size_t)py * s.w + px];
      snap[(int)row * CEL_STAR_BOX_W + col] = v;
    }
  }
}

// 画一颗星（restoreBg=true 时先用快照把方块还原成底色 / 前景再叠星星）
static void drawCelestialStar(const CjkSurface &s, const CelestialStar &st, int idx,
                              uint8_t cov, bool restoreBg)
{
  const uint16_t col = ui::mix565(C_BG, C_STAR, cov);
  const float edge = st.r + 0.5f;
  const float edge2 = edge * edge;
  const uint16_t *snap = sCelSnap[idx];
  const bool hasFb = (s.fb != nullptr);
  for (uint8_t row = 0; row < st.h; row++)
  {
    const int16_t py = (int16_t)(st.y0 + row);
    const float dy = (float)py + 0.5f - st.y;
    for (uint8_t colI = 0; colI < st.w; colI++)
    {
      const int16_t px = (int16_t)(st.x0 + colI);
      if (hasFb)
      {
        const uint16_t bg = snap[(int)row * CEL_STAR_BOX_W + colI];
        if (bg != C_BG)
          continue; // 被轨道 / 文字 / 电量等前景遮挡，保留前景
        if (restoreBg)
          s.fb[(size_t)py * s.w + px] = bg;
      }
      const float dx = (float)px + 0.5f - st.x;
      const float d2 = dx * dx + dy * dy;
      if (d2 > edge2)
        continue;
      cjkBlendPixel(s, px, py, col, ui::coverage(st.r - sqrtf(d2)));
    }
  }
}

// 局部帧：只重画亮度有变化的星点小方块并推屏
static void updateCelestialStars(const CjkSurface &s, uint32_t ms)
{
  for (int i = 0; i < sCelStarCount; i++)
  {
    CelestialStar &st = sCelStars[i];
    if (!st.snapValid)
      continue;
    const uint8_t cov = celestialStarCov(st, ms);
    if (cov == sCelLastCov[i])
      continue;
    sCelLastCov[i] = cov;
    drawCelestialStar(s, st, i, cov, true);
    screen::push(st.x0, st.y0, st.w, st.h);
  }
}

// 底部电量：蓝灰描边图标 + 等宽百分比（充电金色 / 低电琥珀）
static void drawCelestialBattery(const CjkSurface &s, Battery *bat)
{
  const BattInfo b = readBatt(bat);
  const uint16_t col = battColor(b, C_LABEL, C_GOLD, COL_WARN, C_RING_BASE);
  drawBattRowMono(s, b, CX, 392, 14.0f, 8.0f, 4.0f, 1.8f, 0.8f, col, C_TEXT, 2);
}

static void drawCelestial(const CjkSurface &s, const ClockNow &n, bool synced, Battery *bat)
{
  ui::fillRect(s, 0, 0, s.w, s.h, C_BG);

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

  drawCelestialBattery(s, bat);

  // 星点：固定公式分布，按各自相位做闪烁；整屏重绘时先快照再叠到底色像素上
  initCelestialStars();
  const uint32_t ms = millis();
  for (int i = 0; i < sCelStarCount; i++)
  {
    CelestialStar &st = sCelStars[i];
    captureCelestialStar(s, st, i);
    st.snapValid = true;
    const uint8_t cov = celestialStarCov(st, ms);
    sCelLastCov[i] = cov;
    drawCelestialStar(s, st, i, cov, false);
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

// 内圈电量：小号电池图标 + 百分比（充电青色、低电琥珀、常态灰色）
static void drawOrbitalBattery(const CjkSurface &s, Battery *bat, int16_t cy)
{
  const BattInfo b = readBatt(bat);
  const uint16_t col = battColor(b, O_DIM, O_ACCENT, COL_WARN, O_RIM);

  char buf[8];
  const bool showText = b.present && b.pct >= 0;
  int16_t textW = 0;
  if (showText)
  {
    snprintf(buf, sizeof(buf), "%d%%", b.pct);
    textW = (int16_t)cjkTextWidth(FONT_BODY, buf);
  }

  // 图标主体 30×18、圆角 4.5、描边 2；图标在左、百分比在右，整体居中
  const float halfW = 15.0f, halfH = 9.0f, radius = 4.5f, border = 2.0f;
  const float gap = showText ? 8.0f : 0.0f;
  const float iconW = 2.0f * halfW + 3.0f;
  const float left = (float)CX - (iconW + gap + (float)textW) * 0.5f;

  drawBattGlyph(s, left + halfW, (float)cy, halfW, halfH, radius, border, col, b.plugged, b.pct,
                1.0f, O_TEXT);

  if (showText)
  {
    int16_t top, bot;
    inkBounds(FONT_BODY, buf, top, bot);
    cjkDrawText(s, (int16_t)(left + iconW + gap), (int16_t)(cy - (top + bot) / 2), FONT_BODY, col,
                buf);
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
// 风格 7：动森小岛
// ============================================================

static float acQuadY(float x, float x0, float y0, float cx, float cy, float x1, float y1)
{
  float lo = 0.0f, hi = 1.0f;
  for (int i = 0; i < 18; i++)
  {
    const float t = (lo + hi) * 0.5f;
    const float it = 1.0f - t;
    const float xt = it * it * x0 + 2.0f * it * t * cx + t * t * x1;
    if (xt < x)
      lo = t;
    else
      hi = t;
  }
  const float t = (lo + hi) * 0.5f;
  const float it = 1.0f - t;
  return it * it * y0 + 2.0f * it * t * cy + t * t * y1;
}

static inline uint16_t acSkyColor(float y)
{
  float t = y / (0.66f * (float)SCREEN_H);
  if (t < 0.0f)
    t = 0.0f;
  else if (t > 1.0f)
    t = 1.0f;
  return lerp565(AC_SKY_TOP, AC_SKY_BOT, t);
}

static void acFillSky(const CjkSurface &s)
{
  for (int16_t y = 0; y < s.h; y++)
    ui::fillRect(s, 0, y, s.w, 1, acSkyColor((float)y + 0.5f));
}

// 竖向填充一列（y0..y1 之间，带上下边缘覆盖率抗锯齿）
static void acFillSpan(const CjkSurface &s, int16_t x, float y0, float y1, uint16_t color)
{
  if (x < 0 || x >= s.w || y1 <= y0)
    return;
  int16_t ya = (int16_t)floorf(y0);
  int16_t yb = (int16_t)floorf(y1 - 0.001f);
  if (ya < 0)
    ya = 0;
  if (yb > (int16_t)(s.h - 1))
    yb = (int16_t)(s.h - 1);
  for (int16_t y = ya; y <= yb; y++)
  {
    const float py = (float)y + 0.5f;
    const float d = fminf(py - y0, y1 - py);
    const uint8_t cov = ui::coverage(d);
    if (cov)
      cjkBlendPixel(s, x, y, color, cov);
  }
}

static void acStrokeQuad(const CjkSurface &s, float x0, float y0, float cx, float cy, float x1,
                         float y1, float width, uint16_t color, int segs)
{
  float px = x0, py = y0;
  for (int i = 1; i <= segs; i++)
  {
    const float t = (float)i / (float)segs;
    const float it = 1.0f - t;
    const float nx = it * it * x0 + 2.0f * it * t * cx + t * t * x1;
    const float ny = it * it * y0 + 2.0f * it * t * cy + t * t * y1;
    ui::strokeLineAA(s, px, py, nx, ny, width, color);
    px = nx;
    py = ny;
  }
}

// 圆角矩形描边路径上的点（d 为沿周长从左上角直边起点开始的距离）
static void acRrPoint(float cx, float cy, float hw, float hh, float r, float d, float &ox,
                      float &oy)
{
  const float top = 2.0f * (hw - r);
  const float side = 2.0f * (hh - r);
  const float arc = CLK_PI * 0.5f * r;
  if (d < top)
  {
    ox = cx - hw + r + d;
    oy = cy - hh;
    return;
  }
  d -= top;
  if (d < arc)
  {
    const float a = -CLK_PI * 0.5f + (d / arc) * (CLK_PI * 0.5f);
    ox = cx + hw - r + cosf(a) * r;
    oy = cy - hh + r + sinf(a) * r;
    return;
  }
  d -= arc;
  if (d < side)
  {
    ox = cx + hw;
    oy = cy - hh + r + d;
    return;
  }
  d -= side;
  if (d < arc)
  {
    const float a = (d / arc) * (CLK_PI * 0.5f);
    ox = cx + hw - r + cosf(a) * r;
    oy = cy + hh - r + sinf(a) * r;
    return;
  }
  d -= arc;
  if (d < top)
  {
    ox = cx + hw - r - d;
    oy = cy + hh;
    return;
  }
  d -= top;
  if (d < arc)
  {
    const float a = CLK_PI * 0.5f + (d / arc) * (CLK_PI * 0.5f);
    ox = cx - hw + r + cosf(a) * r;
    oy = cy + hh - r + sinf(a) * r;
    return;
  }
  d -= arc;
  if (d < side)
  {
    ox = cx - hw;
    oy = cy + hh - r - d;
    return;
  }
  d -= side;
  if (d < arc)
  {
    const float a = CLK_PI + (d / arc) * (CLK_PI * 0.5f);
    ox = cx - hw + r + cosf(a) * r;
    oy = cy - hh + r + sinf(a) * r;
    return;
  }
  ox = cx - hw + r;
  oy = cy - hh;
}

// 虚线圆角矩形描边（和纸木牌内圈装饰）
static void acStrokeDashedRR(const CjkSurface &s, float cx, float cy, float hw, float hh, float r,
                             float width, float dash, float gap, uint16_t color)
{
  const float perim = 4.0f * (hw - r) + 4.0f * (hh - r) + 2.0f * CLK_PI * r;
  const float step = dash + gap;
  for (float start = 0.0f; start < perim; start += step)
  {
    const float end = fminf(start + dash, perim);
    int segs = (int)ceilf((end - start) / 2.0f);
    if (segs < 1)
      segs = 1;
    float px0, py0;
    acRrPoint(cx, cy, hw, hh, r, start, px0, py0);
    for (int i = 1; i <= segs; i++)
    {
      const float d = start + (end - start) * (float)i / (float)segs;
      float px1, py1;
      acRrPoint(cx, cy, hw, hh, r, d, px1, py1);
      ui::strokeLineAA(s, px0, py0, px1, py1, width, color);
      px0 = px1;
      py0 = py1;
    }
  }
}

// 带透明度的圆角矩形填充（木牌投影）
static void acFillRoundRectAlpha(const CjkSurface &s, float cx, float cy, float hw, float hh,
                                 float r, uint16_t color, uint8_t cov16)
{
  const int16_t xa = (int16_t)floorf(cx - hw - 1.0f), xb = (int16_t)ceilf(cx + hw + 1.0f);
  const int16_t ya = (int16_t)floorf(cy - hh - 1.0f), yb = (int16_t)ceilf(cy + hh + 1.0f);
  for (int16_t y = ya; y <= yb; y++)
  {
    for (int16_t x = xa; x <= xb; x++)
    {
      const float d = ui::roundRectDist((float)x + 0.5f, (float)y + 0.5f, cx, cy, hw, hh, r);
      if (d <= -0.5f)
        continue;
      const uint8_t cov = (uint8_t)(((int)ui::coverage(d) * (int)cov16 + 8) >> 4);
      if (cov)
        cjkBlendPixel(s, x, y, color, cov);
    }
  }
}

static void acFillEllipse(const CjkSurface &s, float cx, float cy, float rx, float ry, float rot,
                          uint16_t color)
{
  if (rx <= 0.0f || ry <= 0.0f)
    return;
  const float ca = cosf(rot), sa = sinf(rot);
  const float ex = sqrtf((rx * ca) * (rx * ca) + (ry * sa) * (ry * sa)) + 1.0f;
  const float ey = sqrtf((rx * sa) * (rx * sa) + (ry * ca) * (ry * ca)) + 1.0f;
  int16_t x0 = ui::imax((int16_t)floorf(cx - ex), 0);
  int16_t x1 = ui::imin((int16_t)ceilf(cx + ex), (int16_t)(s.w - 1));
  int16_t y0 = ui::imax((int16_t)floorf(cy - ey), 0);
  int16_t y1 = ui::imin((int16_t)ceilf(cy + ey), (int16_t)(s.h - 1));
  for (int16_t y = y0; y <= y1; y++)
  {
    const float dy = (float)y + 0.5f - cy;
    for (int16_t x = x0; x <= x1; x++)
    {
      const float dx = (float)x + 0.5f - cx;
      const float lx = dx * ca + dy * sa;
      const float ly = -dx * sa + dy * ca;
      const float qx = lx / rx, qy = ly / ry;
      const float q = sqrtf(qx * qx + qy * qy);
      if (q >= 1.0f + 1.0f / fminf(rx, ry))
        continue;
      const float gx = qx / rx, gy = qy / ry;
      const float grad = sqrtf(gx * gx + gy * gy);
      if (grad < 1e-6f)
        continue;
      const float d = (1.0f - q) / grad;
      cjkBlendPixel(s, x, y, color, ui::coverage(d));
    }
  }
}

static void acLeaf(const CjkSurface &s, float x, float y, float len, float angDeg, uint16_t c,
                   uint16_t veinC)
{
  const float a = angDeg * DEG2RAD_F;
  const float ca = cosf(a), sa = sinf(a);
  const float hw = len * 0.45f;
  const float cxs[4] = {0.0f, len, len, 0.0f};
  const float cys[4] = {-hw, -hw, hw, hw};
  float minx = 1e9f, maxx = -1e9f, miny = 1e9f, maxy = -1e9f;
  for (int i = 0; i < 4; i++)
  {
    const float px = x + cxs[i] * ca - cys[i] * sa;
    const float py = y + cxs[i] * sa + cys[i] * ca;
    if (px < minx) minx = px;
    if (px > maxx) maxx = px;
    if (py < miny) miny = py;
    if (py > maxy) maxy = py;
  }
  int16_t x0 = ui::imax((int16_t)floorf(minx - 1.0f), 0);
  int16_t x1 = ui::imin((int16_t)ceilf(maxx + 1.0f), (int16_t)(s.w - 1));
  int16_t y0 = ui::imax((int16_t)floorf(miny - 1.0f), 0);
  int16_t y1 = ui::imin((int16_t)ceilf(maxy + 1.0f), (int16_t)(s.h - 1));
  for (int16_t py = y0; py <= y1; py++)
  {
    const float dy = (float)py + 0.5f - y;
    for (int16_t px = x0; px <= x1; px++)
    {
      const float dx = (float)px + 0.5f - x;
      const float lx = dx * ca + dy * sa;
      const float ly = -dx * sa + dy * ca;
      const float t = lx / len;
      if (t <= 0.0f || t >= 1.0f)
        continue;
      const float half = len * 0.33f * sinf(CLK_PI * t);
      const float d = half - fabsf(ly);
      if (d <= -0.5f)
        continue;
      cjkBlendPixel(s, px, py, c, ui::coverage(d));
    }
  }
  if (veinC != 0)
  {
    const float w = fmaxf(1.2f, len * 0.07f);
    ui::strokeLineAA(s, x + 0.12f * len * ca, y + 0.12f * len * sa, x + 0.82f * len * ca,
                     y + 0.82f * len * sa, w, veinC);
  }
}

static void acFlower(const CjkSurface &s, float cx, float cy, float r, uint16_t petalC,
                     uint16_t centerC)
{
  for (int i = 0; i < 5; i++)
  {
    const float a = (float)i * 72.0f * DEG2RAD_F - CLK_PI * 0.5f;
    ui::fillDiscAA(s, cx + cosf(a) * r, cy + sinf(a) * r, r * 0.72f, petalC);
  }
  ui::fillDiscAA(s, cx, cy, r * 0.55f, centerC);
}

static void acCloud(const CjkSurface &s, float cx, float cy, float sc)
{
  ui::fillDiscAA(s, cx, cy, 15.0f * sc, AC_CLOUD);
  ui::fillDiscAA(s, cx - 16.0f * sc, cy + 5.0f * sc, 10.0f * sc, AC_CLOUD);
  ui::fillDiscAA(s, cx + 17.0f * sc, cy + 4.0f * sc, 11.0f * sc, AC_CLOUD);
  ui::fillDiscAA(s, cx - 6.0f * sc, cy - 8.0f * sc, 12.0f * sc, AC_CLOUD);
  ui::fillRoundRectAA(s, cx, cy + 6.0f * sc, 25.0f * sc, 9.0f * sc, 9.0f * sc, AC_CLOUD);
}

static void acSun(const CjkSurface &s, float cx, float cy, float r)
{
  for (int i = 0; i < 8; i++)
  {
    const float a = (float)i * 45.0f * DEG2RAD_F;
    const float sn = sinf(a), cs = cosf(a);
    ui::strokeLineAA(s, cx + sn * (r + 5.0f), cy - cs * (r + 5.0f), cx + sn * (r + 11.0f),
                     cy - cs * (r + 11.0f), 3.2f, AC_SUN_LIGHT);
  }
  ui::fillDiscAA(s, cx, cy, r, AC_SUN);
  // 眯眼（向上弯的弧）与微笑（canvas 角度 +90° 换算成 12 点顺时针）
  ui::strokeArcAA(s, cx - 8.0f, cy - 1.0f, 4.2f, 2.4f, 291.6f, 136.8f, AC_SUN_FACE);
  ui::strokeArcAA(s, cx + 8.0f, cy - 1.0f, 4.2f, 2.4f, 291.6f, 136.8f, AC_SUN_FACE);
  ui::strokeArcAA(s, cx, cy + 3.0f, 5.5f, 2.4f, 122.4f, 115.2f, AC_SUN_FACE);
  ui::fillDiscAA(s, cx - 14.0f, cy + 5.0f, 3.6f, AC_BLUSH);
  ui::fillDiscAA(s, cx + 14.0f, cy + 5.0f, 3.6f, AC_BLUSH);
}

static float acHillTopDark(float x)
{
  if (x < 233.0f)
    return acQuadY(x, -10.0f, 356.0f, 120.0f, 304.0f, 233.0f, 314.0f);
  return acQuadY(x, 233.0f, 314.0f, 346.0f, 304.0f, 476.0f, 356.0f);
}

static float acHillTop(float x)
{
  if (x < 233.0f)
    return acQuadY(x, -10.0f, 376.0f, 110.0f, 334.0f, 233.0f, 342.0f);
  return acQuadY(x, 233.0f, 342.0f, 356.0f, 334.0f, 476.0f, 376.0f);
}

static float acHillBottom(float x)
{
  if (x < 233.0f)
    return acQuadY(x, -10.0f, 376.0f, 110.0f, 350.0f, 233.0f, 358.0f);
  return acQuadY(x, 233.0f, 358.0f, 356.0f, 350.0f, 476.0f, 376.0f);
}

static void acHill(const CjkSurface &s)
{
  for (int16_t x = 0; x < s.w; x++)
    acFillSpan(s, x, acHillTopDark((float)x), (float)s.h, AC_HILL_DARK);
  for (int16_t x = 0; x < s.w; x++)
    acFillSpan(s, x, acHillTop((float)x), (float)s.h, AC_HILL);
  for (int16_t x = 0; x < s.w; x++)
    acFillSpan(s, x, acHillTop((float)x), acHillBottom((float)x), AC_HILL_LIGHT);
}

static void acTuft(const CjkSurface &s, float x, float y, uint16_t c)
{
  ui::strokeLineAA(s, x, y, x - 4.0f, y - 8.0f, 2.0f, c);
  ui::strokeLineAA(s, x, y, x, y - 10.0f, 2.0f, c);
  ui::strokeLineAA(s, x, y, x + 4.0f, y - 8.0f, 2.0f, c);
}

static void acTree(const CjkSurface &s, float cx, float baseY)
{
  ui::fillRoundRectAA(s, cx, baseY - 14.0f, 6.0f, 15.0f, 4.0f, AC_WOOD_DARK);
  ui::fillDiscAA(s, cx - 16.0f, baseY - 40.0f, 17.0f, AC_LEAF_DARK);
  ui::fillDiscAA(s, cx + 16.0f, baseY - 40.0f, 17.0f, AC_LEAF_DARK);
  ui::fillDiscAA(s, cx, baseY - 52.0f, 23.0f, AC_LEAF);
  ui::fillDiscAA(s, cx - 14.0f, baseY - 40.0f, 15.0f, AC_LEAF);
  ui::fillDiscAA(s, cx + 14.0f, baseY - 40.0f, 15.0f, AC_LEAF);
  ui::fillDiscAA(s, cx, baseY - 38.0f, 18.0f, AC_LEAF);
  ui::fillDiscAA(s, cx - 7.0f, baseY - 60.0f, 8.0f, AC_HILL_LIGHT);
  ui::fillDiscAA(s, cx + 8.0f, baseY - 44.0f, 3.2f, AC_PINK);
  ui::fillDiscAA(s, cx - 10.0f, baseY - 34.0f, 3.2f, AC_RED);
}

static void acHouse(const CjkSurface &s, float cx, float baseY)
{
  // 烟囱
  ui::fillRoundRectAA(s, cx + 13.0f, baseY - 43.0f, 4.5f, 11.0f, 2.0f, AC_HOUSE);
  ui::strokeRoundRectAA(s, cx + 13.0f, baseY - 43.0f, 4.5f, 11.0f, 2.0f, 2.4f, AC_WOOD_DARK);
  ui::fillRoundRectAA(s, cx + 13.0f, baseY - 51.0f, 7.0f, 3.0f, 1.5f, AC_ROOF_DARK);

  // 炊烟
  ui::fillDiscAA(s, cx + 14.0f, baseY - 58.0f, 3.2f, AC_CLOUD);
  ui::fillDiscAA(s, cx + 18.0f, baseY - 66.0f, 4.2f, AC_CLOUD);

  // 奶油墙体
  ui::fillRoundRectAA(s, cx, baseY - 12.0f, 21.0f, 15.0f, 6.0f, AC_HOUSE);
  ui::strokeRoundRectAA(s, cx, baseY - 12.0f, 21.0f, 15.0f, 6.0f, 2.8f, AC_WOOD_DARK);

  // 圆润人字屋顶：逐列填充 + 曲线描边
  const int16_t xa = (int16_t)floorf(cx - 28.0f), xb = (int16_t)ceilf(cx + 28.0f);
  for (int16_t x = xa; x <= xb; x++)
  {
    float yRoof;
    if ((float)x < cx)
      yRoof = acQuadY((float)x, cx - 28.0f, baseY - 19.0f, cx - 20.0f, baseY - 37.0f, cx,
                      baseY - 45.0f);
    else
      yRoof = acQuadY((float)x, cx, baseY - 45.0f, cx + 20.0f, baseY - 37.0f, cx + 28.0f,
                      baseY - 19.0f);
    acFillSpan(s, x, yRoof, baseY - 19.0f, AC_ROOF);
  }
  acStrokeQuad(s, cx - 28.0f, baseY - 19.0f, cx - 20.0f, baseY - 37.0f, cx, baseY - 45.0f, 2.6f,
               AC_WOOD_DARK, 10);
  acStrokeQuad(s, cx, baseY - 45.0f, cx + 20.0f, baseY - 37.0f, cx + 28.0f, baseY - 19.0f, 2.6f,
               AC_WOOD_DARK, 10);
  ui::strokeLineAA(s, cx - 28.0f, baseY - 19.0f, cx + 28.0f, baseY - 19.0f, 2.6f, AC_WOOD_DARK);
  acStrokeQuad(s, cx - 17.0f, baseY - 25.0f, cx - 12.0f, baseY - 35.0f, cx - 2.0f, baseY - 40.0f,
               2.4f, AC_ROOF_LIGHT, 8);

  // 阁楼小圆窗
  ui::fillDiscAA(s, cx, baseY - 30.0f, 4.2f, AC_YELLOW);
  ui::strokeCircleAA(s, (int16_t)cx, (int16_t)(baseY - 30.0f), 4.2f, 1.8f, AC_WOOD_DARK);
  ui::strokeLineAA(s, cx - 4.2f, baseY - 30.0f, cx + 4.2f, baseY - 30.0f, 1.2f, AC_WOOD_DARK);
  ui::strokeLineAA(s, cx, baseY - 34.2f, cx, baseY - 25.8f, 1.2f, AC_WOOD_DARK);

  // 拱门 + 门把手
  ui::fillRoundRectAA(s, cx - 9.0f, baseY - 5.0f, 6.0f, 8.0f, 5.0f, AC_WOOD);
  ui::strokeRoundRectAA(s, cx - 9.0f, baseY - 5.0f, 6.0f, 8.0f, 5.0f, 2.0f, AC_WOOD_DARK);
  ui::fillDiscAA(s, cx - 5.5f, baseY - 4.0f, 1.3f, AC_YELLOW);

  // 圆窗 + 花箱
  ui::fillDiscAA(s, cx + 10.0f, baseY - 12.0f, 5.0f, AC_YELLOW);
  ui::strokeCircleAA(s, (int16_t)(cx + 10.0f), (int16_t)(baseY - 12.0f), 5.0f, 2.0f, AC_WOOD_DARK);
  ui::strokeLineAA(s, cx + 5.0f, baseY - 12.0f, cx + 15.0f, baseY - 12.0f, 1.3f, AC_WOOD_DARK);
  ui::strokeLineAA(s, cx + 10.0f, baseY - 17.0f, cx + 10.0f, baseY - 7.0f, 1.3f, AC_WOOD_DARK);
  ui::fillRoundRectAA(s, cx + 10.0f, baseY - 4.5f, 7.0f, 2.2f, 1.5f, AC_WOOD);
  ui::fillDiscAA(s, cx + 7.5f, baseY - 6.5f, 1.5f, AC_PINK);
  ui::fillDiscAA(s, cx + 12.5f, baseY - 6.5f, 1.5f, AC_PINK);

  // 屋旁小灌木
  ui::fillDiscAA(s, cx - 25.0f, baseY + 1.0f, 6.0f, AC_LEAF_DARK);
  ui::fillDiscAA(s, cx - 28.0f, baseY + 2.0f, 4.5f, AC_LEAF);
  ui::fillDiscAA(s, cx - 22.0f, baseY + 2.0f, 5.0f, AC_LEAF);
  ui::fillDiscAA(s, cx - 27.0f, baseY - 1.0f, 1.6f, AC_YELLOW);
}

static void acButterfly(const CjkSurface &s, float cx, float cy, float t)
{
  const float flap = 0.35f + 0.65f * fabsf(sinf(t * 5.5f));
  const float rot = sinf(t * 0.9f) * 0.25f;
  const float ca = cosf(rot), sa = sinf(rot);
  // 四片翅膀（局部坐标旋转到屏幕）
  const float lx[4] = {-5.0f * flap, 5.0f * flap, -3.5f * flap, 3.5f * flap};
  const float ly[4] = {-3.0f, -3.0f, 4.0f, 4.0f};
  const float rx[4] = {6.0f * flap, 6.0f * flap, 4.0f * flap, 4.0f * flap};
  const float ry[4] = {5.0f, 5.0f, 3.4f, 3.4f};
  const float wr[4] = {-0.5f, 0.5f, 0.4f, -0.4f};
  for (int i = 0; i < 4; i++)
  {
    const float px = cx + lx[i] * ca - ly[i] * sa;
    const float py = cy + lx[i] * sa + ly[i] * ca;
    acFillEllipse(s, px, py, rx[i], ry[i], rot + wr[i], AC_PINK);
  }
  acFillEllipse(s, cx, cy, 1.6f, 5.0f, rot, AC_BROWN);
}

// 底部奶油电量牌
static void acBattery(const CjkSurface &s, Battery *bat)
{
  const BattInfo b = readBatt(bat);
  const uint16_t col = battColor(b, AC_BROWN, AC_ORANGE, COL_WARN, AC_BROWN_DIM);
  acFillRoundRectAlpha(s, (float)CX, 358.0f, 62.0f, 18.0f, 18.0f, AC_SHADOW, 3);
  ui::fillRoundRectAA(s, (float)CX, 354.0f, 62.0f, 18.0f, 18.0f, AC_CREAM);
  ui::strokeRoundRectAA(s, (float)CX, 354.0f, 62.0f, 18.0f, 18.0f, 4.0f, AC_WOOD_DARK);

  const bool showText = b.present && b.pct >= 0;
  char buf[8];
  int16_t textW = 0;
  if (showText)
  {
    snprintf(buf, sizeof(buf), "%d%%", b.pct);
    textW = trackedWidth(FONT_AC_SMALL, buf, 0);
  }
  const float gap = showText ? 8.0f : 0.0f;
  const float iconW = 11.0f * 2.0f + 3.0f;
  const float left = (float)CX - (iconW + gap + (float)textW) * 0.5f;
  drawBattGlyph(s, left + 11.0f, 354.0f, 11.0f, 7.0f, 3.5f, 1.8f, col, b.plugged, b.pct, 0.7f,
                AC_YELLOW);
  if (showText)
  {
    int16_t top, bot;
    inkBounds(FONT_AC_SMALL, buf, top, bot);
    cjkDrawText(s, (int16_t)(left + iconW + gap), (int16_t)(354.0f - (float)(top + bot) * 0.5f),
                FONT_AC_SMALL, col, buf);
  }
}

static bool sAcButterValid = false;
static bool sAcDotValid = false;
static float sAcButterX = 0.0f, sAcButterY = 0.0f;
static float sAcDotX = 0.0f, sAcDotY = 0.0f;

static void acDrawSecDot(const CjkSurface &s, float mx, float my)
{
  ui::fillDiscAA(s, mx, my, 7.2f, AC_BROWN);
  ui::fillDiscAA(s, mx, my, 5.4f, AC_ORANGE);
  ui::fillDiscAA(s, mx - 1.7f, my - 1.8f, 1.6f, AC_CREAM);
}

static void drawAnimalCrossing(const CjkSurface &s, const ClockNow &n, bool synced, Battery *bat)
{
  acFillSky(s);
  acSun(s, 104.0f, 130.0f, 22.0f);
  acCloud(s, 352.0f, 132.0f, 1.0f);
  acCloud(s, 374.0f, 190.0f, 0.55f);
  acHill(s);

  acFlower(s, 186.0f, 388.0f, 4.2f, AC_PINK, AC_YELLOW);
  acFlower(s, 288.0f, 392.0f, 4.2f, AC_CLOUD, AC_YELLOW);
  acFlower(s, 206.0f, 412.0f, 3.6f, AC_YELLOW, AC_ORANGE);
  acFlower(s, 268.0f, 414.0f, 3.6f, AC_PINK, AC_YELLOW);
  acTuft(s, 168.0f, 400.0f, AC_HILL_DARK);
  acTuft(s, 300.0f, 402.0f, AC_HILL_DARK);
  acTuft(s, 233.0f, 412.0f, AC_HILL_DARK);
  acTuft(s, 188.0f, 428.0f, AC_HILL_DARK);
  acTuft(s, 280.0f, 430.0f, AC_HILL_DARK);

  acTree(s, 136.0f, 392.0f);
  acHouse(s, 318.0f, 392.0f);

  // 日期小牌
  acFillRoundRectAlpha(s, (float)CX, 114.0f, 92.0f, 20.0f, 20.0f, AC_SHADOW, 3);
  ui::fillRoundRectAA(s, (float)CX, 110.0f, 92.0f, 20.0f, 20.0f, AC_CREAM);
  ui::strokeRoundRectAA(s, (float)CX, 110.0f, 92.0f, 20.0f, 20.0f, 4.0f, AC_WOOD_DARK);
  char dateBuf[40];
  snprintf(dateBuf, sizeof(dateBuf), "%d月%d日 %s", n.tm.tm_mon + 1, n.tm.tm_mday,
           WDAY_CN_SHORT[wdayIdx(n.tm.tm_wday)]);
  drawCenteredInk(s, FONT_AC_BODY, 110, AC_BROWN, dateBuf);

  // 时间大牌
  acFillRoundRectAlpha(s, (float)CX, 238.0f, 140.0f, 70.0f, 32.0f, AC_SHADOW, 3);
  ui::fillRoundRectAA(s, (float)CX, 232.0f, 140.0f, 70.0f, 32.0f, AC_CREAM);
  ui::strokeRoundRectAA(s, (float)CX, 232.0f, 140.0f, 70.0f, 32.0f, 5.0f, AC_WOOD_DARK);
  acStrokeDashedRR(s, (float)CX, 232.0f, 129.0f, 59.0f, 25.0f, 2.0f, 5.0f, 6.0f, AC_CREAM_DARK);

  // 左上角两片小叶子
  acLeaf(s, 116.0f, 172.0f, 20.0f, -10.0f, AC_LEAF_DARK, AC_LEAF_DARK);
  acLeaf(s, 110.0f, 168.0f, 28.0f, -42.0f, AC_LEAF, AC_LEAF_DARK);

  // 时间数字
  char hStr[4], mStr[4];
  snprintf(hStr, sizeof(hStr), "%02d", n.tm.tm_hour);
  snprintf(mStr, sizeof(mStr), "%02d", n.tm.tm_min);
  const char *hh = synced ? hStr : "--";
  const char *mm = synced ? mStr : "--";
  const uint16_t timeCol = synced ? AC_BROWN : AC_BROWN_DIM;
  const uint16_t colonCol = synced ? AC_ORANGE : AC_BROWN_DIM;
  const int wHH = cjkTextWidth(FONT_AC_TIME, hh);
  const int wColon = cjkTextWidth(FONT_AC_TIME, ":");
  const int wMM = cjkTextWidth(FONT_AC_TIME, mm);
  const int total = wHH + wColon + wMM;
  const int16_t tx = (int16_t)(CX - total / 2);
  int16_t top, bot;
  inkBounds(FONT_AC_TIME, "0123456789", top, bot);
  const int16_t yTop = (int16_t)(226.0f - (float)(top + bot) * 0.5f);
  if (synced)
  {
    cjkDrawText(s, tx, (int16_t)(yTop + 4), FONT_AC_TIME, AC_CREAM_DARK, hh);
    cjkDrawText(s, (int16_t)(tx + wHH), (int16_t)(yTop + 4), FONT_AC_TIME, AC_CREAM_DARK, ":");
    cjkDrawText(s, (int16_t)(tx + wHH + wColon), (int16_t)(yTop + 4), FONT_AC_TIME, AC_CREAM_DARK,
                mm);
  }
  cjkDrawText(s, tx, yTop, FONT_AC_TIME, timeCol, hh);
  cjkDrawText(s, (int16_t)(tx + wHH), yTop, FONT_AC_TIME, colonCol, ":");
  cjkDrawText(s, (int16_t)(tx + wHH + wColon), yTop, FONT_AC_TIME, timeCol, mm);

  if (!synced)
    drawSyncHint(s, 282, COL_WARN);

  acBattery(s, bat);

  // 60 颗秒珠绕圈
  for (int i = 0; i < 60; i++)
  {
    const bool major = (i % 5 == 0);
    const float a = (float)i * 6.0f * DEG2RAD_F;
    const float px = (float)CX + sinf(a) * 203.0f;
    const float py = (float)CY - cosf(a) * 203.0f;
    if (major)
    {
      ui::fillDiscAA(s, px, py, 4.4f, AC_BROWN_DIM);
      ui::fillDiscAA(s, px, py, 3.1f, AC_CREAM);
    }
    else
    {
      ui::fillDiscAA(s, px, py, 2.1f, AC_CREAM);
    }
  }

  // 木质外框 + 奶油内圈 + 12 颗小钉
  ui::strokeCircleAA(s, CX, CY, 224.0f, 16.0f, AC_WOOD_DARK);
  ui::strokeCircleAA(s, CX, CY, 224.0f, 10.0f, AC_WOOD);
  ui::strokeCircleAA(s, CX, CY, 216.5f, 2.5f, AC_CREAM);
  for (int i = 0; i < 12; i++)
  {
    const float a = (float)(i * 30 + 15) * DEG2RAD_F;
    ui::fillDiscAA(s, (float)CX + sinf(a) * 224.0f, (float)CY - cosf(a) * 224.0f, 2.2f,
                   AC_CREAM_DARK);
  }

  // 静态背景（含秒珠 / 木框 / 电量 / 木牌）到此为止，捕获快照后再画动态的蝴蝶和橙色秒点
  captureSnap(s);

  const float t = (float)n.tm.tm_sec + (float)n.usec / 1000000.0f;
  const float bx = 292.0f + 22.0f * sinf(t * 0.8f);
  const float by = 318.0f + 12.0f * sinf(t * 1.3f);
  acButterfly(s, bx, by, t);
  sAcButterX = bx;
  sAcButterY = by;
  sAcButterValid = true;

  if (synced)
  {
    const float sa = t * 6.0f * DEG2RAD_F;
    const float mx = (float)CX + sinf(sa) * 203.0f;
    const float my = (float)CY - cosf(sa) * 203.0f;
    acDrawSecDot(s, mx, my);
    sAcDotX = mx;
    sAcDotY = my;
    sAcDotValid = true;
  }
  else
  {
    sAcDotValid = false;
  }
}

// 动森小岛局部刷新：只重画蝴蝶与橙色秒点移动包围盒（从背景快照恢复后重画）
static void updateAnimalCrossingPartial(const CjkSurface &s, const ClockNow &n)
{
  if (!sSnapValid || !s.fb)
    return;
  const float t = (float)n.tm.tm_sec + (float)n.usec / 1000000.0f;
  const float bx = 292.0f + 22.0f * sinf(t * 0.8f);
  const float by = 318.0f + 12.0f * sinf(t * 1.3f);
  if (sAcButterValid)
  {
    int16_t x0 = (int16_t)floorf(fminf(sAcButterX, bx) - 24.0f);
    int16_t x1 = (int16_t)ceilf(fmaxf(sAcButterX, bx) + 24.0f);
    int16_t y0 = (int16_t)floorf(fminf(sAcButterY, by) - 20.0f);
    int16_t y1 = (int16_t)ceilf(fmaxf(sAcButterY, by) + 20.0f);
    restoreSnapBox(s, x0, y0, x1, y1);
    acButterfly(s, bx, by, t);
    screen::push(x0, y0, (int16_t)(x1 - x0 + 1), (int16_t)(y1 - y0 + 1));
  }
  sAcButterX = bx;
  sAcButterY = by;
  sAcButterValid = true;

  const float sa = t * 6.0f * DEG2RAD_F;
  const float mx = (float)CX + sinf(sa) * 203.0f;
  const float my = (float)CY - cosf(sa) * 203.0f;
  if (sAcDotValid)
  {
    int16_t x0 = (int16_t)floorf(fminf(sAcDotX, mx) - 10.0f);
    int16_t x1 = (int16_t)ceilf(fmaxf(sAcDotX, mx) + 10.0f);
    int16_t y0 = (int16_t)floorf(fminf(sAcDotY, my) - 10.0f);
    int16_t y1 = (int16_t)ceilf(fmaxf(sAcDotY, my) + 10.0f);
    restoreSnapBox(s, x0, y0, x1, y1);
    acDrawSecDot(s, mx, my);
    screen::push(x0, y0, (int16_t)(x1 - x0 + 1), (int16_t)(y1 - y0 + 1));
  }
  sAcDotX = mx;
  sAcDotY = my;
  sAcDotValid = true;
}

// ============================================================
// 风格 8：EVA 终端
// ============================================================

static const int16_t EVA_TIME_Y = 200;
static const int16_t EVA_SEC_Y = 292;
static const int16_t EVA_DATE_Y = 332;
static const int16_t EVA_BATT_Y = 374;
static const int16_t EVA_HAZ_Y = 408;

static void evaLineNoAA(const CjkSurface &s, int16_t x0, int16_t y0, int16_t x1, int16_t y1,
                        uint16_t c)
{
  int dx = x1 > x0 ? x1 - x0 : x0 - x1;
  int dy = y1 > y0 ? y1 - y0 : y0 - y1;
  dy = -dy;
  const int sx = x0 < x1 ? 1 : -1;
  const int sy = y0 < y1 ? 1 : -1;
  int err = dx + dy;
  for (;;)
  {
    putPixelRaw(s, x0, y0, c);
    if (x0 == x1 && y0 == y1)
      break;
    const int e2 = 2 * err;
    if (e2 >= dy)
    {
      err += dy;
      x0 = (int16_t)(x0 + sx);
    }
    if (e2 <= dx)
    {
      err += dx;
      y0 = (int16_t)(y0 + sy);
    }
  }
}

// 背景六边形网格（MAGI 监视器底纹）：逐条边 Bresenham 画，1px 线条在暗底上够用且快
static void evaHexGrid(const CjkSurface &s)
{
  const float R = 30.0f;
  const float hStep = R * 1.5f;
  const float vStep = sqrtf(3.0f) * R;
  for (int col = -1; (float)col * hStep < (float)s.w + R; col++)
  {
    for (int row = -1; (float)row * vStep < (float)s.h + vStep; row++)
    {
      const float hx = (float)col * hStep;
      const float hy = (float)row * vStep + ((col & 1) ? vStep * 0.5f : 0.0f);
      int16_t px[6], py[6];
      for (int k = 0; k < 6; k++)
      {
        const float a = (float)k * 60.0f * DEG2RAD_F;
        px[k] = (int16_t)floorf(hx + cosf(a) * R + 0.5f);
        py[k] = (int16_t)floorf(hy + sinf(a) * R + 0.5f);
      }
      for (int k = 0; k < 6; k++)
        evaLineNoAA(s, px[k], py[k], px[(k + 1) % 6], py[(k + 1) % 6], E_HEX);
    }
  }
}

// 45° 黄黑警戒条纹带
static void evaHazardBand(const CjkSurface &s, int16_t cx, int16_t cy, int16_t halfW,
                          int16_t halfH, int16_t stripeW, uint16_t c1, uint16_t c2)
{
  const int16_t y0 = (int16_t)(cy - halfH), y1 = (int16_t)(cy + halfH - 1);
  const int16_t x0 = (int16_t)(cx - halfW), x1 = (int16_t)(cx + halfW - 1);
  // 斜边 x + y = 常数；基准条纹起点 (cx-halfW-2halfH, cy+halfH)
  const int base = cx - halfW - 2 * halfH + cy + halfH;
  const int step = stripeW * 2;
  for (int16_t y = y0; y <= y1; y++)
  {
    for (int16_t x = x0; x <= x1; x++)
    {
      int v = (x + y - base) % step;
      if (v < 0)
        v += step;
      putPixelRaw(s, x, y, v < stripeW ? c1 : c2);
    }
  }
}

// HUD 四角括号（直角，不用圆头线）
static void evaBrackets(const CjkSurface &s, int16_t x0, int16_t y0, int16_t x1, int16_t y1,
                        int16_t len, int16_t t, uint16_t col)
{
  ui::fillRect(s, x0, y0, len, t, col);
  ui::fillRect(s, x0, y0, t, len, col);
  ui::fillRect(s, (int16_t)(x1 - len), y0, len, t, col);
  ui::fillRect(s, (int16_t)(x1 - t), y0, t, len, col);
  ui::fillRect(s, x0, (int16_t)(y1 - t), len, t, col);
  ui::fillRect(s, x0, (int16_t)(y1 - len), t, len, col);
  ui::fillRect(s, (int16_t)(x1 - len), (int16_t)(y1 - t), len, t, col);
  ui::fillRect(s, (int16_t)(x1 - t), (int16_t)(y1 - len), t, len, col);
}

static void evaDrawPart(const CjkSurface &s, int16_t x, int16_t yTop, uint16_t col,
                        const char *txt)
{
  static const int8_t OX[4] = {-2, 2, 0, 0};
  static const int8_t OY[4] = {0, 0, -2, 2};
  const uint16_t glow = ui::dim565(col, 4);
  for (int k = 0; k < 4; k++)
    cjkDrawText(s, (int16_t)(x + OX[k]), (int16_t)(yTop + OY[k]), FONT_EVA, glow, txt);
  cjkDrawText(s, x, yTop, FONT_EVA, col, txt);
}

// 底部电量：PWR/CHG 标签 + 10 格 LED 电量块 + 百分比
static void evaBattery(const CjkSurface &s, Battery *bat)
{
  const BattInfo b = readBatt(bat);
  const bool low = b.present && b.pct >= 0 && b.pct <= 15;
  uint16_t col = E_AMBER;
  if (!b.present)
    col = E_DIM;
  else if (b.plugged)
    col = E_GREEN;
  else if (low)
    col = E_RED;

  const char *label = b.plugged ? "CHG" : "PWR";
  char pctBuf[8];
  if (b.present && b.pct >= 0)
    snprintf(pctBuf, sizeof(pctBuf), "%d%%", b.pct);
  else
    snprintf(pctBuf, sizeof(pctBuf), "--%%");

  const int16_t gap = 8, blocks = 10, bw = 12, bgap = 3;
  const int16_t wBar = (int16_t)(blocks * bw + (blocks - 1) * bgap);
  const int16_t wLabel = trackedWidth(FONT_MONO, label, 1);
  const int16_t wPct = trackedWidth(FONT_MONO, pctBuf, 1);
  const int16_t left = (int16_t)(CX - (wLabel + gap + wBar + gap + wPct) / 2);
  int16_t top, bot;
  inkBounds(FONT_MONO, "PWRCHG0123456789%", top, bot);
  const int16_t yTop = (int16_t)(EVA_BATT_Y - (top + bot) / 2);

  drawGlyphsAt(s, FONT_MONO, left, yTop, b.plugged ? col : E_DIM, label, 1);

  int filled = 0;
  if (b.present && b.pct > 0)
    filled = (b.pct + 5) / 10;
  if (filled > blocks)
    filled = blocks;
  int16_t bx = (int16_t)(left + wLabel + gap);
  for (int16_t i = 0; i < blocks; i++)
  {
    const bool on = i < filled;
    ui::fillRect(s, bx, (int16_t)(EVA_BATT_Y - 6), bw, 12, on ? col : E_PANEL);
    if (on)
      ui::fillRect(s, (int16_t)(bx + 1), (int16_t)(EVA_BATT_Y - 5), (int16_t)(bw - 2), 2,
                   ui::mix565(col, E_TEXT, 4));
    bx = (int16_t)(bx + bw + bgap);
  }
  drawGlyphsAt(s, FONT_MONO, (int16_t)(left + wLabel + gap + wBar + gap), yTop, col, pctBuf, 1);
}

// CRT 扫描线：每 4 行压暗 2 行（alpha 0.16 ≈ 3/16 覆盖率）
static void evaScanlines(const CjkSurface &s, int16_t x0, int16_t y0, int16_t x1, int16_t y1)
{
  x0 = ui::imax(x0, 0);
  y0 = ui::imax(y0, 0);
  x1 = ui::imin(x1, (int16_t)(s.w - 1));
  y1 = ui::imin(y1, (int16_t)(s.h - 1));
  for (int16_t y = y0; y <= y1; y++)
  {
    if ((y & 3) >= 2)
      continue;
    for (int16_t x = x0; x <= x1; x++)
      cjkBlendPixel(s, x, y, 0x0000, 3);
  }
}

static bool sEvaBarValid = false;
static int16_t sEvaBarX = 0;

static void drawEva(const CjkSurface &s, const ClockNow &n, bool synced, Battery *bat)
{
  ui::fillRect(s, 0, 0, s.w, s.h, E_BG);
  evaHexGrid(s);

  // 外圈：细环 + 60 刻度 + 四向 HUD 粗弧
  ui::strokeCircleAA(s, CX, CY, 227.0f, 2.0f, E_LINE);
  for (int i = 0; i < 60; i++)
  {
    const bool major = (i % 5 == 0);
    const float a = (float)i * 6.0f * DEG2RAD_F;
    const float sn = sinf(a), cs = cosf(a);
    const float r1 = major ? 210.0f : 215.0f;
    const float r2 = 221.0f;
    ui::strokeLineAA(s, (float)CX + sn * r1, (float)CY - cs * r1, (float)CX + sn * r2,
                     (float)CY - cs * r2, major ? 2.4f : 1.2f, major ? E_ORANGE : E_DIM);
  }
  for (int q = 0; q < 4; q++)
    ui::strokeArcAA(s, (float)CX, (float)CY, 227.0f, 5.0f, (float)(q * 90 - 9), 18.0f, E_ORANGE);

  // 顶部标题
  drawTracked(s, FONT_MONO, CX, 84, E_ORANGE, "NERV · MAGI SYSTEM", 3);

  // 时间 HUD 框：四角括号 + 微型标签
  evaBrackets(s, 88, 132, 378, 268, 20, 3, E_ORANGE);
  drawTrackedLeft(s, FONT_EVA_TINY, 92, 121, E_DIM, "SYS.CLK", 2);
  const char *localLbl = "LOCAL";
  drawTrackedLeft(s, FONT_EVA_TINY,
                  (int16_t)(374 - trackedWidth(FONT_EVA_TINY, localLbl, 2)), 121, E_DIM,
                  localLbl, 2);

  // 大字时间：冒号整秒亮灭交替
  char hStr[4], mStr[4];
  snprintf(hStr, sizeof(hStr), "%02d", n.tm.tm_hour);
  snprintf(mStr, sizeof(mStr), "%02d", n.tm.tm_min);
  const char *hh = synced ? hStr : "--";
  const char *mm = synced ? mStr : "--";
  const uint16_t timeCol = synced ? E_ORANGE : E_DIM;
  const bool colonLit = synced ? ((n.tm.tm_sec % 2) == 0) : true;
  const uint16_t colonCol = synced ? E_AMBER : E_DIM;
  const int16_t wHH = (int16_t)cjkTextWidth(FONT_EVA, hh);
  const int16_t wColon = (int16_t)cjkTextWidth(FONT_EVA, ":");
  const int16_t wMM = (int16_t)cjkTextWidth(FONT_EVA, mm);
  const int16_t x0 = (int16_t)(CX - (wHH + wColon + wMM) / 2);
  int16_t top, bot;
  inkBounds(FONT_EVA, "0123456789", top, bot);
  const int16_t yTop = (int16_t)(EVA_TIME_Y - (top + bot) / 2);
  evaDrawPart(s, x0, yTop, timeCol, hh);
  if (colonLit)
    evaDrawPart(s, (int16_t)(x0 + wHH), yTop, colonCol, ":");
  evaDrawPart(s, (int16_t)(x0 + wHH + wColon), yTop, timeCol, mm);

  // 秒进度条：SEC [==========] 47（标签 / 数字先画，条体在快照后画以便局部刷新）
  char secBuf[4];
  snprintf(secBuf, sizeof(secBuf), "%02d", n.tm.tm_sec);
  const char *secStr = synced ? secBuf : "--";
  const int16_t BAR_W = 150, BAR_H = 8, rowGap = 10;
  const int16_t wSecLbl = trackedWidth(FONT_MONO, "SEC", 1);
  const int16_t wSecNum = trackedWidth(FONT_MONO, secStr, 1);
  const int16_t rowLeft = (int16_t)(CX - (wSecLbl + rowGap + BAR_W + rowGap + wSecNum) / 2);
  int16_t sTop, sBot;
  inkBounds(FONT_MONO, "SEC0123456789", sTop, sBot);
  const int16_t sYTop = (int16_t)(EVA_SEC_Y - (sTop + sBot) / 2);
  drawGlyphsAt(s, FONT_MONO, rowLeft, sYTop, E_DIM, "SEC", 1);
  const int16_t barX = (int16_t)(rowLeft + wSecLbl + rowGap);
  drawGlyphsAt(s, FONT_MONO, (int16_t)(barX + BAR_W + rowGap), sYTop,
               synced ? E_AMBER : E_DIM, secStr, 1);
  sEvaBarX = barX;
  sEvaBarValid = true;

  // 日期 / 未校时提示
  if (synced)
  {
    char dateBuf[32];
    snprintf(dateBuf, sizeof(dateBuf), "%04d.%02d.%02d %s", n.tm.tm_year + 1900,
             n.tm.tm_mon + 1, n.tm.tm_mday, WDAY_EN[wdayIdx(n.tm.tm_wday)]);
    drawTracked(s, FONT_MONO, CX, EVA_DATE_Y, E_TEXT, dateBuf, 2);
  }
  else
  {
    drawSyncHint(s, EVA_DATE_Y, COL_WARN);
  }

  // 底部电量 + 黄黑警戒条纹
  evaBattery(s, bat);
  evaHazardBand(s, CX, EVA_HAZ_Y, 115, 5, 5, E_YELLOW, E_STRIPE_DARK);

  // 静态背景到此为止（不含进度条填充 / 扫描线），捕获快照后画动态条体再叠扫描线
  captureSnap(s);

  const float secFloat = synced ? ((float)n.tm.tm_sec + (float)n.usec / 1000000.0f) : 0.0f;
  ui::fillRect(s, barX, (int16_t)(EVA_SEC_Y - BAR_H / 2), BAR_W, BAR_H, E_PANEL);
  if (synced)
  {
    const int16_t fw = (int16_t)(BAR_W * secFloat / 60.0f + 0.5f);
    if (fw > 0)
      ui::fillRect(s, barX, (int16_t)(EVA_SEC_Y - BAR_H / 2), fw, BAR_H, E_ORANGE);
  }
  // 1px 描边
  ui::fillRect(s, barX, (int16_t)(EVA_SEC_Y - BAR_H / 2), BAR_W, 1, E_LINE);
  ui::fillRect(s, barX, (int16_t)(EVA_SEC_Y + BAR_H / 2 - 1), BAR_W, 1, E_LINE);
  ui::fillRect(s, barX, (int16_t)(EVA_SEC_Y - BAR_H / 2), 1, BAR_H, E_LINE);
  ui::fillRect(s, (int16_t)(barX + BAR_W - 1), (int16_t)(EVA_SEC_Y - BAR_H / 2), 1, BAR_H,
               E_LINE);

  evaScanlines(s, 0, 0, (int16_t)(s.w - 1), (int16_t)(s.h - 1));
}

// EVA 秒进度条局部刷新（条体区域从快照恢复 → 重画填充 / 描边 → 补扫描线）
static void updateEvaBarPartial(const CjkSurface &s, const ClockNow &n)
{
  if (!sSnapValid || !s.fb || !sEvaBarValid)
    return;
  const int16_t barX = sEvaBarX;
  const int16_t y0 = (int16_t)(EVA_SEC_Y - 4);
  const int16_t x1 = (int16_t)(barX + 149);
  const int16_t y1 = (int16_t)(EVA_SEC_Y + 3);
  restoreSnapBox(s, barX, y0, x1, y1);
  ui::fillRect(s, barX, y0, 150, 8, E_PANEL);
  const float secFloat = (float)n.tm.tm_sec + (float)n.usec / 1000000.0f;
  int fw = (int)(150.0f * secFloat / 60.0f + 0.5f);
  if (fw > 150)
    fw = 150;
  if (fw > 0)
    ui::fillRect(s, barX, y0, (int16_t)fw, 8, E_ORANGE);
  ui::fillRect(s, barX, y0, 150, 1, E_LINE);
  ui::fillRect(s, barX, y1, 150, 1, E_LINE);
  ui::fillRect(s, barX, y0, 1, 8, E_LINE);
  ui::fillRect(s, x1, y0, 1, 8, E_LINE);
  evaScanlines(s, barX, y0, x1, y1);
  screen::push(barX, y0, 150, 8);
}

// ============================================================
// 风格 9：复古翻页钟
// ============================================================

static const int16_t FLIP_TIME_CY = 230;
static const int16_t FLIP_TIME_HW = 80;
static const int16_t FLIP_TIME_HH = 86;
static const int16_t FLIP_CARD_GAP = 90;
static const int16_t FLIP_SEC_CY = 350;
static const int16_t FLIP_SEC_HW = 42;
static const int16_t FLIP_SEC_HH = 24;
static const uint32_t FLIP_MS = 460;

static uint16_t *sFlipBufA = nullptr;
static uint16_t *sFlipBufB = nullptr;
static bool sFlipTempsTried = false;

static bool ensureFlipTemps()
{
  if (sFlipBufA && sFlipBufB)
    return true;
  if (sFlipTempsTried)
    return false;
  sFlipTempsTried = true;
  const size_t tw = (size_t)(2 * (FLIP_TIME_HW + 6));
  const size_t th = (size_t)(2 * (FLIP_TIME_HH + 6));
  const size_t bytes = tw * th * sizeof(uint16_t);
  sFlipBufA = (uint16_t *)heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM);
  sFlipBufB = (uint16_t *)heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM);
  if (!sFlipBufA || !sFlipBufB)
  {
    free(sFlipBufA);
    free(sFlipBufB);
    sFlipBufA = nullptr;
    sFlipBufB = nullptr;
    return false;
  }
  return true;
}

// 单张翻页卡片正面：上下两半底色 + 大字 + 中缝 + 圆角裁切 + 外描边 + 两侧铰链
static void flipRenderFace(const CjkSurface &s, int16_t cx, int16_t cy, int16_t hw, int16_t hh,
                           int16_t r, const char *text, const CjkFont &font, uint16_t digitCol)
{
  ui::fillRect(s, (int16_t)(cx - hw), (int16_t)(cy - hh), (int16_t)(hw * 2), hh, FLIP_CARD_TOP);
  ui::fillRect(s, (int16_t)(cx - hw), cy, (int16_t)(hw * 2), hh, FLIP_CARD_BOT);
  ui::fillRect(s, (int16_t)(cx - hw), (int16_t)(cy - hh), (int16_t)(hw * 2), 2,
               ui::mix565(FLIP_CARD_TOP, FLIP_TEXT, 3));
  ui::fillRect(s, (int16_t)(cx - hw), (int16_t)(cy + hh - 2), (int16_t)(hw * 2), 2, FLIP_SEAM);
  drawCenteredInkDigits(s, font, cx, cy, digitCol, text);
  ui::fillRect(s, (int16_t)(cx - hw), (int16_t)(cy - 1), (int16_t)(hw * 2), 3, FLIP_SEAM);

  // 圆角裁切：只扫四个角的小方块，把圆角外像素按覆盖率混回底色
  const int16_t rr = (int16_t)(r + 2);
  const int16_t xL = (int16_t)(cx - hw), xR = (int16_t)(cx + hw - 1);
  const int16_t yT = (int16_t)(cy - hh), yB = (int16_t)(cy + hh - 1);
  if (s.fb)
  {
    for (int corner = 0; corner < 4; corner++)
    {
      const int16_t xa = (corner & 1) ? (int16_t)(xR - rr + 1) : xL;
      const int16_t xb = (corner & 1) ? xR : (int16_t)(xL + rr - 1);
      const int16_t ya = (corner & 2) ? (int16_t)(yB - rr + 1) : yT;
      const int16_t yb = (corner & 2) ? yB : (int16_t)(yT + rr - 1);
      for (int16_t y = ya; y <= yb; y++)
      {
        if (y < 0 || y >= s.h)
          continue;
        for (int16_t x = xa; x <= xb; x++)
        {
          if (x < 0 || x >= s.w)
            continue;
          const float d = ui::roundRectDist((float)x + 0.5f, (float)y + 0.5f, (float)cx,
                                            (float)cy, (float)hw, (float)hh, (float)r);
          if (d >= 0.5f)
            continue;
          uint16_t &px = s.fb[(size_t)y * s.w + x];
          px = ui::mix565(FLIP_BG, px, ui::coverage(d));
        }
      }
    }
  }

  ui::strokeRoundRectAA(s, (float)cx, (float)cy, (float)hw, (float)hh, (float)r, 2.0f, FLIP_LINE);
  ui::fillRoundRectAA(s, (float)(cx - hw), (float)cy, 3.5f, 8.0f, 1.5f, FLIP_HINGE);
  ui::fillRoundRectAA(s, (float)(cx + hw), (float)cy, 3.5f, 8.0f, 1.5f, FLIP_HINGE);
}

// 把临时卡片帧的某一半按 scaleY 压到屏幕（中缝为缩放轴，带压暗）
static void flipBlitHalf(const CjkSurface &s, const CjkSurface &t, int16_t cxDst, int16_t cyDst,
                         int16_t hw, int16_t hh, bool isTop, float scaleY)
{
  if (scaleY <= 0.002f || !t.fb)
    return;
  const int16_t cxT = (int16_t)(t.w / 2);
  const int16_t cyT = (int16_t)(t.h / 2);
  int16_t x0 = (int16_t)(cxDst - hw - 4), x1 = (int16_t)(cxDst + hw + 4);
  int16_t y0 = isTop ? (int16_t)(cyDst - hh - 4) : cyDst;
  int16_t y1 = isTop ? (int16_t)(cyDst - 1) : (int16_t)(cyDst + hh + 4);
  x0 = ui::imax(x0, 0);
  y0 = ui::imax(y0, 0);
  x1 = ui::imin(x1, (int16_t)(s.w - 1));
  y1 = ui::imin(y1, (int16_t)(s.h - 1));
  const bool darken = scaleY < 0.999f;
  const uint8_t darkCov = darken ? (uint8_t)((1.0f - scaleY) * 0.55f * 16.0f + 0.5f) : 0;
  for (int16_t y = y0; y <= y1; y++)
  {
    const float localY = ((float)y + 0.5f - (float)cyDst) / scaleY;
    const int ty = (int)floorf(localY + (float)cyT);
    for (int16_t x = x0; x <= x1; x++)
    {
      const int tx = x - cxDst + cxT;
      uint16_t col = FLIP_BG;
      if (tx >= 0 && tx < t.w && ty >= 0 && ty < t.h)
        col = t.fb[(size_t)ty * t.w + tx];
      if (darkCov)
        col = ui::mix565(col, 0x0000, darkCov);
      putPixelRaw(s, x, y, col);
    }
  }
}

// 翻页卡片：p ∈ [0,1) 时由 oldText 翻到 curText
static void flipDrawCard(const CjkSurface &s, int16_t cx, int16_t cy, int16_t hw, int16_t hh,
                         int16_t r, const CjkFont &font, uint16_t digitCol, const char *curText,
                         const char *oldText, float p)
{
  if (oldText == nullptr || p >= 1.0f)
  {
    flipRenderFace(s, cx, cy, hw, hh, r, curText, font, digitCol);
    return;
  }
  if (!ensureFlipTemps())
  {
    flipRenderFace(s, cx, cy, hw, hh, r, curText, font, digitCol);
    return;
  }
  const int16_t tw = (int16_t)(2 * (hw + 6));
  const int16_t th = (int16_t)(2 * (hh + 6));
  CjkSurface ta = {sFlipBufA, tw, th, nullptr};
  CjkSurface tb = {sFlipBufB, tw, th, nullptr};
  ui::fillRect(ta, 0, 0, tw, th, FLIP_BG);
  ui::fillRect(tb, 0, 0, tw, th, FLIP_BG);
  flipRenderFace(ta, (int16_t)(tw / 2), (int16_t)(th / 2), hw, hh, r, curText, font, digitCol);
  flipRenderFace(tb, (int16_t)(tw / 2), (int16_t)(th / 2), hw, hh, r, oldText, font, digitCol);
  // 静态：上半露出新数字，下半保留旧数字
  flipBlitHalf(s, ta, cx, cy, hw, hh, true, 1.0f);
  flipBlitHalf(s, tb, cx, cy, hw, hh, false, 1.0f);
  if (p < 0.5f)
  {
    // 旧数字上半片绕中缝向下翻（投影高度 cos）
    const float sc = cosf((p / 0.5f) * (CLK_PI * 0.5f));
    flipBlitHalf(s, tb, cx, cy, hw, hh, true, sc);
  }
  else
  {
    // 新数字下半片从水平展开（投影高度 sin）
    const float sc = sinf(((p - 0.5f) / 0.5f) * (CLK_PI * 0.5f));
    flipBlitHalf(s, ta, cx, cy, hw, hh, false, sc);
  }
}

static bool sFlipWasAnimating = false;
static bool sFlipAnimH = false;
static bool sFlipAnimM = false;
static bool sFlipAnimS = false;

// 局部重绘一张卡片：先从快照恢复该卡片矩形（盖掉上一帧翻页残影），再画当前相位并推屏
static void flipRedrawCard(const CjkSurface &s, int16_t cx, int16_t cy, int16_t hw, int16_t hh,
                           int16_t r, const CjkFont &font, uint16_t digitCol, const char *curText,
                           const char *oldText, float p)
{
  restoreSnapBox(s, (int16_t)(cx - hw - 5), (int16_t)(cy - hh - 5), (int16_t)(cx + hw + 5),
                 (int16_t)(cy + hh + 5));
  flipDrawCard(s, cx, cy, hw, hh, r, font, digitCol, curText, oldText, p);
  const int16_t x0 = (int16_t)(cx - hw - 4), y0 = (int16_t)(cy - hh - 4);
  const int16_t w = (int16_t)(2 * hw + 9), h = (int16_t)(2 * hh + 9);
  screen::push(x0, y0, w, h);
}

static void drawFlipClock(const CjkSurface &s, const ClockNow &n, bool synced, Battery *bat)
{
  ui::fillRect(s, 0, 0, s.w, s.h, FLIP_BG);

  // 机壳外圈 + 12 颗螺钉
  ui::strokeCircleAA(s, CX, CY, 228.0f, 2.0f, FLIP_LINE);
  ui::strokeCircleAA(s, CX, CY, 221.0f, 1.0f, FLIP_RIM);
  for (int i = 0; i < 12; i++)
  {
    const float a = (float)(i * 30 + 15) * DEG2RAD_F;
    ui::fillDiscAA(s, (float)CX + sinf(a) * 224.5f, (float)CY - cosf(a) * 224.5f, 2.2f, FLIP_BRAND);
  }

  drawTracked(s, FONT_MONO, CX, 94, FLIP_BRAND, "ORBIS · FLIP CLOCK", 2);
  if (synced)
  {
    char dateBuf[40];
    snprintf(dateBuf, sizeof(dateBuf), "%s · %s %02d", WDAY_EN[wdayIdx(n.tm.tm_wday)],
             MON_EN[n.tm.tm_mon % 12], n.tm.tm_mday);
    drawTracked(s, FONT_MONO, CX, 126, FLIP_DIM, dateBuf, 2);
  }
  else
  {
    drawSyncHint(s, 126, COL_WARN);
  }

  // 冒号：两枚琥珀圆点
  ui::fillDiscAA(s, (float)CX, (float)(FLIP_TIME_CY - 28), 5.5f, synced ? FLIP_AMBER : FLIP_LINE);
  ui::fillDiscAA(s, (float)CX, (float)(FLIP_TIME_CY + 28), 5.5f, synced ? FLIP_AMBER : FLIP_LINE);

  // 秒牌左侧 SEC 标签
  const char *secLbl = "SEC";
  const int16_t wSec = trackedWidth(FONT_MONO, secLbl, 2);
  drawTrackedLeft(s, FONT_MONO, (int16_t)(CX - FLIP_SEC_HW - 14 - wSec), FLIP_SEC_CY, FLIP_DIM,
                  secLbl, 2);

  // 底部电量
  const BattInfo b = readBatt(bat);
  const uint16_t bcol = battColor(b, FLIP_DIM, FLIP_AMBER, COL_WARN, FLIP_LINE);
  drawBattRowMono(s, b, CX, 400, 14.0f, 8.0f, 4.0f, 1.8f, 0.8f, bcol, FLIP_TEXT, 1);

  // 静态背景到此为止（不含卡片），捕获快照后画卡片
  captureSnap(s);

  const float ms = (float)n.usec / 1000.0f;
  const float animP = (ms < (float)FLIP_MS) ? ms / (float)FLIP_MS : 1.0f;
  char hStr[4], mStr[4], sStr[4], hOldBuf[4], mOldBuf[4], sOldBuf[4];
  snprintf(hStr, sizeof(hStr), "%02d", n.tm.tm_hour);
  snprintf(mStr, sizeof(mStr), "%02d", n.tm.tm_min);
  snprintf(sStr, sizeof(sStr), "%02d", n.tm.tm_sec);
  const char *hh = synced ? hStr : "--";
  const char *mm = synced ? mStr : "--";
  const char *ss = synced ? sStr : "--";
  const uint16_t digitCol = synced ? FLIP_TEXT : FLIP_DIM;

  const char *hOld = nullptr;
  const char *mOld = nullptr;
  const char *sOld = nullptr;
  if (synced && animP < 1.0f)
  {
    if (n.tm.tm_min == 0 && n.tm.tm_sec == 0)
    {
      snprintf(hOldBuf, sizeof(hOldBuf), "%02d", (n.tm.tm_hour + 23) % 24);
      hOld = hOldBuf;
    }
    if (n.tm.tm_sec == 0)
    {
      snprintf(mOldBuf, sizeof(mOldBuf), "%02d", (n.tm.tm_min + 59) % 60);
      mOld = mOldBuf;
    }
    snprintf(sOldBuf, sizeof(sOldBuf), "%02d", (n.tm.tm_sec + 59) % 60);
    sOld = sOldBuf;
  }

  flipDrawCard(s, (int16_t)(CX - FLIP_CARD_GAP), FLIP_TIME_CY, FLIP_TIME_HW, FLIP_TIME_HH, 16,
               FONT_DIN_112, digitCol, hh, hOld, hOld == nullptr ? 1.0f : animP);
  flipDrawCard(s, (int16_t)(CX + FLIP_CARD_GAP), FLIP_TIME_CY, FLIP_TIME_HW, FLIP_TIME_HH, 16,
               FONT_DIN_112, digitCol, mm, mOld, mOld == nullptr ? 1.0f : animP);
  flipDrawCard(s, CX, FLIP_SEC_CY, FLIP_SEC_HW, FLIP_SEC_HH, 10, FONT_DIN_30, digitCol, ss, sOld,
               sOld == nullptr ? 1.0f : animP);

  sFlipWasAnimating = synced && animP < 1.0f;
  sFlipAnimH = (hOld != nullptr);
  sFlipAnimM = (mOld != nullptr);
  sFlipAnimS = (sOld != nullptr);
}

static void updateFlipClockPartial(const CjkSurface &s, const ClockNow &n)
{
  if (!sSnapValid || !s.fb)
    return;
  const float ms = (float)n.usec / 1000.0f;
  const float p = (ms < (float)FLIP_MS) ? ms / (float)FLIP_MS : 1.0f;
  char hStr[4], mStr[4], sStr[4], hOldBuf[4], mOldBuf[4], sOldBuf[4];
  snprintf(hStr, sizeof(hStr), "%02d", n.tm.tm_hour);
  snprintf(mStr, sizeof(mStr), "%02d", n.tm.tm_min);
  snprintf(sStr, sizeof(sStr), "%02d", n.tm.tm_sec);

  if (p < 1.0f)
  {
    sFlipWasAnimating = true;
    if (sFlipAnimH)
    {
      snprintf(hOldBuf, sizeof(hOldBuf), "%02d", (n.tm.tm_hour + 23) % 24);
      flipRedrawCard(s, (int16_t)(CX - FLIP_CARD_GAP), FLIP_TIME_CY, FLIP_TIME_HW, FLIP_TIME_HH, 16,
                     FONT_DIN_112, FLIP_TEXT, hStr, hOldBuf, p);
    }
    if (sFlipAnimM)
    {
      snprintf(mOldBuf, sizeof(mOldBuf), "%02d", (n.tm.tm_min + 59) % 60);
      flipRedrawCard(s, (int16_t)(CX + FLIP_CARD_GAP), FLIP_TIME_CY, FLIP_TIME_HW, FLIP_TIME_HH, 16,
                     FONT_DIN_112, FLIP_TEXT, mStr, mOldBuf, p);
    }
    if (sFlipAnimS)
    {
      snprintf(sOldBuf, sizeof(sOldBuf), "%02d", (n.tm.tm_sec + 59) % 60);
      flipRedrawCard(s, CX, FLIP_SEC_CY, FLIP_SEC_HW, FLIP_SEC_HH, 10, FONT_DIN_30, FLIP_TEXT, sStr,
                     sOldBuf, p);
    }
    return;
  }

  // 翻页结束：把参与过动画的卡片补一帧静态图，清掉最后一点残影
  if (!sFlipWasAnimating)
    return;
  if (sFlipAnimH)
    flipRedrawCard(s, (int16_t)(CX - FLIP_CARD_GAP), FLIP_TIME_CY, FLIP_TIME_HW, FLIP_TIME_HH, 16,
                   FONT_DIN_112, FLIP_TEXT, hStr, nullptr, 1.0f);
  if (sFlipAnimM)
    flipRedrawCard(s, (int16_t)(CX + FLIP_CARD_GAP), FLIP_TIME_CY, FLIP_TIME_HW, FLIP_TIME_HH, 16,
                   FONT_DIN_112, FLIP_TEXT, mStr, nullptr, 1.0f);
  if (sFlipAnimS)
    flipRedrawCard(s, CX, FLIP_SEC_CY, FLIP_SEC_HW, FLIP_SEC_HH, 10, FONT_DIN_30, FLIP_TEXT, sStr,
                   nullptr, 1.0f);
  sFlipWasAnimating = false;
  sFlipAnimH = false;
  sFlipAnimM = false;
  sFlipAnimS = false;
}

// ============================================================
// 风格 10：包豪斯几何
// ============================================================

static const int16_t BH_TIME_Y = 230;
static const int16_t BH_DATE_Y = 116;
static const int16_t BH_BATT_Y = 390;
static const float BH_ORBIT_R = 188.0f;

// 轴对齐方块：实心填充 + 居中描边（距离用切比雪夫度量，外角保持直角，和 strokeRect 一致）
static void bhOrbitBlock(const CjkSurface &s, float px, float py, float half, uint16_t fill,
                         float strokeW, uint16_t stroke)
{
  const float pad = half + strokeW * 0.5f + 1.5f;
  const int16_t x0 = ui::imax((int16_t)floorf(px - pad), 0);
  const int16_t x1 = ui::imin((int16_t)ceilf(px + pad), (int16_t)(s.w - 1));
  const int16_t y0 = ui::imax((int16_t)floorf(py - pad), 0);
  const int16_t y1 = ui::imin((int16_t)ceilf(py + pad), (int16_t)(s.h - 1));
  for (int16_t y = y0; y <= y1; y++)
  {
    const float dy = fabsf((float)y + 0.5f - py);
    for (int16_t x = x0; x <= x1; x++)
    {
      const float dx = fabsf((float)x + 0.5f - px);
      const float d = half - fmaxf(dx, dy);
      const uint8_t cf = ui::coverage(d);
      if (cf)
        cjkBlendPixel(s, x, y, fill, cf);
      const uint8_t cs = ui::coverage(strokeW * 0.5f - fabsf(d));
      if (cs)
        cjkBlendPixel(s, x, y, stroke, cs);
    }
  }
}

static void bauhausBattery(const CjkSurface &s, Battery *bat)
{
  const BattInfo b = readBatt(bat);
  const uint16_t col = battColor(b, BH_INK, BH_RED, COL_WARN, BH_DIM);
  const bool showText = b.present && b.pct >= 0;
  char buf[8];
  int16_t labelW = 0;
  if (showText)
  {
    snprintf(buf, sizeof(buf), "%d%%", b.pct);
    labelW = (int16_t)cjkTextWidth(FONT_BH_LABEL, buf);
  }
  const float gap = showText ? 8.0f : 0.0f;
  const float hw = 14.0f, hh = 8.0f;
  const float iconW = hw * 2.0f + 3.0f;
  const float left = (float)CX - (iconW + gap + (float)labelW) * 0.5f;
  drawBattGlyph(s, left + hw, (float)BH_BATT_Y, hw, hh, 4.0f, 1.8f, col, b.plugged, b.pct, 0.8f,
                BH_BG);
  if (showText)
  {
    int16_t top, bot;
    inkBounds(FONT_BH_LABEL, buf, top, bot);
    cjkDrawText(s, (int16_t)(left + iconW + gap),
                (int16_t)((float)BH_BATT_Y - (float)(top + bot) * 0.5f), FONT_BH_LABEL, col, buf);
  }
}

static bool sBhValid = false;
static float sBhPx = 0.0f, sBhPy = 0.0f, sBhHalf = 9.0f;

static void drawBauhaus(const CjkSurface &s, const ClockNow &n, bool synced, Battery *bat)
{
  ui::fillRect(s, 0, 0, s.w, s.h, BH_BG);

  // 背景几何色块
  ui::fillDiscAA(s, 112.0f, 158.0f, 28.0f, BH_YELLOW);
  ui::fillRect(s, 334, 133, 38, 38, BH_BLUE);
  ui::fillRect(s, 108, 318, 36, 36, BH_BLUE);
  ui::fillDiscAA(s, 340.0f, 330.0f, 20.0f, BH_YELLOW);

  // 外圈粗黑环 + 12 刻度
  ui::strokeCircleAA(s, CX, CY, 227.0f, 5.0f, BH_INK);
  for (int i = 0; i < 12; i++)
  {
    const bool major = (i % 3 == 0);
    const float a = (float)i * 30.0f * DEG2RAD_F;
    const float sn = sinf(a), cs = cosf(a);
    const float r1 = major ? 199.0f : 204.0f;
    const float r2 = 214.0f;
    ui::strokeLineAA(s, (float)CX + sn * r1, (float)CY - cs * r1, (float)CX + sn * r2,
                     (float)CY - cs * r2, major ? 4.5f : 2.5f, BH_INK);
  }

  // 秒轨道细环
  ui::strokeCircleAA(s, CX, CY, BH_ORBIT_R, 1.5f, BH_TRACK);

  // 日期红牌
  if (synced)
  {
    char dateBuf[40];
    snprintf(dateBuf, sizeof(dateBuf), "%s %02d · %s", MON_EN[n.tm.tm_mon % 12], n.tm.tm_mday,
             WDAY_EN[wdayIdx(n.tm.tm_wday)]);
    const int16_t w = (int16_t)(trackedWidth(FONT_BH_LABEL, dateBuf, 2) + 34);
    ui::fillRect(s, (int16_t)((float)CX - (float)w * 0.5f), (int16_t)(BH_DATE_Y - 17), w, 34,
                 BH_RED);
    drawTracked(s, FONT_BH_LABEL, CX, BH_DATE_Y, BH_BG, dateBuf, 2);
  }
  else
  {
    drawSyncHint(s, BH_DATE_Y, BH_RED);
  }

  // 粗体时间：HH 黑 + 冒号红 + MM 黑
  char hStr[4], mStr[4];
  snprintf(hStr, sizeof(hStr), "%02d", n.tm.tm_hour);
  snprintf(mStr, sizeof(mStr), "%02d", n.tm.tm_min);
  const char *hh = synced ? hStr : "--";
  const char *mm = synced ? mStr : "--";
  const uint16_t timeCol = synced ? BH_INK : BH_DIM;
  const int16_t wHH = (int16_t)cjkTextWidth(FONT_DIN_112, hh);
  const int16_t wCol = (int16_t)cjkTextWidth(FONT_DIN_112, ":");
  const int16_t wMM = (int16_t)cjkTextWidth(FONT_DIN_112, mm);
  const int16_t tx = (int16_t)(CX - (wHH + wCol + wMM) / 2);
  int16_t top, bot;
  inkBounds(FONT_DIN_112, "0123456789", top, bot);
  const int16_t yTop = (int16_t)(BH_TIME_Y - (top + bot) / 2);
  cjkDrawText(s, tx, yTop, FONT_DIN_112, timeCol, hh);
  cjkDrawText(s, (int16_t)(tx + wHH), yTop, FONT_DIN_112, synced ? BH_RED : BH_DIM, ":");
  cjkDrawText(s, (int16_t)(tx + wHH + wCol), yTop, FONT_DIN_112, timeCol, mm);

  bauhausBattery(s, bat);

  // 静态背景到此为止（不含轨道秒块），捕获快照后画秒块
  captureSnap(s);

  if (synced)
  {
    const float secFloat = (float)n.tm.tm_sec + (float)n.usec / 1000000.0f;
    const float a = secFloat * 6.0f * DEG2RAD_F;
    const float px = (float)CX + sinf(a) * BH_ORBIT_R;
    const float py = (float)CY - cosf(a) * BH_ORBIT_R;
    const float ms = (float)n.usec / 1000.0f;
    const float pop = 1.0f + 0.28f * fmaxf(0.0f, 1.0f - ms / 180.0f);
    static const uint16_t COLS[3] = {BH_RED, BH_YELLOW, BH_BLUE};
    const uint16_t c = COLS[n.tm.tm_sec % 3];
    const float half = 9.0f * pop;
    bhOrbitBlock(s, px, py, half, c, 2.5f, BH_INK);
    sBhPx = px;
    sBhPy = py;
    sBhHalf = half;
    sBhValid = true;
  }
  else
  {
    sBhValid = false;
  }
}

static void updateBauhausPartial(const CjkSurface &s, const ClockNow &n)
{
  if (!sSnapValid || !s.fb || !sBhValid)
    return;
  const float secFloat = (float)n.tm.tm_sec + (float)n.usec / 1000000.0f;
  const float a = secFloat * 6.0f * DEG2RAD_F;
  const float px = (float)CX + sinf(a) * BH_ORBIT_R;
  const float py = (float)CY - cosf(a) * BH_ORBIT_R;
  const float ms = (float)n.usec / 1000.0f;
  const float pop = 1.0f + 0.28f * fmaxf(0.0f, 1.0f - ms / 180.0f);
  static const uint16_t COLS[3] = {BH_RED, BH_YELLOW, BH_BLUE};
  const uint16_t c = COLS[n.tm.tm_sec % 3];
  const float half = 9.0f * pop;
  const float ext = fmaxf(sBhHalf, half) + 4.0f;
  const int16_t x0 = (int16_t)floorf(fminf(sBhPx, px) - ext);
  const int16_t x1 = (int16_t)ceilf(fmaxf(sBhPx, px) + ext);
  const int16_t y0 = (int16_t)floorf(fminf(sBhPy, py) - ext);
  const int16_t y1 = (int16_t)ceilf(fmaxf(sBhPy, py) + ext);
  restoreSnapBox(s, x0, y0, x1, y1);
  bhOrbitBlock(s, px, py, half, c, 2.5f, BH_INK);
  screen::push(x0, y0, (int16_t)(x1 - x0 + 1), (int16_t)(y1 - y0 + 1));
  sBhPx = px;
  sBhPy = py;
  sBhHalf = half;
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
    drawNeon(s, n, synced, bat);
    break;
  case 2:
    drawCockpit(s, n, synced, bat);
    break;
  case 3:
    drawZen(s, n, synced, bat);
    break;
  case 4:
    drawTerminal(s, n, synced, bat);
    break;
  case 5:
    drawCelestial(s, n, synced, bat);
    break;
  case 6:
    drawOrbital(s, n, synced, bat);
    break;
  case 7:
    drawAnimalCrossing(s, n, synced, bat);
    break;
  case 8:
    drawEva(s, n, synced, bat);
    break;
  case 9:
    drawFlipClock(s, n, synced, bat);
    break;
  case 10:
    drawBauhaus(s, n, synced, bat);
    break;
  case 0:
  default:
    drawMinimal(s, n, synced, bat);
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
  _zenDropActive = false;
  sSnapValid = false;
  sAcButterValid = false;
  sAcDotValid = false;
  sEvaBarValid = false;
  sFlipWasAnimating = false;
  sFlipAnimH = sFlipAnimM = sFlipAnimS = false;
  sBhValid = false;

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
  _zenDropActive = _synced && zenDropAt(_frameMs).t < zenDropLifeMs();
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

// 和纸留白：墨滴区局部重绘（晕染动画帧）——铺回纸底 → 画墨滴 → 重画相交前景 → 只推这块
void ClockFace::updateZenDrop(uint32_t ms)
{
  ClockNow n;
  readNow(n);
  const ZenDrop d = zenDropAt(ms);
  const int16_t pad = (int16_t)(ZEN_DROP_RMAX + 2.0f);
  int16_t x0 = (int16_t)(d.cx - pad), x1 = (int16_t)(d.cx + pad);
  int16_t y0 = (int16_t)(d.cy - pad), y1 = (int16_t)(d.cy + pad);
  if (x0 < 0)
    x0 = 0;
  if (y0 < 0)
    y0 = 0;
  if (x1 > (int16_t)(SCREEN_W - 1))
    x1 = (int16_t)(SCREEN_W - 1);
  if (y1 > (int16_t)(SCREEN_H - 1))
    y1 = (int16_t)(SCREEN_H - 1);
  redrawZenDropRegion(_surf, n, _synced, _bat, x0, y0, x1, y1, ms);
  screen::push(x0, y0, (int16_t)(x1 - x0 + 1), (int16_t)(y1 - y0 + 1));
}

// 动森小岛 / EVA / 翻页钟 / 包豪斯 局部刷新入口
void ClockFace::updateAnimalCrossing(const ClockNow &n)
{
  updateAnimalCrossingPartial(_surf, n);
}

void ClockFace::updateEvaBar(const ClockNow &n)
{
  updateEvaBarPartial(_surf, n);
}

void ClockFace::updateFlipClock(const ClockNow &n)
{
  updateFlipClockPartial(_surf, n);
}

void ClockFace::updateBauhaus(const ClockNow &n)
{
  updateBauhausPartial(_surf, n);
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

  if (_style == 7 && _surf.fb && sSnapValid)
  {
    // 动森小岛：分钟级变化整屏重绘；其余时间局部刷新蝴蝶与橙色秒点
    if (minuteChanged)
    {
      renderAll();
      return;
    }
    const uint32_t nowMs = millis();
    if (nowMs - _frameMs < RING_FRAME_MS)
      return;
    _frameMs = nowMs;
    updateAnimalCrossing(n);
    return;
  }

  if (_style == 8 && _surf.fb && sSnapValid)
  {
    // EVA 终端：秒变化整屏重绘（冒号闪烁 / 秒数字）；其余时间局部刷新秒进度条
    if (minuteChanged || n.tm.tm_sec != _lastSec)
    {
      renderAll();
      return;
    }
    const uint32_t nowMs = millis();
    if (nowMs - _frameMs < RING_FRAME_MS)
      return;
    _frameMs = nowMs;
    updateEvaBar(n);
    return;
  }

  if (_style == 9 && _surf.fb && sSnapValid)
  {
    // 复古翻页钟：秒变化整屏重绘；翻牌 460ms 期间局部刷新卡片
    if (minuteChanged || n.tm.tm_sec != _lastSec)
    {
      renderAll();
      return;
    }
    const uint32_t nowMs = millis();
    if (nowMs - _frameMs < RING_FRAME_MS)
      return;
    _frameMs = nowMs;
    updateFlipClock(n);
    return;
  }

  if (_style == 10 && _surf.fb && sSnapValid)
  {
    // 包豪斯几何：分钟级变化整屏重绘；其余时间局部刷新轨道色块秒针
    if (minuteChanged)
    {
      renderAll();
      return;
    }
    const uint32_t nowMs = millis();
    if (nowMs - _frameMs < RING_FRAME_MS)
      return;
    _frameMs = nowMs;
    updateBauhaus(n);
    return;
  }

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

  if (_style == 5 && _surf.fb)
  {
    // 星轨天体：秒变化整屏重绘（时间 / 秒数 / 行星点）；两次整屏之间
    // 按 ~12fps 局部重画星点小方块，做背景星星闪烁
    if (minuteChanged || n.tm.tm_sec != _lastSec)
    {
      renderAll();
      return;
    }
    const uint32_t nowMs = millis();
    if (nowMs - _frameMs < CELESTIAL_FRAME_MS)
      return;
    _frameMs = nowMs;
    updateCelestialStars(_surf, nowMs);
    return;
  }

  if (_style == 3 && _surf.fb)
  {
    // 和纸留白：秒变化整屏重绘（红秒点）；两次整屏之间按 ~16fps 局部重绘墨滴区，
    // 做「墨滴落下 → 晕开 → 淡去」的循环动画；淡完后再补一帧把残影清掉
    if (minuteChanged || n.tm.tm_sec != _lastSec)
    {
      renderAll();
      return;
    }
    const uint32_t nowMs = millis();
    if (nowMs - _frameMs < ZEN_DROP_FRAME_MS)
      return;
    const bool active = zenDropAt(nowMs).t < zenDropLifeMs();
    if (!active)
    {
      if (!_zenDropActive)
        return; // 留白时段，什么都不用画
      _frameMs = nowMs;
      updateZenDrop(nowMs); // 淡出结束的最后一帧：清掉残影
      _zenDropActive = false;
      return;
    }
    _frameMs = nowMs;
    updateZenDrop(nowMs);
    _zenDropActive = true;
    return;
  }

  // 其余风格（含无画布回退）：秒变化整屏重绘一次（1Hz）
  if (n.tm.tm_sec != _lastSec || minuteChanged)
    renderAll();
}
