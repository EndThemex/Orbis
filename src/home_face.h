#pragma once

#include <Arduino_GFX_Library.h>

#include "apps.h"
#include "cjk_font.h"

// ============================================================
// 主页（开机后第一个界面）
//
//   begin(panel, canvas)  拿到面板 / 离屏画布
//   tick()                只在 invalidate() 之后重绘一次（主页是静态页，没有动画）
//   onTouch(x, y)         命中图标就返回对应的 AppId，否则返回 APP_NONE
//   invalidate()          下一帧强制重绘（切回主页 / 息屏唤醒后补一帧）
//
// 主页不碰蓝牙：BLE 只在进媒体页时才 begin()，回主页时 suspend() 停广播 + 断开，
// 所以这里既不持有 AmsClient，也不显示连接状态，主页期间一帧都不重绘。
//
// 布局（圆心 233,233）：
//   r=224~230  外圈（和媒体页同一圈，切换页面时视觉连续）
//   y≈100      顶部品牌字「Orbis」
//   y≈214      图标（r=76 的圆形底 + 强调色图标）
//   y≈296/336  图标下方「功能名」/「一句话说明」
//   y≈396      底部提示「轻触图标进入」
// ============================================================
class HomeFace
{
public:
  void begin(Arduino_GFX *panel, Arduino_Canvas *canvas);

  void tick();

  // 下一帧强制整屏重绘
  void invalidate() { _forceDraw = true; }

  AppId onTouch(int16_t x, int16_t y);

private:
  void render();
  void drawTiles();
  void flush();

  Arduino_GFX *_canvasGfx = nullptr;   // 实际绘制目标（画布或面板）
  Arduino_Canvas *_canvas = nullptr;
  CjkSurface _surf = {nullptr, 0, 0, nullptr};

  bool _forceDraw = true;
};
