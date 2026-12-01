#pragma once

#include <Arduino_GFX_Library.h>

#include "apps.h"
#include "cjk_font.h"

class Battery;

// ============================================================
// 主页（开机后第一个界面）
//
//   begin(panel, canvas, bat)  拿到面板 / 离屏画布 / 电池状态
//   tick()                     静态页：只在 invalidate() 之后重绘一次；
//                              电池有变化或正在充电时只重绘顶部那一小块
//   onTouch(x, y)              命中图标就返回对应的 AppId，否则返回 APP_NONE
//   invalidate()               下一帧强制整屏重绘（切回主页 / 息屏唤醒后补一帧）
//
// 主页不碰蓝牙：BLE 只在进媒体页时才 begin()，回主页时 suspend() 停广播 + 断开，
// 所以这里既不持有 AmsClient，也不显示连接状态。
//
// 布局（圆心 233,233）：
//   纯黑底，不画外圈（AMOLED 黑就不发光，屏幕的物理圆边就是边界）
//   y≈72       顶部居中的电池指示（百分比 + 电量图标），整组以圆心列对齐
//   y≈100      品牌字「Orbis」
//   y≈214      一排功能图标（圆形底 + 强调色图标）：
//              两个功能时 r=76、间距 168；三个功能各自收到 r=58、间距 134，
//              否则最外侧的说明文字会被圆屏的弧切掉
//   y≈296/336  图标下方「功能名」/「一句话说明」
//   y≈396      底部提示「轻触图标进入」
// ============================================================
class HomeFace
{
public:
  void begin(Arduino_GFX *panel, Arduino_Canvas *canvas, Battery *bat);

  void tick();

  // 下一帧强制整屏重绘
  void invalidate() { _forceDraw = true; }

  AppId onTouch(int16_t x, int16_t y);

private:
  void render();
  void drawTiles();
  void flush();

  // 电池指示只画顶部那一小块，画完只推这一块（整屏 flush 要 434KB，不值当）
  void drawBattery();
  void flushBatteryBox();

  Arduino_GFX *_panel = nullptr;      // 真实面板（局部推屏用）
  Arduino_GFX *_canvasGfx = nullptr;  // 实际绘制目标（画布或面板）
  Arduino_Canvas *_canvas = nullptr;
  CjkSurface _surf = {nullptr, 0, 0, nullptr};

  Battery *_bat = nullptr;
  uint16_t *_stage = nullptr;   // 局部推屏的暂存：按行拷成连续位图再推
  uint32_t _batRev = 0;         // 已经画出来的电池状态版本
  uint32_t _pulseStep = 0xFFFFFFFFu; // 充电呼吸动画当前走到了第几步

  bool _forceDraw = true;
};
