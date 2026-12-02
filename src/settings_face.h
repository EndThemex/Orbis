#pragma once

#include <Arduino_GFX_Library.h>

#include "cjk_font.h"

// ============================================================
// 设置页（466x466 圆屏）
//
//   begin(lcd, canvas)     读 NVS 里存过的亮度 / 开关状态，亮度立刻写进面板
//   tick()                 滑块拖动 / 开关翻转时只重画对应脏区，其余时间不画
//   onTouch(x, y)          按下：落在滑块带里就把旋钮吸到手指位置，落在开关行就翻转开关
//   onTouchMove(x, y)      按住拖动：跟随手指实时改面板亮度（不写 NVS）
//   onTouchRelease()       松手才把亮度写进 NVS
//   brightness()           当前亮度 0-255，main.cpp 的息屏唤醒要用它恢复
//   shakeEnabled()         主页「晃动翻页」是否启用，main.cpp 的 loop 里拿它做门
//
// 布局（圆心 233,233）：
//   y≈44        标题「设置」
//   y≈86        亮度百分比（30px）
//   y≈152       太阳（半径和亮度一起变，是「现在有多亮」的直观信号）
//   y≈214       滑块：轨道 x=136~330，两端各一颗小太阳（左暗右亮）
//   y≈288       开关行：「晃动翻页」+ 右侧胶囊开关（整行只有这一项是布尔值）
//   y≈344/386   提示「拖动滑块调节亮度」/「单击 BOOT 返回」
//
// 亮度下限锁在 20/255：真调到 0 的话这块屏就再也调不回来（连设置页自己都看不见）。
// 开关状态存 NVS，默认开 —— 不存的话重启又得重新关一遍，等于没做这个开关。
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

  // 按下：命中滑块带 / 开关行返回 true（命中滑块时已经把旋钮挪过去）
  bool onTouch(int16_t x, int16_t y);
  void onTouchMove(int16_t x, int16_t y);
  void onTouchRelease();

  uint8_t brightness() const { return _brightness; }

  // 主页晃动翻页的总开关（main.cpp 在 loop 里查它）
  bool shakeEnabled() const { return _shakeEnabled; }

private:
  void render();
  void drawValue();
  void drawSunBig();
  void drawTrack();
  void drawToggle();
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

  Arduino_GFX *_panel = nullptr;      // 真实面板（推屏用，基类指针就够）
  Arduino_CO5300 *_lcd = nullptr;     // 同一个对象，改亮度要具体类型
  Arduino_GFX *_canvasGfx = nullptr;  // 实际绘制目标（画布或面板）
  Arduino_Canvas *_canvas = nullptr;
  CjkSurface _surf = {nullptr, 0, 0, nullptr};
  uint16_t *_stage = nullptr;         // 局部推屏暂存：按行拷成连续位图再推

  uint8_t _brightness = 170;          // 0-255，begin() 里改成 NVS 里的值
  bool _shakeEnabled = true;          // 主页晃动翻页，begin() 里改成 NVS 里的值
  bool _shakeSavePending = false;     // 开关变过了但还没落盘（等画面先推出去）
  bool _dragging = false;
  bool _dirty = false;                // 亮度变了，下一帧只补画三块脏区
  bool _dirtyToggle = false;          // 开关翻转了，下一帧只补画开关行
  bool _forceDraw = true;
};
