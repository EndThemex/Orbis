#pragma once

// ============================================================
// 本地配置
// ============================================================

// ---- 时区：CST-8 = 中国标准时间 UTC+8 ----
#ifndef TZ_STRING
#define TZ_STRING "CST-8"
#endif

// ---- 显示 ----
#define CLOCK_BRIGHTNESS 170   // 0-255，AMOLED 别开太满

// ---- BLE / AMS ----
// iPhone「设置 → 蓝牙」里显示的设备名
#ifndef BLE_DEVICE_NAME
#define BLE_DEVICE_NAME "Orbis"
#endif

// ---- 触摸校准（默认与屏幕同向；坐标不对时改这三项）----
// 实测本板 CST9217 的触摸坐标系相对屏幕是 180° 翻转的（X/Y 都要镜像）：
//   Y：点屏幕底部会上报 y≈40，故镜像 Y
//   X：点左边「上一首」会上报 x≈334（右边），结果触发成下一首，故镜像 X
#define TOUCH_SWAP_XY 0
#define TOUCH_MIRROR_X 1
#define TOUCH_MIRROR_Y 1
