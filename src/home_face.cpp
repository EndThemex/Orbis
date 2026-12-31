#include "home_face.h"

#include <Arduino.h>
#include <esp_heap_caps.h>
#include <stdio.h>
#include <string.h>

#include "battery.h"
#include "board_pins.h"
#include "cjk_font.h"
#include "screen.h"
#include "te_sync.h"
#include "ui_draw.h"

// 翻页帧耗时统计：每次翻页结束在串口打一行「N 帧 / 绘制均值 / 推屏均值」，
// 用来核对优化的实际效果（数值会随 QSPI 时钟、PSRAM 状态波动）。
// 调优完改成 0；平时留着也只是每帧多两次 micros()
#define HOME_PROFILE 1

// ---------------- 几何（圆心 233,233）----------------
// 主页不画外圈了：AMOLED 黑底不发光，屏幕那条物理圆边自己就是边界。
static const int16_t CX = SCREEN_W / 2;
// 圆心 y。外圈删掉之后它不等于没用了：两侧的圆弧文字（drawArcText）是绕这个圆心
// 排成一圈字的，字底落在 ARC_EDGE_R 那条弧上，圆心偏一个像素整圈字都会歪。
static const int16_t CY = SCREEN_H / 2;

static const int16_t BRAND_Y = 100;
static const int16_t HINT_Y = 396;

// 功能页：图标居中不动，标题沿左边圆边、说明沿右边圆边排成一圈字。
// 图标圆心就是屏幕圆心（233,233）—— 页面上没有「图标下面的三行字」，
// 它终于能落在真正的正中：墨迹 153~313，上方空 66 到电量框，下方 43 到提示。
// 三个图标的 scale 按「墨迹高度一致」配，不是按比例统一放大：
//   音符 28 → 墨迹 84×112，Bloub 52 → 白团直径 104，齿轮 55 → 外径 110。
// 图标不再带圆底/描边，直接以墨迹落在纯黑页面上。
static const int16_t BIG_TILE_Y = 233;
// 图标 sprite 的边长：装得下最大墨迹（112 高 / 110 宽），四周留 4px 余量。
// 整块仍是黑底，贴上去不用抠图。
static const int16_t TILE_SPRITE_W = 120;
static const int16_t APP_HINT_Y = 356;

// 两侧文字：沿圆边排成一圈字，字底落在同一条圆弧上，每个字按切线方向旋转 ——
// 中文像印章的边款、英文像硬币的环文（字底朝外）。
// 字号：标题把 30px 字形放大到约 40px，说明直接用 30px（原来是 22px）。
// 放大靠绘制时缩放，不再多存一套大字号点阵 —— app 分区只剩 2.7MB，一套全字库要 4MB。
static const float ARC_EDGE_R = 214.0f;  // 字底所在的圆（屏半径 233，留 19px 边）
static const float TITLE_SCALE = 1.35f;  // 30px × 1.35 ≈ 40px
static const float DESC_SCALE = 1.00f;   // 30px 原尺寸
static const float ARC_GAP_DEG = 6.0f;   // 相邻两字之间留的圆心角（字距就是它）
static const float ARC_SWEEP_DEG = 30.0f; // 翻页时文字从本侧下方转进来要走的角

// 分页：拖动跟手 + 松手吸附 + 底部圆点。
// 吸附位移按帧步进（不按挂钟时间），缓动用 easeOutQuad(k)（k = 步数/总步数）：
//   晃动翻页固定 5 步（0.36 / 0.64 / 0.84 / 0.96 / 1.0，约 190ms）
//   拖动松手提交/回弹 2~3 步（从当前 _off 补完剩余距离）
// 一帧 = 绘制 + 等 TE + 推屏 ≈ 35~45ms；拖动帧跳过 TE 等待、不画弧形文字，约 25ms。
static const int16_t DOT_Y = 438;
static const int16_t DOT_GAP = 22;

// 松手结算阈值：拖动超过 120px（约屏高 26%）或快速轻甩（0.6px/ms）就翻页，否则回弹
static const int16_t HOME_DRAG_COMMIT_PX = 120;
static const float HOME_DRAG_FLICK_PX_MS = 0.6f;

// 主页：4 个读数排成 2×2 的圆角卡片网格，每张卡「标签在上、数值在下」。
//
// 以前是裸排的 2×2 文字网格，四组字直接浮在黑底上，信息块之间没有边界；
// 改成每格一张 150×100 的圆角卡（深色卡底 + 1px 描边），四组读数在圆屏中央
// 形成清楚的 2×2 分区，同时保留 AMOLED 黑底：
//   两列中心 153 / 313（卡宽 150、列间距 10），最宽的「02:34:11」占 252~374，
//   左右各留 14px 内边距；卡片外缘 x=78 / 388，离两侧弧形页名（内缘 x≈60 / 406）
//   和圆屏物理边都还有余量。
//   两行中心 206 / 318（卡高 100、行间距 12），上距品牌字墨迹 32px、
//   下距底部提示墨迹约 35px，上下留白基本对称。
// INFO_LABEL_DY / INFO_VALUE_DY 是「墨迹中心」相对卡片中心的偏移：标签在上、
// 数值在下，两者中心相距 42px，整组在卡内上下各留 16px 内边距。
static const int16_t INFO_COL_X[2] = {153, 313};
static const int16_t INFO_ROW_Y[2] = {206, 318};
static const int16_t INFO_LABEL_DY = -24;
static const int16_t INFO_VALUE_DY = 18;
static const int16_t INFO_CARD_W = 150;
static const int16_t INFO_CARD_H = 100;
static const float INFO_CARD_R = 20.0f;

// 卡片 sprite 四周多留 1px：圆角/描边的抗锯齿外沿要落在 sprite 内，否则会被裁掉
static const int16_t CARD_SPRITE_W = INFO_CARD_W + 2;
static const int16_t CARD_SPRITE_H = INFO_CARD_H + 2;

// ---------------- 配色（和媒体页同一套）----------------
static const uint16_t COL_BG = UI_RGB565(0, 0, 0);
static const uint16_t COL_CARD = UI_RGB565(12, 17, 25);    // 卡片底：极暗蓝灰，黑底上隐约可辨
static const uint16_t COL_CARD_EDGE = UI_RGB565(36, 46, 62); // 卡片描边
static const uint16_t COL_RING = UI_RGB565(38, 46, 60);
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
// 加功能：apps.h 加枚举值 → 下面的 APPS[] 加一行 → main.cpp 加分支。
// 每页只显示一个，scale 按「墨迹高度 110 左右」配（纯黑底上没有圆底兜着，再大就显空）。
enum TileIcon : uint8_t
{
  ICON_CLOCK,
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
  {APP_CLOCK, "时钟", "数字表盘", ICON_CLOCK, 50},
  {APP_MEDIA, "媒体", "播放控制", ICON_NOTE, 28},
  {APP_BLOUB, "Bloub", "眨眼小墨点", ICON_BLOB, 52},
  {APP_SETTINGS, "设置", "屏幕亮度", ICON_GEAR, 55},
};

static const int16_t APP_COUNT = (int16_t)(sizeof(APPS) / sizeof(APPS[0]));

static void drawTileIcon(const CjkSurface &s, const HomeTile &tile, int16_t cx, int16_t cy)
{
  switch (tile.icon)
  {
  case ICON_CLOCK:
    ui::drawDigitalClockIcon(s, cx, cy, (float)tile.iconScale, COL_ACCENT);
    break;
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
      ui::fillCapsuleAA(s, cx + sx * eyeDX, cy + eyeDY, eyeStem, eyeR, COL_BG);
    break;
  }
  case ICON_GEAR:
    // 齿轮按「齿顶半径」给尺寸：r=55 时外径 110，和 Bloub 白团（104）看着一般大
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

// 居中绘制：整行跟着 dy 上下走（翻页时整页竖向滑）
static void drawCenteredAt(const CjkSurface &s, const CjkFont &font, int yTop, uint16_t color,
                           const char *text, int16_t dy)
{
  const int w = cjkTextWidth(font, text);
  cjkDrawText(s, (s.w - w) / 2, yTop + dy, font, color, text);
}

// ---------------- HomeFace ----------------

void HomeFace::begin(Arduino_GFX *panel, Arduino_Canvas *canvas, Battery *bat)
{
  _canvasGfx = canvas ? (Arduino_GFX *)canvas : panel;
  _bat = bat;

  // 分页总数 = 主页 1 页 + 每个功能各 1 页
  _pageCount = (int16_t)(1 + APP_COUNT);

  // 抗锯齿混合要直接写像素，只有 rotation 0 的 canvas 帧缓冲才是连续 RGB565
  _surf.fb = (canvas && canvas->getRotation() == 0) ? canvas->getFramebuffer() : nullptr;
  _surf.w = SCREEN_W;
  _surf.h = SCREEN_H;
  _surf.gfx = panel;

  // 电池框的局部推屏不再需要自己的暂存：screen::push() 内部统一处理
  // （0° 下它会按行拷进自己的 stage，90/270 下顺便做重排）

  // 功能图标各预渲染成 sprite（PSRAM）：翻页时图标每帧都换位置，
  // 实时画一个直径 110 的抗锯齿图形每帧要跑十几万次覆盖率混合，
  // 两页一起 ~8ms/帧；预渲染后每帧只剩 120 行 memcpy（<1ms）。
  // 首次进入页面的那一帧也受益，因为 begin() 就把三块都画好了。
  if (!_tiles && _surf.fb)
  {
    const size_t bytes = (size_t)TILE_SPRITE_W * TILE_SPRITE_W * 2 * APP_COUNT;
    _tiles = (uint16_t *)heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM);
    if (!_tiles)
      _tiles = (uint16_t *)malloc(bytes); // PSRAM 不可用时退回内部 RAM（8MB 板上很少发生）
    if (_tiles)
      for (int16_t i = 0; i < APP_COUNT; i++)
        renderTileSprite(i);
    else
      Serial.println("[UI] home 图标 sprite 分配失败，退回逐帧绘制");
  }

  // 卡片底图同样预渲染成一张 sprite（PSRAM）：4 张卡每帧整块拷贝，
  // 比逐帧跑 4 次圆角矩形的浮点距离场快得多（那套 AA 几何是给电池图标这种
  // 小件用的，整卡面积摊到每帧要十几毫秒）
  if (!_cardSprite && _surf.fb)
  {
    const size_t bytes = (size_t)CARD_SPRITE_W * CARD_SPRITE_H * 2;
    _cardSprite = (uint16_t *)heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM);
    if (!_cardSprite)
      _cardSprite = (uint16_t *)malloc(bytes);
    if (_cardSprite)
      renderCardSprite();
    else
      Serial.println("[UI] home 卡片 sprite 分配失败，退回逐帧绘制");
  }

  _forceDraw = true;
}

void HomeFace::renderCardSprite()
{
  if (!_cardSprite)
    return;

  memset(_cardSprite, 0, (size_t)CARD_SPRITE_W * CARD_SPRITE_H * 2);
  CjkSurface s{_cardSprite, CARD_SPRITE_W, CARD_SPRITE_H, nullptr};
  const float cx = (float)CARD_SPRITE_W * 0.5f;
  const float cy = (float)CARD_SPRITE_H * 0.5f;
  const float hw = (float)INFO_CARD_W * 0.5f;
  const float hh = (float)INFO_CARD_H * 0.5f;
  ui::fillRoundRectAA(s, cx, cy, hw, hh, INFO_CARD_R, COL_CARD);
  ui::strokeRoundRectAA(s, cx, cy, hw, hh, INFO_CARD_R, 1.0f, COL_CARD_EDGE);
}

void HomeFace::renderTileSprite(int16_t appIndex)
{
  if (!_tiles)
    return;

  const int16_t side = TILE_SPRITE_W;
  const int16_t c = side / 2;
  uint16_t *buf = _tiles + (size_t)appIndex * side * side;
  memset(buf, 0, (size_t)side * side * 2); // 空白处就是页面底色（黑），整块贴上去不用抠图

  CjkSurface s{buf, side, side, nullptr};
  drawTileIcon(s, APPS[appIndex], c, c);
}

// 整块位图拷到画布（带裁剪）：sprite 一定宽于可见区域吗？不是 —— 上下滑时
// 它会被屏幕边缘裁掉一部分，逐行 memcpy 只拷落在屏内的那几列/几行
static void blitSprite(const CjkSurface &s, const uint16_t *src, int16_t sw, int16_t sh,
                       int16_t dx, int16_t dy)
{
  if (!s.fb)
    return;

  int16_t y0 = 0, y1 = sh, x0 = 0, x1 = sw;
  if (dy < 0)
    y0 = -dy;
  if (dy + sh > s.h)
    y1 = s.h - dy;
  if (dx < 0)
    x0 = -dx;
  if (dx + sw > s.w)
    x1 = s.w - dx;
  if (x1 <= x0 || y1 <= y0)
    return;

  const int16_t n = x1 - x0;
  for (int16_t y = y0; y < y1; y++)
    memcpy(s.fb + (size_t)(dy + y) * s.w + (dx + x0),
           src + (size_t)y * sw + x0, (size_t)n * 2);
}

void HomeFace::flush()
{
  // 推屏卡在面板帧首（TE 上升沿）：一次推屏 17~20ms，横跨面板 16.7ms 的刷新
  // 边界时屏幕上半旧帧、下半新帧，滑动时就是一条肉眼可见的撕裂线。
  // TE 没接好会自动禁用（见 te_sync.cpp），这里不用关心。
  // 只在主页等 TE：媒体页推的是小条带，等了反而拖慢滚动。
  // 拖动帧不等 TE：省掉平均 8ms（最多 16.7ms）的等待，降低跟手延迟；
  // 内容在动时偶发撕裂也不明显，松手吸附和静止帧仍然同步。
  if (!_dragging)
    teSyncWait();
  screen::pushAll();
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

// ---------------- 沿圆边排字 ----------------
// 每个字单独定位 + 单独旋转：字底落在同一个半径（ARC_EDGE_R）上 = 一条圆弧基线，
// 字的「下」朝向半径外，阅读方向沿切线。左列（θ≈180）从上往下读、右列（θ≈0）
// 从下往上读 —— 这是「字底贴圆边」唯一自洽的排法（想让右列也从上往下读，
// 就得把字镜像，那是另一回事）。
// 间距全部用圆心角表示：字宽/半径 = 这个字占的角度，放大字号时弧长自然变宽，
// 不用再去改任何像素常量。
static void drawArcText(const CjkSurface &s, const CjkFont &font, const char *utf8,
                        float centerDeg, float scale, float sweepDeg, uint16_t color)
{
  const float rad = 0.0174532925f;
  const float R_REF = ARC_EDGE_R - 20.0f; // 估算字宽用的参考半径（字心大致在这圈）
  const float gap = ARC_GAP_DEG * rad;

  // 先量整列占多少角度，才能让它以 centerDeg 为轴居中
  float total = 0.0f;
  int16_t n = 0;
  for (const char *p = utf8; *p;)
  {
    const CjkGlyph *g = cjkFind(font, cjkNextCodepoint(p));
    if (!g || !g->w)
      continue;
    n++;
    total += (float)g->adv * scale / R_REF;
  }
  if (!n)
    return;
  total += (float)(n - 1) * gap;

  // θ 沿阅读方向递减：首字从 center + sweep + 总角一半 开始往回走
  float theta = (centerDeg + sweepDeg) * rad + total * 0.5f;
  float acc = 0.0f;
  for (const char *p = utf8; *p;)
  {
    const CjkGlyph *g = cjkFind(font, cjkNextCodepoint(p));
    if (!g || !g->w)
      continue;

    const float span = (float)g->adv * scale / R_REF;
    const float tc = theta - acc - span * 0.5f;                  // 字心所在角度
    const float rInk = ARC_EDGE_R - (float)g->h * scale * 0.5f;  // 字底压在 ARC_EDGE_R 上
    const float px = (float)CX + rInk * cosf(tc);
    const float py = (float)CY + rInk * sinf(tc);
    // 局部 +x（阅读方向）指向 θ 递减，局部 +y（字底）指向半径外
    cjkDrawGlyphRotated(s, font, g, px, py, tc - 1.5707963f, scale, color);

    acc += span + gap;
  }
}

// 沿圆边转进来的文字一边转、一边从黑里亮起来。
// 旧页的文字是直接丢掉的（两页会撞在同一个圆环上），如果新页的字一上来就是全亮，
// 那一帧看着像「文字跳到了下面」。翻页只有 5 帧，从接近全黑起步才盖得住这个硬切。
static uint16_t sweepColor(uint16_t base, float sweepDeg)
{
  if (sweepDeg == 0.0f)
    return base; // 已经到位：不额外算比例，省掉每帧几十次除法
  float p = 1.0f - fabsf(sweepDeg) / ARC_SWEEP_DEG;
  if (p < 0.0f)
    p = 0.0f;
  const uint8_t t = (uint8_t)(2.0f + 14.0f * p);
  return (t >= 16) ? base : ui::dim565(base, t);
}

// 一格读数：先铺一张圆角卡，再在卡内排标签（22px 灰）在上、数值（30px）在下，
// 各自按墨迹中心对齐到卡片中心 + dy
void HomeFace::drawInfoCell(int16_t col, int16_t row, const char *label, const char *value,
                            uint16_t valueColor, int16_t dy)
{
  const int16_t cx = INFO_COL_X[col];
  const int16_t cy = (int16_t)(INFO_ROW_Y[row] + dy);

  // 卡片底图：sprite 整块拷贝；分配失败时退回逐帧 AA 绘制（慢但不会错位）
  if (_cardSprite)
  {
    blitSprite(_surf, _cardSprite, CARD_SPRITE_W, CARD_SPRITE_H,
               (int16_t)(cx - CARD_SPRITE_W / 2), (int16_t)(cy - CARD_SPRITE_H / 2));
  }
  else
  {
    const float hw = (float)INFO_CARD_W * 0.5f;
    const float hh = (float)INFO_CARD_H * 0.5f;
    ui::fillRoundRectAA(_surf, (float)cx, (float)cy, hw, hh, INFO_CARD_R, COL_CARD);
    ui::strokeRoundRectAA(_surf, (float)cx, (float)cy, hw, hh, INFO_CARD_R, 1.0f, COL_CARD_EDGE);
  }

  // 标签和数值各自按实际字宽在卡片中心居中：数值位数会变（"42 C" 65px /
  // "02:34:11" 122px），定死一个 x 的话换个数就歪了
  const int16_t labelTop = (int16_t)(cy + INFO_LABEL_DY - textInkMid(FONT_BODY, label));
  cjkDrawText(_surf, cx - cjkTextWidth(FONT_BODY, label) / 2, labelTop, FONT_BODY, COL_DIM,
              label);

  const int16_t valueTop = (int16_t)(cy + INFO_VALUE_DY - textInkMid(FONT_TITLE, value));
  cjkDrawText(_surf, cx - cjkTextWidth(FONT_TITLE, value) / 2, valueTop, FONT_TITLE, valueColor,
              value);
}

void HomeFace::drawInfoPage(int16_t dy, float sweepDeg, bool labels)
{
  drawCenteredAt(_surf, FONT_BODY, BRAND_Y, COL_DIMMER, "Orbis", dy);

  const bool present = _bat && _bat->present();
  const uint16_t mv = present ? _bat->millivolts() : 0;
  char buf[24];

  // 电量百分比已经在顶部常驻，这里给电压：能看出是不是刚拔电、充电充到哪一段
  if (present && mv > 0)
    snprintf(buf, sizeof(buf), "%u.%02u V", (unsigned)(mv / 1000u),
             (unsigned)((mv % 1000u) / 10u));
  else
    snprintf(buf, sizeof(buf), "--");
  drawInfoCell(0, 0, "电池", buf, COL_TEXT, dy);

  // 已运行：millis() 只在复位时归零，一眼看出是不是刚重启过（也顺便当个秒表）
  const uint32_t up = millis() / 1000u;
  snprintf(buf, sizeof(buf), "%lu:%02lu:%02lu", (unsigned long)(up / 3600u),
           (unsigned long)((up / 60u) % 60u), (unsigned long)(up % 60u));
  drawInfoCell(1, 0, "运行", buf, COL_TEXT, dy);

  // 芯片温度：ESP32-S3 片内传感器，读数比环境高 10~20℃，只用来发现「烫了」。
  // 字体里没有 ℃ / °，所以单位只能写 ASCII 的 C
  const int tc = (int)(temperatureRead() + 0.5f);
  snprintf(buf, sizeof(buf), "%d C", tc);
  drawInfoCell(0, 1, "温度", buf, tc >= 70 ? COL_WARN : COL_TEXT, dy);

  // 空闲堆：跑久了往下掉就是有泄漏，配合「运行」一起看
  snprintf(buf, sizeof(buf), "%lu KB", (unsigned long)(ESP.getFreeHeap() / 1024u));
  drawInfoCell(1, 1, "内存", buf, COL_TEXT, dy);

  // 两侧的页名：和功能页同一套排法（左列中心 180°、右列 0°，字底压在圆边上），
  // 这样「主页」和「媒体 / Bloub / 设置」在翻页时是同一个视觉语汇 —— 翻到哪一页，
  // 圆边上就写着哪一页。旧页滑走时文字直接丢掉，理由同 drawAppPage
  if (labels)
  {
    drawArcText(_surf, FONT_TITLE, "主页", 180.0f, TITLE_SCALE, sweepDeg,
                sweepColor(COL_TEXT, sweepDeg));
    drawArcText(_surf, FONT_TITLE, "HOME", 0.0f, DESC_SCALE, -sweepDeg,
                sweepColor(COL_DIM, sweepDeg));

    // 默认页要告诉人「功能在两边」：不写这句，第一次上电的人只会盯着数据看。
    // 提示固定在原位、和页名一起淡入 —— 原来只在 dy==0 那一帧画，
    // 翻页的 5 帧里它会整个消失，落定才「弹」回来
    drawCenteredAt(_surf, FONT_BODY, HINT_Y, sweepColor(COL_DIMMER, sweepDeg), "滑动切换",
                   0);
  }
}

void HomeFace::drawAppPage(int16_t appIndex, int16_t dy, float sweepDeg, bool labels)
{
  if (appIndex < 0 || appIndex >= APP_COUNT)
    return;

  const HomeTile &tile = APPS[appIndex];
  const int16_t cy = (int16_t)(BIG_TILE_Y + dy);

  // 图标整块上下滑：旧页往上走、新页从下面进来。
  // 有 sprite 就整块 memcpy（<1ms）；滚出屏幕时连拷贝一起跳过。
  // 没有 sprite（分配失败）才退回实时绘制，那条路要跑 26 万次距离判定
  if (cy + TILE_SPRITE_W / 2 > 0 && cy - TILE_SPRITE_W / 2 < SCREEN_H)
  {
    if (_tiles)
      blitSprite(_surf, _tiles + (size_t)appIndex * TILE_SPRITE_W * TILE_SPRITE_W,
                 TILE_SPRITE_W, TILE_SPRITE_W, CX - TILE_SPRITE_W / 2, cy - TILE_SPRITE_W / 2);
    else
    {
      drawTileIcon(_surf, tile, CX, cy);
    }
  }

  // 文字不跟图标上下走：它沿圆边从下方转进来（sweepDeg 从 -ARC_SWEEP_DEG 收到 0）。
  // 只有「停下来的那页」和「滑进来的那页」画文字 —— 两页的文字会撞在同一个圆环上，
  // 旧页滑走时把文字直接丢掉，反正它 5 帧就没了
  if (labels)
  {
    // 一边沿圆边转、一边从黑里亮起来（见 sweepColor）
    const uint16_t nameCol = sweepColor(COL_TEXT, sweepDeg);
    const uint16_t descCol = sweepColor(COL_DIM, sweepDeg);

    // 左列中心 180°、右列 0°；同一个 sweep 取反号，两边才会一起从本侧下方转上来
    drawArcText(_surf, FONT_TITLE, tile.name, 180.0f, TITLE_SCALE, sweepDeg, nameCol);
    drawArcText(_surf, FONT_TITLE, tile.desc, 0.0f, DESC_SCALE, -sweepDeg, descCol);

    // 同主页：提示固定在原位、随 sweep 淡入，翻页过程中不再消失
    drawCenteredAt(_surf, FONT_BODY, APP_HINT_Y, sweepColor(COL_DIMMER, sweepDeg), "轻触进入",
                   0);
  }
}

void HomeFace::drawDots(int16_t active)
{
  // 当前页一个实心大点、其余小点。小点用 3px + COL_DIM：2px 在 466 屏上太暗，
  // 远看只剩一个点，会让人以为总共只有一页
  for (int16_t i = 0; i < _pageCount; i++)
  {
    const int16_t x = (int16_t)(CX + i * DOT_GAP - ((_pageCount - 1) * DOT_GAP) / 2);
    if (i == active)
      ui::fillCircleAA(_surf, x, DOT_Y, 4, COL_TEXT);
    else
      ui::fillCircleAA(_surf, x, DOT_Y, 3, COL_DIM);
  }
}

void HomeFace::drawPage(int16_t page, int16_t dy, float sweepDeg, bool labels)
{
  if (page <= HOME_PAGE_INFO)
    drawInfoPage(dy, sweepDeg, labels);
  else
    drawAppPage((int16_t)(page - HOME_PAGE_FIRST_APP), dy, sweepDeg, labels);
}

void HomeFace::drawBattery()
{
  // 整块擦掉再画：电量数字位数会变，留着上一帧的残影比多擦几个像素难看得多。
  // 擦除框固定不动（局部推屏就靠这个位置），而且它画在所有页之后 ——
  // 竖向翻页时图标从它后面经过，不能被盖住。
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
  // 只推电池那一块。以前是「按行拷进 _stage 再 draw16bitRGBBitmap」，
  // 现在交给 screen::push()：它内部同样按行拷（0° 下），但用批量 writePixels
  // 推屏，比驱动里逐像素 write16 快得多；90/270 下这块也会跟着转。
  screen::push(BATT_BOX_X0, BATT_BOX_Y0, BATT_BOX_W, BATT_BOX_H);
}

void HomeFace::render()
{
  const uint32_t t0 = micros();

  // 纯黑铺底，不画外圈：AMOLED 上黑就是「不发光」，让屏幕自己那条物理圆边当边界。
  // Canvas::fillScreen 是逐像素写 16bit（21.7 万次循环）；黑底直接 memset，
  // PSRAM 写带宽跑得满得多 —— 翻页时这一步每帧都要做，省下来就是帧率
  if (_surf.fb && COL_BG == 0)
    memset(_surf.fb, 0, (size_t)SCREEN_W * SCREEN_H * 2);
  else
    _canvasGfx->fillScreen(COL_BG);

  // 拖动中优先走拖动分支：只有位移非 0 才画两页（死区/拖回原点按静止页画）
  // 吸附/晃动翻页用 _animating 而不是 _off 判断：swipe() 刚置好状态时 _off 还是 0，
  // 只看 _off 会走单页分支，目标页就不画了，圆点却已经跳过去了
  if (_dragging)
  {
    if (_off == 0 || _dragDir == 0)
    {
      // 还在死区内（或拖回原点）：和静止页一样画，手指再动一下才隐藏弧形文字
      drawPage(_page, 0, 0.0f, true);
    }
    else
    {
      // 拖动帧：两页都只画图标/文字，不画弧形页名（逐像素旋转采样太贵）
      drawPage(_animFrom, _off, 0.0f, false);
      drawPage(_animTo, (int16_t)(_off + _toDy0), 0.0f, false);
    }
  }
  else if (_animating || _off != 0)
  {
    // 旧页整块往上/往下滑走，新页从另一侧滑进来（两者正好相距一屏）。
    // 弧形文字只画在「最终停在中间的那一页」上，并且带 sweep —— 它沿圆边从
    // 「该页进来那一侧」转进最终位置：往上翻时新页从下面来，文字也从下往上转；
    // 回弹时起点页从上面回来，文字从上往下转回原位。
    const float signTo = (_toDy0 > 0) ? -1.0f : 1.0f;
    if (_labelOnTo)
    {
      const int16_t dyTo = (int16_t)(_off + _toDy0);
      const int16_t ady = (int16_t)(dyTo < 0 ? -dyTo : dyTo);
      const float sweep = signTo * (float)ARC_SWEEP_DEG * ((float)ady / (float)SCREEN_H);
      drawPage(_animFrom, _off, 0.0f, false);
      drawPage(_animTo, dyTo, sweep, true);
    }
    else
    {
      const int16_t ady = (int16_t)(_off < 0 ? -_off : _off);
      const float sweep = -signTo * (float)ARC_SWEEP_DEG * ((float)ady / (float)SCREEN_H);
      drawPage(_animFrom, _off, sweep, true);
      drawPage(_animTo, (int16_t)(_off + _toDy0), 0.0f, false);
    }
  }
  else
  {
    drawPage(_page, 0, 0.0f, true);
  }

  // 电量固定不动，而且画在页之后：竖向翻页时图标会从它后面经过，不能被盖住
  drawBattery();

  // 圆点固定不动：它属于整个分页容器，不属于某一页。
  // 过半才翻点，和页面一起到位；一开始就翻会显得「点跑在页面前面」
  int16_t dotActive = _page;
  if (_animating || (_dragging && _off != 0 && _dragDir != 0))
  {
    const int16_t half = (int16_t)(SCREEN_H / 2);
    const bool passed = (_toDy0 > 0) ? (_off < -half) : (_off > half);
    dotActive = passed ? _animTo : _animFrom;
  }
  drawDots(dotActive);

  // 帧耗时统计：翻页时每帧都记，动画结束打一行均值（HOME_PROFILE 才打印）。
  // micros() 两次 ~2µs，相比 20ms 的一帧可以忽略
  const uint32_t t1 = micros(); // 绘制完成
  flush();
  const uint32_t t2 = micros();
  _profDrawUs += t1 - t0;
  _profFlushUs += t2 - t1;
  _profFrames++;

  _batRev = _bat ? _bat->revision() : 0;
  _lastSec = millis() / 1000;
}

void HomeFace::dragTo(int16_t dy)
{
  // 吸附动画还没结束时不接管：一次触摸也就一百多毫秒，等它落定即可
  if (!_canvasGfx || _pageCount <= 1 || _animating)
    return;

  if (dy > SCREEN_H)
    dy = SCREEN_H;
  if (dy < -SCREEN_H)
    dy = (int16_t)(-SCREEN_H);

  if (!_dragging)
  {
    _dragging = true;
    _dragDirty = false;
    _dragDir = 0;
    _animFrom = _page;
    _animTo = _page;
    _toDy0 = 0;
    _off = 0;
    _labelOnTo = true;
    _animT0 = millis();
    _profDrawUs = 0;
    _profFlushUs = 0;
    _profFrames = 0;
  }

  if (dy == 0)
  {
    // 拖回原点：恢复成静止页（弧形文字也跟着回来）
    if (_off != 0 || _dragDir != 0)
    {
      _dragDir = 0;
      _off = 0;
      _animFrom = _page;
      _animTo = _page;
      _toDy0 = 0;
      _dragDirty = true;
    }
    return;
  }

  const int8_t dir = (dy < 0) ? 1 : -1;
  if (dir != _dragDir)
  {
    // 中途反向：相邻页换到另一侧，首尾循环照旧
    _dragDir = dir;
    _animDir = dir;
    _animFrom = _page;
    _animTo = (int16_t)((_page + dir + _pageCount) % _pageCount);
    _toDy0 = (dir > 0) ? SCREEN_H : (int16_t)(-SCREEN_H);
  }
  if (dy != _off)
  {
    _off = dy;
    _dragDirty = true;
  }
}

void HomeFace::dragEnd(float velocityPxMs)
{
  if (!_dragging)
    return;
  _dragging = false;
  _dragDirty = false;

#if HOME_PROFILE
  if (_profFrames)
    Serial.printf("[UI] home 拖动 %u 帧 / %lums，绘制均值 %.1fms，推屏均值 %.1fms\n",
                  _profFrames, (unsigned long)(millis() - _animT0),
                  _profDrawUs / 1000.0f / _profFrames,
                  _profFlushUs / 1000.0f / _profFrames);
#endif
  _profDrawUs = 0;
  _profFlushUs = 0;
  _profFrames = 0;

  if (_off == 0 || _dragDir == 0)
  {
    _off = 0;
    _animFrom = _page;
    _animTo = _page;
    _toDy0 = 0;
    _dragDir = 0;
    return;
  }

  // 位移够远，或者朝着拖动方向快速轻甩，就提交翻页；否则回弹回当前页
  const int16_t absOff = (int16_t)(_off < 0 ? -_off : _off);
  bool commit = absOff >= HOME_DRAG_COMMIT_PX;
  if (!commit)
  {
    if (_dragDir > 0 && velocityPxMs <= -HOME_DRAG_FLICK_PX_MS)
      commit = true;
    else if (_dragDir < 0 && velocityPxMs >= HOME_DRAG_FLICK_PX_MS)
      commit = true;
  }

  _settleFromOff = _off;
  if (commit)
  {
    _settleCommit = true;
    _labelOnTo = true;
    // 往上翻时目标页最终要走到 -SCREEN_H（旧页往上走），往下翻反过来
    _settleToOff = (_toDy0 > 0) ? (int16_t)(-SCREEN_H) : SCREEN_H;
  }
  else
  {
    _settleCommit = false;
    _labelOnTo = false;
    _settleToOff = 0;
  }

  const int16_t remain = (int16_t)((_settleToOff - _off < 0) ? -(_settleToOff - _off)
                                                            : (_settleToOff - _off));
  _settleSteps = (remain <= 0) ? 1 : (remain <= 60 ? 2 : 3);
  _animStep = 0;
  _animT0 = millis();
  _animating = true;
  Serial.printf("[UI] home drag %s %d -> %d\n", commit ? "commit" : "cancel", (int)_off,
                (int)_settleToOff);
}

void HomeFace::swipe(int8_t dir)
{
  if (!_canvasGfx || _animating || _dragging || _pageCount <= 1)
    return; // 只有一页时翻页没有意义（理论上不会发生：主页 + 至少一个功能）

  // 循环翻页：最后一页再往上推绕回第一页，第一页往下拉退到最后一页。
  // 手势永远有下一页可翻，所以「滑到头什么都不发生」那个分支没有了。
  // 注意动画方向必须按 dir 记，不能靠比较两页大小 —— 绕回时 _animTo < _animFrom，
  // 但整段动画仍然该往上走
  _animDir = dir;
  const int16_t next = (int16_t)((_page + dir + _pageCount) % _pageCount);

  _animFrom = _page;
  _animTo = next;
  // dir=+1（下一功能）：旧页往上走、新页从下面进来；反过来从上面进来
  _toDy0 = (dir > 0) ? SCREEN_H : (int16_t)(-SCREEN_H);
  _off = 0;
  // 晃动翻页保持原来的 5 帧固定动画（easeOutQuad 的 5 等分采样）
  _settleFromOff = 0;
  _settleToOff = (dir > 0) ? (int16_t)(-SCREEN_H) : SCREEN_H;
  _settleSteps = 5;
  _settleCommit = true;
  _labelOnTo = true;
  _animStep = 0;
  _animT0 = millis(); // 只用于统计总时长，不参与动画推进
  _animating = true;
  _profDrawUs = 0;
  _profFlushUs = 0;
  _profFrames = 0;

  // 这里不再立刻 render：屏幕上本来就是静止的旧页，画一帧位移 0 的画面
  // 等于多推一整屏（~40ms）。本轮 loop 紧接着的 tick() 会直接画出第一步 36%
  Serial.printf("[UI] home 切页 %d -> %d\n", _animFrom, _animTo);
}

void HomeFace::tick()
{
  if (!_canvasGfx)
    return;

  // 拖动中：只有手指位置变了才重绘一帧，停住就不推屏
  if (_dragging)
  {
    if (_dragDirty)
    {
      _dragDirty = false;
      render();
    }
    return;
  }

  if (_animating)
  {
    // 收尾：最后一步已经把目标页画成「位移 0」，这里不再整屏重绘一次。
    // 以前结束分支无条件 render()，那一帧和上一帧视觉上一模一样，白推 40ms
    if (_animStep >= _settleSteps)
    {
#if HOME_PROFILE
      if (_profFrames)
        Serial.printf("[UI] home %s %u 帧 / %lums，绘制均值 %.1fms，推屏均值 %.1fms\n",
                      _settleCommit ? "翻页" : "回弹", _profFrames,
                      (unsigned long)(millis() - _animT0),
                      _profDrawUs / 1000.0f / _profFrames,
                      _profFlushUs / 1000.0f / _profFrames);
#endif
      _profDrawUs = 0;
      _profFlushUs = 0;
      _profFrames = 0;
      _animating = false;
      _page = _settleCommit ? _animTo : _animFrom;
      _off = 0;
      _animFrom = _page;
      _animTo = _page;
      _toDy0 = 0;
      _dragDir = 0;
      _labelOnTo = true;
      return;
    }

    // 每帧推进一步：位移只由步数决定，不受这一帧画了多久影响。
    // easeOutQuad(k) = 1 - (1-k)^2：5 步时正好是 0.36/0.64/0.84/0.96/1.0，
    // 拖动松手则从当前 _off 补完剩余距离到 0 或 ±一屏
    _animStep++;
    int16_t nextOff;
    if (_animStep >= _settleSteps)
    {
      nextOff = _settleToOff;
    }
    else
    {
      const float k = (float)_animStep / (float)_settleSteps;
      const float p = 1.0f - (1.0f - k) * (1.0f - k);
      const float v = (float)_settleFromOff +
                      ((float)_settleToOff - (float)_settleFromOff) * p;
      nextOff = (int16_t)(v + (v >= 0.0f ? 0.5f : -0.5f));
    }
    _off = nextOff;
    render();
    return;
  }

  // 静态页：只有 invalidate() 之后才画一帧
  if (_forceDraw)
  {
    _forceDraw = false;
    render();
    return;
  }

  if (!_bat)
    return;

  // 主页的「运行时长」每秒都在走，整页重绘一次。
  // 40ms 推屏、1s 一次，占空比 4%，比再切一块局部脏区省事得多
  if (_page == HOME_PAGE_INFO)
  {
    const uint32_t sec = millis() / 1000;
    if (sec != _lastSec)
    {
      render();
      return;
    }
  }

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

  if (!_surf.fb)
  {
    // 没有画布时的兜底：整屏重画（第一帧会闪一下，但不会停在旧电量上）
    render();
    return;
  }
  drawBattery();
  flushBatteryBox();
}

AppId HomeFace::onTouch(int16_t x, int16_t y)
{
  // 主页没有可点的东西；滑动途中也别响应（手指还没离开屏幕）
  if (_page == HOME_PAGE_INFO || _off != 0)
    return APP_NONE;

  // 顶部那一带是电量 + 品牌字，点了不该进功能
  if (y < 110)
    return APP_NONE;

  // 底部圆点那一行是「页码」，不是按钮：点它什么都不做，别让它顺手进功能
  if (y > 420)
    return APP_NONE;

  // 一页只有一个功能，所以不要求命中图标 —— 图标、左侧标题、右侧说明、
  // 甚至它们之间的空白都算。文字挪到两侧以后，「半径 180 的圆」已经盖不住
  // 贴在圆边上的那两列了（x≈24 处离圆心 209），干脆放宽成整页。
  // x 没用到，留着是为了和 apps 里其它页面的 onTouch(x, y) 签名一致
  (void)x;

  const int16_t idx = (int16_t)(_page - HOME_PAGE_FIRST_APP);
  if (idx < 0 || idx >= APP_COUNT)
    return APP_NONE;

  Serial.printf("[UI] home page %d -> app %d\n", _page, (int)APPS[idx].app);
  return APPS[idx].app;
}
