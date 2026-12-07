#include "map_data.h"

#include <Arduino.h>
#include <SD_MMC.h>
#include <esp_heap_caps.h>

#include <stdio.h>
#include <string.h>

#include "board_pins.h"

static_assert(sizeof(NavPoint) == 16, "NavPoint 必须和 nav.bin 的 16 字节点记录逐字节对齐");

// ============================================================
// 为什么用 stdio 的 fopen/fread 而不是 Arduino 的 File
//
// core 2.0.17 的 SD_MMCFS::begin() 内部走 esp_vfs_fat_sdmmc_mount(mountpoint, ...)，
// 会把 FAT 文件系统注册到 "/sdcard" 这个挂载点，所以标准 POSIX 的 fopen/fseek/fread
// 直接能用，而且 fseek 到 32 位偏移、一次 fread 一整块都比 File 的逐字节 read 便宜。
// 只要不改挂载点，这条路就一直成立（docs/map/02 第 4 节）。
// ============================================================

namespace
{
// header 末尾的 CRC32 只覆盖前面 44 字节。不引 zlib，也不依赖 esp_rom 的头，
// 44 字节按位算一遍连一微秒都用不到。
uint32_t crc32(const uint8_t *data, size_t len)
{
  uint32_t crc = 0xFFFFFFFFu;
  for (size_t i = 0; i < len; ++i)
  {
    crc ^= data[i];
    for (int b = 0; b < 8; ++b)
      crc = (crc >> 1) ^ (0xEDB88320u & (~(crc & 1u) + 1u));
  }
  return ~crc;
}

uint32_t rdU32(const uint8_t *p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24); }
int32_t rdI32(const uint8_t *p) { return (int32_t)rdU32(p); }
uint16_t rdU16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }

// 微度 → 厘米的系数：1 微度纬度 ≈ 0.11132m = 11.132cm。
// 经度那一侧还要乘 dLat/dLon（网格已经按 cos(lat) 放大成地面正方形，见 02 第 2 节），
// 所以两个方向都换算成厘米之后才是等比的，直接拿微度平方比较会把东西方向压扁。
constexpr int32_t kCmPerMicroLat = 11132; // 1/1000 精度，除以 1000 得到厘米

uint64_t isqrt64(uint64_t v)
{
  uint64_t r = 0;
  uint64_t bit = 1ull << 62;
  while (bit > v)
    bit >>= 2;
  while (bit)
  {
    if (v >= r + bit)
    {
      v -= r + bit;
      r = (r >> 1) + bit;
    }
    else
    {
      r >>= 1;
    }
    bit >>= 2;
  }
  return r;
}
} // namespace

const char *MapData::statusText() const
{
  switch (_status)
  {
  case MapStatus::kOk: return "就绪";
  case MapStatus::kNoCard: return "无 SD 卡";
  case MapStatus::kNoHeader: return "无地图数据";
  case MapStatus::kBadMagic: return "地图格式错误";
  case MapStatus::kBadVersion: return "地图版本不符";
  case MapStatus::kBadDatum: return "坐标系不匹配";
  case MapStatus::kBadCrc: return "地图校验失败";
  case MapStatus::kBadShape: return "地图尺寸异常";
  case MapStatus::kNoMemory: return "内存不足";
  }
  return "未知错误";
}

bool MapData::begin()
{
  _status = MapStatus::kNoCard;

  if (!_sdMounted)
  {
    // 引脚必须在 begin() 之前给：这一版 SD_MMCFS 只认 setPins() 存下的值，
    // 而 esp32s3 变体没定义 BOARD_HAS_SDMMC（默认全是 -1）。
    // 顺序是 clk, cmd, d0 —— 别按 board_pins 里的书写顺序抄。
    SD_MMC.setPins(SDMMC_CLK, SDMMC_CMD, SDMMC_DATA);
    // 第二个参数 true = 1-bit；第三个 false = **绝不自动格式化**（挂载失败会抹卡）
    if (!SD_MMC.begin("/sdcard", true, false))
    {
      Serial.println("[ERR] sd mount failed");
      return false;
    }
    _sdMounted = true;
  }

  if (!readHeader())
    return false;

  if (_tile == nullptr)
  {
    // 块与屏同尺寸 434KB，只能进 PSRAM；分不到就别进页面，省得后面画半张图
    _tile = (uint16_t *)heap_caps_malloc(kRecord, MALLOC_CAP_SPIRAM);
    if (_tile == nullptr)
    {
      _status = MapStatus::kNoMemory;
      Serial.println("[ERR] tile buffer alloc failed");
      return false;
    }
  }

  _status = MapStatus::kOk;
  Serial.printf("[MAP] header ok cols=%u rows=%u grid=%ld/%ld tile=%u\n",
                (unsigned)_g.cols, (unsigned)_g.rows, (long)_g.dLat, (long)_g.dLon,
                (unsigned)kTile);

  // 路线是可选段：没有 nav.bin 也能当地图看
  if (!loadRoute())
    Serial.println("[MAP] no route (nav.bin)");
  return true;
}

bool MapData::readHeader()
{
  FILE *f = fopen("/map/header.bin", "rb");
  if (!f)
  {
    _status = MapStatus::kNoHeader;
    Serial.println("[ERR] header.bin open failed");
    return false;
  }

  uint8_t b[48];
  size_t got = fread(b, 1, sizeof(b), f);
  fclose(f);
  if (got != sizeof(b))
  {
    _status = MapStatus::kNoHeader;
    Serial.println("[ERR] header.bin short");
    return false;
  }

  if (memcmp(b, "ORBISM01", 8) != 0)
  {
    _status = MapStatus::kBadMagic;
    Serial.println("[ERR] header magic mismatch");
    return false;
  }
  if (rdU16(b + 8) != 1)
  {
    _status = MapStatus::kBadVersion;
    Serial.printf("[ERR] header version %u\n", (unsigned)rdU16(b + 8));
    return false;
  }
  if (b[10] != kDatumWgs84)
  {
    // 设备端不做 GCJ-02 反算：让 WGS84 的 GPS 去索引 GCJ-02 的块会偏几百米，
    // 而且不会有任何报错 —— 这种错最难查，所以宁可不让进
    _status = MapStatus::kBadDatum;
    Serial.printf("[ERR] header datum %u (need wgs84)\n", (unsigned)b[10]);
    return false;
  }

  uint32_t stored = rdU32(b + 44);
  uint32_t calc = crc32(b, 44);
  if (stored != calc)
  {
    _status = MapStatus::kBadCrc;
    Serial.printf("[ERR] header crc 0x%08lx != 0x%08lx\n", (unsigned long)stored, (unsigned long)calc);
    return false;
  }

  _g.lat0 = rdI32(b + 12);
  _g.lon0 = rdI32(b + 16);
  _g.dLat = rdI32(b + 20);
  _g.dLon = rdI32(b + 24);
  _g.cols = rdU16(b + 28);
  _g.rows = rdU16(b + 30);
  uint16_t tileW = rdU16(b + 32);
  uint16_t tileH = rdU16(b + 34);
  _g.recordSize = rdU32(b + 36);
  _g.blocksPerFile = rdU32(b + 40);

  if (tileW != kTile || tileH != kTile || _g.recordSize != kRecord ||
      _g.dLat <= 0 || _g.dLon <= 0 || _g.cols == 0 || _g.rows == 0 ||
      _g.blocksPerFile == 0 || _g.blocksPerFile > 255)
  {
    _status = MapStatus::kBadShape;
    Serial.printf("[ERR] header shape tile=%ux%u rec=%lu\n",
                  (unsigned)tileW, (unsigned)tileH, (unsigned long)_g.recordSize);
    return false;
  }
  return true;
}

bool MapData::cellOf(int32_t lat, int32_t lon, int16_t *col, int16_t *row) const
{
  // 先把「负方向越界」挡掉再除：C++ 的整除向零截断，(-100)/5809 得到 0 而不是 -1，
  // 界外一格的点会被当成第一列画上去
  if (lon < _g.lon0 || lat > _g.lat0)
    return false;
  int32_t c = (lon - _g.lon0) / _g.dLon;
  int32_t r = (_g.lat0 - lat) / _g.dLat;
  if (c < 0 || c >= (int32_t)_g.cols || r < 0 || r >= (int32_t)_g.rows)
    return false;
  *col = (int16_t)c;
  *row = (int16_t)r;
  return true;
}

bool MapData::loadTile(int16_t col, int16_t row)
{
  if (_tile == nullptr || col < 0 || row < 0 ||
      col >= (int16_t)_g.cols || row >= (int16_t)_g.rows)
    return false;

  uint32_t group = (uint32_t)col / _g.blocksPerFile;
  uint32_t slot = (uint32_t)col % _g.blocksPerFile;

  char path[40];
  snprintf(path, sizeof(path), "/map/row_%03d_g%02d.bin", (int)row, (int)group);

  uint32_t t0 = micros();
  FILE *f = fopen(path, "rb");
  if (!f)
  {
    Serial.printf("[ERR] open %s\n", path);
    return false;
  }
  long need = (long)(((uint64_t)slot + 1) * _g.recordSize);
  if (fseek(f, 0, SEEK_END) != 0 || ftell(f) < need)
  {
    // 先量文件长度再读：短读会把 _tile 写一半，之后就算返回 false，
    // 那块缓冲也已经是半新半旧的了 —— 页面上会看到拼接起来的怪图
    fclose(f);
    Serial.printf("[ERR] %s too short for slot %lu\n", path, (unsigned long)slot);
    return false;
  }
  if (fseek(f, (long)((uint64_t)slot * _g.recordSize), SEEK_SET) != 0)
  {
    fclose(f);
    Serial.printf("[ERR] seek %s slot %lu\n", path, (unsigned long)slot);
    return false;
  }
  size_t got = fread(_tile, 1, _g.recordSize, f);
  fclose(f);

  if (got != _g.recordSize)
  {
    Serial.printf("[ERR] short read %s %u/%lu\n", path, (unsigned)got, (unsigned long)_g.recordSize);
    return false;
  }

  _lastLoadUs = micros() - t0;
  Serial.printf("[MAP] cell=(%d,%d) col=%d row=%d load=%.1fms\n",
                (int)row, (int)col, (int)col, (int)row, _lastLoadUs / 1000.0f);
  return true;
}

bool MapData::loadRoute()
{
  FILE *f = fopen("/map/nav.bin", "rb");
  if (!f)
    return false;

  uint8_t h[6];
  if (fread(h, 1, sizeof(h), f) != sizeof(h))
  {
    fclose(f);
    return false;
  }
  uint16_t count = rdU16(h);
  if (count == 0 || count > 8192)
  {
    fclose(f);
    return false;
  }

  _pts = (NavPoint *)heap_caps_malloc((size_t)count * sizeof(NavPoint), MALLOC_CAP_SPIRAM);
  if (_pts == nullptr)
  {
    fclose(f);
    return false;
  }
  size_t got = fread(_pts, sizeof(NavPoint), count, f);
  fclose(f);
  if (got != count)
  {
    free(_pts);
    _pts = nullptr;
    return false;
  }

  _ptCount = count;
  navReset();
  Serial.printf("[NAV] %u 个路点，%lu m\n", (unsigned)count,
                (unsigned long)(count ? _pts[count - 1].distFromStart : 0));
  return true;
}

void MapData::navReset()
{
  _navIdx = 0;
  _hint = kNoHint;
  _distToNextM = 0;
  _offRoute = false;
}

void MapData::navUpdate(int32_t lat, int32_t lon)
{
  if (!hasRoute())
    return;

  // 一次 tick 可能连过好几个点（曲线上 OSRM 的几何点密到 1~5m），所以用 while 推到底。
  // 阈值 30m ≈ 270 微度，按 02 第 6 节：不要拿 50*50 当 50 米用。
  constexpr int64_t kAdvance2 = 270 * 270;
  while (_navIdx + 1 < _ptCount)
  {
    const NavPoint &n = _pts[_navIdx + 1];
    int64_t dy = (int64_t)lat - n.lat;
    int64_t dx = (int64_t)lon - n.lon;
    if (dx * dx + dy * dy > kAdvance2)
      break;
    ++_navIdx;
  }
  refreshNav(lat, lon);
}

void MapData::refreshNav(int32_t lat, int32_t lon)
{
  if (!hasRoute())
    return;

  // 显示「下一个」路点的提示：导航要的是提前量，不是事后播报
  const NavPoint &n = _pts[(_navIdx + 1 < _ptCount) ? _navIdx + 1 : _navIdx];
  _hint = n.turnHint;

  int64_t dy = ((int64_t)lat - n.lat) * kCmPerMicroLat / 1000;
  int64_t dx = ((int64_t)lon - n.lon) * kCmPerMicroLat * _g.dLat / ((int64_t)1000 * _g.dLon);
  uint64_t d2 = (uint64_t)(dx * dx + dy * dy);
  uint32_t cm = (uint32_t)isqrt64(d2);
  _distToNextM = cm / 100;

  // 偏航：离下一个路点太远。一期只提示，不重算路线（03 第 6 节）
  _offRoute = (cm > 30000); // 300m
}
