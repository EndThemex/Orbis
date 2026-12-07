#pragma once

#include <stdint.h>

// ============================================================
// 主页上可以进入的功能（App）清单
//
// 加一个新功能时只要同步三处：
//   1) 这里加一个枚举值
//   2) home_face.cpp 顶部的 APPS[] 加一行（名字 / 副标题 / 图标）
//   3) main.cpp 的 enterApp() / tickActive() / invalidateActive() 各加一个分支，
//      再把对应的 Face 对象 begin() 起来
// ============================================================
enum AppId : uint8_t
{
  APP_HOME = 0,    // 主页本身（不是功能，但页面切换和功能共用一套枚举）
  APP_MEDIA,       // 媒体遥控（BLE + AMS）
  APP_BLOUB,       // bloub：会眨眼的小墨点
  APP_SETTINGS,    // 设置：屏幕亮度（存 NVS，重启保持）
  APP_MAP,         // 离线导航：SD 卡地图 + UART GPS
  APP_NONE = 0xFF, // 不是任何页面：主页没点中图标
};
