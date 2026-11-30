#include "home_face.h"

#include <Arduino.h>

#include "board_pins.h"
#include "cjk_font.h"
#include "ui_draw.h"

// ---------------- 几何（圆心 233,233）----------------
static const int16_t CX = SCREEN_W / 2;
static const int16_t CY = SCREEN_H / 2;

static const int16_t RING_R_OUT = 230;
static const int16_t RING_R_IN = 224;

static const int16_t BRAND_Y = 100;
static const int16_t TILE_Y = 214;
static const int16_t TILE_R = 76;
static const int16_t TILE_GAP = 168;    // 有一排多个图标时，相邻图标中心距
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

// ---------------- 主页上的功能图标 ----------------
// 加功能：apps.h 加枚举值 → 下面的 APPS[] 加一行 → main.cpp 加分支
enum TileIcon : uint8_t
{
  ICON_NOTE,
  ICON_BLOB,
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
  {APP_MEDIA, "媒体", "音乐播放控制", ICON_NOTE, 17},
  {APP_BLOUB, "Bloub", "会眨眼的小墨点", ICON_BLOB, 30},
};

static const int16_t APP_COUNT = (int16_t)(sizeof(APPS) / sizeof(APPS[0]));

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
  case ICON_NOTE:
  default:
    // 音符墨迹重心偏左（符头在左、旗在右），右移半个 scale 做视觉居中
    ui::drawNoteIcon(s, cx + tile.iconScale / 2, cy, tile.iconScale, COL_ACCENT);
    break;
  }
}

// ---------------- HomeFace ----------------

void HomeFace::begin(Arduino_GFX *panel, Arduino_Canvas *canvas)
{
  _canvas = canvas;
  _canvasGfx = canvas ? (Arduino_GFX *)canvas : panel;

  // 抗锯齿混合要直接写像素，只有 rotation 0 的 canvas 帧缓冲才是连续 RGB565
  _surf.fb = (canvas && canvas->getRotation() == 0) ? canvas->getFramebuffer() : nullptr;
  _surf.w = SCREEN_W;
  _surf.h = SCREEN_H;
  _surf.gfx = panel;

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

void HomeFace::render()
{
  _canvasGfx->fillScreen(COL_BG);

  // 外圈和媒体页同一圈，切页时「容器」是连续的
  ui::strokeCircleAA(_surf, CX, CY, (RING_R_OUT + RING_R_IN) * 0.5f,
                     RING_R_OUT - RING_R_IN, COL_RING);

  // 主页不显示 BLE 状态（蓝牙只在媒体页里才启动），顶部只放一行品牌字
  ui::drawCentered(_surf, FONT_BODY, BRAND_Y, COL_DIMMER, "Orbis");

  drawTiles();
  ui::drawCentered(_surf, FONT_BODY, HINT_Y, COL_DIMMER, "轻触图标进入");

  flush();
}

void HomeFace::tick()
{
  if (!_canvasGfx)
    return;

  // 静态页：只有 invalidate() 之后才画一帧，平时一帧都不重绘
  if (!_forceDraw)
    return;
  _forceDraw = false;
  render();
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
