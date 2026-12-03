#include "te_sync.h"

#include <Arduino_GFX_Library.h> // Arduino_DataBus 的完整定义（头文件里只有前置声明）

#include "board_pins.h"

// 面板刷新 16.7ms；等待上限放宽到 25ms，覆盖「推屏刚结束、下个 TE 还在路上」的余量
#define TE_WAIT_MS 25
#define TE_DISABLE_AFTER 3 // 连续 N 次等不到就自动禁用（之后不再白等）
#define TE_PROBE_MS 50     // 自检窗口：60Hz 的面板应该来 ~3 个边沿

static volatile uint32_t s_edges = 0; // ISR 只加计数器，等待方轮询它，不在中断里做任何阻塞调用
static bool s_enabled = false;
static uint16_t s_missStreak = 0;

static void IRAM_ATTR onTeEdge()
{
  s_edges++;
}

void teSyncEnableOutput(Arduino_DataBus *bus)
{
  if (!bus)
    return;

  // 0x35 = TEON，0x00 = 每个 V-blank 输出一个脉冲（其余模式还叠加行回扫脉冲）。
  // GFX 库的 co5300_init_operations 把这条注释掉了（应该是怕没人接 TE），这里补上。
  // SLPIN 会把它打回默认，所以 screenWake() 的寄存器补丁里也要再发一次。
  bus->beginWrite();
  bus->writeC8D8(0x35, 0x00);
  bus->endWrite();
}

void teSyncInit()
{
  pinMode(LCD_TE, INPUT);
  attachInterrupt(digitalPinToInterrupt(LCD_TE), onTeEdge, RISING);

  // 自检：一个边沿都没有 = 线没接 / 面板没开 TE。直接禁用，
  // 别让每一次推屏都白等 25ms（那会把帧率砍半还不解决撕裂）
  delay(TE_PROBE_MS);
  if (s_edges == 0)
  {
    Serial.println("[LCD] TE(GPIO13) 50ms 内无边沿，同步未启用（检查接线 / TEON）");
    return;
  }
  s_enabled = true;
  Serial.printf("[LCD] TE 同步已启用（%ums 内 %lu 个边沿）\n",
                (unsigned)TE_PROBE_MS, (unsigned long)s_edges);
}

bool teSyncWait()
{
  if (!s_enabled)
    return false;

  const uint32_t start = micros();
  const uint32_t base = s_edges;
  while (s_edges == base)
  {
    // 反正接下来的 17ms 都是推屏，这里自旋等帧首不算浪费
    if (micros() - start > (uint32_t)TE_WAIT_MS * 1000u)
    {
      if (++s_missStreak >= TE_DISABLE_AFTER)
      {
        s_enabled = false;
        Serial.println("[LCD] TE 连续超时，同步自动禁用");
      }
      return false;
    }
  }
  s_missStreak = 0;
  return true;
}

bool teSyncActive()
{
  return s_enabled;
}
