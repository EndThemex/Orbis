#include "settings_face.h"

#include <Arduino.h>
#include <Preferences.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "board_pins.h"
#include "config.h"
#include "screen.h"
#include "ui_draw.h"

// ---------------- 几何（圆心 233,233）----------------
static const int16_t CX = SCREEN_W / 2;

// 纵向按「墨迹」排，不按行顶排 —— 圆屏上下都是弧线，只留行顶的整数好看，
// 实际字心会偏，检查间距时永远对不上。
//   标题 22px 墨迹 47~69 / 数值 30px 墨迹 87~109 / 太阳墨迹 119~177（半径 15~29）
//   滑块旋钮 193~227（拖动放大到 17）/ 卡片 246~362 / 提示 22px 墨迹 380~402
// 段间空隙 18 / 10 / 16 / 19 / 18，算得上均匀。
static const int16_t TITLE_Y = 41;   // 「设置」行顶（22px：墨迹在行顶 +6~+28）
static const int16_t VALUE_Y = 78;   // 百分比行顶（30px：数字墨迹在行顶 +9~+32）
static const int16_t SUN_CY = 148;   // 中间那颗随亮度变大的太阳
static const int16_t HINT_Y = 374;   // 「单击 BOOT 返回」

// 标题降成 22px 小字以后，百分比才有资格当主视觉。以前两行都是 30px，
// 只靠颜色区分，看着像「设置 67%」是一句话。

static const int16_t TRACK_Y = 210;  // 滑块轨道
static const int16_t TRACK_HW = 97;  // 轨道半宽 → x 136~330
static const int16_t TRACK_HH = 5;
static const int16_t KNOB_R = 15;
static const int16_t KNOB_R_DRAG = 17; // 按住时旋钮放大：手指要有「抓住了」的回应

// 轨道两端的小太阳：左边小且暗、右边大且亮，指一下「往右更亮」。
// 往两端留 36px：旋钮走到头（x=330）时右边还剩 8px 缝，不会和小太阳粘在一起
static const int16_t SUN_LX = CX - TRACK_HW - 36;
static const int16_t SUN_RX = CX + TRACK_HW + 36;
static const float SUN_LR = 9.0f;
static const float SUN_RR = 13.0f;

// 拖动时一次按下的容错带：圆屏上拇指很难正好落在 10px 高的轨道里
static const int16_t TRACK_HIT_V = 34;

// ---------------- 两行设置：一张卡片 ----------------
// 以前是「标签 + 右侧胶囊」两条自由浮在黑色上的行，行距 52、视觉上谁也不属于谁；
// 现在套一张 282x116 的圆角卡片，中间一道分割线，读起来就是一张设置列表。
// 卡片还有个附带好处：整卡都是命中区，不用再猜「点到空白算不算」。
static const int16_t CARD_CY = 304;   // 卡片中心
static const int16_t CARD_HW = 141;   // → x 92~374
static const int16_t CARD_HH = 58;    // → y 246~362
static const int16_t CARD_R = 26;
static const int16_t PAD_L = 114;     // 文字左沿（卡片内缩 22）
static const int16_t PAD_R = 352;     // 控件右沿（卡片内缩 22）
static const int16_t ROW1_CY = 275;   // 屏幕方向
static const int16_t ROW2_CY = 333;   // 晃动翻页
static const int16_t DIV_Y = 304;     // 分割线

// 22px 中文的墨迹中心在行顶 +17 处（yoff 6~7、高 18~22），
// 所以「让字心落在行心」要回退 17px。以前按 -11 摆，字整体低了 6px，
// 和右侧胶囊对不齐 —— 单看不会觉得错，和大圆点并排就很明显。
static const int16_t LABEL_DY = -17;

// 右侧控件：胶囊按钮 / 开关，右沿都贴 PAD_R
static const int16_t DIR_HW = 33;
static const int16_t DIR_HH = 16;
static const int16_t DIR_CX = PAD_R - DIR_HW;
static const char *DIR_LABEL = "屏幕方向";

static const int16_t TOG_HW = 33;
static const int16_t TOG_HH = 16;
static const int16_t TOG_KNOB_R = 12;
static const int16_t TOG_TRAVEL = TOG_HW - TOG_KNOB_R - 3; // 旋钮行程 ±18
static const int16_t TOG_CX = PAD_R - TOG_HW;
static const char *TOG_LABEL = "晃动翻页";

// ---------------- 命中带 ----------------
// 卡片一分为二，一人一半 —— 和画面上的分割线严格对齐。
// 以前为了「别让手指觉得点了没反应」把开关行放宽到 62px，导致两行的分界
// 和画面上的位置对不上（画在 248/300，判在 230/276），点分割线附近会串行。
static const int16_t DIR_HIT_Y0 = 246, DIR_HIT_Y1 = 303;
static const int16_t TOG_HIT_Y0 = 304, TOG_HIT_Y1 = 362;

// 滑块容错带 176~244，和卡片上沿（246）只隔 2px：
// 先把卡片判掉，剩下的才是滑块，两条带不会互相抢。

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
//
// 四边都取偶数不是审美问题：CO5300 的 CASET / RASET 只按偶数像素格寻址，奇起点 /
// 奇宽的窗口会让面板窗口和推过去的像素错开一格。太阳块最早写成 x=195 / 宽 77，
// 整颗太阳拖成一道斜条，就是踩了这个。
// 现在这一层的兜底在 screen::push() 里（而且是**在面板坐标里**对齐 —— 90°/270° 下
// 逻辑 x 对应面板 y，偶奇关系是互换的），下面这些值本身也仍是偶数。
//
// **擦底色不能碰到邻居的墨迹** —— 这里以前就是这么坏的：百分比块从 y=70 铺底，
// 把标题墨迹的最后 4 行（70~73）擦掉了；太阳块从 y=102 铺底，又把百分比墨迹的
// 102~105 擦掉。两块各擦掉 4 行，屏幕上就是「设置」和「67%」底部缺一条。
// 现在每块底色都从邻居墨迹外 2px 起步（69→84、109→116），并且按墨迹算、不按感觉算。
static const int16_t VALUE_X0 = 180, VALUE_Y0 = 84, VALUE_X1 = 286, VALUE_Y1 = 112;
static const int16_t SUN_X0 = 196, SUN_Y0 = 116, SUN_X1 = 270, SUN_Y1 = 180;
static const int16_t TRACK_X0 = 86, TRACK_Y0 = 190, TRACK_X1 = 382, TRACK_Y1 = 230;

// 两行各自的脏区：只覆盖行内内容，**不碰卡片圆角**。
// 卡片是纯色填充，所以「拿卡片色擦一块矩形」和重画整张卡片等价，但便宜得多
// （23000 像素 vs 35000）。矩形范围按卡片在这一高度上的实际边界留了 7px 余量：
// y=252 处卡片实际只伸到 x 101~365（上圆角），所以两个脏区都用 x 108~358。
static const int16_t ROW_X0 = 108, ROW_X1 = 358;
static const int16_t DIRR_Y0 = 252, DIRR_Y1 = 298;
static const int16_t TOGR_Y0 = 308, TOGR_Y1 = 356;

// 开关滑动动画：旋钮在一端到另一端之间走 130ms
static const uint32_t KNOB_ANIM_MS = 130;

// ---------------- 配色（和主页 / 媒体页同一套）----------------
static const uint16_t COL_BG = UI_RGB565(0, 0, 0);
static const uint16_t COL_TEXT = UI_RGB565(232, 238, 248);
static const uint16_t COL_DIM = UI_RGB565(176, 188, 208);
static const uint16_t COL_DIMMER = UI_RGB565(104, 116, 136);
static const uint16_t COL_TRACK = UI_RGB565(34, 42, 56);
static const uint16_t COL_TILE = UI_RGB565(16, 22, 32); // 设置卡片（和主页图标底同色）
static const uint16_t COL_LINE = UI_RGB565(58, 68, 88);   // 卡片分割线
// 开关「关」态的描边：比分割线亮一档。卡片底色是 16,22,32 而不是纯黑，
// 分割线那个暗度在卡片上几乎看不见，开关会变成「只剩一个小灰点」
static const uint16_t COL_SWITCH = UI_RGB565(84, 96, 118);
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

  // 局部推屏不再自己准备暂存：screen::push() 统一按行拷 + 批量 writePixels
  // （以前这里还占着 44KB 的 _stage，现在省掉了）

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

  // 旋钮直接摆在开关当前状态那一端，别从左边滑进来
  _knobPos = _shakeEnabled ? 1.0f : 0.0f;
  _knobFrom = _knobPos;
  _knobX = knobX(_knobPos);

  Serial.printf("[SET] brightness %u%s, shake %d, rot %u\n", (unsigned)_brightness,
                stored >= MIN_BRIGHT ? "" : " (default)", (int)_shakeEnabled,
                (unsigned)screen::rotation());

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

int16_t SettingsFace::knobX(float pos) const
{
  const float x = (float)(TOG_CX - TOG_TRAVEL) + pos * (float)(2 * TOG_TRAVEL);
  return (int16_t)lroundf(x);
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
  // 从「当前画到的位置」起步：手指连点两下时动画会从中途折返，不会跳回去重来
  _knobFrom = _knobPos;
  _knobT0 = millis();
  _knobAnim = true;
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
  const float t = fraction();
  const float r = 15.0f + 14.0f * t;
  const uint8_t tint = (uint8_t)(5.0f + 11.0f * t + 0.5f);
  drawSunShape(_surf, CX, SUN_CY, r, ui::dim565(COL_ACCENT, tint));
}

void SettingsFace::drawTrack()
{
  ui::fillRect(_surf, TRACK_X0, TRACK_Y0, TRACK_X1 - TRACK_X0 + 1, TRACK_Y1 - TRACK_Y0 + 1, COL_BG);

  const int16_t left = CX - TRACK_HW;
  // 变量名别叫 knobX：和成员函数 knobX(pos) 同名，虽然不冲突但太容易看错
  const int16_t kx = (int16_t)lroundf((float)left + fraction() * (float)(2 * TRACK_HW));

  // 轨道底色：半高 5 的横向胶囊（圆角半径取满半高）
  ui::fillRoundRectAA(_surf, (float)CX, (float)TRACK_Y, (float)TRACK_HW, (float)TRACK_HH,
                      (float)TRACK_HH, COL_TRACK);

  // 已填充段：从左端画到旋钮；旋钮本身是不透明的，盖住接缝
  if (kx > left)
  {
    const float hw = (float)(kx - left) * 0.5f;
    ui::fillRoundRectAA(_surf, (float)left + hw, (float)TRACK_Y, hw, (float)TRACK_HH,
                        (float)TRACK_HH, COL_ACCENT);
  }

  drawSunShape(_surf, SUN_LX, TRACK_Y, SUN_LR, COL_DIMMER);
  drawSunShape(_surf, SUN_RX, TRACK_Y, SUN_RR, COL_DIM);

  // 按住时旋钮放大一圈：这是「滑块抓住了」唯一的视觉回应（数值和太阳本来就会动，
  // 但那是结果，不是"我按到了"）
  const int16_t r = _dragging ? KNOB_R_DRAG : KNOB_R;
  ui::fillCircleAA(_surf, kx, TRACK_Y, r, COL_TEXT);
}

void SettingsFace::drawRowDir()
{
  // 只擦行内一块：卡片本身是纯色，用卡片色铺底等价于重画整卡，但便宜
  ui::fillRect(_surf, ROW_X0, DIRR_Y0, ROW_X1 - ROW_X0 + 1, DIRR_Y1 - DIRR_Y0 + 1, COL_TILE);

  cjkDrawText(_surf, PAD_L, ROW1_CY + LABEL_DY, FONT_BODY, COL_TEXT, DIR_LABEL);

  // 按钮：实心强调色胶囊 + 底色字，和开关「开」态同一套语言（都是「可以按」的东西）。
  // 里面写当前角度而不是画图标 —— 90° 和 270° 哪个是「横过来」光看图容易理解反。
  ui::fillRoundRectAA(_surf, (float)DIR_CX, (float)ROW1_CY, (float)DIR_HW, (float)DIR_HH,
                      (float)DIR_HH, COL_ACCENT);

  char buf[8];
  snprintf(buf, sizeof(buf), "%u°", (unsigned)screen::rotation());
  const int w = cjkTextWidth(FONT_BODY, buf);
  cjkDrawText(_surf, DIR_CX - w / 2, ROW1_CY + LABEL_DY, FONT_BODY, COL_BG, buf);
}

void SettingsFace::drawRowToggle()
{
  ui::fillRect(_surf, ROW_X0, TOGR_Y0, ROW_X1 - ROW_X0 + 1, TOGR_Y1 - TOGR_Y0 + 1, COL_TILE);

  cjkDrawText(_surf, PAD_L, ROW2_CY + LABEL_DY, FONT_BODY,
              _shakeEnabled ? COL_TEXT : COL_DIM, TOG_LABEL);

  if (_shakeEnabled)
  {
    // 开：整条填强调色，旋钮用卡片色挖成「洞」—— 比白色旋钮清爽，也省得画描边
    ui::fillRoundRectAA(_surf, (float)TOG_CX, (float)ROW2_CY, (float)TOG_HW, (float)TOG_HH,
                        (float)TOG_HH, COL_ACCENT);
    ui::fillCircleAA(_surf, _knobX, ROW2_CY, TOG_KNOB_R, COL_TILE);
  }
  else
  {
    // 关：只剩一道灰描边，旋钮挪到左边 —— 和「开」拉开对比，一眼能分清状态
    ui::strokeRoundRectAA(_surf, (float)TOG_CX, (float)ROW2_CY, (float)TOG_HW, (float)TOG_HH,
                          (float)TOG_HH, 1.0f, COL_SWITCH);
    ui::fillCircleAA(_surf, _knobX, ROW2_CY, TOG_KNOB_R, COL_DIMMER);
  }
}

void SettingsFace::drawCard()
{
  ui::fillRoundRectAA(_surf, (float)CX, (float)CARD_CY, (float)CARD_HW, (float)CARD_HH,
                      (float)CARD_R, COL_TILE);
  // 分割线从文字左沿画到控件右沿：两头留白，卡片才不像被切断了
  ui::fillRect(_surf, PAD_L, DIV_Y, PAD_R - PAD_L + 1, 1, COL_LINE);

  drawRowDir();
  drawRowToggle();
}

void SettingsFace::flushBox(int16_t x0, int16_t y0, int16_t x1, int16_t y1)
{
  // 裁剪、四边补到偶数格、按行拷进连续暂存、批量 writePixels、按方向重排，
  // 全部在 screen::push() 里（以前这一份代码在本文件和媒体页/主页各抄了一遍）
  screen::push(x0, y0, (int16_t)(x1 - x0 + 1), (int16_t)(y1 - y0 + 1));
}

void SettingsFace::flushAll()
{
  if (_canvas)
    screen::pushAll();
}

void SettingsFace::render()
{
  if (!_canvasGfx)
    return;

  _canvasGfx->fillScreen(COL_BG);

  // 22px 小字当页名：字号一降，下面那个 67% 才是这一页的主角
  ui::drawCentered(_surf, FONT_BODY, TITLE_Y, COL_DIM, "设置");
  drawValue();
  drawSunBig();
  drawTrack();
  drawCard();
  // 只留一行提示：滑块（轨道 + 旋钮 + 两头的小太阳）是通用语言，不用写说明书；
  // 「单击 BOOT 返回」才是屏幕上找不到线索的那个
  ui::drawCentered(_surf, FONT_BODY, HINT_Y, COL_DIMMER, "单击 BOOT 返回");

  flushAll();
}

bool SettingsFace::stepKnob()
{
  if (!_knobAnim)
    return false;

  const float target = _shakeEnabled ? 1.0f : 0.0f;
  const uint32_t dt = millis() - _knobT0;
  float t = (dt >= KNOB_ANIM_MS) ? 1.0f : (float)dt / (float)KNOB_ANIM_MS;
  t = t * t * (3.0f - 2.0f * t); // smoothstep：两头软、中间快
  _knobPos = _knobFrom + (target - _knobFrom) * t;

  if (dt >= KNOB_ANIM_MS)
  {
    _knobPos = target;
    _knobAnim = false;
  }

  // loop 一毫秒能跑到 tick() 好几次，按像素去重：没挪够一格就不推屏
  const int16_t x = knobX(_knobPos);
  if (x == _knobX)
    return false;
  _knobX = x;
  return true;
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

  // 没有画布：整屏重画（拖动时会闪，但数值至少是对的）
  if (!_surf.fb)
  {
    if (_dirty || _dirtyToggle || _knobAnim)
    {
      _dirty = false;
      _dirtyToggle = false;
      // 没有画布就别演动画了：直接落到终点，否则中途停住、旋钮永远卡在半路
      _knobAnim = false;
      _knobPos = _shakeEnabled ? 1.0f : 0.0f;
      _knobX = knobX(_knobPos);
      render();
    }
    flushPendingSave();
    return;
  }

  const bool knobMoved = stepKnob();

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

  // 开关那一行单独推：和滑块的三块互不重叠，同一次 tick 里可以两块都动
  if (_dirtyToggle || knobMoved)
  {
    _dirtyToggle = false;
    drawRowToggle();
    flushBox(ROW_X0, TOGR_Y0, ROW_X1, TOGR_Y1);
  }

  // 画面已经推出去了，这才轮到写 flash
  flushPendingSave();
}

int16_t SettingsFace::takeRotationRequest()
{
  const int16_t r = _pendingRot;
  _pendingRot = -1;
  return r;
}

bool SettingsFace::onTouch(int16_t x, int16_t y)
{
  // 卡片上半：屏幕方向。点一下 +90°，0→90→180→270→0 循环。
  // 这里只挂请求不自己改 —— 改方向要重绘所有页面 + 亮度斜坡，是 main 的事。
  if (y >= DIR_HIT_Y0 && y <= DIR_HIT_Y1)
  {
    // 表里必须用 uint16_t：270 装不进 uint8_t（{90,180,270,0} 的花括号初始化
    // 会被 C++ 判成 narrowing conversion 直接报错）
    static const uint16_t NEXT[4] = {90, 180, 270, 0};
    _pendingRot = (int16_t)NEXT[(screen::rotation() / 90) & 3];
    return true;
  }

  // 卡片下半：晃动翻页
  if (y >= TOG_HIT_Y0 && y <= TOG_HIT_Y1)
  {
    setShakeEnabled(!_shakeEnabled);
    return true;
  }

  // 只认滑块那一条横带：点标题或提示文字不应该改亮度
  if (y < TRACK_Y - TRACK_HIT_V || y > TRACK_Y + TRACK_HIT_V)
    return false;

  _dragging = true;
  _dirty = true; // 旋钮要放大一圈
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
  _dirty = true; // 旋钮缩回原尺寸
  // 只在松手时落盘：拖动过程中每秒几十次 NVS 写入会把 flash 写坏
  save();
}
