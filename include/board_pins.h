#pragma once

// ============================================================
// Waveshare ESP32-S3-Touch-AMOLED-1.75 引脚定义
// 来源：官方仓库 examples/arduino/libraries/Mylibrary/pin_config.h
// 注意：1.75C 版无 TF 卡槽，但屏幕/触摸引脚一致。
// ============================================================

// ---- CO5300 AMOLED（QSPI）----
#define LCD_SDIO0 4
#define LCD_SDIO1 5
#define LCD_SDIO2 6
#define LCD_SDIO3 7
#define LCD_SCLK 38
#define LCD_CS 12
#define LCD_RESET 39

// 面板可视区域 466x466，控制器 480x480，列偏移 6
#define SCREEN_W 466
#define SCREEN_H 466
#define LCD_COL_OFFSET 6

// CO5300 的 TE（Tearing Effect）输出。te_sync.cpp 在推屏前等它的上升沿，
// 把推屏卡在面板帧首，滑动才不会有撕裂线（见 docs/主页滑动流畅度-优化笔记.md）
#define LCD_TE 13

// ---- CST9217 触摸（I2C）----
#define IIC_SDA 15
#define IIC_SCL 14
#define TP_INT 11
#define TP_RESET 40

// ---- AXP2101 电源管理（PWR 按键接在 PWRKEY 上，不是 GPIO）----
// 官方例程通过 AXP2101 的 PKEY 中断识别 PWR 短按，enable 寄存器 0x40~0x42 /
// 状态寄存器 0x48~0x4A 一一对应
#define IIC_ADDR_AXP2101 0x34

// ---- BOOT 按键（板载 BOOT，接 GPIO0，按下拉低）----
// 运行期作为「返回主页」键。注意 GPIO0 是 strapping 引脚：开机瞬间按住会进下载模式，
// 所以程序里只在 setup 之后才把它当普通输入用。
#define BOOT_BTN 0

// ---- SD 卡（1-bit SDMMC，挂载期间勿复用 GPIO1/2/3）----
// 注意先后顺序：core 2.0.17 的 SD_MMCFS 只认 setPins() 存下的值，而 esp32s3 变体的
// pins_arduino.h 里没有 BOARD_HAS_SDMMC（默认 -1）。所以必须
//   SD_MMC.setPins(SDMMC_CLK, SDMMC_CMD, SDMMC_DATA);   // 顺序是 clk, cmd, d0
//   SD_MMC.begin("/sdcard", true, false);              // 1-bit，绝不自动格式化
// 少调 setPins 的报错是 "some SD pins are not set"，症状是「卡没问题但永远挂不上」。
#define SDMMC_CLK 2
#define SDMMC_CMD 1
#define SDMMC_DATA 3

// ---- 8P 扩展口（外接 GPS / 传感器）----
// -G 版本的板载 LC76G 就接在 17/18（UART），和这里冲突；是 -G 版就别外接。
#define GPS_RX 17    // 接模块 TXD，UART1 RX
#define GPS_TX 18    // 接模块 RXD，只在需要下发配置时用
#define GPS_PWR 16   // ON/OFF，**低有效关断**：进导航页拉高，退出拉低
