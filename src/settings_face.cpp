#include "settings_face.h"

#include <Arduino.h>
#include <Preferences.h>
#include <esp_heap_caps.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "board_pins.h"
#include "config.h"
#include "ui_draw.h"

// ---------------- 几何（圆心 233,233）----------------
static const int16_t CX = SCREEN_W / 2;

// 多了一行开关，整列整体上移压紧：圆屏上下边缘是弧线，内容挤在中间才不贴边
static const int16_t TITLE_Y = 44;   // 「设置」
static const int16_t VALUE_Y = 86;   // 百分比
static const int16_t SUN_CY = 152;   // 中间那颗随亮度变大的太阳
static const int16_t TRACK_Y = 214;  // 滑块轨道
static const int16_t TRACK_HW = 97;  // 轨道半宽 → x 136~330
static const int16_t TRACK_HH = 5;
static const int16_t KNOB_R = 15;
static const int16_t TOG_Y = 288;    // 开关行中心
static const int16_t HINT_Y = 344;
static const int16_t BACK_Y = 386;

// 轨道两端的小太阳：左边小且暗、右边大且亮，指一下「往右更亮」。
// 往两端留 36px：旋钮走到头（x=330）时右边还剩 8px 缝，不会和小太阳粘在一起
static const int16_t SUN_LX = CX - TRACK_HW - 36;
static const int16_t SUN_RX = CX + TRACK_HW + 36;
static const float SUN_LR = 9.0f;
static const float SUN_RR = 13.0f;

// 拖动时一次按下的容错带：圆屏上拇指很难正好落在 10px 高的轨道里
static const int16_t TRACK_HIT_V = 34;

// ---------------- 晃动翻页开关 ----------------
// 胶囊轨道 66x32，旋钮 r=12 在两端各留 3px 边（行程 ±18）。
// 标签右对齐贴到轨道左边缘前 24px，字宽按字体实测算 —— 换文案不用改常量。
static const int16_t TOG_CX = 289;
static const int16_t TOG_HW = 33;
static const int16_t TOG_HH = 16;
static const int16_t TOG_KNOB_R = 12;
static const int16_t TOG_TRAVEL = TOG_HW - TOG_KNOB_R - 3;
static const int16_t TOG_LABEL_GAP = 24;
static const char *TOG_LABEL = "晃动翻页";
// 22px 字的行顶：让墨迹视觉中心落在 TOG_Y 上
static const int16_t TOG_LABEL_Y = TOG_Y - 11;

// 「点哪儿才算点到开关」——刻意和上面的脏区（TOG_X0..TOG_Y1，那是给推屏用的
// 最小包围）分开：
//   脏区贴着墨迹，离胶囊/文字只剩 8px 余量。拿它当命中带的话，上边到滑块之间
//   留了 26px 纯死区，右边胶囊外侧也是空的 —— 刚进页面还没对准旋钮时点一下，
//   手指落在死区里就是「点了没反应」，看着像坏了。
//   所以命中带按「整行」来（和主页一页一个功能、整页都算命中是同一套思路）：
//   y 从滑块容错带下沿 250 一直盖到提示文字上方 338，x 干脆不判 —— 这一行除了
//   开关没有别的可点物，宁可放宽也不要让人怀疑开关坏了。
static const int16_t TOG_HIT_Y0 = 250, TOG_HIT_Y1 = 338;

// ---------------- 亮度范围 ----------------
// 下限 20/255：AMOLED 写 0 就是全黑，调下去以后连设置页自己都看不见，没法再调回来
static const uint8_t MIN_BRIGHT = 20;
static const uint8_t MAX_BRIGHT = 255;

static const uint8_t DEFAULT_BRIGHT = CLOCK_BRIGHTNESS;

// NVS：跟 BLE 绑定信息同一个区，命名空间分开
static const char *NVS_NAMESPACE = "orbis";
static const char *NVS_KEY = "bright";
static const char *NVS_KEY_SHAKE = "shake";

// ---------------- 脏区 ----------------
// 拖动时只重画这几块，各自推一次：加起来 50KB 左右，50Hz 拖动也吃得下。
// 四块互不重叠（VALUE 底边 118 / SUN 120~185 / TRACK 190~239 / TOGGLE 264~313），
// 否则后画的那块会把前一块的边缘擦掉。
//
// **左边界必须是偶数、宽度也必须是偶数**：QSPI 是按 16bit 打包像素写的，
// 奇起点 / 奇宽的窗口会整体差半个像素，而每行的起点都依赖上一行的结束位置，
// 误差逐行累加 —— 推上去就是「斜向拉伸」。太阳块最早写成 x=195 / 宽 77，
// 整颗太阳拖成一道斜条，就是踩了这个。（媒体页的 flushRect 同样做了偶数对齐。）
static const int16_t VALUE_X0 = 186, VALUE_Y0 = 82, VALUE_X1 = 281, VALUE_Y1 = 118;
static const int16_t SUN_X0 = 196, SUN_Y0 = 120, SUN_X1 = 270, SUN_Y1 = 184;
static const int16_t TRACK_X0 = 90, TRACK_Y0 = 190, TRACK_X1 = 381, TRACK_Y1 = 238;
static const int16_t TOG_X0 = 136, TOG_Y0 = 264, TOG_X1 = 330, TOG_Y1 = 312;

// 暂存缓冲取四块脏区的最大包围：宽看滑块（292），高看太阳块。
// 高度要按 flushBox 实际会推的块算：它会把下边界扩到奇数格（SUN_Y1 | 1），
// 所以太阳块是 120~185 共 66 行。取 66（偶数）后整块一次推完。
static const int16_t STAGE_W = TRACK_X1 - TRACK_X0 + 1;
static const int16_t STAGE_H = (int16_t)((SUN_Y1 | 1) - SUN_Y0 + 1);

// ---------------- 配色（和主页 / 媒体页同一套）----------------
static const uint16_t COL_BG = UI_RGB565(0, 0, 0);
static const uint16_t COL_TEXT = UI_RGB565(232, 238, 248);
static const uint16_t COL_DIM = UI_RGB565(176, 188, 208);
static const uint16_t COL_DIMMER = UI_RGB565(104, 116, 136);
static const uint16_t COL_TRACK = UI_RGB565(34, 42, 56);
static const uint16_t COL_LINE = UI_RGB565(58, 68, 88); // 开关「关」态的空心描边
static const uint16_t COL_ACCENT = UI_RGB565(0, 214, 255);

// 太阳：实心圆 + 8 根三角光线，r 是圆心到光线尖端。
// 光线做成三角形而不是「胶囊」：ui_draw.h 里只有竖立胶囊，光线要绕一圈。
static void drawSunShape(const CjkSurface &s, int16_t cx, int16_t cy, float r, uint16_t color)
{
  // 8 根光线，每根相隔 π/4。这里写成字面量而不是 PI：Arduino.h 把 PI 定义成宏，
  // 同名局部变量会在预处理阶段被换成数字，报 "expected unqualified-id before numeric constant"
  const float STEP = 0.78539816f;
  ui::fillCircleAA(s, cx, cy, (int16_t)(r * 0.55f + 0.5f), color);

  const float inner = r * 0.70f; // 光线根部：和圆心之间留一道缝，光线不会糊在圆上
  const float half = r * 0.12f;  // 光线根部半宽
  for (int i = 0; i < 8; i++)
  {
    const float a = (float)i * STEP;
    const float ca = cosf(a), sa = sinf(a);
    const int16_t tipX = (int16_t)lroundf(cx + ca * r);
    const int16_t tipY = (int16_t)lroundf(cy + sa * r);
    const int16_t b1x = (int16_t)lroundf(cx + ca * inner - sa * half);
    const int16_t b1y = (int16_t)lroundf(cy + sa * inner + ca * half);
    const int16_t b2x = (int16_t)lroundf(cx + ca * inner + sa * half);
    const int16_t b2y = (int16_t)lroundf(cy + sa * inner - ca * half);
    ui::fillTriangleAA(s, tipX, tipY, b1x, b1y, b2x, b2y, color);
  }
}

// ---------------- SettingsFace ----------------

void SettingsFace::begin(Arduino_CO5300 *lcd, Arduino_Canvas *canvas)
{
  _lcd = lcd;
  _panel = lcd;
  _canvas = canvas;
  _canvasGfx = canvas ? (Arduino_GFX *)canvas : lcd;

  // 抗锯齿混合要直接写像素，只有 rotation 0 的 canvas 帧缓冲才是连续 RGB565
  _surf.fb = (canvas && canvas->getRotation() == 0) ? canvas->getFramebuffer() : nullptr;
  _surf.w = SCREEN_W;
  _surf.h = SCREEN_H;
  _surf.gfx = lcd;

  // 暂存只在拖动时用到，占 44KB：优先放 PSRAM，别长期占内部 RAM（BLE 起来后很紧）
  if (!_stage)
  {
    const size_t bytes = (size_t)STAGE_W * STAGE_H * 2;
    _stage = (uint16_t *)heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM);
    if (!_stage)
      _stage = (uint16_t *)malloc(bytes); // PSRAM 不可用时退回内部 RAM
  }
  if (!_stage)
    Serial.println("[UI] settings 暂存分配失败，拖动时退回整屏重绘");

  // 上电时读回上次的亮度 / 开关：调过以后重启不该又跳回默认值
  Preferences prefs;
  uint8_t stored = 0;
  if (prefs.begin(NVS_NAMESPACE, true))
  {
    stored = prefs.getUChar(NVS_KEY, 0);
    // 没用过的新设备 getBool 给默认值 1（默认开），和以前的行为一致
    _shakeEnabled = prefs.getBool(NVS_KEY_SHAKE, true);
    prefs.end();
  }
  _brightness = (stored >= MIN_BRIGHT) ? stored : DEFAULT_BRIGHT;
  if (_lcd)
    _lcd->setBrightness(_brightness);
  Serial.printf("[SET] brightness %u%s, shake %d\n", (unsigned)_brightness,
                stored >= MIN_BRIGHT ? "" : " (default)", (int)_shakeEnabled);

  _forceDraw = true;
}

int SettingsFace::percent() const
{
  return ((int)_brightness * 100 + 127) / 255;
}

float SettingsFace::fraction() const
{
  return (float)(_brightness - MIN_BRIGHT) / (float)(MAX_BRIGHT - MIN_BRIGHT);
}

void SettingsFace::setBrightness(uint8_t v)
{
  // 上界就是 uint8_t 的 255，不用再夹
  if (v < MIN_BRIGHT)
    v = MIN_BRIGHT;
  if (v == _brightness)
    return;
  _brightness = v;
  if (_lcd)
    _lcd->setBrightness(v);
  _dirty = true;
}

void SettingsFace::save()
{
  Preferences prefs;
  if (!prefs.begin(NVS_NAMESPACE, false))
    return;
  prefs.putUChar(NVS_KEY, _brightness);
  prefs.end();
  Serial.printf("[SET] brightness %u saved\n", (unsigned)_brightness);
}

void SettingsFace::saveShake()
{
  Preferences prefs;
  if (!prefs.begin(NVS_NAMESPACE, false))
    return;
  prefs.putBool(NVS_KEY_SHAKE, _shakeEnabled);
  prefs.end();
  Serial.printf("[SET] shake %s saved\n", _shakeEnabled ? "on" : "off");
}

void SettingsFace::setShakeEnabled(bool on)
{
  if (on == _shakeEnabled)
    return;
  _shakeEnabled = on;
  _dirtyToggle = true;
  // 落盘让 tick() 在推完这一块之后再写：NVS 的 commit 是一次 flash 写（十几到几十
  // ms，赶上 GC 更久），夹在「按下」和「画面更新」中间的话，手指点下去到胶囊变色
  // 之间会空一截，快一点的人会以为没点上。
  _shakeSavePending = true;
}

void SettingsFace::flushPendingSave()
{
  if (!_shakeSavePending)
    return;
  _shakeSavePending = false;
  saveShake();
}

void SettingsFace::applyTouchX(int16_t x)
{
  const int16_t left = CX - TRACK_HW;
  float t = (float)(x - left) / (float)(2 * TRACK_HW);
  if (t < 0.0f)
    t = 0.0f;
  if (t > 1.0f)
    t = 1.0f;
  setBrightness((uint8_t)((float)MIN_BRIGHT + t * (float)(MAX_BRIGHT - MIN_BRIGHT) + 0.5f));
}

void SettingsFace::drawValue()
{
  char buf[8];
  snprintf(buf, sizeof(buf), "%d%%", percent());
  ui::fillRect(_surf, VALUE_X0, VALUE_Y0, VALUE_X1 - VALUE_X0 + 1, VALUE_Y1 - VALUE_Y0 + 1, COL_BG);
  ui::drawCentered(_surf, FONT_TITLE, VALUE_Y, COL_TEXT, buf);
}

void SettingsFace::drawSunBig()
{
  ui::fillRect(_surf, SUN_X0, SUN_Y0, SUN_X1 - SUN_X0 + 1, SUN_Y1 - SUN_Y0 + 1, COL_BG);

  // 半径 15→29、颜色从「深灰青」到满亮度强调色：一眼看出现在有多亮
  // （比原来 17→34 小一圈：上面多挤了一行开关，太阳再大就顶到百分比了）
  const float t = fraction();
  const float r = 15.0f + 14.0f * t;
  const uint8_t tint = (uint8_t)(5.0f + 11.0f * t + 0.5f);
  drawSunShape(_surf, CX, SUN_CY, r, ui::dim565(COL_ACCENT, tint));
}

void SettingsFace::drawTrack()
{
  ui::fillRect(_surf, TRACK_X0, TRACK_Y0, TRACK_X1 - TRACK_X0 + 1, TRACK_Y1 - TRACK_Y0 + 1, COL_BG);

  const int16_t left = CX - TRACK_HW;
  const int16_t knobX = (int16_t)lroundf((float)left + fraction() * (float)(2 * TRACK_HW));

  // 轨道底色：半高 5 的横向胶囊（圆角半径取满半高）
  ui::fillRoundRectAA(_surf, (float)CX, (float)TRACK_Y, (float)TRACK_HW, (float)TRACK_HH,
                      (float)TRACK_HH, COL_TRACK);

  // 已填充段：从左端画到旋钮；旋钮本身是不透明的，盖住接缝
  if (knobX > left)
  {
    const float hw = (float)(knobX - left) * 0.5f;
    ui::fillRoundRectAA(_surf, (float)left + hw, (float)TRACK_Y, hw, (float)TRACK_HH,
                        (float)TRACK_HH, COL_ACCENT);
  }

  drawSunShape(_surf, SUN_LX, TRACK_Y, SUN_LR, COL_DIMMER);
  drawSunShape(_surf, SUN_RX, TRACK_Y, SUN_RR, COL_DIM);

  ui::fillCircleAA(_surf, knobX, TRACK_Y, KNOB_R, COL_TEXT);
}

void SettingsFace::drawToggle()
{
  ui::fillRect(_surf, TOG_X0, TOG_Y0, TOG_X1 - TOG_X0 + 1, TOG_Y1 - TOG_Y0 + 1, COL_BG);

  // 标签右对齐贴住轨道左侧：字宽按字体实测算，换个长点的文案也不会和开关粘在一起
  const int labelW = cjkTextWidth(FONT_BODY, TOG_LABEL);
  const int16_t labelRight = TOG_CX - TOG_HW - TOG_LABEL_GAP;
  cjkDrawText(_surf, labelRight - labelW, TOG_LABEL_Y, FONT_BODY,
              _shakeEnabled ? COL_TEXT : COL_DIMMER, TOG_LABEL);

  if (_shakeEnabled)
  {
    // 开：整条填强调色，旋钮用底色挖成「洞」—— 黑底上比白色旋钮更清爽
    ui::fillRoundRectAA(_surf, (float)TOG_CX, (float)TOG_Y, (float)TOG_HW, (float)TOG_HH,
                        (float)TOG_HH, COL_ACCENT);
    ui::fillCircleAA(_surf, TOG_CX + TOG_TRAVEL, TOG_Y, TOG_KNOB_R, COL_BG);
  }
  else
  {
    // 关：只剩一道灰描边，旋钮挪到左边 —— 和「开」拉开对比，一眼能分清状态
    ui::strokeRoundRectAA(_surf, (float)TOG_CX, (float)TOG_Y, (float)TOG_HW, (float)TOG_HH,
                          (float)TOG_HH, 1.0f, COL_LINE);
    ui::fillCircleAA(_surf, TOG_CX - TOG_TRAVEL, TOG_Y, TOG_KNOB_R, COL_DIMMER);
  }
}

void SettingsFace::flushBox(int16_t x0, int16_t y0, int16_t x1, int16_t y1)
{
  if (!_surf.fb || !_panel)
    return; // 没有画布时绘制直接落在面板上，不用再推

  // 四边向外扩到偶数格：CO5300 的 CASET / RASET 都只按偶数像素格寻址，奇数边界会让
  // 面板窗口和推过去的像素错开 1 行/1 列（半像素误差逐行累加时还会拉成斜条，太阳那次
  // 就是这么废的）。上面三块脏区本来就落在偶数格上，这里再兜一次底；多出来的列/行照抄
  // framebuffer，带不进旧内容。
  x0 = (int16_t)(x0 & ~1);
  y0 = (int16_t)(y0 & ~1);
  x1 = (int16_t)(x1 | 1);
  y1 = (int16_t)(y1 | 1);
  if (x1 > SCREEN_W - 1)
    x1 = SCREEN_W - 1;
  if (y1 > SCREEN_H - 1)
    y1 = SCREEN_H - 1;

  int16_t w = x1 - x0 + 1;
  if (w > STAGE_W)
    w = STAGE_W; // 按设计不会发生，兜底防止越界写

  if (!_stage)
  {
    // 暂存没了就只能整行推（源是整行连续，可以直接传指针；宽 466 也是偶数）
    _panel->draw16bitRGBBitmap(0, y0, _surf.fb + (size_t)y0 * _surf.w, _surf.w, y1 - y0 + 1);
    return;
  }

  // 高度可能超过暂存（太阳块 76 行 > 滑块块 50 行），按偶数高度分带推：
  // 带高取奇数的话，每条带的窗口又会踩上面那条偶数边界的坑。
  // STAGE_H 本身已是偶数（76），太阳块正好一次推完，分带只是兜底。
  const int16_t band = (int16_t)(STAGE_H & ~1);
  for (int16_t y = y0; y <= y1; y += band)
  {
    int16_t h = y1 - y + 1;
    if (h > band)
      h = band;
    for (int16_t row = 0; row < h; row++)
      memcpy(_stage + (size_t)row * w, _surf.fb + (size_t)(y + row) * _surf.w + x0,
             (size_t)w * 2);
    _panel->draw16bitRGBBitmap(x0, y, _stage, w, h);
  }
}

void SettingsFace::flushAll()
{
  if (_canvas)
    _canvas->flush();
}

void SettingsFace::render()
{
  if (!_canvasGfx)
    return;

  _canvasGfx->fillScreen(COL_BG);

  ui::drawCentered(_surf, FONT_TITLE, TITLE_Y, COL_TEXT, "设置");
  drawValue();
  drawSunBig();
  drawTrack();
  drawToggle();
  ui::drawCentered(_surf, FONT_BODY, HINT_Y, COL_DIM, "拖动滑块调节亮度");
  ui::drawCentered(_surf, FONT_BODY, BACK_Y, COL_DIMMER, "单击 BOOT 返回");

  flushAll();
}

void SettingsFace::tick()
{
  if (!_canvasGfx)
    return;

  if (_forceDraw)
  {
    _forceDraw = false;
    render();
    flushPendingSave();
    return;
  }

  if (!_dirty && !_dirtyToggle)
  {
    flushPendingSave();
    return;
  }
  if (!_surf.fb || !_stage)
  {
    // 没有画布 / 暂存：整屏重画（拖动时会闪，但数值至少是对的）
    _dirty = false;
    _dirtyToggle = false;
    render();
    flushPendingSave();
    return;
  }

  if (_dirty)
  {
    _dirty = false;
    drawValue();
    flushBox(VALUE_X0, VALUE_Y0, VALUE_X1, VALUE_Y1);
    drawSunBig();
    flushBox(SUN_X0, SUN_Y0, SUN_X1, SUN_Y1);
    drawTrack();
    flushBox(TRACK_X0, TRACK_Y0, TRACK_X1, TRACK_Y1);
  }
  if (_dirtyToggle)
  {
    _dirtyToggle = false;
    drawToggle();
    flushBox(TOG_X0, TOG_Y0, TOG_X1, TOG_Y1);
  }

  // 画面已经推出去了，这才轮到写 flash
  flushPendingSave();
}

bool SettingsFace::onTouch(int16_t x, int16_t y)
{
  // 开关行：整条横带都算命中，x 不判（理由见 TOG_HIT_Y0 那段注释）。
  // 判断放在滑块前面：两者只在 250 这一条线上相接，不会互相抢。
  if (y >= TOG_HIT_Y0 && y <= TOG_HIT_Y1)
  {
    setShakeEnabled(!_shakeEnabled);
    return true;
  }

  // 只认滑块那一条横带：点标题或提示文字不应该改亮度
  if (y < TRACK_Y - TRACK_HIT_V || y > TRACK_Y + TRACK_HIT_V)
    return false;

  _dragging = true;
  applyTouchX(x);
  return true;
}

void SettingsFace::onTouchMove(int16_t x, int16_t y)
{
  (void)y; // 抓住以后只跟横坐标走，手指上下飘不影响数值
  if (_dragging)
    applyTouchX(x);
}

void SettingsFace::onTouchRelease()
{
  // 手指还按着就按 BOOT 走了的场景：tick() 没机会跑，这里补一次落盘
  flushPendingSave();

  if (!_dragging)
    return;
  _dragging = false;
  // 只在松手时落盘：拖动过程中每秒几十次 NVS 写入会把 flash 写坏
  save();
}
