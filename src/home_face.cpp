#include "home_face.h"

#include <Arduino.h>
#include <stdio.h>
#include <string.h>

#include "battery.h"
#include "board_pins.h"
#include "cjk_font.h"
#include "ui_draw.h"

// ---------------- 几何（圆心 233,233）----------------
// 主页不画外圈了：AMOLED 黑底不发光，屏幕那条物理圆边自己就是边界。
static const int16_t CX = SCREEN_W / 2;

static const int16_t BRAND_Y = 100;
static const int16_t TILE_Y = 214;
static const int16_t TILE_HIT_PAD = 12; // 命中半径比图标大一圈，圆屏上更好按
static const int16_t NAME_Y = 296;
static const int16_t DESC_Y = 336;
static const int16_t HINT_Y = 396;

// ---------------- 配色（和媒体页同一套）----------------
static const uint16_t COL_BG = UI_RGB565(0, 0, 0);
static const uint16_t COL_RING = UI_RGB565(38, 46, 60);
static const uint16_t COL_TILE = UI_RGB565(16, 22, 32);
static const uint16_t COL_ACCENT = UI_RGB565(0, 214, 255);
static const uint16_t COL_TEXT = UI_RGB565(232, 238, 248);
static const uint16_t COL_DIM = UI_RGB565(176, 188, 208);
static const uint16_t COL_DIMMER = UI_RGB565(104, 116, 136);
static const uint16_t COL_WARN = UI_RGB565(255, 176, 32);

// ---------------- 顶部电池指示 ----------------
// 图标 + 百分比作为一整组在屏幕顶部水平居中（CX），图标中心 y=72。
// 「Orbis」的墨迹在 106~124，电量墨迹在 63~81，两者间距 25px —— 电量像
// 品牌字上面的一条状态行；再往上就顶到圆屏的收口（y=56 时屏宽只剩 300px）。
static const int16_t BATT_CY = 72;
static const float BATT_HW = 17.0f;      // 主体半宽（宽 34）
static const float BATT_HH = 10.0f;      // 主体半高（高 20）
static const float BATT_R = 5.0f;        // 圆角
static const float BATT_BORDER = 2.0f;   // 描边
static const int16_t BATT_TEXT_GAP = 8;  // 百分比文字与图标的间距
static const int16_t LOW_BATT_PCT = 15;  // 低于这个电量换成琥珀色

// 局部重绘框。整组以 CX 为中心，最宽的一格是「100%」（59px）+ 间距 + 图标（37px）
// = 104px，所以 x 只需 181~285；框再往外放 10px 余量，清底色时不会啃到别的元素。
// 四边都要落在偶数格上：CO5300 的 CASET/RASET 只认偶数边界，宽或高带奇数时
// 面板会把窗口对齐到偶数像素，整块内容跟着挪一格（局部刷新独有的错位）。
static const int16_t BATT_BOX_X0 = 170;
static const int16_t BATT_BOX_Y0 = 56;
static const int16_t BATT_BOX_X1 = 295;
static const int16_t BATT_BOX_Y1 = 87;   // 86 时高度 31 是奇数，补一行凑成 32
static const int16_t BATT_BOX_W = BATT_BOX_X1 - BATT_BOX_X0 + 1;
static const int16_t BATT_BOX_H = BATT_BOX_Y1 - BATT_BOX_Y0 + 1;

// ---------------- 主页上的功能图标 ----------------
// 加功能：apps.h 加枚举值 → 下面的 APPS[] 加一行 → main.cpp 加分支
enum TileIcon : uint8_t
{
  ICON_NOTE,
  ICON_BLOB,
  ICON_GEAR,
};

struct HomeTile
{
  AppId app;
  const char *name;
  const char *desc;
  TileIcon icon;
  int16_t iconScale;
};

static const HomeTile APPS[] =
{
  {APP_MEDIA, "媒体", "播放控制", ICON_NOTE, 13},
  {APP_BLOUB, "Bloub", "眨眼小墨点", ICON_BLOB, 23},
  {APP_SETTINGS, "设置", "屏幕亮度", ICON_GEAR, 26},
};

static const int16_t APP_COUNT = (int16_t)(sizeof(APPS) / sizeof(APPS[0]));

// 一排图标得整个塞进圆屏：两个功能时 r=76 的大图标刚好，摆到三个就得各自瘦一圈。
// 收不放的代价在说明文字上：三格摊开后外侧那格中心落在 x=99，六字说明宽 132px、
// 左缘到 x=31，而 y≈364 那行屏幕的可用半宽只剩约 192px（x 从 41 起）——
// 最后半个字会被圆屏的弧削掉。所以说明统一压到 4~5 个字（≤110px）。
static const int16_t TILE_R = (APP_COUNT <= 2) ? 76 : 58;
static const int16_t TILE_GAP = (APP_COUNT <= 2) ? 168 : 134;

// 图标横向居中：只有一个功能时就在正中，将来一排多个时自动摊开
static int16_t tileX(int index)
{
  const int16_t first = CX - (int16_t)((APP_COUNT - 1) * TILE_GAP) / 2;
  return first + index * TILE_GAP;
}

static void drawTileIcon(const CjkSurface &s, const HomeTile &tile, int16_t cx, int16_t cy)
{
  switch (tile.icon)
  {
  case ICON_BLOB:
  {
    // 小墨点：浅色团块 + 两只竖瞳（用底色挖出来，和页面里「眼睛是洞」同一个意思）。
    // 眼睛照 Bloub 页面量出来的比例缩：宽 0.186R、高 0.412R、中心距 0.53R。
    // 一只眼睛是一条胶囊而不是两个叠起来的圆 —— 那样重叠处会鼓出腰，看着像粘在一起。
    const int16_t r = tile.iconScale;
    ui::fillCircleAA(s, cx, cy, r, COL_TEXT);
    const int16_t eyeR = (int16_t)(r * 0.093f + 0.5f);     // 半宽
    const int16_t eyeStem = (int16_t)(r * 0.113f + 0.5f);  // 直段半长（两端半圆另算）
    const int16_t eyeDX = (int16_t)(r * 0.267f + 0.5f);    // 中心距的一半
    const int16_t eyeDY = -(r / 15);                       // 略微偏上，像在看你
    for (int16_t sx = -1; sx <= 1; sx += 2)
      ui::fillCapsuleAA(s, cx + sx * eyeDX, cy + eyeDY, eyeStem, eyeR, COL_TILE);
    break;
  }
  case ICON_GEAR:
    // 齿轮按「齿顶半径」给尺寸：r=26 时外径 52，和 Bloub 团块（直径 46）看着一般大
    ui::drawGearIcon(s, cx, cy, (float)tile.iconScale, COL_ACCENT);
    break;
  case ICON_NOTE:
  default:
    // 音符墨迹重心偏左（符头在左、旗在右），右移半个 scale 做视觉居中
    ui::drawNoteIcon(s, cx + tile.iconScale / 2, cy, tile.iconScale, COL_ACCENT);
    break;
  }
}

// ---------------- 电池图标 ----------------
// 闪电：两道三角上下叠起来，中间在 x≈0 处接住，就是图标里那个折线箭头
static void drawBolt(const CjkSurface &s, int16_t cx, int16_t cy, uint16_t color)
{
  ui::fillTriangleAA(s, cx + 2, cy - 7, cx - 4, cy + 1, cx + 0, cy + 1, color);
  ui::fillTriangleAA(s, cx - 2, cy + 7, cx + 4, cy - 1, cx + 0, cy - 1, color);
}

// ---------------- HomeFace ----------------

void HomeFace::begin(Arduino_GFX *panel, Arduino_Canvas *canvas, Battery *bat)
{
  _panel = panel;
  _canvas = canvas;
  _canvasGfx = canvas ? (Arduino_GFX *)canvas : panel;
  _bat = bat;

  // 抗锯齿混合要直接写像素，只有 rotation 0 的 canvas 帧缓冲才是连续 RGB565
  _surf.fb = (canvas && canvas->getRotation() == 0) ? canvas->getFramebuffer() : nullptr;
  _surf.w = SCREEN_W;
  _surf.h = SCREEN_H;
  _surf.gfx = panel;

  if (!_stage)
    _stage = (uint16_t *)malloc((size_t)BATT_BOX_W * BATT_BOX_H * 2);
  if (!_stage)
    Serial.println("[UI] home 电池暂存分配失败，电量指示退化为整屏重绘");

  _forceDraw = true;
}

void HomeFace::flush()
{
  if (_canvas)
    _canvas->flush();
}

void HomeFace::drawTiles()
{
  for (int16_t i = 0; i < APP_COUNT; i++)
  {
    const HomeTile &tile = APPS[i];
    const int16_t x = tileX(i);

    ui::fillCircleAA(_surf, x, TILE_Y, TILE_R, COL_TILE);
    ui::strokeCircleAA(_surf, x, TILE_Y, TILE_R, 1.0f, COL_RING);
    drawTileIcon(_surf, tile, x, TILE_Y);

    // 文字按各自图标居中（以后一排多个功能时也对得上）
    const int nameW = cjkTextWidth(FONT_TITLE, tile.name);
    cjkDrawText(_surf, x - nameW / 2, NAME_Y, FONT_TITLE, COL_TEXT, tile.name);

    const int descW = cjkTextWidth(FONT_BODY, tile.desc);
    cjkDrawText(_surf, x - descW / 2, DESC_Y, FONT_BODY, COL_DIM, tile.desc);
  }
}

// 一段文字「墨迹」的垂直中心（相对行顶）。百分比要和电池图标上下居中时必须按墨迹量：
// 数字只占 yoff=7..24 那 17px，按 ascent 框（ascent/2）居中会整体偏低 4px ——
// 图标看着比数字沉下去一截，就是这个原因。
static int16_t textInkMid(const CjkFont &font, const char *utf8)
{
  int16_t top = 0;
  int16_t bottom = font.ascent;
  bool first = true;
  const char *p = utf8;
  while (*p)
  {
    const CjkGlyph *g = cjkFind(font, cjkNextCodepoint(p));
    if (!g)
      continue;
    const int16_t t = g->yoff;
    const int16_t b = (int16_t)(g->yoff + g->h);
    if (first || t < top)
      top = t;
    if (first || b > bottom)
      bottom = b;
    first = false;
  }
  return (int16_t)((top + bottom) / 2);
}

void HomeFace::drawBattery()
{
  // 整块擦掉再画：电量数字位数会变，留着上一帧的残影比多擦几个像素难看得多
  ui::fillRect(_surf, BATT_BOX_X0, BATT_BOX_Y0, BATT_BOX_W, BATT_BOX_H, COL_BG);

  const bool present = _bat && _bat->present();
  const bool charging = present && _bat->charging();
  const bool plugged = present && _bat->plugged();
  const int pct = present ? _bat->percent() : -1;

  // 没插电池（纯 USB 供电的开发板）：只留一圈极淡的轮廓，不编假数字
  // 平时和品牌字同一个灰度：主页首要是「选功能」，电量是次要信息，
  // 只有「插着电」和「快没电」才用彩色跳出来。
  uint16_t col = COL_DIMMER;
  uint16_t textCol = COL_DIMMER;
  if (!present)
  {
    col = COL_RING;
    textCol = COL_RING;
  }
  else if (plugged)
  {
    // 充电中：亮度 50%~100% 每 100ms 一步地呼吸，肉眼是「正在充」的活信号；
    // PMU 报充满时充电方向位会回到待机，这时闪电常亮，不再呼吸
    if (charging)
    {
      const uint32_t phase = (millis() / 100) & 0x0F;
      const uint8_t t = (uint8_t)(phase < 8 ? 16 - phase : 8 + (phase - 8));
      col = ui::dim565(COL_ACCENT, t);
    }
    else
    {
      col = COL_ACCENT;
    }
    textCol = COL_ACCENT;
  }
  else if (pct >= 0 && pct <= LOW_BATT_PCT)
  {
    col = COL_WARN;
    textCol = COL_WARN;
  }

  // 先算出整组有多宽再定位：百分比宽度随位数变（"8%" 33px / "84%" 46px / "100%" 59px），
  // 要按实际字宽一起居中，不能把图标钉在某个 x 上只让数字往左长 ——
  // 那样居中永远差着位数变化的那几个像素。
  char buf[8];
  const bool showText = present && pct >= 0;
  int16_t textW = 0;
  if (showText)
  {
    snprintf(buf, sizeof(buf), "%d%%", pct);
    textW = (int16_t)cjkTextWidth(FONT_BODY, buf);
  }

  const int16_t gap = showText ? BATT_TEXT_GAP : 0;
  const int16_t iconW = (int16_t)(2.0f * BATT_HW + 3.0f); // 主体 + 右侧正极凸点
  const int16_t left = (int16_t)(CX - (textW + gap + iconW) / 2);
  const int16_t iconCX = (int16_t)(left + textW + gap + BATT_HW);

  // 主体：一圈描边 + 右侧正极凸点
  ui::strokeRoundRectAA(_surf, iconCX, BATT_CY, BATT_HW, BATT_HH, BATT_R, BATT_BORDER, col);
  ui::fillRoundRectAA(_surf, iconCX + BATT_HW + 1.5f, BATT_CY, 1.5f, 5.0f, 1.2f, col);

  // 内腔（描边以内再留 2px 呼吸空间，电量条不会和描边糊成一根粗边）
  const float iw = BATT_HW - BATT_BORDER - 2.0f;
  const float ih = BATT_HH - BATT_BORDER - 1.0f;

  if (plugged)
  {
    // 插着电时不画电量条，直接放个闪电 —— 34x20 里又填色又叠闪电会糊成一团，
    // 电量另有右边的百分比数字
    drawBolt(_surf, iconCX, BATT_CY, COL_TEXT);
  }
  else if (present && pct > 0)
  {
    const float full = 2.0f * iw;
    float fw = full * (float)pct / 100.0f;
    if (fw < 3.0f)
      fw = 3.0f; // 1~5% 时至少留一小截，别看着像图标里头空着
    if (fw > full)
      fw = full;
    ui::fillRoundRectAA(_surf, (iconCX - iw) + fw * 0.5f, BATT_CY, fw * 0.5f, ih, 1.0f, col);
  }

  if (showText)
  {
    // 数字的墨迹中心和图标中心对齐，不是行框中心
    const int16_t yTop = (int16_t)(BATT_CY - textInkMid(FONT_BODY, buf));
    cjkDrawText(_surf, left, yTop, FONT_BODY, textCol, buf);
  }
}

void HomeFace::flushBatteryBox()
{
  // fb 为空（没有 canvas）时绘制直接落在面板上，不需要再推一次
  if (!_surf.fb || !_panel || !_stage)
    return;

  for (int16_t row = 0; row < BATT_BOX_H; row++)
    memcpy(_stage + (size_t)row * BATT_BOX_W,
           _surf.fb + (size_t)(BATT_BOX_Y0 + row) * _surf.w + BATT_BOX_X0,
           (size_t)BATT_BOX_W * 2);
  _panel->draw16bitRGBBitmap(BATT_BOX_X0, BATT_BOX_Y0, _stage, BATT_BOX_W, BATT_BOX_H);
}

void HomeFace::render()
{
  // 纯黑铺底，不画外圈：AMOLED 上黑就是「不发光」，让屏幕自己那条物理圆边当边界
  _canvasGfx->fillScreen(COL_BG);

  // 主页不显示 BLE 状态（蓝牙只在媒体页里才启动），顶部只有居中的电量指示 + 一行品牌字
  drawBattery();
  ui::drawCentered(_surf, FONT_BODY, BRAND_Y, COL_DIMMER, "Orbis");

  drawTiles();
  ui::drawCentered(_surf, FONT_BODY, HINT_Y, COL_DIMMER, "轻触图标进入");

  flush();
  _batRev = _bat ? _bat->revision() : 0;
}

void HomeFace::tick()
{
  if (!_canvasGfx)
    return;

  // 静态页：只有 invalidate() 之后才画一帧
  if (_forceDraw)
  {
    _forceDraw = false;
    render();
    return;
  }

  if (!_bat)
    return;

  bool dirty = false;
  if (_bat->revision() != _batRev)
  {
    _batRev = _bat->revision();
    dirty = true;
  }

  // 充电时让图标缓慢呼吸；不充电就把相位复位，下次插电从第一帧开始
  if (_bat->charging())
  {
    const uint32_t step = millis() / 100;
    if (step != _pulseStep)
    {
      _pulseStep = step;
      dirty = true;
    }
  }
  else
  {
    _pulseStep = 0xFFFFFFFFu;
  }

  if (!dirty)
    return;

  if (!_surf.fb || !_stage)
  {
    // 没有画布 / 暂存时的兜底：整屏重画（第一帧会闪一下，但不会停在旧电量上）
    render();
    return;
  }
  drawBattery();
  flushBatteryBox();
}

AppId HomeFace::onTouch(int16_t x, int16_t y)
{
  for (int16_t i = 0; i < APP_COUNT; i++)
  {
    const int16_t dx = x - tileX(i);
    const int16_t dy = y - TILE_Y;
    const int16_t r = TILE_R + TILE_HIT_PAD;
    if ((int32_t)dx * dx + (int32_t)dy * dy <= (int32_t)r * r)
    {
      Serial.printf("[UI] home tile %d -> app %d\n", i, (int)APPS[i].app);
      return APPS[i].app;
    }
  }
  return APP_NONE;
}
