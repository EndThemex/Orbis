#include <Arduino.h>
#include <Wire.h>

#include <TouchDrvCSTXXX.hpp>

#include "driver/gpio.h"
#include "esp_sleep.h"
#include "soc/soc_memory_types.h" // esp_ptr_external_ram()

#include "ams_client.h"
#include "apps.h"
#include "axp2101.h"
#include "battery.h"
#include "bloub_face.h"
#include "board_pins.h"
#include "clock_face.h"
#include "config.h"
#include "home_face.h"
#include "media_face.h"
#include "screen.h"
#include "settings_face.h"
#include "shake_detect.h"
#include "te_sync.h"
#include "time_sync.h"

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
static ClockFace clockFace;

// 当前显示的功能页；APP_NONE 只用于「还没进过任何页面」的初始状态
static AppId currentApp = APP_NONE;

// 触摸
static TouchDrvCST92xx touch;
static bool touchOk = false;
static bool touchDown = false;
static uint32_t lastTouchPollMs = 0;
static int16_t lastTouchX = 0, lastTouchY = 0;

// 主页手势：按下记起点 → 移动超过死区锁定方向 → 竖向拖动跟手、松手吸附。
// 死区 10px 内既不算拖动也不算点击失败；松手时几乎没动（<12px）才算点击。
// 点击不设时间上限：按住犹豫两秒再松手也应该算点击（长按是以后的事）。
#define HOME_TAP_PX 12
#define HOME_DRAG_DEADZONE 10
// 表盘横向滑动仍用原来的固定阈值
#define HOME_SWIPE_PX 30
enum HomeGesture : uint8_t
{
  HOME_GESTURE_NONE,   // 还在死区内，等方向锁定
  HOME_GESTURE_DRAG,   // 竖向拖动中
  HOME_GESTURE_IGNORE, // 横向占优，本次手势不再翻页
};
static bool homeDown = false;
static int16_t homeX0 = 0, homeY0 = 0;
static int16_t homeMaxMove = 0;  // 这次按下过程中最大的单轴位移，用来判「几乎没动」
static HomeGesture homeGesture = HOME_GESTURE_NONE;
static int16_t homeLastY = 0;        // 上一次拖动采样位置，用来估算松手速度
static uint32_t homeLastMoveMs = 0;
static float homeVelPxMs = 0.0f;     // 手指纵向速度（px/ms，向下为正）

// 表盘手势：左右滑动切换时钟风格。阈值与主页共用同一套死区（12~30px）：
// 横向位移够大且横向占优才算切换，斜着划 / 上下摸都不响应。
static bool clockDown = false;
static int16_t clockX0 = 0, clockY0 = 0;
static bool clockDragged = false;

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

// 晃动翻页（QMI8658 加速度高通差分，免调零，见 shake_detect.h）
// 只在主页生效：其他页面有自己的交互语义，别让甩一下手误触。
// 设置页有一条总开关（settings.shakeEnabled()），关掉后这里连传感器都不读。
static ShakeDetect shake;

// AXP2101 PWRKEY 中断（寄存器地址与读写封装在 axp2101.h，和 battery.cpp 共用）
#define AXP_CLICK_EDGE_MASK 0x03   // 正 / 负边沿
#define AXP_CLICK_DOWN_MASK 0x01   // 按下（正）边沿，单击只数这一个

// PWR 键手势参数：双击息屏/亮屏，单击不响应，长按仍是 PMU 硬件关机
#define PWR_DOUBLE_CLICK_MS 550 // 两击之间的最大间隔（含第一击按住的时间）
#define PWR_CLICK_GUARD_MS 30   // 同一次按下被重复上报时的保护

// 息屏后的休眠节拍。PWRKEY 中断没有引脚接到 ESP32（只进 PMU），双击只能
// 靠定时醒来读 IRQ_ST1；IRQ 是锁存的，漏不了边沿，但两次「按下」锁存的是同
// 一个 bit，醒来太晚的话快速双击会被合并成一次单击 —— 所以取 100ms，
// 既能让手快的双击分成两拍读到，亮屏延迟也压在 100ms 以内。
#define SLEEP_TICK_US 100000

// 息屏后是否让 CPU 一起睡。早期实测唤醒后屏幕是花的 / 崩在 PSRAM 上，
// 一度把它关成 0 —— 根因是 light sleep 默认会断 VDD_SDIO，PSRAM 既没电也不刷新。
// 现在 lightSleepTick() 里用 esp_sleep_pd_config(VDDSDIO, ON) 保持供电
// （代价约 0.5~1mA，见那里的注释），所以这里保持 1。真要回退时改 0 即可。
#define LIGHT_SLEEP_ENABLE 1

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

  // 打开面板的 TE 输出（0x35）：推屏前等 GPIO13 的上升沿消撕裂。
  // SLPIN 会把它打回默认，screenWake() 的寄存器补丁里还要再发一次
  teSyncEnableOutput(bus);
  teSyncInit(); // GPIO 中断 + 自检，线没接就自动禁用，不会白等

  // 先黑屏；亮度不在这里设 —— settings.begin() 会按 NVS 里存过的值恢复，
  // 只设一次，省掉一次面板写。
  gfx->fillScreen(0);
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
  // 434KB 靠大块 malloc 自动落 PSRAM；这里实探一次，换 core / 换配置后
  // 如果它掉进内部 RAM，串口能第一时间看到
  Serial.printf("[LCD] canvas ready, framebuffer in %s\n",
                esp_ptr_external_ram(canvas->getFramebuffer()) ? "PSRAM" : "internal RAM");
  return canvas;
}

// ---------------- 功能页切换 ----------------
// 所有页面共用同一块 canvas，各自进来第一件事就是整屏重绘，所以直接切就行。
// 切页时同步补画一帧：等下一次 loop 再画的话，屏幕会先黑一下/停在上一页几十毫秒。

static void invalidateActive()
{
  switch (currentApp)
  {
  case APP_CLOCK:
    clockFace.invalidate();
    break;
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
  case APP_CLOCK:
    clockFace.tick();
    break;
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

  // 回主页一律从功能页开始：状态页是「顺路看一眼」的，
  // 下次回来应该先看到能点的图标
  if (app == APP_HOME)
    home.showDefault();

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
//
// 但「亮度 0」只是不发光的黑：CO5300 仍在正常模式扫描，QSPI 时钟和面板 DC-DC
// 照常工作，屏这一块还能白吃好几 mA。要真省电得发 DISPOFF + SLPIN（0x28/0x10）。
static void screenSleep()
{
  if (!screenOn)
    return;
  screenOn = false;
  gfx->setBrightness(0); // 先变黑再让面板睡，免得看到「亮着突然断电」的闪
  gfx->displayOff();     // 内部两段 delay 共 240ms，息屏路径上无感
  Serial.println("[PWR] screen off");
}

static void screenWake()
{
  if (screenOn)
    return;
  screenOn = true;
  gfx->displayOn(); // DISPON + SLPOUT，同样各带 120ms 等待

  // SLPIN 会把这几条打回上电默认值，而 displayOn() 只发 0x29/0x11，不补的话
  // 唤醒后是花屏或全黑（QSPI 模式一旦掉回单线就什么都推不上去）。
  // 值与 co5300_init_operations 保持一致，改初始化表时这里要同步。
  bus->beginWrite();
  bus->writeC8D8(0xFE, 0x00); // 回到用户命令页
  bus->writeC8D8(0xC4, 0x80); // SPI mode control → QSPI
  bus->writeC8D8(0x3A, 0x55); // 16bit/pixel
  bus->writeC8D8(0x53, 0x20); // CTRL Display1
  bus->writeC8D8(0x63, 0xFF); // HBM 亮度上限
  bus->endWrite();
  teSyncEnableOutput(bus); // SLPIN 把 TEON 打回了默认，必须补回

  // 息屏期间没跑 tick()，先在黑屏下补画一帧再恢复亮度，避免闪出旧画面。
  // 顺带把电量刷一次：息屏几小时后醒来，图标不能还是睡前那个数。
  battery.poll();
  invalidateActive();
  tickActive();
  // 恢复的是「设置页里调的亮度」，不是编译期的 CLOCK_BRIGHTNESS
  gfx->setBrightness(settings.brightness());
  Serial.println("[PWR] screen on");
}

// ---------------- 屏幕方向切换 ----------------
// 面板本身不支持 90/270（CO5300 没有 MV 位），旋转是 screen::push() 在推屏时
// 把像素重排出来的。所以「切方向」不需要重新初始化面板，只要：改状态 → 让当前
// 页面整屏重绘 → 按新角度推一帧。所有页面的绘制代码都还在逻辑坐标系里，不用动。
static void applyScreenRotation(uint16_t deg)
{
  if (!screen::setRotation(deg))
    return;

  // 整屏重排要几十毫秒。方向切换是低频操作，允许这里阻塞：
  // 先压黑遮住那一下，再分几级把亮度拉回来 —— 观感像「换了个界面」，
  // 而不是「画面抖了一下」。
  gfx->setBrightness(0);
  invalidateActive();
  tickActive();
  const uint8_t target = settings.brightness();
  // 循环变量必须是 int：b 用 uint8_t 的话 240 + 45 会回绕成 29，条件永远成立 → 死循环
  for (int b = 60; b < (int)target; b += 45)
  {
    gfx->setBrightness((uint8_t)b);
    delay(25);
  }
  gfx->setBrightness(target);
  Serial.printf("[UI] rotation %u\n", (unsigned)deg);
}

static void pollTouch()
{
  // 10ms 一采（原来是 20ms）：快速滑动时手指 20ms 能走 40px 以上，
  // 采样太稀会让「滑到头」和「滑了一小段」分不开；设置页的滑块也顺带变顺
  if (!touchOk || millis() - lastTouchPollMs < 10)
    return;
  lastTouchPollMs = millis();

  int16_t x[1] = {0}, y[1] = {0};
  const uint8_t points = touch.getPoint(x, y, 1);

  // 触摸芯片报的是面板坐标；界面按逻辑坐标画，所以一进来就换成逻辑坐标。
  // 换在这一处，后面所有命中判定、滑动位移、lastTouchX/Y 全都自动跟着方向走。
  if (points > 0)
    screen::toLogical(x[0], y[0]);

  if (points == 0)
  {
    if (!touchDown)
      return;

    touchDown = false;
    // 主页：松手结算 —— 拖动中松手交给吸附；全程几乎没动才算点击
    if (currentApp == APP_HOME && homeDown)
    {
      homeDown = false;
      if (homeGesture == HOME_GESTURE_DRAG)
      {
        // 手指停住超过 100ms 再抬起就不算甩动，避免用过期速度误翻页
        const float vel = (millis() - homeLastMoveMs <= 100) ? homeVelPxMs : 0.0f;
        home.dragEnd(vel);
        Serial.printf("[TOUCH] home drag end vel=%.2f\n", vel);
      }
      else if (homeGesture == HOME_GESTURE_NONE && homeMaxMove < HOME_TAP_PX)
      {
        const AppId hit = home.onTouch(lastTouchX, lastTouchY);
        Serial.printf("[TOUCH] home tap (%d,%d) -> app %d\n", lastTouchX, lastTouchY, (int)hit);
        enterApp(hit);
      }
      homeGesture = HOME_GESTURE_NONE;
    }
    // 设置页的滑块就是靠这一下把亮度写进 NVS
    if (currentApp == APP_SETTINGS)
      settings.onTouchRelease();
    // 表盘左右滑：松手只清掉按下状态（切页在移动过程中已经触发）
    if (currentApp == APP_CLOCK)
      clockDown = false;
    return;
  }

  lastTouchX = x[0];
  lastTouchY = y[0];

  if (touchDown)
  {
    // 按住不放：主页看竖直位移要不要切页，设置页看滑块拖到哪儿了，
    // 其他页面只在按下那一帧响应
    if (currentApp == APP_HOME && homeDown)
    {
      const int16_t dx = (int16_t)(x[0] - homeX0);
      const int16_t dy = (int16_t)(y[0] - homeY0);
      const int16_t adx = (int16_t)(dx < 0 ? -dx : dx);
      const int16_t ady = (int16_t)(dy < 0 ? -dy : dy);
      const int16_t moved = adx > ady ? adx : ady;
      if (moved > homeMaxMove)
        homeMaxMove = moved;

      if (homeGesture == HOME_GESTURE_NONE)
      {
        // 超过死区才锁方向：竖向占优进入拖动，横向占优本次手势直接作废
        if (moved >= HOME_DRAG_DEADZONE)
        {
          if (ady > adx)
          {
            homeGesture = HOME_GESTURE_DRAG;
            homeLastY = y[0];
            homeLastMoveMs = millis();
            homeVelPxMs = 0.0f;
            // 扣除死区，避免一进入拖动就跳 10px
            int16_t off = dy;
            if (off < -HOME_DRAG_DEADZONE)
              off = (int16_t)(off + HOME_DRAG_DEADZONE);
            else if (off > HOME_DRAG_DEADZONE)
              off = (int16_t)(off - HOME_DRAG_DEADZONE);
            else
              off = 0;
            home.dragTo(off);
          }
          else
          {
            homeGesture = HOME_GESTURE_IGNORE;
          }
        }
      }
      else if (homeGesture == HOME_GESTURE_DRAG)
      {
        // 手指往上推 = 下一页（内容跟着往上走）；往下拉 = 上一页，首尾循环
        const uint32_t now = millis();
        const uint32_t dt = now - homeLastMoveMs;
        if (dt > 0)
        {
          homeVelPxMs = (float)(y[0] - homeLastY) / (float)dt;
          homeLastY = y[0];
          homeLastMoveMs = now;
        }
        int16_t off = dy;
        if (off < -HOME_DRAG_DEADZONE)
          off = (int16_t)(off + HOME_DRAG_DEADZONE);
        else if (off > HOME_DRAG_DEADZONE)
          off = (int16_t)(off - HOME_DRAG_DEADZONE);
        else
          off = 0;
        home.dragTo(off);
      }
    }
    if (currentApp == APP_CLOCK && clockDown && !clockDragged)
    {
      const int16_t dx = (int16_t)(x[0] - clockX0);
      const int16_t dy = (int16_t)(y[0] - clockY0);
      const int16_t adx = (int16_t)(dx < 0 ? -dx : dx);
      const int16_t ady = (int16_t)(dy < 0 ? -dy : dy);
      // 横向占优才算切风格：斜着划、上下摸都不响应
      if (adx >= HOME_SWIPE_PX && adx > ady)
      {
        clockDragged = true;
        // 手指往左滑 = 下一个风格；往右滑 = 上一个（首尾循环）
        clockFace.swipe(dx < 0 ? +1 : -1);
        Serial.printf("[TOUCH] clock swipe dx=%d -> style %u\n", dx,
                      (unsigned)clockFace.style());
      }
    }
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

  // 主页：按下只记起点，等松手判「点击」还是「滑动」
  // 功能页：自己处理按键
  switch (currentApp)
  {
  case APP_HOME:
    homeDown = true;
    homeX0 = x[0];
    homeY0 = y[0];
    homeMaxMove = 0;
    homeGesture = HOME_GESTURE_NONE;
    homeLastY = y[0];
    homeLastMoveMs = millis();
    homeVelPxMs = 0.0f;
    Serial.printf("[TOUCH] home down (%d,%d) pts=%u\n", x[0], y[0], points);
    break;
  case APP_BLOUB:
    // 圆屏上点哪儿都算戳它一下，不必命中具体按钮
    bloub.onTouch(x[0], y[0]);
    Serial.printf("[TOUCH] down (%d,%d) pts=%u -> poke\n", x[0], y[0], points);
    break;
  case APP_CLOCK:
    // 表盘没有可点元素（返回主页靠 BOOT / 双击 PWR），触摸只记起点，
    // 移动时判左右滑切换风格
    clockDown = true;
    clockX0 = x[0];
    clockY0 = y[0];
    clockDragged = false;
    break;
  case APP_SETTINGS:
  {
    const bool hit = settings.onTouch(x[0], y[0]);
    Serial.printf("[TOUCH] down (%d,%d) pts=%u slider=%d\n", x[0], y[0], points, hit);
    // 「屏幕方向」那一行点完只是把请求挂起来，真正改方向（重绘 + 亮度斜坡）
    // 在这里做，设置页自己不用操心推屏顺序
    const int16_t req = settings.takeRotationRequest();
    if (req >= 0)
      applyScreenRotation((uint16_t)req);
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

// ---------------- 息屏休眠 ----------------
// 息屏后能不能让 CPU 一起睡，取决于三件事：
//   1. 媒体页连着 iPhone —— light sleep 会连带停掉 BT 控制器，链路必断；
//   2. 插着 USB —— Serial 走 USB-CDC，USB PHY 一断电串口就掉线，调试时很难受；
//   3. 屏幕本来就是亮的。
// 剩下的场景（主页/设置/Bloub 息屏、电池供电）才是真正需要省电的时候。
static bool canLightSleep()
{
  if (screenOn)
    return false;
  if (currentApp == APP_MEDIA)
    return false;
  if (battery.plugged())
    return false;
  return LIGHT_SLEEP_ENABLE != 0;
}

// 息屏后的一轮：进 light sleep → 醒来处理唤醒源 → 回到 loop。
// 唤醒有三条路：TP_INT（手指按下拉低）、BOOT（按下拉低）、100ms 定时器。
// 就算触摸/按键的 GPIO 唤醒因为芯片侧行为不灵，定时器醒来那一下也会补
// 一次 pollTouch / pollBootButton，最多迟一个节拍，不至于「叫不醒」。
static void lightSleepTick()
{
  // S3 的 GPIO 唤醒只认电平，两个键都是「按下拉低」，正好匹配
  gpio_wakeup_enable((gpio_num_t)TP_INT, GPIO_INTR_LOW_LEVEL);
  gpio_wakeup_enable((gpio_num_t)BOOT_BTN, GPIO_INTR_LOW_LEVEL);
  esp_sleep_enable_gpio_wakeup();
  esp_sleep_enable_timer_wakeup(SLEEP_TICK_US);

  // canvas 的 434KB framebuffer 在 8MB OPI PSRAM 上。light sleep 默认会断掉
  // VDD_SDIO，PSRAM 既没电也不刷新，唤醒后访问它就是野指针 —— 这不是「画面
  // 内容旧了」的问题，而是内存本身不可用。保持供电后它会进 self-refresh，
  // 代价约 0.5~1mA，换来醒来能安全整帧重绘。
  esp_sleep_pd_config(ESP_PD_DOMAIN_VDDSDIO, ESP_PD_OPTION_ON);

  esp_light_sleep_start();

  gpio_wakeup_disable((gpio_num_t)TP_INT);
  gpio_wakeup_disable((gpio_num_t)BOOT_BTN);

  // 不查「是哪个脚唤醒的」：esp_sleep_get_gpio_wakeup_status() 被
  // SOC_GPIO_SUPPORT_DEEPSLEEP_WAKEUP 包着，S3 上根本没有这个 API（那是给
  // 支持 deep sleep GPIO 唤醒的芯片用的，S3 走 ext1）。醒来直接按原来的
  // 轮询逻辑处理，谁真的按下了谁自己会结算 —— 噪声导致的瞬时低电平也不会误亮屏。
  lastTouchPollMs = 0;
  pollTouch();      // 内部走「黑屏时只点亮、不把这一下透传给界面」的分支

  // BOOT 必须交给 pollBootButton 走统一的边沿/时长判定，不能在这里直接
  // screenWake：那样松手会被当成一次正常单击，从功能页退回主页。
  pollBootButton();

  pollPowerKey(); // 双击亮屏在这里结算
  battery.poll(); // 2s 限流，醒来顺手刷新电量

  // USB 插拔状态最多滞后 2s；这个窗口里若收到校时命令，不能因为走了
  // light sleep 分支就漏掉
  if (timeSync::poll())
    clockFace.setSynced(true);
}

void setup()
{
  Serial.begin(115200);
  delay(200);
  Serial.println("\n[Orbis] launcher boot");

  initDisplay();
  Arduino_Canvas *canvas = createCanvas();
  // 放在各页面 begin() 之前：它要从 NVS 读回方向，并按当前角度确定推屏参数
  screen::begin(gfx, canvas);

  home.begin(gfx, canvas, &battery);
  media.begin(gfx, canvas, &ams);
  bloub.begin(gfx, canvas);
  settings.begin(gfx, canvas); // 放在 initDisplay 之后：它会把 NVS 里的亮度写回面板
  initTouch();
  initPmu();
  battery.begin();   // 跟在 initPmu 后面：同样走 Wire，且要在主页第一帧之前采样
  clockFace.begin(gfx, canvas, &battery);
  timeSync::begin(); // 设时区 + 从 PCF85063 恢复时间 + 准备串口校时
  // 表盘 begin() 在前，这里把 RTC 恢复结果同步给它，免得明明有正确时间还显示等待态
  clockFace.setSynced(timeSync::synced());
  initBootButton();
  shake.begin();     // 挂在触摸后面：Wire 已由 initTouch 拉起，探测失败也只是禁用晃动翻页

  // 不在这里 ams.begin()：BLE 由 enterApp(APP_MEDIA) 按需拉起
  // 开机先进主页：选功能，再点进对应页面；BOOT 键随时退回主页
  enterApp(APP_HOME);
}

void loop()
{
  // 息屏且条件允许：屏幕已 SLPIN，CPU 也睡下去，只按唤醒节拍处理输入
  if (canLightSleep())
  {
    lightSleepTick();
    return;
  }

  // 主页期间不跑 AMS（蓝牙没启动/已挂起），省掉每轮的状态机开销
  if (currentApp == APP_MEDIA)
    ams.loop();
  battery.poll(); // 内部 2s 限流，主页的电量图标靠它刷新
  // 串口校时：任何页面都能收；收到有效时间就写入系统时钟并通知表盘
  if (timeSync::poll())
    clockFace.setSynced(true);
  pollPowerKey();
  pollBootButton();
  pollTouch();
  // 晃动翻页：朝屏幕上方甩 = 触摸上滑（下一页），朝下甩相反。
  // 息屏不响应晃动，两条路径都堵死了：
  //   电池供电息屏 → canLightSleep() 进 light sleep，这里根本轮询不到；
  //   插着 USB 息屏 → 虽然还醒着，但 screenOn 挡住了 poll()。
  // 醒来后 shake.poll() 里 >1s 的轮询间隔会重置重力基准 + 400ms 收敛期，
  // 所以唤醒瞬间手里的动作也不会被当成甩动。
  // 动画期间不触发 —— swipe() 自己也挡了 _animating，这里只是省一次空调用。
  // 开关关掉时连 poll() 都不调：QMI8658 在 I2C 上，每拍 10ms 一次读也是笔开销；
  // 关掉后 >1s 的空档正好让下次打开时自动重置重力基准，不用额外处理。
  //
  // 方向 != 0 时整条关掉：shake_detect 的判据是「只看映射到屏幕上方的那一根轴」
  // （SHAKE_UP_AXIS），转 90° 后"屏幕上方"在加速度计坐标系里换了一根轴，
  // 判据直接失效。为它做一套随角度变化的轴映射要重新校准一次，性价比很低 ——
  // 圆屏本来就是触摸优先，晃动翻页在横装/反装时先让位。
  if (screenOn && currentApp == APP_HOME && settings.shakeEnabled() &&
      screen::rotation() == 0)
  {
    const int8_t dir = shake.poll();
    if (dir != 0 && !home.animating())
      home.swipe(dir);
  }
  if (screenOn)
    tickActive();
  // 亮屏 5ms 让 UI 的 30fps 节拍更准；黑屏（媒体页/插着 USB 那两种）没必要那么勤。
  // 主页翻页时一帧本来就被绘制 + 推屏占满，5ms 的睡眠只是白等，压到 1ms
  if ((currentApp == APP_HOME && home.animating()) ||
      (currentApp == APP_CLOCK && clockFace.animating()))
    delay(1);
  else
    delay(screenOn ? 5 : 20);
}
