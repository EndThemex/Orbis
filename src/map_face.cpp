#include "map_face.h"

#include <Arduino.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "screen.h"
#include "te_sync.h"
#include "ui_draw.h"

namespace
{
constexpr int16_t kPatch = 34;          // 光点补丁边长（够装下 9px 圆 + 航向箭头）
constexpr int16_t kHalf = kPatch / 2;
constexpr int16_t kEdge = kHalf;        // 光点离屏幕边缘至少留这么多，补丁才不会越界

constexpr uint16_t kAmber = UI_RGB565(255, 176, 64);
constexpr uint16_t kCyan = UI_RGB565(0, 214, 240);
constexpr uint16_t kWhite = UI_RGB565(255, 255, 255);
constexpr uint16_t kGray = UI_RGB565(120, 120, 128);
constexpr uint16_t kDim = UI_RGB565(150, 150, 160);
constexpr uint16_t kPanelColor = UI_RGB565(12, 13, 16);

// 底部提示胶囊的外框（drawHud 和推屏都用这一份，别各写一遍）
constexpr int16_t kHudCx = MapData::kTile / 2;
constexpr int16_t kHudCy = 388;
constexpr int16_t kHudHw = 140;
constexpr int16_t kHudHh = 26;
constexpr int16_t kHudX0 = kHudCx - kHudHw;
constexpr int16_t kHudY0 = kHudCy - kHudHh;
constexpr int16_t kHudW = kHudHw * 2;
constexpr int16_t kHudH = kHudHh * 2;

// 提示码 → 中文短串。固件内置，nav.bin 里只存 0~16 的索引（02 第 6 节）。
const char *const kHints[] = {
    "出发", "到达", "直行", "稍向右", "右转", "急右转", "掉头",
    "稍向左", "左转", "急左转", "环岛", "汇入", "上匝道", "下匝道",
    "岔路", "道路改名", "路尽头"};
constexpr int kHintCount = (int)(sizeof(kHints) / sizeof(kHints[0]));

// 点到线段的有向距离（用来画抗锯齿粗线；比拿矩形拼角省事，斜线也不会出现缺口）
float distToSeg(float px, float py, float x0, float y0, float x1, float y1)
{
  float dx = x1 - x0, dy = y1 - y0;
  float len2 = dx * dx + dy * dy;
  float t = 0.0f;
  if (len2 > 1e-6f)
  {
    t = ((px - x0) * dx + (py - y0) * dy) / len2;
    if (t < 0.0f)
      t = 0.0f;
    else if (t > 1.0f)
      t = 1.0f;
  }
  const float qx = x0 + t * dx - px;
  const float qy = y0 + t * dy - py;
  return sqrtf(qx * qx + qy * qy);
}

void drawThickSeg(const CjkSurface &s, float x0, float y0, float x1, float y1, float halfW,
                  uint16_t color)
{
  const float lo_x = fminf(x0, x1) - halfW - 1.0f;
  const float hi_x = fmaxf(x0, x1) + halfW + 1.0f;
  const float lo_y = fminf(y0, y1) - halfW - 1.0f;
  const float hi_y = fmaxf(y0, y1) + halfW + 1.0f;
  int16_t xa = (int16_t)fmaxf(0.0f, floorf(lo_x));
  int16_t xb = (int16_t)fminf((float)(s.w - 1), ceilf(hi_x));
  int16_t ya = (int16_t)fmaxf(0.0f, floorf(lo_y));
  int16_t yb = (int16_t)fminf((float)(s.h - 1), ceilf(hi_y));
  for (int16_t y = ya; y <= yb; ++y)
  {
    const float py = y + 0.5f;
    for (int16_t x = xa; x <= xb; ++x)
    {
      const float d = distToSeg(x + 0.5f, py, x0, y0, x1, y1);
      const uint8_t cov = ui::coverage(halfW - d);
      if (cov)
        cjkBlendPixel(s, x, y, color, cov);
    }
  }
}
} // namespace

void MapFace::begin(Arduino_GFX *gfx, Arduino_Canvas *canvas, MapData *map, GpsNmea *gps)
{
  _panel = gfx;
  _canvas = canvas;
  _map = map;
  _gps = gps;
  _surf.fb = canvas ? canvas->getFramebuffer() : nullptr;
  _surf.w = MapData::kTile;
  _surf.h = MapData::kTile;
  _surf.gfx = gfx;
  _forceDraw = true;
  _haveCell = false;
  _patchValid = false;
  _hud[0] = '\0';
  if (_surf.fb == nullptr)
    Serial.println("[MAP] no canvas framebuffer");
}

void MapFace::onEnter()
{
  // SD 挂载 + header 校验放这里，不放 setup：不用地图的人不该为它多等两百毫秒。
  // 每次进页都试一次 —— 上次没插卡、这次插上了就能直接用。
  if (_map && !_map->ready())
    _map->begin();

  // GPS 只在导航页开着：平时断电，省电也免得占着 UART1
  if (_gps)
    _gps->begin(kDefaultBaud);

  // 不重置 _haveCell：上一格的底图留着，重新进页第一帧就有图看，
  // 不用等下一次定位（冷启动可能要几十秒）
  _forceDraw = true;
  _hud[0] = '\0';
}

void MapFace::onLeave()
{
  if (_gps)
    _gps->end();
}

int16_t MapFace::projX(int32_t lon) const
{
  return (int16_t)(((int64_t)lon - _lonCell) * MapData::kTile / _map->grid().dLon);
}

int16_t MapFace::projY(int32_t lat) const
{
  return (int16_t)(((int64_t)_latCell - lat) * MapData::kTile / _map->grid().dLat);
}

void MapFace::blitBase()
{
  // 块与屏同尺寸，整块贴 —— 没有缩放、没有居中偏移，这也是「块必须 466」的原因
  memcpy(_surf.fb, _map->base(), MapData::kRecord);
}

void MapFace::drawRoute()
{
  if (!_map->hasRoute())
    return;
  const NavPoint *pts = _map->navPoints();
  const uint16_t n = _map->navCount();
  const int32_t dLon = _map->grid().dLon;
  const int32_t dLat = _map->grid().dLat;

  for (uint16_t i = 0; i + 1 < n; ++i)
  {
    const int32_t x0 = ((int64_t)pts[i].lon - _lonCell) * MapData::kTile / dLon;
    const int32_t y0 = ((int64_t)_latCell - pts[i].lat) * MapData::kTile / dLat;
    const int32_t x1 = ((int64_t)pts[i + 1].lon - _lonCell) * MapData::kTile / dLon;
    const int32_t y1 = ((int64_t)_latCell - pts[i + 1].lat) * MapData::kTile / dLat;
    // 整段都在屏外就跳过（bbox 判断，别让 148 段里没上屏的白算）
    if ((x0 < -4 && x1 < -4) || (x0 > 470 && x1 > 470) ||
        (y0 < -4 && y1 < -4) || (y0 > 470 && y1 > 470))
      continue;
    drawThickSeg(_surf, (float)x0, (float)y0, (float)x1, (float)y1, 1.6f, kAmber);
  }
}

void MapFace::capturePatch(int16_t px, int16_t py)
{
  _patchX = (int16_t)(px - kHalf);
  _patchY = (int16_t)(py - kHalf);
  if (_patchX < 0)
    _patchX = 0;
  if (_patchY < 0)
    _patchY = 0;
  if (_patchX > _surf.w - kPatch)
    _patchX = _surf.w - kPatch;
  if (_patchY > _surf.h - kPatch)
    _patchY = _surf.h - kPatch;
  for (int16_t r = 0; r < kPatch; ++r)
    memcpy(_patch + r * kPatch, _surf.fb + (size_t)(_patchY + r) * _surf.w + _patchX,
           (size_t)kPatch * 2);
  _patchValid = true;
}

void MapFace::restorePatch()
{
  if (!_patchValid)
    return;
  for (int16_t r = 0; r < kPatch; ++r)
    memcpy(_surf.fb + (size_t)(_patchY + r) * _surf.w + _patchX, _patch + r * kPatch,
           (size_t)kPatch * 2);
}

void MapFace::drawMarker(int16_t px, int16_t py, bool valid, bool heading, int16_t courseX10)
{
  const uint16_t core = valid ? kCyan : kGray;
  const uint16_t ring = valid ? kWhite : kDim;

  // 航向箭头（北向上：0° = 屏幕上方）。零速时 RMC 照样给角度，但那角度没意义，
  // 由调用方用 speed 门限挡掉（03 第 7 节的闸门）
  if (heading)
  {
    const float a = (float)courseX10 * 0.1f * 0.017453292f;
    const float sx = sinf(a), cy = cosf(a);
    const int16_t tipX = (int16_t)lroundf(px + sx * 15.0f);
    const int16_t tipY = (int16_t)lroundf(py - cy * 15.0f);
    const int16_t b1x = (int16_t)lroundf(px - cy * 5.0f + sx * 5.0f);
    const int16_t b1y = (int16_t)lroundf(py - sx * 5.0f - cy * 5.0f);
    const int16_t b2x = (int16_t)lroundf(px + cy * 5.0f + sx * 5.0f);
    const int16_t b2y = (int16_t)lroundf(py + sx * 5.0f - cy * 5.0f);
    ui::fillTriangleAA(_surf, tipX, tipY, b1x, b1y, b2x, b2y, ring);
  }

  ui::strokeCircleAA(_surf, px, py, 7.0f, 2.4f, ring);
  ui::fillCircleAA(_surf, px, py, 5, core);
}

bool MapFace::drawHud(bool valid, bool inRegion, bool antennaOpen, const GpsFix &f)
{
  char text[40];
  if (!valid)
  {
    // 天线开路比「一直灰着」有用：模块自己就在报 ANTENNA OPEN
    snprintf(text, sizeof(text), "%s", antennaOpen ? "请检查天线" : "等待定位");
  }
  else if (!inRegion)
  {
    snprintf(text, sizeof(text), "区域外");
  }
  else if (_map->hasRoute() && _map->navHint() != MapData::kNoHint)
  {
    const uint8_t code = _map->navHint();
    const char *hint = (code < kHintCount) ? kHints[code] : "";
    const uint32_t d = _map->navDistToNextM();
    if (d >= 1000)
      snprintf(text, sizeof(text), "%s %.1fkm", hint, d / 1000.0f);
    else
      snprintf(text, sizeof(text), "%s %lum", hint, (unsigned long)d);
  }
  else
  {
    snprintf(text, sizeof(text), "卫星 %u", (unsigned)f.sats);
  }
  if (strcmp(text, _hud) == 0)
    return false; // 没变就别重画，也别推屏
  strncpy(_hud, text, sizeof(_hud) - 1);
  _hud[sizeof(_hud) - 1] = '\0';

  // 底部胶囊：圆屏在 y=388 处还有 ±147px 的可见宽度，140 的半宽正好留白
  ui::fillRoundRectAA(_surf, kHudCx, kHudCy, kHudHw, kHudHh, 26.0f, kPanelColor);
  ui::strokeRoundRectAA(_surf, kHudCx, kHudCy, kHudHw, kHudHh, 26.0f, 1.0f,
                        valid ? UI_RGB565(48, 50, 58) : UI_RGB565(64, 44, 44));

  const CjkFont &font = FONT_BODY;
  const int w = cjkTextWidth(font, _hud);
  // 22px 中文墨迹中心在行顶 +17 —— 按墨迹对齐，别按行顶
  cjkDrawText(_surf, kHudCx - w / 2, kHudCy - 17, font, valid ? kWhite : kDim, _hud);
  return true;
}

void MapFace::drawNotice(const char *text, const char *sub)
{
  ui::fillRect(_surf, 0, 0, _surf.w, _surf.h, 0x0000);
  const int w = cjkTextWidth(FONT_BODY, text);
  cjkDrawText(_surf, (_surf.w - w) / 2, 210, FONT_BODY, kWhite, text);
  if (sub && sub[0])
  {
    const int w2 = cjkTextWidth(FONT_BODY, sub);
    cjkDrawText(_surf, (_surf.w - w2) / 2, 248, FONT_BODY, kDim, sub);
  }
}

void MapFace::renderFull(const GpsFix &f, bool inRegion)
{
  _patchValid = false; // 整屏重画之后，旧补丁的坐标已经没有意义了
  blitBase();
  drawRoute();

  int16_t px = 0, py = 0;
  bool showMarker = inRegion;
  if (showMarker)
  {
    px = projX(f.lon);
    py = projY(f.lat);
    if (px < kEdge)
      px = kEdge;
    if (py < kEdge)
      py = kEdge;
    if (px > _surf.w - 1 - kEdge)
      px = _surf.w - 1 - kEdge;
    if (py > _surf.h - 1 - kEdge)
      py = _surf.h - 1 - kEdge;
  }

  // 提示先画，光点补丁从画布上抓 —— 这样还回去的时候提示和路线都还在
  drawHud(f.valid, inRegion, f.antennaOpen, f);

  if (showMarker)
  {
    capturePatch(px, py);
    drawMarker(px, py, true, f.valid && f.speedX10 >= 5, (int16_t)f.courseX10);
    _mx = px;
    _my = py;
  }
  else
  {
    _mx = -1;
    _my = -1;
  }
}

void MapFace::moveMarker(const GpsFix &f, bool inRegion)
{
  int16_t px = -1, py = -1;
  if (inRegion)
  {
    px = projX(f.lon);
    py = projY(f.lat);
    if (px < kEdge)
      px = kEdge;
    if (py < kEdge)
      py = kEdge;
    if (px > _surf.w - 1 - kEdge)
      px = _surf.w - 1 - kEdge;
    if (py > _surf.h - 1 - kEdge)
      py = _surf.h - 1 - kEdge;
  }

  // 位置没动：这一帧只可能提示文字变了（1Hz 定位，大多数 tick 走这里）
  if (px == _mx && py == _my)
  {
    if (drawHud(f.valid, inRegion, f.antennaOpen, f))
      screen::push(kHudX0, kHudY0, kHudW, kHudH);
    return;
  }

  const int16_t oldX = _patchX, oldY = _patchY;
  const bool hadPatch = _patchValid;

  // 顺序不能换：先还补丁（擦掉旧光点，补丁自带路线和提示），再重画提示，
  // 再抓新补丁，最后画光点 —— 反过来会把提示擦出洞
  restorePatch();
  const bool hudChanged = drawHud(f.valid, inRegion, f.antennaOpen, f);

  if (px < 0)
  {
    _mx = -1;
    _my = -1;
    if (hadPatch)
      screen::push(oldX, oldY, kPatch, kPatch);
    if (hudChanged)
      screen::push(kHudX0, kHudY0, kHudW, kHudH);
    return;
  }

  capturePatch(px, py);
  drawMarker(px, py, true, f.valid && f.speedX10 >= 5, (int16_t)f.courseX10);
  _mx = px;
  _my = py;

  // 推联合脏区：一次 copy，比推两次（两次 TE 等待）划算
  int16_t x0 = _patchX, y0 = _patchY, x1 = _patchX + kPatch, y1 = _patchY + kPatch;
  if (hadPatch)
  {
    if (oldX < x0)
      x0 = oldX;
    if (oldY < y0)
      y0 = oldY;
    if (oldX + kPatch > x1)
      x1 = oldX + kPatch;
    if (oldY + kPatch > y1)
      y1 = oldY + kPatch;
  }
  if (hudChanged)
  {
    if (kHudX0 < x0)
      x0 = kHudX0;
    if (kHudY0 < y0)
      y0 = kHudY0;
    if (kHudX0 + kHudW > x1)
      x1 = kHudX0 + kHudW;
    if (kHudY0 + kHudH > y1)
      y1 = kHudY0 + kHudH;
  }
  screen::push(x0, y0, (int16_t)(x1 - x0), (int16_t)(y1 - y0));
}

void MapFace::tick()
{
  if (_surf.fb == nullptr || _map == nullptr)
    return;
  if (_gps)
    _gps->poll();

  if (!_map->ready())
  {
    if (_forceDraw)
    {
      teSyncWait();
      drawNotice(_map->statusText(), "检查 SD 卡 /map/");
      screen::pushAll();
      _forceDraw = false;
    }
    return;
  }

  const GpsFix f = _gps->fix();

  int16_t col = 0, row = 0;
  bool inRegion = f.valid && _map->cellOf(f.lat, f.lon, &col, &row);

  // 从没定位过：先把地图中心当预览铺出来。P0 只插 SD 卡、不接 GPS 也能验底图，
  // 一旦有定位就自动跳到真实格子，不用退出重进。
  bool hasTarget = inRegion;
  if (!inRegion && !_haveCell && !f.valid)
  {
    col = (int16_t)(_map->grid().cols / 2);
    row = (int16_t)(_map->grid().rows / 2);
    hasTarget = true;
  }

  const bool cellChanged = hasTarget && (!_haveCell || col != _col || row != _row);
  const bool wantFull = _forceDraw || cellChanged;

  if (inRegion)
    _map->navUpdate(f.lat, f.lon);

  if (!wantFull)
  {
    moveMarker(f, inRegion);
    return;
  }

  // 整屏重画的帧：先等帧首，再算这一帧（顺序反了会白过一帧，03 第 5 节）
  teSyncWait();

  bool loadOk = _haveCell;
  if (hasTarget && (cellChanged || !_haveCell))
  {
    // 只有真的要换格才读卡：整屏重画（息屏唤醒 / 换方向后补帧）不该再读一遍 434KB
    loadOk = _map->loadTile(col, row);
    if (loadOk)
    {
      _col = col;
      _row = row;
      _haveCell = true;
      _lonCell = _map->grid().lon0 + (int32_t)col * _map->grid().dLon;
      _latCell = _map->grid().lat0 - (int32_t)row * _map->grid().dLat;
    }
  }

  if (_haveCell && loadOk)
  {
    renderFull(f, inRegion);
  }
  else
  {
    // 一次都没换成功过：全屏一句话，不读卡
    // （局部变量别叫 main —— 那是入口函数的名字，某些编译器直接报错）
    const char *sub = "";
    const char *title = "等待定位";
    if (!inRegion && f.valid)
      title = "区域外";
    else if (inRegion && !loadOk)
    {
      title = "地图读取失败";
      sub = "检查 SD 卡";
    }
    else if (f.antennaOpen)
      title = "请检查天线";
    drawNotice(title, sub);
    _mx = -1;
    _patchValid = false;
    _hud[0] = '\0';
  }
  screen::pushAll();
  _forceDraw = false;
}

bool MapFace::onTouch(int16_t x, int16_t y)
{
  (void)x;
  (void)y;
  return false;
}
