#pragma once

#include <Arduino_GFX_Library.h>

#include "apps.h"
#include "cjk_font.h"

class Battery;

// ============================================================
// 主页（开机后第一个界面）
//
// 纵向 N 页，每页只讲一件事：
//   第 0 页「主页」  品牌字 + 电池电压 / 已运行 / 芯片温度 / 空闲内存（默认页）
//   第 1 页起        每个功能各占一页，中间一个大图标 + 沿圆边排的标题/说明，点进去
// 底部圆点标当前页（圆点数 = 1 + 功能数），翻到头会绕回去（循环翻页）。
//
// 每一页（含第 0 页）都在左右两侧沿圆边排页名：左边中文、右边英文/说明，
// 字底压在半径 214 的圆弧上、每个字按切线旋转。翻页时新页的页名从本侧下方
// 转上来，旧页的直接丢掉 —— 翻到哪一页，圆边上就写着哪一页。
//
// 为什么默认停在主页：这块板平时摆着就是看数据的（电量/温度/运行），
// 功能是「要用了才滑过去」的东西；反过来把三个图标摊在首页，信息就没地方放了。
//
//   begin(panel, canvas, bat)  拿到面板 / 离屏画布 / 电池状态
//   tick()                     动画推进 + 主页秒级刷新 + 电池局部刷新
//   onTouch(x, y)              功能页命中内容区就返回该页的 AppId，否则 APP_NONE
//                              （只在「松手且没滑过」时调用，见 main.cpp）
//   dragTo(dy)                 跟手拖动：dy 是手指相对按下点的纵向位移（上推为负），
//                              内容按 dy 平移；两页都只画图标/文字，不画弧形页名
//   dragEnd(velocity)          松手结算：距离或速度够就吸附到相邻页，否则回弹
//   swipe(dir)                 +1 下一页 / -1 上一页（首尾循环），晃动翻页用固定动画
//   showDefault()              回到默认页（BOOT 退回主页时用）
//   invalidate()               下一帧强制整屏重绘（切回主页 / 息屏唤醒后补一帧）
//
// 拖动帧的取舍：整屏 push 是 434KB ≈ 18~20ms，绘制压到 3~6ms，一帧约 25ms（40fps），
// 跟手会落后手指约一帧，但比 190ms 的固定动画自然得多。拖动期间跳过 TE 等待、
// 隐藏两侧弧形文字（逐像素旋转采样是整帧最贵的一块），松手吸附时再带 sweep 淡入。
//
// 主页不碰蓝牙：BLE 只在进媒体页时才 begin()，回主页时 suspend() 停广播 + 断开，
// 所以这里既不持有 AmsClient，也不显示连接状态。
//
// 布局（圆心 233,233）：
//   纯黑底，不画外圈（AMOLED 黑就不发光，屏幕的物理圆边就是边界）
//   y≈72       顶部居中的电池指示（百分比 + 电量图标），每页都有
//   y≈100      品牌字「Orbis」
//   主页        4 个读数排成 2×2 圆角卡片网格（深色卡底 + 1px 描边，标签在上、
//              数值在下），列心 153 / 313、行中心 206 / 318
//   功能页      大图标居中 (233,233)，墨迹约 110px，不带圆底
//   两侧        页名沿圆边竖排：左列中心 180°、右列中心 0°
//   y≈356/396  底部提示（功能页「轻触进入」/ 主页「滑动切换」）
//   y≈438      分页圆点
// ============================================================

// 第 0 页固定是主页（数据页），功能页从 1 开始（页号 - 1 就是 APPS[] 的下标）
static const int16_t HOME_PAGE_INFO = 0;
static const int16_t HOME_PAGE_FIRST_APP = 1;

class HomeFace
{
public:
  void begin(Arduino_GFX *panel, Arduino_Canvas *canvas, Battery *bat);

  void tick();

  // 下一帧强制整屏重绘
  void invalidate() { _forceDraw = true; }

  // 回到默认页（主页），由 main.cpp 在「BOOT 退回主页」时调用
  void showDefault()
  {
    _page = HOME_PAGE_INFO;
    _off = 0;
    _animStep = 0;
    _animating = false;
    _dragging = false;
    _dragDirty = false;
    _dragDir = 0;
    _animFrom = _page;
    _animTo = _page;
    _toDy0 = 0;
    _labelOnTo = true;
  }

  // 跟手拖动：dy 为手指相对按下点的纵向位移（上推为负），首尾循环
  void dragTo(int16_t dy);

  // 松手结算：velocityPxMs 为手指纵向速度（px/ms，向下为正）
  void dragEnd(float velocityPxMs);

  // dir = +1 下一页（手指向上推）/ -1 上一页（手指向下推）；首尾循环
  void swipe(int8_t dir);

  // 是否正在拖动或翻页：main.cpp 的 loop 节拍据此把睡眠压到 1ms、挡住晃动翻页
  bool animating() const { return _animating || _dragging; }

  // 只有功能页（且点在内容区）才返回 AppId
  AppId onTouch(int16_t x, int16_t y);

private:
  void render();
  void drawBattery();
  void flushBatteryBox();
  void flush();

  // 一页的全部内容，整体纵向偏移 dy（翻页时两页各画一次）。
  // sweepDeg 只在 labels=true 时有用：文字沿圆边从下方转进来，0 表示已经到位
  void drawPage(int16_t page, int16_t dy, float sweepDeg, bool labels);
  void drawInfoPage(int16_t dy, float sweepDeg, bool labels);
  void drawAppPage(int16_t appIndex, int16_t dy, float sweepDeg, bool labels);

  // 主页的一个读数格：标签（22px 灰）在上、数值（30px）在下，各自按字宽在列心居中
  void drawInfoCell(int16_t col, int16_t row, const char *label, const char *value,
                    uint16_t valueColor, int16_t dy);

  // 分页圆点：固定不动，不属于任何一页
  void drawDots(int16_t active);

  // 把一个功能图标（纯墨水图形，无圆底/描边）预渲染进 sprite。
  // 翻页时图标每帧都换位置，实时算一遍抗锯齿圆太贵（见 drawAppPage 的注释）
  void renderTileSprite(int16_t appIndex);

  // 预渲染主页的圆角卡片底图（卡底 + 描边），4 格读数共用同一张
  void renderCardSprite();

  Arduino_GFX *_canvasGfx = nullptr;  // 实际绘制目标（画布或面板）
  CjkSurface _surf = {nullptr, 0, 0, nullptr};

  Battery *_bat = nullptr;
  uint16_t *_tiles = nullptr;   // 功能图标 sprite：APP_COUNT 块 120×120，PSRAM
  uint16_t *_cardSprite = nullptr; // 主页圆角卡片底图：一块 152×102，PSRAM
  uint32_t _batRev = 0;         // 已经画出来的电池状态版本
  uint32_t _pulseStep = 0xFFFFFFFFu; // 充电呼吸动画当前走到了第几步
  uint32_t _lastSec = 0;        // 信息页上次刷新的秒（运行时长每秒都在变）

  // 帧耗时统计（每次翻页结束在串口打一行均值）
  uint32_t _profDrawUs = 0;
  uint32_t _profFlushUs = 0;
  uint16_t _profFrames = 0;

  // 分页状态：_off != 0 时正在拖动或翻页，_animFrom 是起点页、_animTo 是目标页，
  // 目标页的起始纵向位移是 _toDy0（+466 从下面进来 / -466 从上面进来），
  // 动画方向单独记在 _animDir（循环翻页时 _animTo 可能比 _animFrom 小）
  int16_t _page = HOME_PAGE_INFO;
  int16_t _pageCount = 1;       // 1（主页）+ 功能数，begin() 里定
  int16_t _off = 0;
  int16_t _animFrom = HOME_PAGE_INFO;
  int16_t _animTo = HOME_PAGE_INFO;
  int16_t _toDy0 = 0;
  int8_t _animDir = 1;
  int16_t _animStep = 0;   // 翻页已推进的帧数（0.._settleSteps）
  uint32_t _animT0 = 0;    // 翻页起点时刻，只用于统计总时长
  bool _animating = false;

  // 跟手拖动状态：_dragDirty 表示手指位置变了、下一轮 tick 需要重绘一帧
  bool _dragging = false;
  bool _dragDirty = false;
  int8_t _dragDir = 0;     // +1 下一页 / -1 上一页 / 0 还没拖动

  // 松手吸附：从 _settleFromOff 缓动到 _settleToOff；_settleCommit 为 false 时
  // 是回弹（停在 _animFrom），为 true 时落到 _animTo。
  // _labelOnTo 表示弧形页名画在目标页（提交）还是起点页（回弹），
  // 拖动过程中两页都不画。
  int16_t _settleFromOff = 0;
  int16_t _settleToOff = 0;
  int16_t _settleSteps = 1;
  bool _settleCommit = false;
  bool _labelOnTo = true;

  bool _forceDraw = true;
};
