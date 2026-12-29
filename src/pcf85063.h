#pragma once

#include <Arduino.h>
#include <Wire.h>
#include <time.h>

// ============================================================
// PCF85063A 实时时钟（板载，挂在主 I2C：SDA=15 / SCL=14）
//
// 为什么需要它：settimeofday() 只写 ESP32 的系统时钟，掉电就回到 1970。
// 校时成功后把时间写进这颗 RTC，开机再从它读回来，表盘就不必每次插 USB
// 都重新等校时。无论时间来自 USB 串口还是 USB 网卡 NTP，都走这一层持久化。
//
// 寄存器依据 NXP PCF85063A datasheet Rev.7：
//   7-bit 地址 0x51；0x04~0x0A 一次性 burst 读/写 7 个字节（秒~年，BCD）；
//   读/写期间所有时间计数器被冻结，避免进位时读到跳变值；
//   Control_1(0x00) 的 STOP(bit5) 用于写时间时复位分频链；
//   Seconds(0x04) 的 OS(bit7)=1 表示晶振停过、时间不可信。
// ============================================================
namespace pcf85063
{
static const uint8_t ADDR = 0x51;
static const uint8_t REG_CTRL1 = 0x00;
static const uint8_t REG_SEC = 0x04;
static const uint8_t CTRL1_STOP = 0x20;
static const uint8_t CTRL1_EXT_TEST = 0x80;
static const uint8_t SEC_OS = 0x80;

inline uint8_t bcd2bin(uint8_t v) { return (uint8_t)((v >> 4) * 10 + (v & 0x0F)); }
inline uint8_t bin2bcd(uint8_t v) { return (uint8_t)(((v / 10) << 4) | (v % 10)); }
// 两个半字节都必须是 0~9，用来拒掉 0x0A / 0x1F 这类非 BCD 的乱码
inline bool bcdDigitsOk(uint8_t v) { return (v >> 4) <= 9 && (v & 0x0F) <= 9; }

// Wire 须已 begin()。探测芯片并启动走时：
// 清 Control_1 的 STOP（分频链复位 / 停走）与 EXT_TEST，保留 CAP_SEL 等原有配置。
// 注意 AXP2101 的 RTCLDO 默认常开（PMU system reset 时唯一不关的输出），
// 只要接了锂电池，断电期间 RTC 就由电池持续供电，不需要软件再开电源。
inline bool begin()
{
  Wire.beginTransmission(ADDR);
  Wire.write(REG_CTRL1);
  if (Wire.endTransmission(false) != 0)
    return false;
  if (Wire.requestFrom((int)ADDR, 1) != 1)
    return false;
  const uint8_t ctrl1 = (uint8_t)Wire.read();

  if (ctrl1 & (CTRL1_STOP | CTRL1_EXT_TEST))
  {
    Wire.beginTransmission(ADDR);
    Wire.write(REG_CTRL1);
    Wire.write((uint8_t)(ctrl1 & ~(CTRL1_STOP | CTRL1_EXT_TEST)));
    if (Wire.endTransmission() != 0)
      return false;
  }
  return true;
}

// 读回时间。OS 置位或 BCD 非法时返回 false（等效于「未校时」）。
inline bool read(struct tm &t)
{
  Wire.beginTransmission(ADDR);
  Wire.write(REG_SEC);
  if (Wire.endTransmission(false) != 0)
    return false;
  if (Wire.requestFrom((int)ADDR, 7) != 7)
    return false;

  uint8_t b[7];
  for (int i = 0; i < 7; i++)
  {
    if (!Wire.available())
      return false;
    b[i] = (uint8_t)Wire.read();
  }
  if (b[0] & SEC_OS)
    return false;

  const uint8_t secRaw = b[0] & 0x7F;
  const uint8_t minRaw = b[1] & 0x7F;
  const uint8_t hourRaw = b[2] & 0x3F;
  const uint8_t mdayRaw = b[3] & 0x3F;
  const uint8_t wday = b[4] & 0x07;
  const uint8_t monRaw = b[5] & 0x1F;
  const uint8_t yearRaw = b[6];

  // BCD 半字节非法（含 A~F）或数值越界时当作无效，不把乱码灌进系统时钟
  if (!bcdDigitsOk(secRaw) || !bcdDigitsOk(minRaw) || !bcdDigitsOk(hourRaw) ||
      !bcdDigitsOk(mdayRaw) || !bcdDigitsOk(monRaw) || !bcdDigitsOk(yearRaw))
    return false;

  const uint8_t sec = bcd2bin(secRaw);
  const uint8_t min = bcd2bin(minRaw);
  const uint8_t hour = bcd2bin(hourRaw);
  const uint8_t mday = bcd2bin(mdayRaw);
  const uint8_t mon = bcd2bin(monRaw);
  const uint8_t year = bcd2bin(yearRaw);
  if (sec > 59 || min > 59 || hour > 23 || mday < 1 || mday > 31 ||
      wday > 6 || mon < 1 || mon > 12)
    return false;

  t = {};
  t.tm_sec = sec;
  t.tm_min = min;
  t.tm_hour = hour;
  t.tm_mday = mday;
  t.tm_wday = wday;
  t.tm_mon = mon - 1;
  t.tm_year = 2000 + year - 1900;
  t.tm_isdst = 0;
  return true;
}

// 写入时间并启动走时。UC 的 struct tm 已由 localtime_r 按 TZ_STRING 转成本地时间。
inline bool write(const struct tm &t)
{
  if (t.tm_year + 1900 < 2000 || t.tm_year + 1900 > 2099)
    return false;

  // 读 Control_1；写之前清 EXT_TEST，避免误入外部时钟测试模式
  Wire.beginTransmission(ADDR);
  Wire.write(REG_CTRL1);
  if (Wire.endTransmission(false) != 0)
    return false;
  if (Wire.requestFrom((int)ADDR, 1) != 1)
    return false;
  const uint8_t ctrl1 = (uint8_t)(Wire.read() & ~CTRL1_EXT_TEST);

  bool ok = true;

  // 停走 → 复位分频链
  Wire.beginTransmission(ADDR);
  Wire.write(REG_CTRL1);
  Wire.write((uint8_t)(ctrl1 | CTRL1_STOP));
  if (Wire.endTransmission() != 0)
    ok = false;

  // 秒寄存器 bit7 是 OS 标志，写入时清零表示晶振正常
  const uint8_t b[7] = {
      bin2bcd((uint8_t)t.tm_sec),
      bin2bcd((uint8_t)t.tm_min),
      bin2bcd((uint8_t)t.tm_hour),
      bin2bcd((uint8_t)t.tm_mday),
      (uint8_t)(t.tm_wday & 0x07),
      bin2bcd((uint8_t)(t.tm_mon + 1)),
      bin2bcd((uint8_t)(t.tm_year + 1900 - 2000)),
  };
  Wire.beginTransmission(ADDR);
  Wire.write(REG_SEC);
  Wire.write(b, 7);
  if (Wire.endTransmission() != 0)
    ok = false;

  // 无论前面哪一步失败都尝试恢复走时：否则 STOP=1 残留会让 RTC 一直停走，
  // 之后「关机再开机」读到的就是冻住的时间
  Wire.beginTransmission(ADDR);
  Wire.write(REG_CTRL1);
  Wire.write((uint8_t)(ctrl1 & ~CTRL1_STOP));
  if (Wire.endTransmission() != 0)
    ok = false;

  return ok;
}
} // namespace pcf85063
