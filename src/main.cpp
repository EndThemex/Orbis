#include <Arduino.h>
#include <Wire.h>

#include <TouchDrvCSTXXX.hpp>

#include "ams_client.h"
#include "apps.h"
#include "axp2101.h"
#include "battery.h"
#include "bloub_face.h"
#include "board_pins.h"
#include "config.h"
#include "home_face.h"
#include "media_face.h"
#include "settings_face.h"

// 显示
static Arduino_DataBus *bus = nullptr;
static Arduino_CO5300 *gfx = nullptr;

// 功能页 + AMS（AMS 一直在后台跑，主页也靠它显示连接状态）
static AmsClient ams;
static Battery battery;
static HomeFace home;
static MediaFace media;
static BloubFace bloub;
static SettingsFace settings;

// 当前显示的功能页；APP_NONE 只用于「还没进过任何页面」的初始状态
static AppId currentApp = APP_NONE;

// 触摸
static TouchDrvCST92xx touch;
static bool touchOk = false;
static bool touchDown = false;
static uint32_t lastTouchPollMs = 0;

// 屏幕开关 / PWR 按键
static bool screenOn = true;
static bool pmuOk = false;
static uint32_t lastPwrPollMs = 0;
static uint32_t lastPwrClickMs = 0;
static bool pwrWaitSecond = false; // 已经数到第一击，正在等第二击

// BOOT 按键
static bool bootDown = false;
static uint32_t bootDownMs = 0;
static uint32_t lastBootPollMs = 0;
static uint32_t lastBootClickMs = 0;

// AXP2101 PWRKEY 中断（寄存器地址与读写封装在 axp2101.h，和 battery.cpp 共用）
#define AXP_CLICK_EDGE_MASK 0x03   // 正 / 负边沿
#define AXP_CLICK_DOWN_MASK 0x01   // 按下（正）边沿，单击只数这一个

// PWR 键手势参数：双击息屏/亮屏，单击不响应，长按仍是 PMU 硬件关机
#define PWR_DOUBLE_CLICK_MS 550 // 两击之间的最大间隔（含第一击按住的时间）
#define PWR_CLICK_GUARD_MS 30   // 同一次按下被重复上报时的保护

static void initDisplay()
{
  // 注意：Arduino_GFX 1.6.0 的 CO5300 构造函数多一个 bool ips 参数（1.6.4 才去掉），
  //       漏掉它会让后续参数整体左移 → w/h/offset 全错，屏幕画不出东西。
  bus = new Arduino_ESP32QSPI(LCD_CS, LCD_SCLK, LCD_SDIO0, LCD_SDIO1, LCD_SDIO2, LCD_SDIO3);
  gfx = new Arduino_CO5300(bus, LCD_RESET, 0 /* rotation */, false /* ips */,
                           SCREEN_W, SCREEN_H, LCD_COL_OFFSET, 0, 0, 0);
  if (!gfx->begin())
    Serial.println("[LCD] CO5300 init FAILED, 检查排线/供电");
  else
    Serial.printf("[LCD] CO5300 ready %dx%d\n", gfx->width(), gfx->height());

  gfx->fillScreen(0);
  gfx->setBrightness(CLOCK_BRIGHTNESS);
}

static Arduino_Canvas *createCanvas()
{
  // 466x466x2 = 434KB，放 PSRAM；有画布才能整帧重绘不闪
  Arduino_Canvas *canvas = new Arduino_Canvas(SCREEN_W, SCREEN_H, gfx);
  if (!canvas->begin(GFX_SKIP_OUTPUT_BEGIN) || !canvas->getFramebuffer())
  {
    Serial.println("[LCD] canvas alloc FAILED, 退回直绘模式");
    delete canvas;
    return nullptr;
  }
  Serial.println("[LCD] canvas ready (PSRAM framebuffer)");
  return canvas;
}

// ---------------- 功能页切换 ----------------
// 所有页面共用同一块 canvas，各自进来第一件事就是整屏重绘，所以直接切就行。
// 切页时同步补画一帧：等下一次 loop 再画的话，屏幕会先黑一下/停在上一页几十毫秒。

static void invalidateActive()
{
  switch (currentApp)
  {
  case APP_MEDIA:
    media.invalidate();
    break;
  case APP_BLOUB:
    bloub.invalidate();
    break;
  case APP_SETTINGS:
    settings.invalidate();
    break;
  case APP_HOME:
  default:
    home.invalidate();
    break;
  }
}

static void tickActive()
{
  switch (currentApp)
  {
  case APP_MEDIA:
    media.tick();
    break;
  case APP_BLOUB:
    bloub.tick();
    break;
  case APP_SETTINGS:
    settings.tick();
    break;
  case APP_HOME:
  default:
    home.tick();
    break;
  }
}

static void enterApp(AppId app)
{
  if (app == APP_NONE || app == currentApp)
    return;

  const AppId prev = currentApp;
  currentApp = app;
  Serial.printf("[UI] enter app %d\n", (int)app);

  invalidateActive();
  if (screenOn)
    tickActive();

  // 页面先画出来再动蓝牙：协议栈初始化要几百毫秒，别让人盯着主页等。
  // 媒体页第一帧就是「等待 iPhone 连接」，等广播起来了自然会连上。
  if (app == APP_MEDIA)
  {
    if (!ams.started())
      ams.begin();
    else
      ams.resume();
  }
  else if (prev == APP_MEDIA)
  {
    ams.suspend();
  }
  if (prev == APP_SETTINGS)
  {
    // 手指还按在滑块上时按 BOOT 走了：补一次结算，亮度照样落盘，
    // 免得下次进来 _dragging 还是 true、第一下触摸就跳值
    settings.onTouchRelease();
  }
}

static void initTouch()
{
  pinMode(TP_RESET, OUTPUT);
  pinMode(TP_INT, INPUT_PULLUP);
  touch.setPins(TP_RESET, TP_INT);
  touchOk = touch.begin(Wire, CST92XX_SLAVE_ADDRESS, IIC_SDA, IIC_SCL);

  // I2C 总线扫描：确认触摸芯片/PMIC 等是否在线
  Serial.print("[I2C] found:");
  uint8_t found = 0;
  for (uint8_t a = 0x08; a < 0x78; a++)
  {
    Wire.beginTransmission(a);
    if (Wire.endTransmission() == 0)
    {
      Serial.printf(" 0x%02X", a);
      found++;
    }
  }
  Serial.printf(" (%u)\n", found);

  if (!touchOk)
  {
    Serial.println("[TOUCH] CST9217 init FAILED，屏幕按钮不可用");
    return;
  }
  touch.setMaxCoordinates(SCREEN_W, SCREEN_H);
#if TOUCH_SWAP_XY
  touch.setSwapXY(true);
#endif
#if TOUCH_MIRROR_X || TOUCH_MIRROR_Y
  touch.setMirrorXY(TOUCH_MIRROR_X, TOUCH_MIRROR_Y);
#endif

  uint16_t rx = 0, ry = 0;
  touch.getResolution(rx, ry);
  Serial.printf("[TOUCH] %s ready, chip res=%ux%u, max=%ux%u, swap=%d\n",
                touch.getModelName(), rx, ry, SCREEN_W, SCREEN_H, TOUCH_SWAP_XY);
}

// ---------------- 屏幕开关 ----------------
// 官方例程（04_LVGL_AXP2101_ADC_Data 与综合项目）就是靠 AXP2101 的 PWRKEY 中断
// 触发 toggleBacklight：AMOLED 亮度写 0 即整屏黑，恢复时写回 CLOCK_BRIGHTNESS。
static void screenSleep()
{
  if (!screenOn)
    return;
  screenOn = false;
  gfx->setBrightness(0);
  Serial.println("[PWR] screen off");
}

static void screenWake()
{
  if (screenOn)
    return;
  screenOn = true;
  // 息屏期间没跑 tick()，先在黑屏下补画一帧再恢复亮度，避免闪出旧画面
  invalidateActive();
  tickActive();
  // 恢复的是「设置页里调的亮度」，不是编译期的 CLOCK_BRIGHTNESS
  gfx->setBrightness(settings.brightness());
  Serial.println("[PWR] screen on");
}

static void pollTouch()
{
  if (!touchOk || millis() - lastTouchPollMs < 20)
    return;
  lastTouchPollMs = millis();

  int16_t x[1] = {0}, y[1] = {0};
  const uint8_t points = touch.getPoint(x, y, 1);

  if (points == 0)
  {
    if (touchDown)
    {
      touchDown = false;
      // 松手才结算：设置页的滑块就是靠这一下把亮度写进 NVS
      if (currentApp == APP_SETTINGS)
        settings.onTouchRelease();
    }
    return;
  }

  if (touchDown)
  {
    // 按住不放：只有设置页的滑块关心「拖到哪儿了」，其他页面只在按下那一帧响应
    if (currentApp == APP_SETTINGS)
      settings.onTouchMove(x[0], y[0]);
    return;
  }

  touchDown = true;
  if (!screenOn)
  {
    // 息屏时触摸只负责点亮，不再下发给界面
    screenWake();
    return;
  }

  // 主页：点中图标就进对应的功能页；功能页：自己处理按键
  switch (currentApp)
  {
  case APP_HOME:
  {
    const AppId hit = home.onTouch(x[0], y[0]);
    Serial.printf("[TOUCH] down (%d,%d) pts=%u -> app %d\n", x[0], y[0], points, (int)hit);
    enterApp(hit);
    break;
  }
  case APP_BLOUB:
    // 圆屏上点哪儿都算戳它一下，不必命中具体按钮
    bloub.onTouch(x[0], y[0]);
    Serial.printf("[TOUCH] down (%d,%d) pts=%u -> poke\n", x[0], y[0], points);
    break;
  case APP_SETTINGS:
  {
    const bool hit = settings.onTouch(x[0], y[0]);
    Serial.printf("[TOUCH] down (%d,%d) pts=%u slider=%d\n", x[0], y[0], points, hit);
    break;
  }
  case APP_MEDIA:
  default:
  {
    const bool hit = media.onTouch(x[0], y[0]);
    Serial.printf("[TOUCH] down (%d,%d) pts=%u hit=%d\n", x[0], y[0], points, hit);
    break;
  }
  }
}

// ---------------- BOOT 键：退回主页 ----------------
// 只认「短按」：按住 ≥25ms（滤掉抖动）、松开时总时长 ≤900ms 才算一次单击。
// 长按这里不处理，留给以后做配网/复位之类。
static void initBootButton()
{
  pinMode(BOOT_BTN, INPUT_PULLUP);
  bootDown = (digitalRead(BOOT_BTN) == LOW);
}

static void onBootClick()
{
  if (!screenOn)
  {
    // 黑屏时按 BOOT 只负责点亮，不切页（避免一按就退到看不出来的一页）
    screenWake();
    return;
  }
  if (currentApp == APP_HOME)
    return;

  Serial.println("[UI] BOOT click -> home");
  enterApp(APP_HOME);
}

static void pollBootButton()
{
  if (millis() - lastBootPollMs < 10)
    return;
  lastBootPollMs = millis();

  const bool down = (digitalRead(BOOT_BTN) == LOW);
  if (down && !bootDown)
  {
    bootDown = true;
    bootDownMs = millis();
    return;
  }
  if (down || !bootDown)
    return;

  bootDown = false;
  const uint32_t held = millis() - bootDownMs;
  if (held < 25 || held > 900)
    return;
  if (millis() - lastBootClickMs < 180)   // 连击去抖
    return;
  lastBootClickMs = millis();
  onBootClick();
}

static void initPmu()
{
  uint8_t id = 0;
  if (!axp::readRegs(AXP_REG_IC_TYPE, &id, 1))
  {
    Serial.println("[PMU] AXP2101 无响应，PWR 键不可用");
    return;
  }
  Serial.printf("[PMU] AXP2101 online, IC type=0x%02X\n", id);

  // 打开 PWRKEY 正/负边沿中断，状态寄存器才会锁存按键事件
  uint8_t en = 0;
  if (axp::readRegs(AXP_REG_IRQ_EN1, &en, 1))
    axp::write(AXP_REG_IRQ_EN1, (uint8_t)(en | AXP_CLICK_EDGE_MASK));

  // 清掉上电过程中残留的中断，避免一开机就误判一次按键
  uint8_t st[3] = {0};
  if (axp::readRegs(AXP_REG_IRQ_ST1 - 1, st, 3))
  {
    axp::write(AXP_REG_IRQ_ST1 - 1, st[0]);
    axp::write(AXP_REG_IRQ_ST1, st[1]);
    axp::write(AXP_REG_IRQ_ST1 + 1, st[2]);
  }
  pmuOk = true;
}

// PWR 键：双击切换息屏/亮屏。
// 一次单击会先后产生「按下」「松开」两个边沿，这里只数「按下」边沿，所以一击算一次；
// 单击什么都不做 —— AXP2101 的长按（约 6s）直接硬件关机，把「息屏」挪到双击就不会打架。
static void pollPowerKey()
{
  if (!pmuOk || millis() - lastPwrPollMs < 20)
    return;
  lastPwrPollMs = millis();

  uint8_t st = 0;
  if (!axp::readRegs(AXP_REG_IRQ_ST1, &st, 1))
    return;
  if (!(st & AXP_CLICK_EDGE_MASK))
    return;
  axp::write(AXP_REG_IRQ_ST1, st); // 写 1 清中断

  if (!(st & AXP_CLICK_DOWN_MASK))
    return; // 松开边沿不计入手势

  const uint32_t now = millis();
  if (now - lastPwrClickMs < PWR_CLICK_GUARD_MS)
    return;

  const bool second = pwrWaitSecond && (now - lastPwrClickMs <= PWR_DOUBLE_CLICK_MS);
  lastPwrClickMs = now;
  pwrWaitSecond = !second; // 第二击结算完就复位，下次重新从单击开始数

  if (!second)
    return; // 单击：不响应（防止和长按关机冲突）

  if (screenOn)
    screenSleep();
  else
    screenWake();
}

void setup()
{
  Serial.begin(115200);
  delay(200);
  Serial.println("\n[Orbis] launcher boot");

  initDisplay();
  Arduino_Canvas *canvas = createCanvas();

  home.begin(gfx, canvas, &battery);
  media.begin(gfx, canvas, &ams);
  bloub.begin(gfx, canvas);
  settings.begin(gfx, canvas); // 放在 initDisplay 之后：它会把 NVS 里的亮度写回面板
  initTouch();
  initPmu();
  battery.begin();   // 跟在 initPmu 后面：同样走 Wire，且要在主页第一帧之前采样
  initBootButton();

  // 不在这里 ams.begin()：BLE 由 enterApp(APP_MEDIA) 按需拉起
  // 开机先进主页：选功能，再点进对应页面；BOOT 键随时退回主页
  enterApp(APP_HOME);
}

void loop()
{
  // 主页期间不跑 AMS（蓝牙没启动/已挂起），省掉每轮的状态机开销
  if (currentApp == APP_MEDIA)
    ams.loop();
  battery.poll(); // 内部 2s 限流，主页的电量图标靠它刷新
  pollPowerKey();
  pollBootButton();
  pollTouch();
  if (screenOn)
    tickActive();
  // 5ms 让 UI 的 30fps 节拍更准（tick 内部自己按帧限流，不会多画）
  delay(5);
}
