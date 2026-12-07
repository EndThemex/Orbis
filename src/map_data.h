#pragma once

#include <stdint.h>

// ============================================================
// 离线地图数据层
//
// 只做「从 SD 卡把字节搬进 PSRAM」：挂载、header 校验、按卷 + 固定偏移取块、
// 路线表读取与推进。格式定义在 docs/map/02 第 5、6 节，改格式先改那份文档。
//
// 为什么不在这里画任何东西：跨格换图、标记合成、脏区推屏都是页面的事。
// 数据层一旦开始操心像素，就没法再单独验证了 —— 现在可以用
// `build_map.py --png-mosaic` 把落盘的分卷读回来对拍，前提是这一层只搬字节。
// ============================================================

enum class MapStatus : uint8_t
{
  kOk = 0,
  kNoCard,      // 挂载失败：没插卡 / 卡格式不对 / 引脚没配对
  kNoHeader,    // /map/header.bin 打不开
  kBadMagic,    // 不是 ORBISM01
  kBadVersion,  // 版本不认识
  kBadDatum,    // datum != WGS84：设备端不做 GCJ-02 反算，直接拒绝
  kBadCrc,      // header 自己校验不过
  kBadShape,    // 尺寸/网格参数不合理
  kNoMemory,    // PSRAM 分配失败
};

struct MapGrid
{
  int32_t lat0;   // 网格左上角纬度（微度）
  int32_t lon0;   // 网格左上角经度（微度）
  int32_t dLat;   // 纬度步长（微度）
  int32_t dLon;   // 经度步长（微度），已按 cos(lat) 放大成地面正方形
  uint16_t cols;
  uint16_t rows;
  uint32_t recordSize;
  uint32_t blocksPerFile;
};

// 与 nav.bin 的 points[] 逐字节对应（16 字节，可以直接 memcpy）
struct NavPoint
{
  int32_t lat;
  int32_t lon;
  uint32_t distFromStart;
  uint8_t turnHint;
  uint8_t flags;
  uint16_t reserved;
};

class MapData
{
public:
  static constexpr int16_t kTile = 466;                     // 块与屏同尺寸
  static constexpr uint32_t kRecord = (uint32_t)kTile * kTile * 2u;
  static constexpr uint8_t kDatumWgs84 = 0;
  static constexpr uint8_t kNoHint = 255;

  // 越界后自动挂载 + 校验 + 载入路线。返回 false 时 status() 说明原因。
  bool begin();

  bool ready() const { return _tile != nullptr; }
  MapStatus status() const { return _status; }
  const char *statusText() const;
  const MapGrid &grid() const { return _g; }

  // 经纬度（微度）→ 格子号。超出预切区域返回 false。
  bool cellOf(int32_t lat, int32_t lon, int16_t *col, int16_t *row) const;
  // 读一整块到 base()。失败时 base() 内容不变（保留上一块，别显示半新半旧）
  bool loadTile(int16_t col, int16_t row);
  const uint16_t *base() const { return _tile; }
  uint32_t lastLoadUs() const { return _lastLoadUs; }

  // ---- 路线 ----
  bool hasRoute() const { return _pts != nullptr && _ptCount > 0; }
  const NavPoint *navPoints() const { return _pts; }
  uint16_t navCount() const { return _ptCount; }
  uint16_t navIndex() const { return _navIdx; }
  void navReset();
  void navUpdate(int32_t lat, int32_t lon);

  // 下一个路点的提示码（255 = 该点没有提示），以及到它的直线距离（米）
  uint8_t navHint() const { return _hint; }
  uint32_t navDistToNextM() const { return _distToNextM; }
  bool navOffRoute() const { return _offRoute; }

private:
  bool readHeader();
  bool loadRoute();
  void refreshNav(int32_t lat, int32_t lon);

  MapGrid _g{};
  MapStatus _status = MapStatus::kNoCard;
  uint16_t *_tile = nullptr;
  uint32_t _lastLoadUs = 0;
  bool _sdMounted = false;

  NavPoint *_pts = nullptr;
  uint16_t _ptCount = 0;
  uint16_t _navIdx = 0;
  uint8_t _hint = kNoHint;
  uint32_t _distToNextM = 0;
  bool _offRoute = false;
};
