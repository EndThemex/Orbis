#include "screen.h"

#include <Preferences.h>
#include <esp_heap_caps.h>
#include <stddef.h>
#include <string.h>

#include "board_pins.h"

namespace screen
{
namespace
{
// 方屏，宽高同一个数。所有公式都按 S x S 写，换屏只要这里和 SCREEN_W/H 一致。
const int16_t S = SCREEN_W;

// 和设置页共用同一个 NVS 区（命名空间分开，键名不冲突）
const char *NVS_NAMESPACE = "orbis";
const char *NVS_KEY = "rot";

Arduino_TFT *_tft = nullptr;
Arduino_Canvas *_canvas = nullptr;
uint16_t *_fb = nullptr; // 逻辑序的 RGB565 帧缓冲（canvas rotation 恒为 0）
// 角度用 uint16_t：270 装不进 uint8_t，塞进去会静默变成 14，然后所有 case 都不命中
uint16_t _rot = 0;

// 90/270 没法把 fb 的子矩形直接喂总线：同一列像素隔着 466 个 uint16，
// writePixels 要求整块连续。所以先重排进这块暂存，再一次性推。
// 只在真正用到时才分配，0° 的路径一个字节都不碰。
uint16_t *_stage = nullptr;

bool ensureStage()
{
  if (_stage)
    return true;
  // 一次按整屏要：分带只省内存不省带宽，而带宽才是瓶颈；8MB PSRAM 里 434KB 是 5%
  const size_t bytes = (size_t)S * S * sizeof(uint16_t);
  _stage = (uint16_t *)heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM);
  if (!_stage)
    _stage = (uint16_t *)heap_caps_malloc(bytes, MALLOC_CAP_8BIT);
  if (!_stage)
    Serial.println("[LCD] rotate stage alloc FAILED (需要 434KB)");
  return _stage != nullptr;
}

// 面板窗口四边扩到偶数（多的列 / 行照抄 framebuffer，内容本来就是对的）。
//
// **必须在面板坐标里做**：90° 下逻辑 x 对应面板 y，偶奇关系整体互换 ——
// 先把逻辑坐标对齐到偶数，到面板上正好错开一格。CO5300 的 CASET / RASET
// 都只按偶数像素格寻址，错一格就是「整块内容挪一格」，半像素误差逐行累加
// 时还会拉成斜条（设置页太阳那次就是这么废的）。
bool alignEven(int16_t &x, int16_t &y, int16_t &w, int16_t &h)
{
  int16_t x1 = (int16_t)((x + w - 1) | 1);
  int16_t y1 = (int16_t)((y + h - 1) | 1);
  x = (int16_t)(x & ~1);
  y = (int16_t)(y & ~1);
  if (x1 > S - 1)
    x1 = (int16_t)(S - 1);
  if (y1 > S - 1)
    y1 = (int16_t)(S - 1);
  w = (int16_t)(x1 - x + 1);
  h = (int16_t)(y1 - y + 1);
  return (w > 0 && h > 0);
}

void load()
{
  Preferences prefs;
  if (!prefs.begin(NVS_NAMESPACE, true))
    return;
  // 存的是「第几档」（0..3）而不是角度本身：NVS 的 uchar 只有 0~255，270 存不进去。
  // 档位比角度还更稳 —— 以后要加 45° 这类档位，索引不会和旧值撞车。
  const uint8_t idx = prefs.getUChar(NVS_KEY, 0);
  prefs.end();
  if (idx <= 3)
    _rot = (uint16_t)(idx * 90);
}

void save()
{
  Preferences prefs;
  if (!prefs.begin(NVS_NAMESPACE, false))
    return;
  prefs.putUChar(NVS_KEY, (uint8_t)(_rot / 90));
  prefs.end();
}
} // namespace

bool begin(Arduino_CO5300 *lcd, Arduino_Canvas *canvas)
{
  _canvas = canvas;
  _tft = static_cast<Arduino_TFT *>(lcd);

  // 只有 rotation == 0 的画布 framebuffer 才是连续 RGB565，各页面的抗锯齿和
  // 灰阶字体全部依赖这一点（它们自己也会判一次，这里再兜一层）
  _fb = (canvas && canvas->getRotation() == 0) ? canvas->getFramebuffer() : nullptr;

  load();
  Serial.printf("[LCD] rotation %u, fb %s\n", (unsigned)_rot, _fb ? "ok" : "MISSING");
  return _fb != nullptr;
}

uint16_t rotation() { return _rot; }

bool setRotation(uint16_t deg)
{
  if (deg != 0 && deg != 90 && deg != 180 && deg != 270)
    return false;
  if (deg == _rot)
    return false;
  _rot = deg;
  save();
  return true;
}

void push(int16_t x, int16_t y, int16_t w, int16_t h)
{
  if (!_tft || w <= 0 || h <= 0)
    return;

  // 没有连续帧缓冲（画布分配失败 / rotation 非 0）时绘制已经直接落在面板上了，
  // 这时旋转无从下手，退回整屏推，至少不是黑屏
  if (!_fb)
  {
    if (_canvas)
      _canvas->flush();
    return;
  }

  // 逻辑矩形先裁到屏内（Bloub 的脏区会带负坐标）
  if (x < 0)
  {
    w += x;
    x = 0;
  }
  if (y < 0)
  {
    h += y;
    y = 0;
  }
  if (x + w > S)
    w = (int16_t)(S - x);
  if (y + h > S)
    h = (int16_t)(S - y);
  if (w <= 0 || h <= 0)
    return;

  // 0° 下「几乎整行」的脏区直接扩成整行：扩出来的列本来就是屏内的有效像素，
  // 而整行宽能命中下面 4a 的零拷贝直推，省掉一整遍重排 memcpy。
  // 阈值取 7/8：再窄的话多推的字节就比 memcpy 贵了（实测有效带宽 ~24MB/s，
  // 推满 466 列约 39µs 一行，而一行重排 memcpy 只要 2~3µs）。
  // 只有 0° 能这么干 —— 转过 90° 之后「整行」在面板上是「整列」，
  // 而且整行宽在 4b 里也要走暂存，扩了反而多推。
  if (_rot == 0 && w < S && w >= (int16_t)((S * 7) / 8))
  {
    x = 0;
    w = S;
  }

  // ---- 1) 逻辑 → 面板（顺时针 rot）：矩形整体映射，不用逐像素算边界 ----
  int16_t px, py, pw, ph;
  switch (_rot)
  {
  case 90:
    px = (int16_t)(S - (y + h));
    py = x;
    pw = h;
    ph = w;
    break;
  case 180:
    px = (int16_t)(S - (x + w));
    py = (int16_t)(S - (y + h));
    pw = w;
    ph = h;
    break;
  case 270:
    px = y;
    py = (int16_t)(S - (x + w));
    pw = h;
    ph = w;
    break;
  default: // 0°
    px = x;
    py = y;
    pw = w;
    ph = h;
    break;
  }

  // ---- 2) 面板坐标里对齐偶数 ----
  if (!alignEven(px, py, pw, ph))
    return;

  // ---- 3) 反算回逻辑矩形：对齐最多把窗口各扩 1px，扩出来的像素也是屏内有效内容 ----
  int16_t lx, ly, lw, lh;
  switch (_rot)
  {
  case 90:
    lx = py;
    ly = (int16_t)(S - (px + pw));
    lw = ph;
    lh = pw;
    break;
  case 180:
    lx = (int16_t)(S - (px + pw));
    ly = (int16_t)(S - (py + ph));
    lw = pw;
    lh = ph;
    break;
  case 270:
    lx = (int16_t)(S - (py + ph));
    ly = px;
    lw = ph;
    lh = pw;
    break;
  default: // 0°
    lx = px;
    ly = py;
    lw = pw;
    lh = ph;
    break;
  }

  // ---- 4a) 0° 且整行宽：fb 这一段本来就是连续的，零拷贝直推 ----
  // 主页翻页和 Bloub 每帧都走这里，退化成暂存会直接掉帧。
  if (_rot == 0 && lw == S)
  {
    _tft->writeAddrWindow(0, ly, (uint16_t)S, (uint16_t)lh);
    _tft->writePixels(_fb + (size_t)ly * S, (uint32_t)S * lh);
    return;
  }

  if (!ensureStage())
  {
    // 分不到暂存：方向退回 0°（写回 NVS，免得下次开机又黑屏）。只在真的在转的时候
    // 退一次 —— 0° 都分不到的话直接放弃这一块，否则会自己调自己递归到栈溢出。
    if (_rot != 0)
    {
      _rot = 0;
      save();
      push(x, y, w, h);
    }
    return;
  }

  // ---- 4b) 重排进暂存（覆盖 90/180/270，也覆盖 0° 的非整行宽脏区）----
  // 约定：暂存按「面板行序」排，dst[j * pw + i] 是面板 (px+i, py+j)。
  uint16_t *dst = _stage;
  const uint16_t *fb = _fb;
  switch (_rot)
  {
  case 90:
    // 面板第 j 行 = 逻辑第 (lx+j) 列；面板第 i 列 = 逻辑第 (ly+lh-1-i) 行。
    // 目的连续写、源跨过 466 个 uint16 往回跳，是四支里最贵的。
    for (int16_t j = 0; j < ph; j++)
    {
      const uint16_t *col = fb + (size_t)(ly + lh - 1) * S + (lx + j);
      uint16_t *d = dst + (size_t)j * pw;
      for (int16_t i = 0; i < pw; i++)
        d[i] = col[-(ptrdiff_t)i * S];
    }
    break;

  case 270:
    // 顺时针 270° = 逆时针 90°：面板 (X,Y) ← 逻辑 (x,y)，X = y、Y = S-1-x，
    // 反解就是 y = X、x = S-1-Y。所以面板第 j 行取「逻辑第 (lx+lw-1-j) 列」、
    // 第 i 列取「逻辑第 (ly+i) 行」，即
    //   dst[j*pw+i] = fb[(ly+i)*S + (lx+lw-1-j)]
    // 每个像素都要跨 466 个 uint16 取一次，和 90° 同构，不能整行 memcpy。
    // （这一支原来写成「整行倒序 memcpy」，那其实是上下翻转 —— 90°/180° 都对、
    //   唯独 270° 是镜像，就是这个原因。）
    for (int16_t j = 0; j < ph; j++)
    {
      uint16_t *d = dst + (size_t)j * pw;
      const uint16_t *src = fb + (size_t)ly * S + (lx + lw - 1 - j);
      for (int16_t i = 0; i < pw; i++)
        d[i] = src[(ptrdiff_t)i * S];
    }
    break;

  case 180:
    // 行序倒、行内也倒（唯一一支可以整段倒着拷的）
    for (int16_t j = 0; j < ph; j++)
    {
      const uint16_t *row = fb + (size_t)(ly + lh - 1 - j) * S + (lx + lw - 1);
      uint16_t *d = dst + (size_t)j * pw;
      for (int16_t i = 0; i < pw; i++)
        d[i] = row[-(ptrdiff_t)i];
    }
    break;

  default: // 0°，非整行宽：按行整段拷
    for (int16_t j = 0; j < ph; j++)
      memcpy(dst + (size_t)j * pw, fb + (size_t)(ly + j) * S + lx, (size_t)pw * 2);
    break;
  }

  // ---- 5) 一次设窗 + 一次整块 writePixels ----
  // 别按行反复调 writePixels：每次调用都会重发 0x32，而驱动只在同一次 CS
  // 事务内用 VARIABLE flags 续传（见 Arduino_ESP32QSPI::write16bitBeRGBBitmapR1）。
  _tft->writeAddrWindow(px, py, (uint16_t)pw, (uint16_t)ph);
  _tft->writePixels(_stage, (uint32_t)pw * ph);
}

void pushAll() { push(0, 0, S, S); }

void toLogical(int16_t &x, int16_t &y)
{
  const int16_t px = x, py = y;
  switch (_rot)
  {
  case 90: // 面板 = (S-1-逻辑y, 逻辑x)  →  逻辑 = (面板y, S-1-面板x)
    x = py;
    y = (int16_t)(S - 1 - px);
    break;
  case 180:
    x = (int16_t)(S - 1 - px);
    y = (int16_t)(S - 1 - py);
    break;
  case 270: // 面板 = (逻辑y, S-1-逻辑x)  →  逻辑 = (S-1-面板y, 面板x)
    x = (int16_t)(S - 1 - py);
    y = px;
    break;
  default:
    break;
  }
}
} // namespace screen
