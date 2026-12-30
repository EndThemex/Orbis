#pragma once

#include <Arduino_GFX_Library.h>
#include <time.h>

#include "cjk_font.h"

class Battery;

// 时间快照：各风格绘制共用（tm 本地时间 + 微秒 + epoch 秒）
struct ClockNow
{
  struct tm tm;
  int32_t usec;
  time_t sec;
};

// ============================================================
// 多风格时钟表盘（466×466 圆屏）
//
//   7 种风格，左右滑动切换（首尾循环），选择存 NVS（orbis / clkui）：
//     0 极简指针   黑底细刻度 + 圆头指针 + 橙色秒针
//     1 霓虹数字   渐变大字 + 辉光 + 外圈毫秒级平滑秒环 + 底部透视网格
//     2 琥珀仪表   驾驶舱计时器：粗刻度环 + 琥珀数字 + 数字窗 HH:MM:SS
//     3 和纸留白   米色纸底 + 衬线大字 + 朱红秒点 + 朱印「時」
//     4 绿磷终端   七段荧光绿数字 + 闪烁冒号/光标 + 扫描线
//     5 星轨天体   深靛星空 + 金色秒弧 + 月相 + 细衬线时间
//     6 三环轨道   Apple Fitness 风格：三条 18px 圆头渐变环走时 / 分 / 秒，
//                  同色暗底槽 + 柔光，内圈保留数字时间、日期、电量
//
//   begin(panel, canvas, bat)  拿面板 / 离屏画布 / 电池数据
//   setSynced(true)            校时成功：显示真实时间；未校时显示占位 + 「等待校时」
//   tick()                     主循环调用：霓虹秒环 / 三环秒环局部刷新（~30fps），
//                              其余风格每秒整屏重绘一次
//   swipe(dir)                 +1 下一个风格 / -1 上一个（首尾循环），带横向滑屏动画
//   animating()                滑屏动画是否进行中（main.cpp 据此收紧 loop 节拍）
//   invalidate()               下一帧强制整屏重绘（切页 / 唤醒 / 方向切换）
// ============================================================
class ClockFace
{
public:
  static const uint8_t STYLE_COUNT = 7;

  void begin(Arduino_GFX *panel, Arduino_Canvas *canvas, Battery *bat);
  void setSynced(bool synced);
  void invalidate()
  {
    _forceDraw = true;
    _animating = false;
  }
  void tick();

  void swipe(int8_t dir);
  bool animating() const { return _animating; }
  uint8_t style() const { return _style; }

private:
  void renderAll();
  void updateNeonRing(const ClockNow &n);
  void updateOrbital(const ClockNow &n);
  void stepSlide();
  void saveStyle();

  Arduino_GFX *_panel = nullptr;
  Arduino_Canvas *_canvas = nullptr;
  CjkSurface _surf = {nullptr, 0, 0, nullptr};
  Battery *_bat = nullptr;

  uint8_t _style = 0;
  bool _synced = false;
  bool _forceDraw = true;
  uint32_t _frameMs = 0;
  float _ringDeg = 0.0f;
  float _orbSecSweep = 0.0f;
  float _orbMinSweep = 0.0f;
  uint32_t _batRev = 0xFFFFFFFFu;
  int8_t _lastHour = -1, _lastMin = -1, _lastMday = -1, _lastSec = -1;

  // 风格切换横向滑屏：两块 466×466 帧缓冲（PSRAM，首次切换时分配）
  bool _animating = false;
  int8_t _slideDir = 1;
  uint8_t _toStyle = 0;
  int16_t _animStep = 0;
  uint16_t *_slideOld = nullptr;
  uint16_t *_slideNew = nullptr;
};
