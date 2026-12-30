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
//   11 种风格，左右滑动切换（首尾循环），选择存 NVS（orbis / clkui）：
//     0 极简指针   黑底细刻度 + 圆头指针 + 橙色秒针 + 顶部细描边电量
//     1 霓虹数字   渐变大字 + 辉光 + 外圈毫秒级平滑渐变秒环 + 底部渐变透视网格 + 顶部霓虹电量
//     2 琥珀仪表   驾驶舱计时器：粗刻度环 + 琥珀数字 + 数字窗 HH:MM:SS + 顶部电量小窗
//     3 和纸留白   米色纸底 + 墨滴晕染动画（12s 循环：落墨 → 晕开 → 淡去）+ 居中毛笔「光阴」水印 +
//                  顶部中文日期 + 衬线大字 + 朱红秒点 + 朱印「時」+ 朱印下淡墨电量
//     4 绿磷终端   七段荧光绿数字 + 闪烁冒号/光标 + 扫描线 + 底部 BAT[...] 文本条
//     5 星轨天体   深靛星空 + 金色秒弧 + 月相 + 细衬线时间 + 底部蓝灰电量 +
//                  背景星点闪烁（两次整屏之间局部刷新小方块）
//     6 三环轨道   Apple Fitness 风格：三条 18px 圆头渐变环走时 / 分 / 秒，
//                  同色暗底槽 + 柔光，内圈保留数字时间、日期、电量
//     7 动森小岛   晴空草坡小岛 + 奶油木牌大字 + 笑脸太阳与云朵 + 果树小屋蝴蝶 +
//                  60 颗秒珠绕圈 + 底部电量牌（蝴蝶与橙色秒点局部平滑刷新）
//     8 EVA 终端   NERV/MAGI 风格：六边形底纹 + 琥珀大字 + 闪烁冒号 + HUD 括号框 +
//                  SEC 进度条 + 黄黑警戒条纹 + PWR 电量格（秒进度条局部平滑刷新）
//     9 复古翻页钟 深色机壳 + 上下翻页卡片 + 中缝铰链，时/分/秒牌翻页动画 +
//                  顶部日期 + 底部秒牌与电量（翻牌期间局部刷新）
//    10 包豪斯几何 米白底 + 红黄蓝几何色块 + 粗体 DIN 数字 + 红色日期牌 +
//                  轨道色块秒针（每秒换色弹跳，局部平滑刷新）
//   各风格电量配色统一：常态 = 风格主文字色，充电 = 风格强调色 + 闪电，
//   低电（<=15%）= 琥珀 COL_WARN（和纸留白用朱红），无电池 = 暗色描边图标。
//
//   begin(panel, canvas, bat)  拿面板 / 离屏画布 / 电池数据
//   setSynced(true)            校时成功：显示真实时间；未校时显示占位 + 「等待校时」
//   tick()                     主循环调用：霓虹秒环 / 三环秒环 / 动森小岛 / EVA 进度条 /
//                              包豪斯轨道块局部刷新（~30fps），和纸留白墨滴晕染（~16fps），
//                              星轨天体星点闪烁（~12fps），翻页钟翻牌期间局部刷新，
//                              其余风格每秒整屏重绘一次
//   swipe(dir)                 +1 下一个风格 / -1 上一个（首尾循环），带横向滑屏动画
//   animating()                滑屏动画是否进行中（main.cpp 据此收紧 loop 节拍）
//   invalidate()               下一帧强制整屏重绘（切页 / 唤醒 / 方向切换）
// ============================================================
class ClockFace
{
public:
  static const uint8_t STYLE_COUNT = 11;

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
  void updateZenDrop(uint32_t ms);
  void updateOrbital(const ClockNow &n);
  void updateAnimalCrossing(const ClockNow &n);
  void updateEvaBar(const ClockNow &n);
  void updateFlipClock(const ClockNow &n);
  void updateBauhaus(const ClockNow &n);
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
  bool _zenDropActive = false; // 和纸留白墨滴是否还在「有墨」时段（淡完要补一帧清场）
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
