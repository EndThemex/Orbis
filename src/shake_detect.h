#pragma once

#include <Arduino.h>

// ============================================================
// 晃动翻页 —— QMI8658 只读三轴加速度，陀螺仪完全不碰。
//
// 为什么不需要开机静止调零：静态零偏同时存在于原始信号和它的慢速平均
// 值里，做 a - lpf(a) 的高通差分时被两边消掉；重力方向用低通在线估计，
// 自己缓慢跟随姿态变化。整条链路没有「必须保持静止采基准」的环节，
// 就算开机瞬间设备在动，低通几百毫秒内自然收敛（收敛期不判甩动）。
// ============================================================

// ---- 芯片轴 → 屏幕方向的映射（板上实测校准，方法见下）----
// 屏幕坐标系：CLOCK_ROTATE_DEG=0 时 12 点方向为「上」，触摸上滑 = home.swipe(+1)。
// SHAKE_UP_AXIS：屏幕「上」方向对应 QMI8658 的哪根轴（0=X 1=Y 2=Z）。
// SHAKE_UP_SIGN：该轴线性加速度为正时，是否等于「朝屏幕上方加速」。
//
// 校准：把 SHAKE_DEBUG_LOG 打成 1，朝屏幕上方甩一下，串口里哪根轴出现
// 大幅摆动、峰是正还是负，就照着改这两个值再关掉日志。
#ifndef SHAKE_UP_AXIS
#define SHAKE_UP_AXIS 1
#endif
#ifndef SHAKE_UP_SIGN
#define SHAKE_UP_SIGN 1
#endif

#if SHAKE_UP_AXIS < 0 || SHAKE_UP_AXIS > 2
#error "SHAKE_UP_AXIS 必须是 0/1/2"
#endif

// 1 = 把三轴线性加速度打上串口（只在重新校准 SHAKE_UP_AXIS / SHAKE_UP_SIGN 时打开）
#ifndef SHAKE_DEBUG_LOG
#define SHAKE_DEBUG_LOG 0
#endif

// 头文件只持有指针，前置声明即可，真正的驱动头留给 .cpp 包 —— 保持本头轻量
class SensorQMI8658;

class ShakeDetect
{
public:
  // 拉起 QMI8658（只开加速度计）。失败返回 false，主页晃动翻页自动禁用，
  // 其余功能不受影响。
  bool begin();

  // 主循环里轮询（内部 10ms 节流）。返回 +1 = 朝屏幕上方甩了一下
  // （等同触摸上滑，翻下一页）；-1 = 朝下；0 = 无事发生。
  int8_t poll();

private:
  // 两峰状态机：S_IDLE 等第一峰（加速），S_ARMED 等反向的减速峰。
  // 甩出去必然要被手收住，两个峰都齐了才算一次完整甩动；
  // 磕碰、桌面震动往往是孤立的单峰，等不到反向峰就超时放弃。
  enum State
  {
    S_IDLE,
    S_ARMED,
  };

  SensorQMI8658 *_imu = nullptr;
  float _gv[3] = {0, 0, 0}; // 低通输出 = 重力 + 零偏（慢线）
  State _state = S_IDLE;
  int8_t _dir = 0;          // S_ARMED 期间记下的第一峰方向
  uint32_t _lastTickMs = 0;
  uint32_t _lastPollMs = 0; // 上一次真正读到数据的时间，用于识别「刚回到主页」
  uint32_t _stateMs = 0;    // 进入当前状态的时间
  uint32_t _warmupUntil = 0;
  uint32_t _lastTrigMs = 0;
};
