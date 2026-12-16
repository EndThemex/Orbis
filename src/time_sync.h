#pragma once

#include <Arduino.h>

// ============================================================
// 串口校时
//
//   begin()   在 setup() 里调一次：设置时区（TZ_STRING）= 清空行缓冲
//   poll()    在 loop() 里随便调：收到完整一行且解析成功就写入系统时钟，
//             返回 true（调用方据此通知表盘切到「已校时」状态）
//   synced()  本次上电是否已成功收到过串口校时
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
