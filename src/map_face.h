#pragma once

#include <Arduino_GFX_Library.h>

#include "cjk_font.h"
#include "gps_nmea.h"
#include "map_data.h"

// ============================================================
// 导航页（466x466 圆屏，北向上，1:1 不缩放）
//
//   begin(lcd, canvas, map, gps)   一次性绑定，不碰硬件
//   onEnter() / onLeave()          进页才给 GPS 上电、退页断电（省电，也避免占着 UART）
//   tick()                         拉串口、算格子、换底图、动光点、刷提示
//   invalidate()                   下一帧整屏重画
//
// 三种画面：
//   1. 有定位且在区域内 —— 底图 + 路线 + 光点 + 底部提示
//   2. 参数没问题但没定位 —— 底图保持不动，光点灰，提示「无定位」
//   3. 地图不可用 / 区域外 —— 全屏一句话，不画底图（不读 SD）
//
// 刷新的两条路（docs/map/03 第 5 节）：
//   · 跨格或整屏重绘：贴底图 + 路线 → 抓光点补丁 → 画光点 → 整屏推
//   · 同格移动：把上一帧的补丁还回去 → 重画提示（若变了）→ 抓新补丁 → 画光点 → 推联合脏区
// 补丁是从**画布**上抓的（不是从底图缓冲），所以它自带路线和提示，还回去不会擦出洞。
//
// 屏幕方向：一期固定 0°。screen::push() 会按 NVS 里的角度做软件重排，页面只管画
// 「正着看」的坐标；要是允许 90°，北向上的地图会跟着侧倒，和用户朝向对不上（03 第 9 节）。
// ============================================================
class MapFace
{
public:
  // DX-GP22 的波特率公开资料没写，P0 要用 USB-TTL 实测；实测出来改这里
  static constexpr uint32_t kDefaultBaud = 9600;

  void begin(Arduino_GFX *gfx, Arduino_Canvas *canvas, MapData *map, GpsNmea *gps);

  void onEnter();
  void onLeave();

  void invalidate() { _forceDraw = true; }
  void tick();

  // 导航页一期没有可点的东西：BOOT 回主页是全局行为
  bool onTouch(int16_t x, int16_t y);
  void onTouchMove(int16_t x, int16_t y) {}
  void onTouchRelease() {}

private:
  void renderFull(const GpsFix &f, bool inRegion);
  void blitBase();
  void drawRoute();
  void drawMarker(int16_t px, int16_t py, bool valid, bool heading, int16_t courseX10);
  bool drawHud(bool valid, bool inRegion, bool antennaOpen, const GpsFix &f);
  void drawNotice(const char *text, const char *sub);
  void moveMarker(const GpsFix &f, bool inRegion);
  void capturePatch(int16_t px, int16_t py);
  void restorePatch();

  int16_t projX(int32_t lon) const;
  int16_t projY(int32_t lat) const;

  Arduino_GFX *_panel = nullptr;
  Arduino_Canvas *_canvas = nullptr;
  CjkSurface _surf = {nullptr, 0, 0, nullptr};
  MapData *_map = nullptr;
  GpsNmea *_gps = nullptr;

  bool _forceDraw = true;
  bool _haveCell = false;
  int16_t _col = 0, _row = 0;
  int32_t _lonCell = 0, _latCell = 0; // 当前格左上角（微度）

  int16_t _mx = -1, _my = -1;         // 光点上一帧的位置（-1 = 还没画）
  int16_t _patchX = 0, _patchY = 0;   // 补丁左上角
  uint16_t _patch[34 * 34];           // 34x34 的画布拷贝
  bool _patchValid = false;

  char _hud[40] = {0};
};
