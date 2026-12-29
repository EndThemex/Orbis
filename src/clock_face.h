#pragma once

#include <Arduino_GFX_Library.h>
#include <time.h>

#include "cjk_font.h"

class Battery;

// ============================================================
// 数字时钟表盘（466×466 圆屏，方案 A）
//
//   begin(panel, canvas, bat)  拿面板 / 离屏画布 / 电池数据
//   setSynced(true)            校时成功（RTC 恢复 / USB 下发 / NTP）：显示时间、秒环变青
//   tick()                     主循环里随便调：秒环按 ~30fps 局部刷新，
//                              分钟 / 日期 / 电量变化时才重绘对应区域
//   invalidate()               下一帧强制整屏重绘（切页 / 唤醒 / 方向切换）
//
// 布局（圆心 233,233）：
//   外圈细线    r = 231
//   秒进度环    r 219~226，从 12 点顺时针，按毫秒连续推进（不是 1 秒一跳）
//   顶部电量    y = 86
//   主时间      HH:MM，140px 点阵，墨迹中心 y = 205，冒号青色常亮
//   日期        「12月16日 周三」，墨迹中心 y = 340
//   校时状态    只在未校时显示琥珀色「等待校时」（墨迹中心 y = 392）；
//               校时成功后整行隐藏，不显示「已校时」
//
// 未校时不显示假时间：主时间画成灰色的「--:--」，日期留空。
// ============================================================
class ClockFace
{
public:
  void begin(Arduino_GFX *panel, Arduino_Canvas *canvas, Battery *bat);
  void setSynced(bool synced);
  bool synced() const { return _synced; }
  void invalidate() { _forceDraw = true; }
  void tick();

private:
  void render();
  void drawBattery();
  void drawTime(const struct tm &now);
  void drawDate(const struct tm &now);
  void drawSyncHint();
  void updateRing();
  void updateTimeText();

  Arduino_GFX *_panel = nullptr;
  Arduino_Canvas *_canvas = nullptr;
  CjkSurface _surf = {nullptr, 0, 0, nullptr};
  Battery *_bat = nullptr;

  bool _synced = false;
  bool _forceDraw = true;
  uint32_t _frameMs = 0;
  uint32_t _batRev = 0xFFFFFFFFu;
  float _ringDeg = 0.0f;
  int8_t _lastHour = -1, _lastMin = -1, _lastWday = -1, _lastMday = -1;
};
