#pragma once

#include <stdint.h>

// ============================================================
// 电池状态（AXP2101 片上 ADC + 电量计）
//
//   begin()   打开电池电压 ADC / 电池检测通道，并立刻采一次
//   poll()    每 2s 采一次（内部限流，loop 里随便调）
//
// 仅供主页顶部居中的电量指示使用，所以只对外暴露「够画图标」的几项：
//   present()   电池是否接入（只插 USB 的开发板 = false）
//   plugged()   VBUS 是否插入
//   charging()  正在充电（插着电且 PMU 报充电中）
//   percent()   0~100，无电池时 -1
//   millivolts() 滤波后的电池电压，无电池时 0
//   revision()  状态变化计数，界面靠它决定要不要重绘
// ============================================================
class Battery
{
public:
  void begin();
  void poll();

  bool present() const { return _present; }
  bool plugged() const { return _plugged; }
  bool charging() const { return _charging; }
  int percent() const { return _percent; }
  uint16_t millivolts() const { return _mv; }
  uint32_t revision() const { return _rev; }

private:
  bool _ok = false;
  bool _present = false;
  bool _plugged = false;
  bool _charging = false;
  int _percent = -1;
  uint16_t _mv = 0;

  // 只有「present / plugged / charging / percent」变了才 ++ 并让界面重绘；
  // 电压每 2s 都在抖，但屏幕上不显示电压，不能因为滤波值变一点就重画
  uint16_t _key = 0xFFFF;
  uint32_t _rev = 1;
  uint32_t _lastPollMs = 0;
};
