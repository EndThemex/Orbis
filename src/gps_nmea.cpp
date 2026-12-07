#include "gps_nmea.h"

#include <Arduino.h>
#include <string.h>

#include "board_pins.h"

namespace
{
// '$' 之后按逗号切字段，返回第 idx 个字段的起点并把长度写进 len。
// 不修改缓冲、不分配，$xxx,yy*CS 里的 '*' 也算一个终止符。
const char *fieldAt(const char *line, int idx, int *len)
{
  int f = 0;
  const char *p = line + 1;
  const char *s = p;
  for (;;)
  {
    char c = *p;
    if (c == ',' || c == '*' || c == '\0')
    {
      if (f == idx)
      {
        *len = (int)(p - s);
        return s;
      }
      if (c != ',')
        return nullptr;
      ++f;
      ++p;
      s = p;
    }
    else
    {
      ++p;
    }
  }
}

bool isDigit(char c) { return c >= '0' && c <= '9'; }

// 无符号整数；碰到非数字就停。空字段返回 -1。
int32_t parseInt(const char *s, int n)
{
  int i = 0;
  bool neg = false;
  if (i < n && (s[i] == '-' || s[i] == '+'))
    neg = (s[i++] == '-');
  int32_t v = 0;
  bool any = false;
  for (; i < n && isDigit(s[i]); ++i)
  {
    v = v * 10 + (s[i] - '0');
    any = true;
  }
  if (!any)
    return -1;
  return neg ? -v : v;
}

// "120.28" → 12028。decimals 决定放大倍数；小数不够就在右边补零。
int32_t parseFixed(const char *s, int n, int decimals)
{
  int i = 0;
  bool neg = false;
  if (i < n && (s[i] == '-' || s[i] == '+'))
    neg = (s[i++] == '-');
  int32_t v = 0;
  bool any = false;
  for (; i < n && isDigit(s[i]); ++i)
  {
    v = v * 10 + (s[i] - '0');
    any = true;
  }
  int32_t scale = 1;
  for (int k = 0; k < decimals; ++k)
    scale *= 10;
  if (i < n && s[i] == '.')
  {
    ++i;
    int take = decimals;
    while (i < n && isDigit(s[i]) && take > 0)
    {
      v = v * 10 + (s[i] - '0');
      --take;
      ++i;
      any = true;
    }
    for (; take > 0; --take)
      v *= 10;
  }
  else
  {
    v *= scale;
  }
  return neg ? -v : v;
}

// "3422.07633" / "11707.33659" → 微度。degDigits：纬度 2，经度 3。
// 分钟部分按 1e-5 分放大后除以 6 就得到微度（1e-5 分 = 1/6 微度），
// +3 是四舍五入 —— 直接截断会少 1 微度，和文档里的验算对不上（01 第 4.2 节）。
int32_t parseDegrees(const char *s, int n, int degDigits)
{
  int i = 0;
  int32_t deg = 0;
  for (int k = 0; k < degDigits && i < n && isDigit(s[i]); ++k, ++i)
    deg = deg * 10 + (s[i] - '0');

  int32_t minWhole = 0;
  for (int k = 0; k < 2 && i < n && isDigit(s[i]); ++k, ++i)
    minWhole = minWhole * 10 + (s[i] - '0');

  int32_t frac = 0;
  if (i < n && s[i] == '.')
  {
    ++i;
    int fd = 0;
    for (; i < n && isDigit(s[i]) && fd < 5; ++i, ++fd)
      frac = frac * 10 + (s[i] - '0');
    for (; fd < 5; ++fd)
      frac *= 10;
  }
  int32_t scaled = minWhole * 100000 + frac;
  return deg * 1000000 + (scaled + 3) / 6;
}

// "132417.000" → UTC 当日毫秒
uint32_t parseTimeMs(const char *s, int n)
{
  int i = 0;
  int32_t h = 0, m = 0, sec = 0, ms = 0;
  auto take2 = [&](int32_t &out) {
    out = 0;
    for (int k = 0; k < 2 && i < n && isDigit(s[i]); ++k, ++i)
      out = out * 10 + (s[i] - '0');
  };
  take2(h);
  take2(m);
  take2(sec);
  if (i < n && s[i] == '.')
  {
    ++i;
    int32_t frac = 0;
    int fd = 0;
    for (; i < n && isDigit(s[i]) && fd < 3; ++i, ++fd)
      frac = frac * 10 + (s[i] - '0');
    for (; fd < 3; ++fd)
      frac *= 10;
    ms = frac;
  }
  return ((uint32_t)h * 3600u + (uint32_t)m * 60u + (uint32_t)sec) * 1000u + (uint32_t)ms;
}

int hexVal(char c)
{
  if (c >= '0' && c <= '9')
    return c - '0';
  if (c >= 'A' && c <= 'F')
    return c - 'A' + 10;
  if (c >= 'a' && c <= 'f')
    return c - 'a' + 10;
  return -1;
}
} // namespace

bool GpsNmea::begin(uint32_t baud)
{
  if (_running)
    return true;
  pinMode(GPS_PWR, OUTPUT);
  digitalWrite(GPS_PWR, HIGH); // 低有效关断，先拉高再开串口
  Serial1.begin(baud, SERIAL_8N1, GPS_RX, GPS_TX);
  _len = 0;
  _overflow = false;
  _running = true;
  // 重进页面时把时效性清零：不清的话，上一次留下的时间戳会让 valid 短暂为真，
  // 光点会在旧坐标上闪一下
  _rmcAt = 0;
  _ggaAt = 0;
  _rmcStatusA = false;
  _fix.valid = false;
  _fix.ageMs = 0xFFFFFFFFu;
  Serial.printf("[GPS] begin baud=%lu rx=%d tx=%d\n", (unsigned long)baud, GPS_RX, GPS_TX);
  return true;
}

void GpsNmea::end()
{
  if (!_running)
    return;
  Serial1.end();
  digitalWrite(GPS_PWR, LOW);
  _running = false;
  _fix.valid = false;
  Serial.println("[GPS] end");
}

void GpsNmea::poll()
{
  if (!_running)
    return;

  // 每次最多吃 512 字节：115200 下 GSV 会连发十来句，读完会把一帧拖长
  int budget = 512;
  while (budget-- > 0 && Serial1.available() > 0)
  {
    char c = (char)Serial1.read();
    if (c == '\n')
    {
      _buf[_len] = '\0';
      if (!_overflow && _len > 0)
        commit(_buf);
      _len = 0;
      _overflow = false;
      continue;
    }
    if (_overflow)
      continue;
    if (c == '\r')
      continue;
    if (_len >= (uint8_t)(sizeof(_buf) - 1))
    {
      // 溢出不能直接丢字符了事：要一直丢到下一个换行，否则下一句的句头会被吞进去，
      // 接着连丢好几帧（症状是「偶发定位延迟 1~2 秒」，很难查）
      _overflow = true;
      continue;
    }
    _buf[_len++] = c;
  }
  refreshValid();
}

void GpsNmea::commit(char *line)
{
  if (line[0] != '$')
    return;
  char *star = strchr(line, '*');
  if (!star || star[1] == '\0' || star[2] == '\0')
    return;

  uint8_t sum = 0;
  for (char *p = line + 1; p < star; ++p)
    sum ^= (uint8_t)*p;
  int hi = hexVal(star[1]);
  int lo = hexVal(star[2]);
  if (hi < 0 || lo < 0 || (uint8_t)((hi << 4) | lo) != sum)
  {
    ++_badLines;
    return;
  }
  *star = '\0'; // 之后的字段切分就不用再管校验位了
  ++_okLines;

  if (!strncmp(line, "$GNRMC", 6) || !strncmp(line, "$GPRMC", 6))
    parseRmc(line);
  else if (!strncmp(line, "$GNGGA", 6) || !strncmp(line, "$GPGGA", 6))
    parseGga(line);
  else if (!strncmp(line, "$GPTXT", 6) || !strncmp(line, "$GNTXT", 6))
  {
    // 天线状态：模块只在出问题时发这句，不去猜具体文案，认几个关键字就够
    if (strstr(line, "ANTENNA"))
      _fix.antennaOpen = (strstr(line, "OPEN") != nullptr) || (strstr(line, "SHORT") != nullptr);
  }
}

void GpsNmea::parseRmc(const char *line)
{
  int len = 0;
  const char *status = fieldAt(line, 2, &len);
  _rmcStatusA = (status != nullptr && len == 1 && status[0] == 'A');

  if (_rmcStatusA)
  {
    const char *lat = fieldAt(line, 3, &len);
    int latLen = len;
    const char *ns = fieldAt(line, 4, &len);
    const char *lon = fieldAt(line, 5, &len);
    int lonLen = len;
    const char *ew = fieldAt(line, 6, &len);
    if (lat && ns && lon && ew && latLen > 4 && lonLen > 5)
    {
      int32_t mLat = parseDegrees(lat, latLen, 2);
      int32_t mLon = parseDegrees(lon, lonLen, 3);
      if (ns[0] == 'S')
        mLat = -mLat;
      if (ew[0] == 'W')
        mLon = -mLon;
      _fix.lat = mLat;
      _fix.lon = mLon;
    }
  }

  const char *knots = fieldAt(line, 7, &len);
  if (knots && len > 0)
  {
    int32_t centi = parseFixed(knots, len, 2); // 节 × 100
    if (centi >= 0)
      _fix.speedX10 = (uint16_t)((int64_t)centi * 514 / 10000); // 0.1 m/s
  }

  const char *course = fieldAt(line, 8, &len);
  if (course && len > 0)
  {
    int32_t centi = parseFixed(course, len, 2); // 度 × 100
    if (centi >= 0)
      _fix.courseX10 = (uint16_t)(centi / 10);
  }

  const char *time = fieldAt(line, 1, &len);
  if (time && len >= 6)
    _fix.utcMs = parseTimeMs(time, len);

  _rmcAt = millis();
}

void GpsNmea::parseGga(const char *line)
{
  int len = 0;
  const char *q = fieldAt(line, 6, &len);
  if (q && len > 0)
  {
    int32_t v = parseInt(q, len);
    if (v >= 0)
      _fix.quality = (uint8_t)v;
  }
  const char *sats = fieldAt(line, 7, &len);
  if (sats && len > 0)
  {
    int32_t v = parseInt(sats, len);
    if (v >= 0)
      _fix.sats = (uint8_t)v;
  }
  _ggaAt = millis();
  _ggaSeen = true;
}

void GpsNmea::refreshValid()
{
  uint32_t now = millis();
  if (_rmcAt != 0)
    _fix.ageMs = (now >= _rmcAt) ? (now - _rmcAt) : 0;
  else
    _fix.ageMs = 0xFFFFFFFFu; // 一次都没定过位

  bool fresh = (_rmcAt != 0) && ((now - _rmcAt) < 2000);
  // 模块如果没配 GGA 输出，就只信 RMC 的状态位；配了就必须质量 > 0
  bool ggaOk = !_ggaSeen || (_fix.quality > 0);
  bool ggaFresh = !_ggaSeen || ((now - _ggaAt) < 2500);

  bool wasValid = _fix.valid;
  _fix.valid = fresh && _rmcStatusA && ggaOk && ggaFresh;

  // 只在状态翻转时打日志，1Hz 的定位不该刷屏
  if (_fix.valid != wasValid)
  {
    if (_fix.valid)
      Serial.printf("[GPS] fix=1 lat=%ld lon=%ld sats=%u\n",
                    (long)_fix.lat, (long)_fix.lon, (unsigned)_fix.sats);
    else
      Serial.printf("[GPS] fix=0 age=%lums sats=%u q=%u\n",
                    (unsigned long)_fix.ageMs, (unsigned)_fix.sats, (unsigned)_fix.quality);
  }
}
