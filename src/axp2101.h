#pragma once

#include <Wire.h>

#include "board_pins.h"

// ============================================================
// AXP2101 最小 I2C 访问（只做寄存器读写，不初始化 PMU）
//
// 板子已经由 PMU 的上电时序跑起来了，固件只需要读两类东西：
//   PWR 键中断（main.cpp）      → IRQ_EN1 / IRQ_ST1
//   电池电压 / 电量 / 充电状态（battery.cpp）→ STATUS1/2、ADC、电量计
// 两处各抄一遍 Wire 时序迟早会走样，所以抽成 inline 头文件共用。
//
// 寄存器来源：XPowersLib 的 AXP2101Constants.h（就这几个用得着的）。
// ============================================================

// ---- STATUS1（0x00）----
#define AXP_REG_STATUS1 0x00
#define AXP_ST1_VBUS_GOOD 0x20 // VBUS 电压正常
#define AXP_ST1_BAT_PRESENT 0x08 // 电池接入

// ---- STATUS2（0x01）----
#define AXP_REG_STATUS2 0x01
#define AXP_ST2_DIR_SHIFT 5    // bit7:5 充放电方向：0 待机 / 1 充电 / 2 放电
#define AXP_ST2_VBUS_IN_N 0x08 // VBUS 插入标志，低有效
#define AXP_ST2_CHG_MASK 0x07  // bit2:0 充电阶段：0 三态 / 1 预充 / 2 恒流 / 3 恒压 / 4 充满 / 5 停止

// ---- 其它 ----
#define AXP_REG_IC_TYPE 0x03
#define AXP_REG_ADC_CHANNEL_CTRL 0x30 // bit0 电池电压 / bit2 VBUS / bit3 VSYS / bit4 温度 / bit5 通用
#define AXP_REG_BAT_VOL_H 0x34        // 电池电压高 5 位（低 3 位保留）
#define AXP_REG_BAT_VOL_L 0x35        // 电池电压低 8 位 → 13bit，1mV/LSB
#define AXP_REG_BAT_DET_CTRL 0x68     // bit0 电池检测
#define AXP_REG_BAT_PERCENT 0xA4      // 0~100，PMU 片上电量计（未校准前可能返回 0）
#define AXP_REG_IRQ_EN1 0x41          // PWRKEY 正/负边沿使能
#define AXP_REG_IRQ_ST1 0x49          // 与 IRQ_EN1 对应的状态寄存器

namespace axp
{

inline bool write(uint8_t reg, uint8_t val)
{
  Wire.beginTransmission(IIC_ADDR_AXP2101);
  Wire.write(reg);
  Wire.write(val);
  return Wire.endTransmission() == 0;
}

inline bool readRegs(uint8_t reg, uint8_t *buf, uint8_t len)
{
  Wire.beginTransmission(IIC_ADDR_AXP2101);
  Wire.write(reg);
  if (Wire.endTransmission(false) != 0)
    return false;
  if (Wire.requestFrom((uint8_t)IIC_ADDR_AXP2101, (uint8_t)len) != len)
    return false;
  for (uint8_t i = 0; i < len; i++)
    buf[i] = Wire.read();
  return true;
}

// 单字节读：失败返回 -1（寄存器 0 是合法值，不能用 0 当错误码）
inline int read(uint8_t reg)
{
  uint8_t v = 0;
  return readRegs(reg, &v, 1) ? (int)v : -1;
}

} // namespace axp
