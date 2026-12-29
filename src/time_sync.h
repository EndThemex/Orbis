#pragma once

#include <Arduino.h>

// ============================================================
// 时间同步（USB 下发 + PCF85063 RTC 持久化）
//
//   begin()   在 setup() 里调一次，须在 Wire.begin() 之后：设置时区、
//             从板载 PCF85063 恢复时间（有备份供电时断电重启免校时）
//   poll()    在 loop() 里随便调：收到完整一行且解析成功就写入系统时钟
//             和 PCF85063，返回 true（调用方据此通知表盘刷新）
//   synced()  当前系统时钟是否可信（RTC 恢复或本次收到校时都是 true）
//
// 串口命令（一行一条，\r / \n 结尾）：
//   TIME 2026-12-16 14:32:00     本地时间，按 TZ_STRING 时区解释
//   T1734423000                  Unix 时间戳（秒）
// ============================================================
namespace timeSync
{
void begin();
bool poll();
bool synced();
} // namespace timeSync
