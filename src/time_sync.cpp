#include "time_sync.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>

#include "config.h"   // TZ_STRING

namespace timeSync
{
namespace
{
// 不能叫 LINE_MAX：newlib 的 <limits.h>（被 Arduino.h 带进来）已经把它定义成宏
const uint8_t SYNC_LINE_MAX = 64;
char _line[SYNC_LINE_MAX];
uint8_t _len = 0;
bool _synced = false;

void applyTime(time_t epoch)
{
  struct timeval tv;
  tv.tv_sec = epoch;
  tv.tv_usec = 0;
  settimeofday(&tv, nullptr);
  _synced = true;

  struct tm tm;
  localtime_r(&epoch, &tm);
  Serial.printf("[TIME] synced %04d-%02d-%02d %02d:%02d:%02d\n",
                tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
                tm.tm_hour, tm.tm_min, tm.tm_sec);
}

bool parseLine(char *s)
{
  while (*s == ' ' || *s == '\t')
    s++;
  size_t n = strlen(s);
  while (n > 0 && (s[n - 1] == ' ' || s[n - 1] == '\t'))
    s[--n] = 0;
  if (n == 0)
    return false;

  // T<unix秒>
  if (s[0] == 'T' && s[1] >= '0' && s[1] <= '9')
  {
    char *end = nullptr;
    const unsigned long long v = strtoull(s + 1, &end, 10);
    if (end == s + 1 || *end != 0 || v < 1577836800ULL) // 2020-01-01 之前视为无效
      return false;
    applyTime((time_t)v);
    return true;
  }

  // TIME YYYY-MM-DD HH:MM:SS
  int y, mo, d, h, mi, sec;
  if (sscanf(s, "TIME %d-%d-%d %d:%d:%d", &y, &mo, &d, &h, &mi, &sec) == 6)
  {
    if (y < 2020 || y > 2099 || mo < 1 || mo > 12 || d < 1 || d > 31 ||
        h < 0 || h > 23 || mi < 0 || mi > 59 || sec < 0 || sec > 59)
      return false;

    struct tm t;
    memset(&t, 0, sizeof(t));
    t.tm_year = y - 1900;
    t.tm_mon = mo - 1;
    t.tm_mday = d;
    t.tm_hour = h;
    t.tm_min = mi;
    t.tm_sec = sec;
    t.tm_isdst = 0;
    const time_t epoch = mktime(&t);   // 按当前 TZ（TZ_STRING）解释成本地时间
    if (epoch <= 0)
      return false;
    applyTime(epoch);
    return true;
  }

  return false;
}
} // namespace

void begin()
{
  // 时区：localtime_r / mktime 都按它算（CST-8 = UTC+8）
  setenv("TZ", TZ_STRING, 1);
  tzset();
  _len = 0;
  _synced = false;
}

bool poll()
{
  bool got = false;
  while (Serial.available() > 0)
  {
    const int c = Serial.read();
    if (c < 0)
      break;
    if (c == '\r' || c == '\n')
    {
      if (_len > 0)
      {
        _line[_len] = 0;
        _len = 0;
        if (parseLine(_line))
          got = true;
      }
      continue;
    }
    if (_len < SYNC_LINE_MAX - 1)
      _line[_len++] = (char)c;
    else
      _len = 0;   // 超长行直接丢掉，避免溢出
  }
  return got;
}

bool synced()
{
  return _synced;
}
} // namespace timeSync
