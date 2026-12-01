# Orbis

Waveshare **ESP32-S3-Touch-AMOLED-1.75**（466×466 CO5300 QSPI 圆屏）上的 Arduino / PlatformIO 工程。
当前进度：**v0.6 主页 + 媒体遥控 + Bloub 小墨点 + 设置（屏幕亮度）+ 电量指示** —— 开机先进主页（功能选择），点图标进入对应功能页；
**蓝牙只在媒体页里启动**（主页不广播、不连手机），媒体页走 Apple Media Service（AMS），
显示 iPhone 正在播放的歌名/歌手/专辑/进度，点屏幕控制上一首 / 播放暂停 / 下一首；
**单击 BOOT 键退回主页**（顺带停广播并断开），**双击 PWR 键亮灭屏**（单击不响应，长按仍关机）。
主页顶部居中常驻**电量图标 + 百分比**（读 AXP2101 的电池 ADC / 电量计），充电时变青色并呼吸、低电量变琥珀色。
第二个功能页 **Bloub** 是纯黑底上的一双会眨的眼睛（AMOLED 不发光的那部分等于不存在）：16 张表情自动轮换，戳一下演一个动画。
第三个功能页 **设置** 只有一项：拖动滑块调屏幕亮度（实时生效、松手才存 NVS，重启保持）。
旧的模拟表盘代码仍在仓库里但 `main.cpp` 已不引用。

## 硬件

| 项目 | 参数 |
|---|---|
| 主控 | ESP32-S3R8，16MB Flash + 8MB OPI PSRAM |
| 屏幕 | CO5300 QSPI AMOLED，466×466，控制器 480×480（列偏移 6） |
| 触摸 | CST9217（I2C 0x5A，SDA 15 / SCL 14 / INT 11 / RST 40）|
| 其他 | AXP2101 PMIC、QMI8658 IMU、PCF85063 RTC、ES7210 双麦、ES8311 功放、TF 卡 |

屏幕引脚（见 `include/board_pins.h`）：
`CS 12 / SCLK 38 / D0-D3 4-7 / RST 39`，TE 引脚 GPIO13（本程序暂未用到）。

## 目录

```
platformio.ini          # 平台 / Flash / PSRAM / 依赖
include/board_pins.h    # 官方引脚定义（含 BOOT 键 GPIO0）
include/config.h        # WiFi、时区、NTP、亮度、BLE 设备名、触摸校准
src/main.cpp            # 启动、功能页路由（主页 / 媒体页 / Bloub）、屏幕开关、BOOT 键、主循环
src/home_face.h/.cpp    # 主页：功能图标网格、顶部电量指示、点选进入
src/apps.h              # 功能（App）枚举表，加新功能从这里开始
src/battery.h/.cpp      # 电池状态：AXP2101 电池 ADC / 电量计 / 充电方向，2s 轮询一次
src/axp2101.h           # AXP2101 最小 I2C 读写 + 用到的寄存器地址（main / battery 共用）
src/ui_draw.h           # 覆盖率抗锯齿几何 + 居中文字 + 音符 / 齿轮 / 圆角矩形 / 调暗
src/media_face.h/.cpp   # 媒体页绘制（布局常量、圆环、按钮）
src/bloub_face.h/.cpp   # Bloub 页：16 张表情 + 9 个动画、扫描线填充、球面眼睛、轨道环
src/settings_face.h/.cpp # 设置页：亮度滑块（拖动实时生效，松手写 NVS）
src/bloub_data.h        # Bloub 的数据（3 个轮廓 + 6 条轨道环 + 16 张表情），预览也读它
src/ams_client.h/.cpp   # BLE + AMS 协议（配对、Remote Command、播放信息解析）
src/cjk_font.h/.cpp     # 2bpp 灰阶点阵字体渲染 + RGB565 alpha 混合
src/font_title_30.cpp   # 30px 标题字体（10711 字形，2bpp，约 2.2MB 位图）
src/font_body_22.cpp    # 22px 正文字体（10711 字形，2bpp，约 1.2MB 位图）
src/font_num_52.cpp     # 52px 配对码数字（0-9 + 空格，2bpp，约 3KB 位图）
src/clock_face.h/.cpp   # 旧表盘（main.cpp 未引用，仅保留几何代码与预览文档）
tools/gen_font.py       # 字体生成脚本（FreeType 灰阶 → 2bpp 打包成 .cpp）
tools/preview_face.py   # 不开硬件、离线渲染媒体页预览图（核对布局/抗锯齿）
tools/preview_home.py   # 不开硬件、离线渲染主页预览图（纯标准库，不依赖 numpy/Pillow）
tools/preview_settings.py # 同上，渲染设置页（复用 preview_home 的渲染原语）
tools/preview_bloub.py  # 不开硬件、离线渲染 Bloub（动画总览 / 16 张表情总览 / 单帧大图）
docs/                   # 预览图与巡检资料
```

## 用法

1. 一般只需改 `include/config.h`：`BLE_DEVICE_NAME`（iPhone 蓝牙列表里显示的名字）、
   `CLOCK_BRIGHTNESS`（**只在 NVS 里还没有存过亮度时**当默认值用，平时在设置页里调）、
   触摸校准三项（`TOUCH_SWAP_XY` / `TOUCH_MIRROR_X` / `TOUCH_MIRROR_Y`）。
   `WIFI_*` / NTP 是旧表盘用到的，媒体页不联网。
2. 编译：`pio run`
3. 烧录：`pio run -t upload`（默认 `upload_speed = 921600`，失败可降到 460800）
4. 看日志：`pio device monitor`

使用流程：开机先显示**主页**（品牌字 + 功能图标，**此时蓝牙还没启动**），轻触「媒体」图标才进媒体页、
同时把 BLE 拉起来开始广播；在 iPhone 的「设置 → 蓝牙」里选 `Orbis`，若弹出配对码，屏幕会用 52px 数字显示
（`在 iPhone 上输入此配对码`），配对完成后显示当前播放，点屏幕底部三个圆钮控制上一首 / 播放暂停 / 下一首；
**单击 BOOT 键随时退回主页**（退出时停广播并断开 iPhone；黑屏时按 BOOT 只点亮屏幕，不切页），**双击 PWR 键亮灭屏**（息屏后面板和 CPU 一起睡，摸屏或按 BOOT 也能叫醒）。
点主页的「设置」图标进亮度页，拖动滑块调屏幕亮度（松手存 NVS，重启保持）。

串口正常输出（主页 + 进媒体页）：

```
[Orbis] launcher boot
[LCD] CO5300 ready 466x466
[LCD] canvas ready (PSRAM framebuffer)
[I2C] found: 0x34 0x51 0x5A ...
[TOUCH] CST9217 ready, ...
[PMU] AXP2101 online, IC type=0x4A
[SET] brightness 170 (default)
[BATT] battery 3987mV 74% (plugged=0 charging=0)
[UI] enter app 0
[TOUCH] down (233,214) pts=1 -> app 1
[UI] enter app 1
[AMS] advertising as "Orbis"
...
[BATT] 4121mV 83% plugged=1 charging=1 dir=1 chg=2
...
[UI] BOOT click -> home
[UI] enter app 0
[AMS] suspended, advertising stopped

[UI] enter app 3
[TOUCH] down (300,280) pts=1 slider=1
[SET] brightness 128 saved
```

> 注意日志顺序：开机只有 `[UI] enter app 0`（主页），不会出现 `[AMS] advertising`；
> 点了媒体图标才看到 `[AMS] advertising as "Orbis"`。退到主页时先画主页、再 `suspended`。
> `[BATT]` 那行只在**状态真的变了**（接入 / 插电 / 充电方向 / 百分比）时才打，不是每 2s 一条。

## 主页（开机首屏）

![主页](docs/media_home.png)

开机先落到主页，选功能再进去；任何功能页里单击 **BOOT** 都退回主页。主页**不启动蓝牙、不显示连接状态**，
只在「切进来」和「息屏唤醒」时整屏画一帧；之后唯一的动态内容就是顶部的电量指示（见下）。

### 顶部电量指示

| 状态 | 外观 |
|---|---|
| 正常放电 | 次级灰的电池图标 + 百分比，图标内是电量条（8% 时只剩一小截） |
| 正在充电 | 描边和百分比变青色，图标里改画白色闪电，亮度 50%↔100% 每 100ms 一步地呼吸 |
| 充满 / 插着电但没在充 | 同上，但闪电常亮（PMU 报「充满」时充电方向位是待机，不再呼吸） |
| ≤15% | 图标和数字变琥珀色（`COL_WARN`，和媒体页告警同一支颜色） |
| 没接电池（纯 USB 开发板） | 只留一圈极淡的轮廓，不显示假数字 |

- 数据来自 `src/battery.cpp`：`STATUS1` 的 bit3 看电池是否接入、`STATUS2` 的 bit7:5 看充放电方向
  （1 充电 / 2 放电 / 0 待机）、`0x34/0x35` 是 13bit 电池电压（1mV/LSB）、`0xA4` 是 PMU 电量计。
- 百分比优先用电量计（`0xA4` 落在 1~100 时直接采信，带载时比电压准）；电量计还没学出曲线时
  （它需要走完一次完整充放）退回按电压插值，表在 `battery.cpp` 的 `LUT_MV / LUT_PCT`。
- 电压过一阶滤波（`(_mv*3 + raw)/4`），否则 ADC 抖动会让电量档位来回跳；
  但**只有 present / plugged / charging / percent 变化才 `revision()++`**，界面靠它决定重绘。
- 轮询 2s 一次，`loop()` 里无条件调 `Battery::poll()`（内部限流），息屏期间照样采，
  唤醒时整屏重画就直接是新值。
- **重绘只推那一小块**：`BATT_BOX`（126×31）先在 canvas 帧缓冲里擦掉重画，再用
  `draw16bitRGBBitmap` 推 7.6KB。整屏 flush 是 434KB≈40ms，充电呼吸时每秒 10 帧根本推不起。
- 布局上这一块在 y=56~86、x=170~295：整组以圆心列 x=233 居中，最宽的一格是「100%」
  （59px）+ 间距 8 + 图标 37 = 104px，x 只到 181~285，框再各留 10px 余量。
- 百分比按**墨迹**而不是行框和图标对齐：数字的墨迹只占行顶下方 7~24 那 17px，用
  `ascent/2` 居中会整体偏低 4px（图标看着比数字沉一截）。`textInkMid()` 取首末墨迹的中点，
  再把 `yTop` 反推成「墨迹中心 = 图标中心」。

### 蓝牙按需启动

| 时机 | 动作 |
|---|---|
| 开机 / 停在主页 | 完全不碰 BLE（协议栈都没 init，省 RAM 和电） |
| 第一次点进媒体页 | `AmsClient::begin()`：初始化协议栈 + 开始广播 |
| 之后每次点进媒体页 | `AmsClient::resume()`：重新广播（已绑定的 iPhone 几秒内自动连回） |
| 退回主页 | `AmsClient::suspend()`：停广播 → 断虚拟 GATT 连接 → 断物理链路，`onDisconnect` 里看到挂起标志就不再广播 |
| 主页期间 | `loop()` 里不跑 `ams.loop()`，AMS 状态机整段停转 |

- 目的：主页不会一开机就去连 iPhone，也不会在你只想看看主页/待机时占着蓝牙。
- 回媒体页能不能自动连回来，取决于 iOS 对「广播里索取 AMS」的外设的自动重连行为
  （已绑定 + Service Solicitation，正常几秒内连回）。实机上如果发现停广播后再也不自动连，
  就得在 iPhone「设置 → 蓝牙」里点一下 `Orbis`，或者改成「主页里保留链路、只停订阅」的方案。
- 取舍：`suspend()` 只停广播 + 断开，**协议栈仍保持初始化**（反复 `BLEDevice::deinit()` / `init()`
  容易踩到 Bluedroid 的内存和绑定恢复问题，收益不大）。真要彻底断电，可以在 `suspend()` 里接
  `esp_bt_controller_disable()`，那就需要重新测试绑定恢复流程。

### 布局（圆心 233,233，常量在 `src/home_face.cpp` 顶部）

| 内容 | 位置 | 字体 / 样式 |
|---|---|---|
| 电量图标 + 百分比（顶部居中） | 图标中心 y=72，整组以 x=233 居中 | FONT_BODY 22px，平时和品牌字同灰 |
| 品牌字「Orbis」 | y=100 | FONT_BODY 22px，次级灰 |
| 功能图标（圆形底 + 强调色图标） | 中心 (233, 214)，横向摊开 | 三个功能时 r=58、间距 134 |
| 功能名 | y=296 | FONT_TITLE 30px |
| 一句话说明 | y=336 | FONT_BODY 22px，次级灰，**最多 5 个字** |
| 底部提示「轻触图标进入」 | y=396 | FONT_BODY 22px，更次一级灰 |

- **主页不画外圈**：AMOLED 上黑色就是不发光，屏幕那条物理圆边本身就是边界；
  少画一条 r≈227 的灰环，黑底也更彻底（媒体页仍有它自己的环，那圈是进度环的底）。
- 图标按 `APPS[]` 的条数自动横向摊开，文字各自跟图标居中。
- **图标尺寸随条数收放**：两个功能时 `TILE_R = 76 / TILE_GAP = 168`（原来那版的大图标）；
  三个功能收到 `58 / 134`。不收会出事 —— 一排三格摊开后最外侧的说明文字，
  左缘落在 x≈44，而 y≈364 那行屏幕的可用半宽只剩约 192px（x 从 41 起），
  六字说明（132px 宽）会被圆屏的弧削掉第一笔。所以三个功能的说明都压到 4~5 个字。
- 命中半径比图标大 12px（`TILE_HIT_PAD`），圆屏上用拇指点不容易点空。
- `tick()` 默认什么都不做：只有 `invalidate()`（切进来 / 息屏唤醒）或电池状态 / 充电动画需要时才画；
  不持有 `AmsClient`，所以主页期间 CPU 基本只有 10~20ms 一次的按键和触摸轮询。

### 加一个新功能（三步）

1. `src/apps.h` 加枚举值（`APP_xxx`）；
2. `src/home_face.cpp` 的 `APPS[]` 加一行：`{APP_xxx, "名字", "一句话说明", 图标枚举, scale}`，
   新图标在 `drawTileIcon()` 里加一个 `case`（`ui_draw.h` 里有现成的圆/三角/描边可用）；
3. `src/main.cpp` 里 `begin()` 一下新的 Face，并在 `enterApp()` / `tickActive()` / `invalidateActive()`
   三个 `switch` 里加分支，然后在 `pollTouch()` 里把触摸转给它。

`main.cpp` 只做路由：`currentApp`（`AppId`）+ `enterApp()` 切页，切页时会**立刻**补画一帧
（否则屏幕会停在上一页几十毫秒）；息屏时不 tick，点亮前先 `invalidate()` 再补一帧，和以前一样。

### BOOT 键

- 接 GPIO0（`BOOT_BTN`，按下拉低、内部上拉），`pollBootButton()` 每 10ms 轮询一次。
- 只认**短按**：按住 ≥25ms（滤抖动）、松开时总时长 ≤900ms 算一次单击，另外 180ms 内不重复响应。
  长按没有绑定动作，留给以后做配网/复位。
- 单击行为：功能页 → 主页；已经在主页 → 什么都不做；屏幕黑着 → 只唤醒（避免「按一下却换到了看不见的页」）。
- GPIO0 是 strapping 引脚，**开机瞬间**按住会进下载模式，这是硬件行为，程序里改不了；
  运行期才把它当普通输入。

### PWR 键

- 接 AXP2101 的 PWRKEY，`pollPowerKey()` 每 20ms 读一次 `IRQ_ST1`（`0x49`），读后写回清中断。
- **双击**（两击间隔 ≤ `PWR_DOUBLE_CLICK_MS`，550ms）切换息屏 / 亮屏；**单击不响应**。
  之所以要双击：AXP2101 的**长按关机是硬件行为**（约 6s 直接切电，程序里拦不住），
  以前单击就息屏，和「想关机却先黑屏」的观感冲突。
- 只数**按下边沿**（`IRQ_ST1` bit0），一次单击的按下/松开两个边沿只算一次；
  `PWR_CLICK_GUARD_MS`（30ms）防止同一次按下被重复上报。
- **长按关机不需要代码**：按住超过 `OFFLEVEL` 时由 AXP2101 自己切电（`REG 0x27[3:2]`，
  1000/01=6s(默认)/10=8s/11=10s，见 datasheet 7.5.4.3），整机掉电、串口没有任何打印，
  跟拔电池现象一样。`initPmu()` 没动过 `0x27`，所以现在就是**默认 6s**。
  想改时长就写 `REG 0x27` 这两位；想「立即关机」则由软件写 `REG 0x10 bit0 = 1`。
  （另有 16s 超长按强切，由 `REG 0x10 bit2` 控制，默认关闭。）
- 息屏是**两级**的：先 `setBrightness(0)` 变黑，再 `displayOff()` 发 DISPOFF + SLPIN（`0x28`/`0x10`），
  面板从正常扫描掉到待机。只关亮度不够 —— AMOLED 黑屏时像素不发光，但驱动 IC、QSPI 和
  DC-DC 照常工作，还能白吃好几 mA。
- 亮屏要先把 SLPIN 打回默认的几个寄存器补回去（`0xC4`=QSPI、`0x3A`=16bit、`0x53`/`0x63`），
  再 `invalidate()` + 补一帧，最后才恢复亮度，否则唤醒后是花屏或全黑。
- 息屏后 CPU 也跟着进 **light sleep**（详见下面「息屏省电」一节）：触摸/BOOT 按下拉低即醒，
  PWR 双击靠 100ms 定时器醒来读 `IRQ_ST1` 结算。
- 状态里没有「待机超时自动息屏」，只有明确的双击才会黑屏。

### 息屏省电（light sleep）

息屏后 `loop()` 走 `canLightSleep()` → `lightSleepTick()`，屏幕 SLPIN 之外再让 CPU 睡下去：

| 场景 | 屏 | CPU | 说明 |
|---|---|---|---|
| 主页 / 设置 / Bloub 息屏，电池供电 | SLPIN | light sleep，100ms 一拍 | 真正要省电的场景 |
| 媒体页息屏 | SLPIN | 不睡 | BLE 链路在 light sleep 里必断，息屏听歌就废了 |
| 息屏但插着 USB | SLPIN | 不睡 | `Serial` 走 USB-CDC，USB PHY 断电会让串口掉线重连 |

唤醒源有三条，任何一条都能把屏幕叫回来：

- **TP_INT（GPIO11）**、**BOOT（GPIO0）**：两者都是「按下拉低」，配成 `GPIO_INTR_LOW_LEVEL` 直接唤醒；
- **100ms 定时器**：PWR 键接在 AXP2101 的 PWRKEY 上，IRQ 没有引脚接到 ESP32，只能定时醒来读
  `IRQ_ST1`。IRQ 是锁存的不会漏边沿，但两次「按下」锁存的是同一个 bit，醒来太晚会把快速双击
  合并成单击 —— 所以节拍取 100ms。

三个容易踩的点：

- **PSRAM 必须保持供电**：canvas 的 434KB framebuffer 在 8MB OPI PSRAM 上，light sleep 默认断
  VDD_SDIO，PSRAM 没电也不刷新，唤醒后访问它就是野指针（不是「内容旧了」，是内存本身不可用）。
  进睡前 `esp_sleep_pd_config(ESP_PD_DOMAIN_VDDSDIO, ESP_PD_OPTION_ON)` 让它进 self-refresh，
  代价约 0.5~1mA。
- **定时器醒来是兜底**：即使触摸芯片的 INT 行为不如预期，每拍也会补一次 `pollTouch()` /
  `pollBootButton()`，最多迟 100ms，不会「叫不醒」。
- **实测**：拿 USB 电流表看息屏电流（电池供电、拔掉 USB，否则走的是「不睡」那条分支）。
  如果唤醒后花屏或崩在 PSRAM 上，把 `main.cpp` 的 `LIGHT_SLEEP_ENABLE` 改成 0 即可退回
  「只睡屏」的版本，功能不受影响。

## 设置页

![设置页](docs/settings.png)

主页第三个图标进来（齿轮）。目前只有一项：**屏幕亮度**。

### 操作

| 动作 | 结果 |
|---|---|
| 在滑块横带上按下 | 旋钮立刻吸到手指的横坐标，面板当场改亮度 |
| 按住左右拖 | 实时跟随（只跟横坐标，手指上下飘不影响数值） |
| 松手 | 把亮度写进 NVS（`orbis/bright`），重启后还是这个值 |
| 单击 BOOT | 回主页（和别的功能页一样） |

### 亮度模型

- 范围 **20~255**：AMOLED 写 0 就是全黑，真调到 0 之后连设置页自己都看不见、调不回来，
  所以下限锁在 20。百分比按 `brightness*100/255` 显示，最低那档写的是「8%」。
- 默认值取 `CLOCK_BRIGHTNESS`（170），**只在 NVS 里还没存过**的时候用；之后每次开机先读 NVS。
- 息屏唤醒恢复的也是这里的值（`main.cpp` 的 `screenWake()` 调 `settings.brightness()`），
  不再是编译期常量 —— 否则调暗以后双击 PWR 亮屏会突然跳回 170。
- 只在**松手**时落盘：拖动时每秒几十次触点，一次一写会把 flash 写坏。

### 布局（圆心 233,233，常量在 `src/settings_face.cpp` 顶部）

| 内容 | 位置 | 字体 / 样式 |
|---|---|---|
| 标题「设置」 | y=66 | FONT_TITLE 30px |
| 亮度百分比 | y=124 | FONT_TITLE 30px，主文字色 |
| 太阳（随亮度变大变亮） | 中心 (233,196)，r=17~34 | 强调色 `dim565` 从 t=5 到 t=16 |
| 滑块 | 轨道 y=276、x=136~330（半高 5 的胶囊），旋钮 r=15 | 已填充段强调色，旋钮近白 |
| 轨道两端小太阳 | x=100 / 366，r=9 / 13 | 左暗右亮，暗示「往右更亮」 |
| 「拖动滑块调节亮度」/「单击 BOOT 返回」 | y=338 / 380 | FONT_BODY 22px，两档灰 |

- 拖动时只重画三块脏区（数字 96×39、太阳 78×75、滑块 292×49），各自推一次，合计约 48KB；
  整屏 flush 是 434KB ≈ 40ms，拖动会明显发涩。
- 三块脏区必须互不重叠（数字底边 160 / 太阳 162~236 / 滑块顶边 252），
  否则后画的那块会把前一块的边缘擦掉。
- **脏区的左边界和宽度都必须是偶数**（QSPI 按 16bit 打包像素）：奇起点 / 奇宽的窗口会整体差
  半个像素，而每行起点依赖上一行结束位置，误差逐行累加 —— 第一版太阳块写成 x=195 / 宽 77，
  实机上整颗太阳被拉成一道斜条。`flushBox()` 里现在有 `x0 &= ~1; x1 |= 1` 的兜底对齐
  （媒体页的 `flushRect()` 同样处理）。
- 滑块的可点区域是一条 ±34px 的横带（`TRACK_HIT_V`），不是 10px 的轨道本身 ——
  圆屏上拇指很难正好落在细条上。
- 太阳的光线是 8 个三角形（`fillTriangleAA`）：`ui_draw.h` 里只有竖立胶囊，
  绕一圈的光线只能自己摆三角形。
- `main.cpp` 的 `pollTouch()` 因此比原来多两条路径：按住不放时把坐标喂给
  `settings.onTouchMove()`，松手时调 `settings.onTouchRelease()`（别的页面仍然只在按下那一帧响应）。

## 媒体页

![播放界面](docs/media_face_aa_playing.png)

> 预览图由 `tools/preview_face.py` 按设备同一套算法（2bpp 解码 + 1/16 覆盖率混合 + RGB565 帧缓冲）渲染，
> 用于在没有硬件时核对布局与抗锯齿效果。

### 布局（圆心 233,233，常量都在 `src/media_face.cpp` 顶部）

> 进媒体页的瞬间由 `enterApp(APP_MEDIA)` 起蓝牙（首次 `begin()`、之后 `resume()`），
> 页面第一帧就是「等待 iPhone 连接」，不需要额外的加载态。

| 内容 | 位置 | 字体 |
|---|---|---|
| 进度环 | r=224–230（6px 带宽，0° 在 12 点、顺时针） | — |
| 状态行（连接状态 / 播放器名） | y=78，左侧带 4px 状态圆点 | FONT_BODY 22px |
| 歌名（最多两行，超出用 …） | y=126 / 162（单行时 138） | FONT_TITLE 30px |
| 歌手 / 专辑（超宽自动截断） | y=208 / 240 | FONT_BODY 22px |
| 三个圆形按钮 | y=352，x=132 / 233 / 334，r=37 / 42 / 37 | — |
| 已播/总时长 | y=408 | FONT_BODY 22px |
| 配对码 | y=168（墨迹 184–225） | FONT_NUM 52px |

重绘策略：只有布局/文案真的变化（换歌、暂停、连接状态、按键高亮）才整帧重绘一次；
播放过程中按固定 30fps 做**局部刷新**——进度环只补「旧弧尖→新弧尖」那一小块、
时间文字只在秒变化时重画、滚动文字带各自推自己那一条，不再整屏 `flush()`
（整帧 434KB 搬一次就是几十毫秒，那正是卡顿的来源）。息屏时不 tick，点亮前先补一帧。

### 渲染管线（重要）

**为什么要自己写抗锯齿**：Arduino_GFX 的 `drawCircle` / `fillCircle` / `fillTriangle` 都是 Bresenham
硬边，自带字体只有 ASCII、`setTextSize(n)` 是整数倍放大的方块字；在 466px 的 AMOLED 上锯齿非常明显。

1. **文字 = 2bpp 灰阶点阵 + 逐像素 alpha 混合**
   - `tools/gen_font.py` 用 FreeType（`PIL.ImageFont` + 微软雅黑，缺字回退 Yu Gothic / MS Gothic）
     渲染灰阶，量化成 **4 级覆盖度**（0/1/2/3），每像素 2 bit、**4 像素/字节、MSB 在左**、行按字节对齐；
     字形是「紧贴墨迹」的裁剪图 + 相对行顶的偏移（`xoff/yoff`）+ 前进宽度 `adv`。
   - 运行时在 `cjkFind()` 二分查找（`glyphs` 按码位升序），`drawGlyph()` 解码 2bpp 后按覆盖度混合：
     `COVERAGE = {0, 5, 11, 16}`（1/16 单位），`blend565()` 用 `(src&0xF81F)*cov + (dst&0xF81F)*inv >> 4`
     一次算完 R/B，再单独算 G，5/6/5 字段之间有足够空位不会进位。
   - **为什么不用 4bpp**：4bpp 位图会是 1-bit 的 4 倍（约 7MB），固件涨到 ~8.4MB，
     超出 `default_16MB.csv` 的 6.4MB app 分区；2bpp（3.5MB 位图，固件约 4.9MB）刚好够。
     真要 4bpp 就得换单 app 分区表并放弃 OTA。
   - 绘制目标用 `CjkSurface`（canvas 的 RGB565 framebuffer + w/h，可选的 `gfx` 退化路径），
     因为 alpha 混合必须直接读写像素，走不了 Arduino_GFX 的 API。`_surf.fb` 只在
     **canvas rotation == 0** 时有效（帧缓冲才是连续 RGB565），`MediaFace::begin()` 里做了判断。

2. **几何 = 覆盖率抗锯齿**（`src/ui_draw.h`，全部用同一个 `cjkBlendPixel()` 混合；主页和媒体页共用）
   - `coverage(d)`：把「到边缘的距离」映射成 0–16 的 1/16 覆盖率，`d>=0.5` 直接覆盖、`d<=-0.5` 跳过。
   - `fillCircleAA` / `strokeCircleAA`：圆形按半径距离算覆盖率；细环用 `width=1.0`。
   - `fillCapsuleAA`：竖立的胶囊（两端半圆 + 中间直边），主页 Bloub 图标的竖瞳用它。
   - `fillRoundRectAA` / `strokeRoundRectAA`：圆角矩形（SDF 取「内部为正」，和上面几个函数口径一致），
     主页顶部的电池图标用它 —— 描边直接算「外轮廓 / 内轮廓两条距离取小」，
     比「填一块再拿底色掏洞」干净，四角不会漏出描边色的毛刺。
   - `fillTriangleAA`：三条有向边的距离取最小值（`edgeDist`），对角线自然获得抗锯齿。
   - `fillRect` / `drawCentered` / `drawNoteIcon`：铺底色、居中一行字、音符图标（主页媒体图标与媒体页空状态同一份）。
   - `paintRingRect` + `ringSpanC`（在 `media_face.cpp`，进度环专用）：**按行先算环带 x 区间**
     （外圈 `xo`、内圈 `xi`，`xi==0` 时整行只画一次避免中心像素重复混合），只遍历环带内约 8.6k 像素，
     不是整圆 bbox 21 万像素；进度弧的弧尖按「弧长像素」算覆盖率
     （`coverage(dist * (deg - ang) * DEG2RAD)`），所以不再按 `atan2f` 硬切角度，弧尖走动是亚像素平滑的。
   - 增量刷新时只给 `paintRingRect` 一个包围盒（`wedgeBBox` 由脏角度算出来），帧内成本约几百像素。
   - 帧成本：整帧填充 + 环 ~8.6k px + 圆形/三角形 ~25k px + 文字 ~6k px，只在换歌等时机做一次。

### 改字体 / 改字号

```bash
pip install pillow fonttools numpy
python tools/gen_font.py          # 重新生成 src/font_*.cpp（约 19MB 源码，编译会慢一些）
```

- 字号、字重、字符集都改脚本里的 `jobs` / `build_charset()`；改完要同步改 `media_face.cpp`
  顶部的布局常量（`ARTIST_Y` / `ALBUM_Y` / `TIME_Y` 等按 ascent 变化微调）。
- `FONT_*` 的 `lineHeight/ascent` 由脚本按 `getmetrics()` 自动写入；`ascent` 也被
  `drawHeader()` 用来算状态圆点的垂直居中。
- 旧版 1-bit 的 `src/font_body_20.cpp` 已删除，别再引用。

### 不开硬件验证版面

`tools/preview_face.py` 会解析 `src/font_*.cpp` 的 2bpp 数据，并按 `media_face.cpp` 同一套
覆盖率抗锯齿 / RGB565 混合算法渲染 PNG，改完字体或布局常量先跑一次，比烧板子快得多：

```bash
python tools/preview_face.py                    # 输出到 .screenshots/
python tools/preview_face.py --out docs         # 输出到 docs/（README 用的预览图就是这样来的）
python tools/preview_face.py --title 想你的夜 --artist 周杰伦 --progress 0.3
```

产出的 `media_face_aa_playing.png` / `_pairing.png` / `_idle.png` 对应播放中、配对、空闲三个状态。
脚本里的布局常量和 `media_face.cpp` 是两份拷贝，改布局时两边都要同步（否则预览会骗人）。

主页用另一支脚本（纯标准库，机器上没装 numpy / Pillow 也能跑，PNG 是手写的）：

```bash
python tools/preview_home.py                    # 输出到 .screenshots/media_home.png
python tools/preview_home.py --out docs         # README 里的主页图
python tools/preview_home.py --name home_draft  # 换一个输出文件名，方便对比两版布局
python tools/preview_home.py --batt 46:chg      # 顶部画成「充电中 46%」
                                                # 另有 100:full（插电已充满）/ 8（低电量）/ off（没接电池）
```

它里面的常量和 `home_face.cpp` 同样是两份拷贝（`BRAND_Y` / `TILE_Y` / `TILE_R` / `TILE_GAP` /
`NAME_Y` / `DESC_Y` / `HINT_Y` / `BATT_*`，以及 `APPS[]` 的图标类型和 scale），改主页布局时两边一起改。

设置页也有自己的预览脚本（直接 import `preview_home.py` 的渲染原语，不再抄一份几何算法）：

```bash
python tools/preview_settings.py                     # 输出到 .screenshots/settings.png
python tools/preview_settings.py --out docs          # README 里的设置页图
python tools/preview_settings.py --brightness 20     # 亮度下限那档（太阳最小最暗）
python tools/preview_settings.py --brightness 255    # 最亮那档（太阳最大最亮）
```

> 主页不画外圈之后，预览图里圆屏外那一圈深灰（`COL_BEZEL`）是**脚本自己补的**，
> 只为让人看出「这是块圆屏」；设备上那里不发光，什么都没有。

## AMS（Apple Media Service）要点

代码在 `src/ams_client.h/.cpp`，和 Moddable / MusicStation 的做法一致：

- **生命周期**：`begin()` / `suspend()` / `resume()` 三个入口，只在进媒体页时才拉起蓝牙
  （详见上面「蓝牙按需启动」）。`suspend()` 之后 `loop()` 直接返回，AMS 状态机完全停转。
- **角色是「外设 + GATT Client」两头**：ESP32 先作 BLE 外设广播，并在广播数据里塞
  128-bit **Service Solicitation**（`ESP_BLE_AD_TYPE_128SOL_SRV_UUID` + AMS UUID），iPhone 才会
  把它识别成媒体遥控器并**主动发起连接和配对**；加密完成后，ESP32 再以 GATT Client 身份在
  同一条物理链路上 `esp_ble_gattc_open`（对已有 ACL 只建虚拟连接）去发现 iPhone 的 AMS 服务。
- UUID：Service `89D3502B-0F36-433A-8EF4-C502AD55F8DC`，
  Entity Update `2F7CABCE-808D-411F-9A0C-BB92BA96C102`，
  Remote Command `9B3C81D8-57B1-4A8A-B8DF-0E56F7CA51C2`。
- 配对参数：`ESP_LE_AUTH_REQ_SC_MITM_BOND` + `ESP_IO_CAP_OUT`（显示配对码，`FONT_NUM` 就是显示它），
  密钥 16 字节，绑定信息存 NVS，重连不需要重新配对。
- 通知格式：`[EntityID][AttributeID][Flags][UTF-8 Value…]`
  - Entity：0=Player / 1=Queue / 2=Track
  - Player 属性：0=Name / 1=PlaybackInfo（`state,rate,elapsed` 逗号分隔）/ 2=Volume（0–1 浮点，代码里换成 0–100）
  - Track 属性：0=Artist / 1=Album / 2=Title / 3=Duration
- 控制命令走 Remote Command 的写特征值：0=Play / 1=Pause / 2=Toggle / 3=Next / 4=Prev。
- **进度条不靠 iPhone 每秒推送**：收到 PlaybackInfo 时记下 `elapsed` 和本地毫秒时刻，
  UI 用 `AmsClient::elapsedNow()` 按 `rate` 外推；`tick()` 只对歌名/歌手/专辑/播放状态等
  做指纹比对（`elapsed` 不参与），内容没变时走局部刷新，不再为了走进度条整屏重绘。
- 断连后自动回到广播状态（日志 `[AMS] disconnected, resume advertising`），等待下次连接。

## Bloub（会眨眼的小墨点）

![Bloub 状态总览](docs/bloub_board.png)

形象来自 [jeremy-prt/bloub](https://github.com/jeremy-prt/bloub)（MIT）：**一个填充的团块 + 两只
眼睛**，没有别的。原版是网页上的 SVG，这里按同一套测量数据在圆屏上重画了一遍。

### 两套东西：表情 / 动画

原项目里有**两件互不相干的事**，这里照同样的分法，别混：

- **表情（16 张）**：**只靠眼睛**。头的朝向、两眼间距、胶囊的宽高、每只眼**自己**的倾斜角、
  睁开程度。身体一个像素都不画 —— 所以纯黑屏幕上天然成立，只有眼睛在发光。
- **动画（9 个）**：身体在变形（蛋形 / 六边形 / 三个点 / 小球 / 三角 + 轨道环），
  眼睛跟着身体走。每个动画带自己从视频里量出来的脸，**不套表情**（原版也只让待机套表情）。

![16 张表情](docs/bloub_expressions.png)

### 操作

| 动作 | 结果 |
|---|---|
| 进入页面 | 从待机开始：随机一张表情 + 眨眼（1.9~4.6s 一次，偶尔双眨）+ 视线漂移 |
| 待机时 | 每 6~14s **自动换一张**表情（不会连着两张一样），过渡 0.75s |
| 轻触屏幕任意位置 | 演一个动画，做完回待机，**表情不变** |
| 单击 BOOT | 回主页 |

动画顺序（固定，不用随机，行为可复现）：
眨眼 → 瞪大眼 → 张望 → 通知（蓝点）→ 轨道（彩色环）。

蛋形 / 六边形 / 思考三点 / 休眠小球这四个动画的**内容就是轮廓本身**，在纯黑底上看不见，
所以默认跳过（见下面的 `COL_INK`）；把身体改成非黑就会自动加回轮换里。

### 表情表（`src/bloub_data.h` 的 `BLOUB_EXPRESSIONS`）

| 表情 | 关键参数 | 表情 | 关键参数 |
|---|---|---|---|
| `neutre` 中性 | 基准 | `effraye` 惊吓 | 大眼 0.4×0.6，间距拉到 20.5° |
| `attentif` 专注 | 略大略前倾 | `mefiant` 狐疑 | 大小眼 0.4 / 0.15 |
| `surpris` 惊讶 | 圆眼 0.45×0.47 | `confus` 困惑 | 倾斜 **−18 / +14**，大小眼 |
| `excite` 兴奋 | 倾斜 **−10 / +10** | `curieux` 好奇 | 倾斜 **−8 / −8**（同侧）+ 歪头 15° |
| `heureux` 开心 | 眯成弧，倾斜 **+14 / −14** | `fier` 得意 | 横缝，倾斜 **+18 / −18** |
| `hilare` 大笑 | 更扁，倾斜 **+20 / −20** | `timide` 害羞 | 眼小 0.17×0.3、低头、间距收窄 |
| `colere` 生气 | 倾斜 **+30 / −30**（上端向中间收） | `blase` 无聊 | 横缝 0.3×0.12，视线瞥向 −22° |
| `triste` 难过 | 倾斜 **−28 / +28**（上端向外撇） | `somnolent` 困 | `open 0.42` 半闭，不用倾斜 |

**`tilt` 是本地以前缺的那根杠杆**（`BloubEyeCfg::tilt`）。没有它，两只眼睛只能被头的
`roll` 甩向同一侧；而生气要「上端向中间收拢」、难过要「上端向外撇开」，是**镜像**的，
单靠 `roll` 永远做不出来。它作用在球面切平面**之后**：绕视线轴把 `(er, down)` 这对基向量转一下。

### 和原版的三处差别（都是有意的）

1. **整屏铺满 + 纯黑**：团块半径 = 屏幕半径 233px，而且**团块的颜色就是 0**。
   AMOLED 逐像素自发光，写 `0x0000` 就是三个子像素全灭 —— 不发光、不耗电，
   也不需要任何开关。所以屏幕上看不到轮廓，只有眼睛（和装饰）在亮。
2. **白眼睛**：原版是黑身体上挖出来的洞（洞里透纸色）。现在背景是黑的，洞里透出来什么都没有，
   所以直接把眼睛画白；透视、倾斜、眨眼压扁这些还是原版那套球面投影算出来的。
3. **表情自动轮换 + 动画按住戳**，没搬原版那个时间线编辑器。

> 想看得见轮廓（暗处能看出蛋形、六边形、思考的三个点）就把 `bloub_face.cpp` 里的
> `COL_INK` 从 `UI_RGB565(0,0,0)` 改成 `UI_RGB565(10,10,12)`：轮廓渲染、眼睛按轮廓裁剪、
> 那四个状态都会自动回来（`BODY_VISIBLE` 就是这条开关）。

### 渲染（`src/bloub_face.cpp`）

- **姿势是时间的纯函数**：`pose(t)` 没有任何跨帧状态，所以切页回来、息屏唤醒、
  连点几下都不会留下中途姿态。形变 = 两个姿势之间半径线性插值 + 指数 ease-out。
- **轮廓**：64 个角度上的半径（`src/bloub_data.h`，原版从参考视频逐帧量出来的），
  按 Catmull-Rom 细分成 256 点多边形，扫描线填充：每条像素行 4 条子采样线
  → 纵向 4 级覆盖率、横向解析覆盖率，和 `ui_draw.h` 同一套 1/16 口径。
- **眼睛**：球面切平面上的椭圆投影（头一偏，外侧那只就自然变窄变小，不是贴图），
  眨眼是屏幕纵向压扁；按轮廓逐行裁剪，身体缩成蛋形/六边形/三角时自动被剪掉。
- **轨道环**：3D 圆的投影，`z<0` 的半圈先画、被身体盖住，才有「绕着转」的立体感。
- **脏矩形**：身体不发光时没有轮廓要维护，整屏只在进入页面 / 息屏唤醒时清一次；
  之后每帧只把上一帧的眼睛（和轨道环）用黑擦掉、画新的，再推那一小块 ——
  待机每帧只动几百 KB 里的几十 KB，30fps 很轻松（`FRAME_MS` 限流）。
- **眼睛不出屏**：视线甩太狠时会把中心收进 `EYE_SAFE_R = 0.62` 个球半径内，
  否则眼睛会被屏幕边缘切出一道白边，看着像坏了。

### 不开硬件看效果

```bash
python tools/preview_bloub.py                           # 动画总览 → .screenshots/
python tools/preview_bloub.py --board expr             # 16 张表情总览（4x4）
python tools/preview_bloub.py --state idle --expr triste  # 单张表情大图
python tools/preview_bloub.py --state orbit --t 1.2    # 单个动画的单帧大图
python tools/preview_bloub.py --out docs               # README 用图
```

脚本和固件**共用** `src/bloub_data.h` 里的轮廓/轨道环数据（不再有「两份拷贝」的坑），
渲染算法也是同一套，改完 `bloub_face.cpp` 先跑它看效果，比烧板子快。

## 旧表盘（`src/clock_face.cpp`，当前未接线）

![表盘预览](docs/clock_preview.png)

- 结构（圆心 233,233）：外圈 r=231 → 秒进度环 219–226 → 60 个刻度点 r=208（每 5 分钟放大）→ 1–12 小时数字 r=186（size 4，24×32 点阵，数字 6 的位置留给日期）。
- 指针：时针 130px / 分针 178px / 秒针 200px（带 30px 尾巴），根部 11px 轴心。
- 底部（6 点位置）显示 `WED 11-25`（星期 + 月-日）。
- **颜色即状态**：秒针与秒环为**青色**= 已 NTP 校时；**琥珀色**= 没连上网，当前用的是编译时间。
- 渲染方式：**PSRAM 离屏画布（466×466×2 = 434KB）+ 每秒整帧重绘 + 一次 flush**。
  - 为什么不用「擦旧指针再画新指针」：那样指针必须短于所有静态元素（否则擦除会擦掉刻度/数字），指针只能做到半径的 40%，实机上看着「缩在中间」。
  - 整帧推送避免了中间态闪烁；实测一帧约 **49ms**（含 434KB QSPI 写入），1Hz 完全够用。
  - PSRAM 分配失败时自动退回直绘模式（会轻微闪），日志会打印 `canvas alloc FAILED`。

## 整屏旋转（仅旧表盘用到）

`include/config.h` 里的 `CLOCK_ROTATE_DEG`（度，顺时针为正）可让整个画面旋转任意角度，**当前默认 0（关闭）**，
媒体页不使用这个开关（`MediaFace` 始终 rotation 0，抗锯齿混合直接依赖连续帧缓冲）。

- 屏幕控制器的 `MADCTL` 只能整 90° 转（`setRotation(0~3)`），45° 这类角度只能在像素层做：
  画布画完后，对每个目标像素反算源坐标（`R(-θ)`，Q16.16 定点递减），最近邻取样到第二块 PSRAM 缓冲，再整帧推屏。
- 旋转围绕屏幕中心，表盘本身是个圆（内容都在 r≈231 以内），所以转任意角度都不会被裁掉。
- 取样是最近邻，45° 下细线（1px 外圈、2px 秒环）会有轻微锯齿；数字是 4 倍放大的点阵，转后仍然清晰。
- 设 `CLOCK_ROTATE_DEG 0` 即回到不旋转的直推路径（省一块 434KB 缓冲和一个像素循环）。

![旋转 45° 预览](docs/clock_preview_rot45.png)

## 已知取舍 / 下一步

- Flash 预算吃紧：字体位图已占 3.5MB / 6.4MB app 分区（固件约 4.9MB）。再往上堆内容前，
  先考虑换单 app 分区表（`board_build.partitions`）或缩减 `gen_font.py` 的字符集。
- 亮度可以在设置页里调（20~255，存 NVS，重启保持），但**只有这一项设置**；对比度还没动，
  面板支持 `gfx->setContrast(CO5300_LowContrast~HighContrast)`
  （WCE 寄存器，提升对比度，深色背景上文字更利），需要时在 `initDisplay()` 里加一行。
- 息屏已经做了两级省电：面板 SLPIN + CPU light sleep（见「息屏省电」一节）。还没做的：
  息屏时把 BLE 协议栈 `deinit()`、触摸芯片进低功耗扫描（`0xD10F`）—— 后者要注意
  SensorLib 的 `touch.sleep()` 会把 IRQ/RST 改成 open-drain，之后就再也唤不醒了，
  只能自己发低功耗扫描命令。抬腕亮屏同理，得先接 QMI8658。
- 电量指示只在主页。媒体页 / Bloub 页没有电池图标 —— 那两页是全屏绘制 + 自己的局部刷新节奏，
  加图标要各自维护一块脏区，暂时没做。另外 AXP2101 的 `0xA4` 电量计要**走完一次完整充放**
  才学得准，之前按电压插值兜底，所以新板子前几天的百分比只能当参考。
- 主页现在有「媒体」「Bloub」「设置」三个功能（`APPS[]` 三条，`TILE_GAP=134` 横向摊开）；
  再加第四个就得重新收尺寸（一排四格在 466px 圆屏上已经要塞到 r≈45、说明文字只剩 4 个字）。
  主页暂时不显示时间（固件里没有 RTC/NTP 数据源，以前表盘用的 WiFi 校时流程已经不在 `main.cpp` 里了）。
- BOOT 长按还没有绑定动作（例如进配网 / 恢复出厂），`pollBootButton()` 里 `held > 900` 的分支就是留的钩子。
- 回主页只做「停广播 + 断开」，BLE 协议栈仍保持初始化（省 RAM 的角度看不是最省的，但比反复
  `deinit()/init()` 稳）。真要彻底关射频，在 `AmsClient::suspend()` 里加 `esp_bt_controller_disable()`，
  然后重点回归绑定恢复与重连流程。
- 旧表盘（`clock_face.cpp`）没有接抗锯齿，也没有接入 `main.cpp`；如果以后要切表盘，
  直接复用 `ui_draw.h` 的 AA 几何 + `CjkSurface`。

## 工具链备注（踩过的坑）

- 平台用 `espressif32@6.8.0`（Arduino core 2.0.17），本机已有完整缓存；带字体源文件的首次全编会
  明显变慢（`font_title_30.cpp` 约 12MB、`font_body_22.cpp` 约 7MB），增量编译很快。
- **Arduino_GFX 必须锁 1.6.0**：1.6.1 起 `Arduino_ESP32SPI.h` 开始 include `esp32-hal-periman.h`，那是 Arduino core 3.x 才有的头文件，在 2.0.17 上必然报 `No such file or directory`。
- 若想用官方验证的 Arduino core 3.3.10 一系，把 `platform` 换成 pioarduino 分支（`.../releases/download/55.03.313/platform-espressif32.zip`），`lib_deps` 改回 `^1.6.9`。
- **core 2.0.17 没有 `MIN` / `MAX` 宏**（`Arduino.h` 里写明为避免和 C++ 冲突不定义 `min/max`），
  需要时用 `ui_draw.h` 里的 `ui::imin()/ui::imax()`；`RAD_TO_DEG` / `DEG_TO_RAD` 是有的。
- `Arduino_Canvas` 的帧缓冲是 **RGB565**，`getFramebuffer()` 拿到的指针只在 rotation 0 时可当作
  连续的 `w*h` 数组直接写；canvas 的 `flush()` 用 `draw16bitRGBBitmap` 推屏，字节序由驱动处理。
- 当前产物：Flash 约 **4.9MB / 6.4MB（app 分区）**，其中 2bpp 字体位图 3.53MB
  （标题 2.33MB + 正文 1.25MB + 配对码 3KB）+ 字形索引表约 0.3MB；PSRAM 里额外占 434KB 帧缓冲。


