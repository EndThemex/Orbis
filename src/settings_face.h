#pragma once

#include <Arduino_GFX_Library.h>

#include "cjk_font.h"

// ============================================================
// 设置页（466x466 圆屏）
//
//   begin(lcd, canvas)     读 NVS 里存过的亮度 / 开关状态，亮度立刻写进面板
//   tick()                 滑块拖动 / 开关滑动动画时只重画对应脏区，其余时间不画
//   onTouch(x, y)          按下：落在滑块带里就把旋钮吸到手指位置，落在卡片上半
//                          就挂一个「切方向」请求（由 main 取走执行），落在卡片
//                          下半就翻转开关（带滑动动画）
//   onTouchMove(x, y)      按住拖动：跟随手指实时改面板亮度（不写 NVS）
//   onTouchRelease()       松手才把亮度写进 NVS
//   brightness()           当前亮度 0-255，main.cpp 的息屏唤醒要用它恢复
//   shakeEnabled()         主页「晃动翻页」是否启用，main.cpp 的 loop 里拿它做门
//   takeRotationRequest()  取走「切方向」请求（-1 = 没有）
//
// 布局（圆心 233,233；纵向按墨迹算，括号里是墨迹范围）：
//   y=41    「设置」22px 小字（47~69）—— 页名让位给数值，只做标注
//   y=78    亮度百分比 30px（87~109）—— 这一页的主角
//   y=148   太阳（半径 15~29 随亮度变，墨迹 119~177）
//   y=210   滑块：轨道 x=136~330，两端各一颗小太阳（左暗右亮），旋钮按住放大
//   y=246   设置卡片（282x116，y 246~362），中间一道分割线分两行：
//             y=275  「屏幕方向」 + 右侧胶囊按钮（写着当前角度，点一下 +90°）
//             y=333  「晃动翻页」 + 右侧胶囊开关（旋钮滑动 130ms）
//   y=374   「单击 BOOT 返回」
//
// 亮度下限锁在 20/255：真调到 0 的话这块屏就再也调不回来（连设置页自己都看不见）。
// 开关状态存 NVS，默认开 —— 不存的话重启又得重新关一遍，等于没做这个开关。
// 方向存在 screen 模块自己的 NVS 键里（见 screen.cpp），这里只负责显示和发起请求。
// ============================================================
class SettingsFace
{
public:
  // 亮度只有 CO5300 面板自己有（setBrightness 不在 Arduino_GFX 基类上），
  // 所以这里收的是具体类型，而不是像别的页那样收 Arduino_GFX*
  void begin(Arduino_CO5300 *lcd, Arduino_Canvas *canvas);

  void tick();

  // 下一帧强制整屏重绘（切进来 / 息屏唤醒后补一帧）
  void invalidate() { _forceDraw = true; }

  // 按下：命中滑块带 / 卡片行返回 true（命中滑块时已经把旋钮挪过去）
  bool onTouch(int16_t x, int16_t y);
  void onTouchMove(int16_t x, int16_t y);
  void onTouchRelease();

  uint8_t brightness() const { return _brightness; }

  // 主页晃动翻页的总开关（main.cpp 在 loop 里查它）
  bool shakeEnabled() const { return _shakeEnabled; }

  // 「屏幕方向」那一行点了之后挂在这里，由 main.cpp 取走并真正切方向：
  // 改方向要重绘所有页面 + 亮度斜坡，那是全局的事，不该由设置页自己做。
  // 没有请求时返回 -1。
  int16_t takeRotationRequest();

private:
  void render();
  void drawValue();
  void drawSunBig();
  void drawTrack();
  void drawCard();
  void drawRowDir();
  void drawRowToggle();
  void flushAll();

  // 局部推屏：只推一块脏区（整屏 flush 434KB ≈ 40ms，拖动时根本推不起）
  void flushBox(int16_t x0, int16_t y0, int16_t x1, int16_t y1);

  void applyTouchX(int16_t x);
  void setBrightness(uint8_t v);
  void setShakeEnabled(bool on);
  void flushPendingSave();
  void save();
  void saveShake();
  int percent() const;
  float fraction() const;

  // 开关旋钮的动画：0 = 关、1 = 开。stepKnob() 按 millis() 推进，
  // 返回「这一帧旋钮是否挪动了一个像素」（挪不动就不用推屏）
  int16_t knobX(float pos) const;
  bool stepKnob();

  Arduino_GFX *_panel = nullptr;      // 真实面板（推屏用，基类指针就够）
  Arduino_CO5300 *_lcd = nullptr;     // 同一个对象，改亮度要具体类型
  Arduino_GFX *_canvasGfx = nullptr;  // 实际绘制目标（画布或面板）
  Arduino_Canvas *_canvas = nullptr;
  CjkSurface _surf = {nullptr, 0, 0, nullptr};

  uint8_t _brightness = 170;          // 0-255，begin() 里改成 NVS 里的值
  bool _shakeEnabled = true;          // 主页晃动翻页，begin() 里改成 NVS 里的值
  bool _shakeSavePending = false;     // 开关变过了但还没落盘（等画面先推出去）
  int16_t _pendingRot = -1;           // 方向切换请求（0/90/180/270），-1 = 没有
  bool _dragging = false;
  bool _dirty = false;                // 亮度变了，下一帧只补画三块脏区
  bool _dirtyToggle = false;          // 开关翻转了，下一帧补画开关那一行
  bool _forceDraw = true;

  // 开关旋钮的滑动动画
  float _knobPos = 1.0f;              // 当前画到的位置
  float _knobFrom = 1.0f;             // 本次动画的起点（连点时从中途折返）
  int16_t _knobX = 0;                 // 上一次推屏时的旋钮 x，用来按像素去重
  uint32_t _knobT0 = 0;               // 本次动画的起点时刻（millis）
  bool _knobAnim = false;
};
