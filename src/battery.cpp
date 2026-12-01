#include "battery.h"

#include <Arduino.h>

#include "axp2101.h"

namespace
{

constexpr uint32_t POLL_MS = 2000;

// 单节锂电的开路电压 → 电量。PMU 自带的电量计（0xA4）要走完一次完整充放才学得准，
// 之前常常一直返回 0；这时按电压插值，至少能看出「大概几成」。
// 表按 4.2V 满 / 3.3V 空取的常见充放电曲线，中间段故意留平（3.7V 附近平台期）。
const uint16_t LUT_MV[] = {3300, 3400, 3500, 3600, 3650, 3700, 3750,
                           3800, 3900, 4000, 4100, 4200};
const uint8_t LUT_PCT[] = {0, 5, 10, 20, 30, 40, 50, 60, 70, 80, 90, 100};
constexpr uint8_t LUT_N = sizeof(LUT_MV) / sizeof(LUT_MV[0]);

int percentFromMv(uint16_t mv)
{
  if (mv <= LUT_MV[0])
    return 0;
  if (mv >= LUT_MV[LUT_N - 1])
    return 100;
  for (uint8_t i = 1; i < LUT_N; i++)
  {
    if (mv <= LUT_MV[i])
    {
      const int span = LUT_MV[i] - LUT_MV[i - 1];
      const int rise = mv - LUT_MV[i - 1];
      return LUT_PCT[i - 1] + (LUT_PCT[i] - LUT_PCT[i - 1]) * rise / span;
    }
  }
  return 100;
}

} // namespace

void Battery::begin()
{
  // 打开电池电压 ADC（0x30 bit0）和电池检测（0x68 bit0）。只置位、不动别的通道：
  // TS / VSYS / VBUS 保持 PMU 上电默认，免得改坏充电配置（TS 会影响充电终止）。
  const int adc = axp::read(AXP_REG_ADC_CHANNEL_CTRL);
  if (adc < 0)
  {
    Serial.println("[BATT] AXP2101 无响应，电量不可用");
    return;
  }
  if (!(adc & 0x01))
    axp::write(AXP_REG_ADC_CHANNEL_CTRL, (uint8_t)(adc | 0x01));

  const int det = axp::read(AXP_REG_BAT_DET_CTRL);
  if (det >= 0 && !(det & 0x01))
    axp::write(AXP_REG_BAT_DET_CTRL, (uint8_t)(det | 0x01));

  _lastPollMs = 0; // 第一次 poll 立刻采样，别让主页第一帧空着
  poll();

  Serial.printf("[BATT] %s %umV %d%% (plugged=%d charging=%d)\n",
                _present ? "battery" : "no battery", (unsigned)_mv, _percent,
                _plugged ? 1 : 0, _charging ? 1 : 0);
}

void Battery::poll()
{
  const uint32_t now = millis();
  if (_lastPollMs && now - _lastPollMs < POLL_MS)
    return;
  _lastPollMs = now;

  const int st1 = axp::read(AXP_REG_STATUS1);
  const int st2 = axp::read(AXP_REG_STATUS2);
  if (st1 < 0 || st2 < 0)
  {
    if (_ok)
    {
      _ok = false;
      Serial.println("[BATT] AXP2101 读取失败");
    }
    return;
  }
  _ok = true;

  const bool present = (st1 & AXP_ST1_BAT_PRESENT) != 0;
  const bool vbus = (st1 & AXP_ST1_VBUS_GOOD) != 0 && (st2 & AXP_ST2_VBUS_IN_N) == 0;
  const uint8_t dir = (uint8_t)((st2 >> AXP_ST2_DIR_SHIFT) & 0x07);
  const bool charging = present && vbus && dir == 1;

  uint16_t mv = 0;
  if (present)
  {
    const int h = axp::read(AXP_REG_BAT_VOL_H);
    const int l = axp::read(AXP_REG_BAT_VOL_L);
    if (h >= 0 && l >= 0)
      mv = (uint16_t)(((h & 0x1F) << 8) | l); // 13bit，1mV/LSB
  }

  // 电压一阶滤波：ADC 本身有 ±10mV 抖动，带载时还会掉一截，不滤的话电量会一档档来回跳
  if (present && mv >= 2500 && mv <= 4600)
    _mv = _mv ? (uint16_t)((_mv * 3u + mv) / 4u) : mv;
  else if (!present)
    _mv = 0;

  int percent = -1;
  if (present)
  {
    const int gauge = axp::read(AXP_REG_BAT_PERCENT);
    if (gauge >= 1 && gauge <= 100)
      percent = gauge; // 电量计学会了就用它（比电压更准，尤其带载时）
    else if (_mv)
      percent = percentFromMv(_mv);
  }

  const uint16_t key = (uint16_t)((present ? 0x01 : 0) | (vbus ? 0x02 : 0) |
                                  (charging ? 0x04 : 0) | ((uint16_t)(percent + 1) << 3));
  if (key == _key)
    return;

  _key = key;
  _present = present;
  _plugged = vbus;
  _charging = charging;
  _percent = percent;
  _rev++;
  Serial.printf("[BATT] %umV %d%% plugged=%d charging=%d dir=%u chg=%u\n", (unsigned)_mv, percent,
                vbus ? 1 : 0, charging ? 1 : 0, (unsigned)dir,
                (unsigned)(st2 & AXP_ST2_CHG_MASK));
}
