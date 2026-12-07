#pragma once

#include <stdint.h>

// ============================================================
// 大夏龙雀 DX-GP22 的 NMEA 解析（UART1）
//
// 只认两句，其余整句丢掉：
//   $GNRMC  位置 / 速度 / 航向 / 时间 / 定位状态
//   $GNGGA  定位质量 / 卫星数（用来判断这份坐标到底可不可信）
// 另外顺带盯一眼 $GPTXT 里的 ANTENNA OPEN（天线没接好时永远定不到位，
// 这个提示比「一直灰着」有用得多）。
//
// 为什么手写状态机而不是 strtok / atof：前者会原地改写缓冲，后者是软件浮点，
// 这条路径每秒都在跑。这里全是整数，度分转微度的公式见 docs/map/01 第 4.2 节。
//
// 串口在进入导航页时才 begin()、退出就 end() 并拉低 ON/OFF，平时 GPS 是断电的。
// ============================================================

struct GpsFix
{
  bool valid;        // RMC 状态 A + GGA 质量 > 0 + 两句都新鲜
  bool antennaOpen;  // 模块报 ANTENNA OPEN / SHORT
  int32_t lat;       // 微度，WGS84（无效定位时保留上一次的值）
  int32_t lon;
  uint16_t speedX10;  // 0.1 m/s（RMC 的节 × 0.514）
  uint16_t courseX10; // 0.1 度（零速时不可信，见 03 第 7 节）
  uint8_t sats;
  uint8_t quality;
  uint32_t utcMs;   // RMC 的 hhmmss.ss 换算成 UTC 当日毫秒
  uint32_t ageMs;   // 距上一次有效 RMC 的时间；从没定位过时是 0xFFFFFFFF
};

class GpsNmea
{
public:
  // 打开 UART1（16 脚 ON/OFF 拉高）。日志只在状态变化时打，不刷屏。
  bool begin(uint32_t baud = 9600);
  void end();
  bool running() const { return _running; }

  // loop 里随便调：内部按字节喂状态机，每次最多吃 512 字节，不霸占主循环
  void poll();
  const GpsFix &fix() const { return _fix; }

  uint32_t okLines() const { return _okLines; }
  uint32_t badLines() const { return _badLines; }

private:
  void commit(char *line);
  void parseRmc(const char *line);
  void parseGga(const char *line);
  void refreshValid();

  char _buf[128];
  uint8_t _len = 0;
  bool _overflow = false;
  bool _running = false;

  GpsFix _fix{};
  bool _rmcStatusA = false;
  bool _ggaSeen = false;
  uint32_t _rmcAt = 0;
  uint32_t _ggaAt = 0;
  uint32_t _okLines = 0;
  uint32_t _badLines = 0;
};
