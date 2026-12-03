#include "bloub_face.h"

#include <Arduino.h>
#include <esp_system.h>   // esp_random()：给自动切换的随机序列起种
#include <math.h>

#include "board_pins.h"
#include "screen.h"
#include "te_sync.h"
#include "ui_draw.h"

// ============================================================
// bloub 的渲染与动画
//
// 数据（轮廓 / 轨道环）在 bloub_data.h，是原版从参考视频里一帧帧量出来的；
// tools/preview_bloub.py 是同一套算法的离线参考实现，改这里之后跑一下预览。
//
// 每帧只做三件事：算一个姿势 → 画 → 推脏矩形。姿势是时间的纯函数，
// 所以「戳一下换状态」只是换了个函数，不需要任何回滚逻辑。
//
// 触发方式有两种：戳屏（按表逐个轮换，确定可复现）和待机自动切换（随机，
// 见 AUTO_* 常量）。两条路径都走 startReaction()，形变和眨眼的行为完全一致。
// ============================================================

// ---------------- 几何 ----------------
// 球半径 = 屏幕半径：团块占满整屏，屏幕边缘就是轮廓边缘
static const float BODY_R = 233.0f;
// 轨道环单独一个参考半径：跟着 233 会整个甩出屏幕
static const float ARC_R = 148.0f;
// 通知点往里收，否则 1.003 倍半径正好落在屏幕外
static const float NOTIF_K = 0.82f;
// 每条扫描线 4 个子采样 → 纵向 4 级覆盖率
static const int SUB = 4;

// ---------------- 配色 ----------------
// AMOLED 是逐像素自发光：写 0 就是三个子像素全灭，物理上不发光也不耗电，
// 不需要任何开关。所以背景直接给 0，让整块圆屏在暗处彻底消失。
static const uint16_t COL_BG = UI_RGB565(0, 0, 0);

// 团块的颜色。**给 0 = 身体不发光**：屏幕上看不到轮廓，只有眼睛和装饰在亮，
// 这就是「纯黑脸」的效果（也是最省电的）。想重新看见轮廓（蛋形、六边形、
// 思考的三个点、休眠小球都靠轮廓表达），把它改成 UI_RGB565(10, 10, 12)
// 即可 —— 本文件里所有轮廓渲染都按这个常量自动开关。
static const uint16_t COL_INK = UI_RGB565(0, 0, 0);

// 身体是不是「看得见」。看不见时：不画轮廓、不拿轮廓裁眼睛、
// 也不轮换那些只靠轮廓表达的状态。
static const bool BODY_VISIBLE = (COL_INK != COL_BG);
static const uint16_t COL_EYE = UI_RGB565(255, 255, 255);
static const uint16_t COL_NOTIF = UI_RGB565(0x24, 0x96, 0xe8); // 原版量出来的蓝

// ---------------- 脸（face.ts，全是测量值）----------------
static const float EYE_SPLIT = 15.46f;
static const float EYE_W = 0.186f;
static const float EYE_H = 0.412f;
static const float REST_YAW = 28.49f;
static const float REST_PITCH = 28.62f;
static const float REST_ROLL = -13.0f;

// ---------------- 装饰（decor.ts）----------------
static const float DOT_X[3] = {-0.557f, -0.013f, 0.532f};
static const float DOT_R = 0.165f;
static const float DOT_PEAK = 1.25f;

static const float NOTIF_ANGLE = -42.0f;
static const float NOTIF_DIST = 1.003f;
static const float NOTIF_R = 0.15f;
static const float NOTIF_POP = 1.14f;
static const float NOTIF_MARGIN = 0.054f;

static const float TAU = 6.28318531f;
static const float DEG = 0.01745329f;

// 帧节拍：一帧跨几个面板帧。1 = 60fps（面板原生），2 = 30fps。
//
// 只推眼睛那一小块时一帧连绘制带推屏才 3~6ms，60fps 完全跑得动；眼睛是跟着
// 视线漂移慢慢动的，60fps 和 30fps 的差别一眼就能看出来（30fps 像在「一格一格
// 挪」）。想省电改成 2，撕裂不会回来 —— 每帧照样卡在帧首，只是隔一帧推一次。
static const uint32_t FRAME_DIV = 1;

// TE 不可用时的兜底节流（保守取 30fps）。正常路径根本走不到这里：
// 真实节拍是「等 FRAME_DIV 个 TE 边沿」，见 tick()。
static const uint32_t FRAME_MS = 33;

// ---------------- 待机自动切换 ----------------
// 待机够久就自己换个反应，间隔在这里调（秒）。太短显得焦躁、太长就不像活的：
// 3~7s 的空档 + 反应本身 1.3~3.4s，整体 4~10s 动一次，是「桌面小东西」的节奏。
static const float AUTO_IDLE_MIN = 3.0f;
static const float AUTO_IDLE_MAX = 7.0f;
// 刚进页面（或息屏唤醒）时多等一会儿：一进去就动，像是被吓了一跳
static const float AUTO_FIRST_MIN = 4.0f;
static const float AUTO_FIRST_MAX = 9.0f;
static const bool AUTO_SWITCH = true;   // 关掉就退回「只响应戳屏」

// ---------------- 表情自动轮换 ----------------
// 表情是「心情」不是「动作」，节奏该比动画慢一个数量级：动画 4~10s 动一次，
// 换表情 6~14s 一次。再快就显得急躁，像在抽搐而不是在「有情绪」。
static const float EXPR_IDLE_MIN = 6.0f;
static const float EXPR_IDLE_MAX = 14.0f;
// 两张表情之间滑过去的时间。比动画的形变（0.3~0.55s）略长：眼睛的形状
// 变化幅度大（0.186 → 0.45 的圆眼），走太快会像闪了一下。
static const float EXPR_BLEND = 0.75f;

// 想确认一帧到底花在哪：改成 1，串口每 30 帧打一行 avg / max（微秒）
#define BLOUB_PROFILE 0

// 眼睛中心离屏幕圆心最远多少（单位：球半径）。超过就整张脸等比往回收，
// 否则快速甩视线时眼睛会被屏幕边缘切出一道白边，看着像坏了。
static const float EYE_SAFE_R = 0.62f;

// 推屏不再需要暂存缓冲：flushRect() 直接对着 framebuffer 逐行写总线
// （一次设窗 + 连续 writePixels），所以这里既没有 _stageBuf 也没有 340x300 的
// PSRAM 常驻，更不用每帧 memcpy 一遍脏区。

// ============================================================
// 小工具
// ============================================================

static inline float clampf(float v, float lo = 0.0f, float hi = 1.0f)
{
  return v < lo ? lo : (v > hi ? hi : v);
}

// 原版量出来的过渡曲线：指数 ease-out，身体从不过冲
static inline float easeOutQuint(float t)
{
  const float u = 1.0f - t;
  return 1.0f - u * u * u * u * u;
}

static inline float easeOutCubic(float t)
{
  const float u = 1.0f - t;
  return 1.0f - u * u * u;
}

static inline float easeInOutCubic(float t)
{
  return t < 0.5f ? 4.0f * t * t * t : 1.0f - powf(-2.0f * t + 2.0f, 3.0f) * 0.5f;
}

// 周期噪声：几条正弦叠起来，用在视线漂移上（原版 loopNoise）
static inline float loopNoise(float t, float period, float seed)
{
  const float p = (t / period) * TAU;
  return 0.55f * sinf(p + seed) + 0.3f * sinf(2.0f * p + seed * 1.7f + 1.1f) +
         0.15f * sinf(3.0f * p + seed * 2.3f + 2.4f);
}

static inline uint8_t covOf(float d)
{
  if (d <= -0.5f)
    return 0;
  if (d >= 0.5f)
    return 16;
  return (uint8_t)((d + 0.5f) * 16.0f + 0.5f);
}

// 轨道环的颜色：固定亮度转一圈色相（原版 wheel()）
static uint16_t hsl565(float hue, float s = 0.55f, float l = 0.62f)
{
  float h = fmodf(hue, 360.0f);
  if (h < 0)
    h += 360.0f;
  const float c = (1.0f - fabsf(2.0f * l - 1.0f)) * s;
  const float x = c * (1.0f - fabsf(fmodf(h / 60.0f, 2.0f) - 1.0f));
  const float m = l - c * 0.5f;
  float r = 0, g = 0, b = 0;
  if (h < 60)
  {
    r = c;
    g = x;
  }
  else if (h < 120)
  {
    r = x;
    g = c;
  }
  else if (h < 180)
  {
    g = c;
    b = x;
  }
  else if (h < 240)
  {
    g = x;
    b = c;
  }
  else if (h < 300)
  {
    r = x;
    b = c;
  }
  else
  {
    r = c;
    b = x;
  }
  return UI_RGB565((uint8_t)((r + m) * 255.0f), (uint8_t)((g + m) * 255.0f),
                   (uint8_t)((b + m) * 255.0f));
}

// ---------------- 眨眼 ----------------
// 原版是拿固定种子提前抽好的时间表：1.9~4.6s 一次，偶尔补一个双眨眼。
// 这里把「间隔」固化成表，用累计和重放同一张表 —— 确定性、无运行期状态。
//
// 重放必须落在「完整周期」上：间隔表 24 项、双眨眼每 5 次出现一次，
// 两者的最小公倍数是 120 次，120 次间隔的累计值就是一个完整周期。
// 末次间隔（GAPS[23]）正好接在下一轮第一个眨眼之前，所以按周期取模的接缝
// 与连续时间轴逐点一致（已用脚本比对 10 万秒：最大误差 1.2e-7，
// 1h / 6h / 24h 的眨眼次数与参考实现完全相同）。
// 早期版本只重放 400 次就返回 1.0：页面停留约 22 分钟后眨眼会永久停住，
// 而且每帧都要空转 400 次。
static const float BLINK_GAPS[24] = {
    2.4f, 3.7f, 1.9f, 4.6f, 2.9f, 3.1f, 4.2f, 2.2f, 3.8f, 2.6f, 4.4f, 3.3f,
    2.0f, 3.5f, 4.1f, 2.8f, 3.9f, 2.3f, 4.5f, 3.0f, 2.7f, 4.0f, 3.6f, 2.1f};
static const int BLINK_GAPS_N = (int)(sizeof(BLINK_GAPS) / sizeof(BLINK_GAPS[0]));
static const int BLINK_CYCLE = 120; // lcm(BLINK_GAPS_N, 5)
static const float BLINK_DUR = 0.18f;

// 一次眨眼的开合曲线：闭得快（0~45%）、睁得慢（45%~100%）
static inline float blinkLidShape(float k)
{
  return k < 0.45f ? 1.0f - k / 0.45f : (k - 0.45f) / 0.55f;
}

// 一个完整周期的时长（秒）：只在第一次调用时累加一遍
static float blinkCycleSeconds()
{
  static float len = 0.0f;
  if (len == 0.0f)
  {
    for (int i = 0; i < BLINK_CYCLE; i++)
    {
      len += BLINK_GAPS[i % BLINK_GAPS_N];
      if (i % 5 == 3) // 双眨眼多等的那 0.24s 也算进周期
        len += 0.24f;
    }
  }
  return len;
}

static float blinkLid(float t)
{
  float v = t - 1.4f; // 进入页面 1.4s 后第一次眨眼
  if (v < 0.0f)
    return 1.0f;
  v = fmodf(v, blinkCycleSeconds());

  float acc = 0.0f;
  for (int i = 0; i < BLINK_CYCLE; i++)
  {
    if (v < acc)
      break;
    const float k = (v - acc) / BLINK_DUR;
    if (k <= 1.0f)
      return blinkLidShape(k);
    acc += BLINK_GAPS[i % BLINK_GAPS_N];
    if (i % 5 == 3) // 双眨眼：紧跟着再来一下
    {
      if (v < acc)
        break;
      const float k2 = (v - acc) / BLINK_DUR;
      if (k2 <= 1.0f)
        return blinkLidShape(k2);
      acc += 0.24f;
    }
  }
  return 1.0f;
}

// ============================================================
// 姿势：每个状态一个纯函数 pose(t)
// ============================================================

// 头朝向 → 三个正交轴：f 指向前方（朝观众），right 向右，down 向下。
// 旋转顺序和原版 face.ts 的 eyePoses() 完全一致：yaw 绕 f/right，pitch 绕 down/f，
// roll 绕 right/down。眼睛的透视（外侧那只更窄更小）就是从这三根轴里算出来的。
static void spinAxes(float a[3], float b[3], float angle)
{
  const float c = cosf(angle), s = sinf(angle);
  const float na[3] = {a[0] * c + b[0] * s, a[1] * c + b[1] * s, a[2] * c + b[2] * s};
  const float nb[3] = {b[0] * c - a[0] * s, b[1] * c - a[1] * s, b[2] * c - a[2] * s};
  for (int i = 0; i < 3; i++)
  {
    a[i] = na[i];
    b[i] = nb[i];
  }
}

static void headBasis(float yawDeg, float pitchDeg, float rollDeg, float f[3], float right[3],
                      float down[3])
{
  f[0] = 0; f[1] = 0; f[2] = 1;
  right[0] = 1; right[1] = 0; right[2] = 0;
  down[0] = 0; down[1] = 1; down[2] = 0;
  spinAxes(f, right, yawDeg * DEG);
  spinAxes(down, f, pitchDeg * DEG);
  spinAxes(right, down, rollDeg * DEG);
}

// 一只眼睛的中心在屏幕上离圆心多远（0 = 正中，1 = 球轮廓上）
static float eyeRadius(float yaw, float pitch, float roll, float split, float side)
{
  float f[3], right[3], down[3];
  headBasis(yaw, pitch, roll, f, right, down);
  const float a = split * side * DEG;
  const float ca = cosf(a), sa = sinf(a);
  const float x = f[0] * ca + right[0] * sa;
  const float y = f[1] * ca + right[1] * sa;
  return sqrtf(x * x + y * y);
}

static void setCircle(BloubPose &p, float r, float cx = 0.0f, float cy = 0.0f)
{
  for (int i = 0; i < BLOUB_SAMPLES; i++)
    p.radii[i] = r;
  p.rot = 0.0f;
  p.cx = cx;
  p.cy = cy;
}

static void setProfile(BloubPose &p, const float *src, float rot = 0.0f, float cx = 0.0f,
                       float cy = 0.0f)
{
  for (int i = 0; i < BLOUB_SAMPLES; i++)
    p.radii[i] = src[i];
  p.rot = rot;
  p.cx = cx;
  p.cy = cy;
}

// 中性姿势：正圆的球，静止的脸
static void setBase(BloubPose &p)
{
  setCircle(p, 1.0f);
  p.yaw = REST_YAW;
  p.pitch = REST_PITCH;
  p.roll = REST_ROLL;
  p.split = EYE_SPLIT;
  p.eyes[0].w = p.eyes[1].w = EYE_W;
  p.eyes[0].h = p.eyes[1].h = EYE_H;
  p.eyes[0].open = p.eyes[1].open = 1.0f;
  p.eyes[0].tilt = p.eyes[1].tilt = 0.0f;
  p.eyeAlpha = 1.0f;
  p.dotCount = 0;
  p.hasNotif = false;
  p.nx = p.ny = p.nr = p.notch = 0.0f;
  for (int i = 0; i < 6; i++)
    p.arcAlpha[i] = 0.0f;
}

// 待机的眼睛位置。原版量出来是 yaw 28.49 / pitch 28.62（贴着球面右上），
// 那是为了让眼睛落在球体上；现在球看不见了，干脆正对镜头：
// yaw / roll 给 0，两眼同宽、竖直、以屏幕中线左右对称。
// pitch 留 +4°，把眼位抬到水平中线以上 —— 眼睛正好落在圆心会显得有点呆（像被钉住），
// 抬一点才像一张脸。4° ≈ 直径的 5%（15px），再大就开始"往上看"了。
// （下面 poseLook 还在用这三个值当基准。）
static const float IDLE_YAW = 0.0f;
static const float IDLE_PITCH = 4.0f;
static const float IDLE_ROLL = 0.0f;

// ============================================================
// 表情
//
// 和下面的动画是两条线：动画改的是**身体轮廓**，表情只改**眼睛**。
// 一张表情就是一组数（头的朝向 / 间距 / 每只眼的宽高、倾斜、睁开），
// 把它们写进姿势就完事 —— 不碰轮廓，所以纯黑底上不需要画任何东西。
//
// 过渡用两条曲线之间逐项线性插值 + ease-out，和动画之间用的是同一条，
// 所以「换表情」和「换动画」看起来是同一个物种的动作。
// ============================================================

// 两张表情之间按 k 插值写进姿势（a == b 时就是直接赋值）
static void applyExpression(BloubPose &p, const BloubExpression &a, const BloubExpression &b,
                            float k)
{
  const float u = 1.0f - k;
  p.yaw = a.yaw * u + b.yaw * k;
  p.pitch = a.pitch * u + b.pitch * k;
  p.roll = a.roll * u + b.roll * k;
  p.split = a.split * u + b.split * k;

  p.eyes[0].w = a.w0 * u + b.w0 * k;
  p.eyes[0].h = a.h0 * u + b.h0 * k;
  p.eyes[0].tilt = a.t0 * u + b.t0 * k;
  p.eyes[0].open = a.o0 * u + b.o0 * k;

  p.eyes[1].w = a.w1 * u + b.w1 * k;
  p.eyes[1].h = a.h1 * u + b.h1 * k;
  p.eyes[1].tilt = a.t1 * u + b.t1 * k;
  p.eyes[1].open = a.o1 * u + b.o1 * k;
}

static void poseWink(BloubPose &p, float t)
{
  (void)t;
  setBase(p);
  p.yaw = -5.37f;
  p.pitch = 4.55f;
  p.roll = 6.7f;
  p.split = 16.25f;
  // 闭着的眼不是「睁着的眼压扁」，是一条比睁眼更宽的横杠（量得 0.447 对 0.236）
  p.eyes[0].w = 0.236f;
  p.eyes[0].h = 0.464f;
  p.eyes[1].w = 0.447f;
  p.eyes[1].h = 0.089f;
}

static void poseWide(BloubPose &p, float t)
{
  (void)t;
  setBase(p);
  p.yaw = 6.92f;
  p.pitch = -21.96f;
  p.roll = 11.6f;
  p.split = 18.43f;
  p.eyes[0].w = p.eyes[1].w = 0.356f;
  p.eyes[0].h = p.eyes[1].h = 0.875f;
}

// 三个点从左到右依次脉冲；球本身变成中间那个点，所以形变是连续的
static float dotPulse(float t, int index)
{
  float p = fmodf((t - index * 0.5f) / 1.5f, 1.0f);
  if (p < 0.0f)
    p += 1.0f;
  const float k = p < 0.5f ? 0.5f - 0.5f * cosf(p * TAU) : 0.0f;
  return clampf(k * 2.0f);
}

static void poseThinking(BloubPose &p, float t)
{
  setBase(p);
  const float mid = dotPulse(t, 1);
  const float emerge = 0.3f + 0.7f * easeOutCubic(clampf(t / 0.3f));
  setCircle(p, DOT_R * (1.0f + (DOT_PEAK - 1.0f) * mid), DOT_X[1]);
  p.eyeAlpha = 0.0f;
  p.dotCount = 2;
  p.dots[0].x = DOT_X[0] * emerge;
  p.dots[0].y = 0.0f;
  p.dots[0].r = DOT_R * (1.0f + (DOT_PEAK - 1.0f) * dotPulse(t, 0));
  p.dots[1].x = DOT_X[2] * emerge;
  p.dots[1].y = 0.0f;
  p.dots[1].r = DOT_R * (1.0f + (DOT_PEAK - 1.0f) * dotPulse(t, 2));
}

static void poseNotify(BloubPose &p, float t)
{
  setBase(p);
  // 蓝点的 pop：0.3s 左右冲到 +14%，然后稳住
  const float k = clampf(t / 0.45f);
  const float pop = 1.0f + (NOTIF_POP - 1.0f) * sinf(k * PI) * (1.0f - k * 0.35f);
  const float r = NOTIF_R * (k < 1.0f ? pop : 1.0f);
  const float a = NOTIF_ANGLE * DEG;
  p.yaw = -21.94f;      // 视线扭到反方向
  p.pitch = -5.82f;
  p.roll = -12.2f;
  p.split = 18.89f;
  p.eyes[0].w = p.eyes[1].w = 0.505f;
  p.eyes[0].h = p.eyes[1].h = 0.498f;
  p.hasNotif = true;
  p.nx = cosf(a) * NOTIF_DIST;
  p.ny = sinf(a) * NOTIF_DIST;
  p.nr = r;
  p.notch = r + NOTIF_MARGIN;
}

static void poseEgg(BloubPose &p, float t)
{
  (void)t;
  setBase(p);
  setProfile(p, BLOUB_PROFILE_EGG);
  p.yaw = 19.97f;
  p.pitch = 26.01f;
  p.roll = -17.1f;
  p.split = 11.07f;     // 眼睛跟着身体一起收紧
  p.eyes[0].w = p.eyes[1].w = 0.164f;
  p.eyes[0].h = p.eyes[1].h = 0.385f;
}

static void poseHexagon(BloubPose &p, float t)
{
  (void)t;
  setBase(p);
  setProfile(p, BLOUB_PROFILE_HEXAGON);
  p.yaw = 23.11f;
  p.pitch = 24.42f;
  p.roll = -13.3f;
  p.split = 13.37f;
  p.eyes[0].w = p.eyes[1].w = 0.177f;
  p.eyes[0].h = p.eyes[1].h = 0.411f;
}

static void poseSleep(BloubPose &p, float t)
{
  setBase(p);
  // 量得的上下弹跳：±0.19 绕着 +0.11，周期 0.6s
  setCircle(p, 0.1585f, 0.0f, 0.11f + sinf(t * (TAU / 0.6f)) * 0.19f);
  p.eyeAlpha = 0.0f;
}

// 张望：身体看不见的时候，眼睛就是全部的表情，所以给一个「左右看一圈」的状态
static void poseLook(BloubPose &p, float t)
{
  setBase(p);
  const float k = clampf(t / 2.2f);
  const float s = sinf(k * PI * 2.0f);          // 先右、再左、回来
  p.yaw = IDLE_YAW + s * 42.0f;
  p.pitch = IDLE_PITCH - 8.0f * sinf(k * PI * 3.0f);
  p.split = EYE_SPLIT + 2.0f * s;
  p.eyes[0].w = p.eyes[1].w = 0.2f;
  p.eyes[0].h = p.eyes[1].h = 0.44f;
}

// 三角形不绕自己转：中心绕原点画半径 0.213 的圆 —— 所以看着像「翻」不像「转」
static const float TRI_ORBIT = 0.213f;

static void poseOrbit(BloubPose &p, float t)
{
  setBase(p);
  const float ramp = easeInOutCubic(clampf(t / 0.35f));
  const float rot = -TAU * 1.25f * t * ramp;      // 1.25 圈/秒，逆时针
  const float back = easeInOutCubic(clampf((t - 1.6f) / 0.9f));

  // 三角 → 圆：半径逐点插值，同时中心偏移收回
  setProfile(p, BLOUB_PROFILE_TRIANGLE, rot, -TRI_ORBIT * sinf(rot), TRI_ORBIT * cosf(rot));
  for (int i = 0; i < BLOUB_SAMPLES; i++)
    p.radii[i] += (1.0f - p.radii[i]) * back;
  p.cx *= (1.0f - back);
  p.cy *= (1.0f - back);

  // 眼睛绕球面跑，比轮廓快约 3 倍
  // 眼睛跟着转圈的幅度收小了：球看不见之后，±65 度会把眼睛甩成一条贴边的白缝
  p.yaw = IDLE_YAW + sinf(t * 6.5f) * 24.0f * (1.0f - back);
  p.pitch = -4.0f + back * 32.0f;
  p.roll = -13.0f;
  p.eyes[0].w = p.eyes[1].w = 0.18f;
  p.eyes[0].h = p.eyes[1].h = 0.34f + back * 0.07f;

  const float fade = clampf(t / 0.8f) * clampf((3.6f - t) / 0.9f);
  for (int i = 0; i < 6; i++)
    p.arcAlpha[i] = fade * clampf((t - i * 0.13f) / 0.3f);
}

// 戳一下的轮换顺序：固定，所以行为可复现（比随机更好调试）
struct Reaction
{
  float duration, morph;
  bool blinkIn;             // 形变被一个眨眼盖住（原版的行为）
  bool needsBody;           // 只靠轮廓表达的状态：身体不发光时跳过
  void (*fn)(BloubPose &, float);
};

static const Reaction REACTIONS[] = {
    {1.3f, 0.30f, true, false, poseWink},
    {1.4f, 0.45f, true, false, poseWide},
    {2.4f, 0.45f, false, false, poseLook},
    {1.8f, 0.45f, true, false, poseNotify},
    {3.4f, 0.55f, false, false, poseOrbit},
    {2.2f, 0.35f, true, true, poseThinking},
    {1.5f, 0.35f, true, true, poseEgg},
    {1.3f, 0.35f, true, true, poseHexagon},
    {2.2f, 0.45f, false, true, poseSleep},
};
static const uint8_t REACTION_COUNT = sizeof(REACTIONS) / sizeof(REACTIONS[0]);

// 两个姿势之间插值：半径线性、旋转走最短路、眼睛尺寸和朝向一起补
static void blendPose(BloubPose &out, const BloubPose &a, const BloubPose &b, float t)
{
  for (int i = 0; i < BLOUB_SAMPLES; i++)
    out.radii[i] = a.radii[i] + (b.radii[i] - a.radii[i]) * t;

  float drot = b.rot - a.rot;
  while (drot > PI)
    drot -= TAU;
  while (drot < -PI)
    drot += TAU;
  out.rot = a.rot + drot * t;
  out.cx = a.cx + (b.cx - a.cx) * t;
  out.cy = a.cy + (b.cy - a.cy) * t;

  out.yaw = a.yaw + (b.yaw - a.yaw) * t;
  out.pitch = a.pitch + (b.pitch - a.pitch) * t;
  out.roll = a.roll + (b.roll - a.roll) * t;
  out.split = a.split + (b.split - a.split) * t;

  for (int i = 0; i < 2; i++)
  {
    out.eyes[i].w = a.eyes[i].w + (b.eyes[i].w - a.eyes[i].w) * t;
    out.eyes[i].h = a.eyes[i].h + (b.eyes[i].h - a.eyes[i].h) * t;
    out.eyes[i].open = a.eyes[i].open + (b.eyes[i].open - a.eyes[i].open) * t;
    out.eyes[i].tilt = a.eyes[i].tilt + (b.eyes[i].tilt - a.eyes[i].tilt) * t;
  }
  out.eyeAlpha = a.eyeAlpha + (b.eyeAlpha - a.eyeAlpha) * t;

  // 装饰不过渡位置，只跟着形变淡入：省事，而且原版这时也是整块换的
  out.dotCount = t > 0.5f ? b.dotCount : a.dotCount;
  if (out.dotCount)
  {
    out.dots[0] = b.dots[0];
    out.dots[1] = b.dots[1];
  }
  out.hasNotif = t > 0.5f ? b.hasNotif : a.hasNotif;
  out.nx = b.nx;
  out.ny = b.ny;
  out.nr = b.nr;
  out.notch = b.notch;
  for (int i = 0; i < 6; i++)
    out.arcAlpha[i] = b.arcAlpha[i] * t;

}

// ============================================================
// BloubFace
// ============================================================

// 扫描线填充用的桶：head 按行挂边，next 串起同一起始行的边
static int16_t s_head[SCREEN_H + 2];
static int16_t s_next[BLOUB_SAMPLES * 4];

void BloubFace::begin(Arduino_GFX *panel, Arduino_Canvas *canvas)
{
  _panel = panel;
  _canvas = canvas;
  _gfx = canvas ? (Arduino_GFX *)canvas : panel;

  // 抗锯齿混合要直接写像素，只有 rotation 0 的 canvas 帧缓冲才是连续 RGB565
  _surf.fb = (canvas && canvas->getRotation() == 0) ? canvas->getFramebuffer() : nullptr;
  _surf.w = SCREEN_W;
  _surf.h = SCREEN_H;
  _surf.gfx = panel;

  // 局部推屏不再需要暂存：flushRect() 直接对着 framebuffer 逐行写总线
  memset(_cov, 0, sizeof(_cov));
  // 行边界先设成「空」：眼睛裁剪靠它判断，没画过的行不能给 0
  for (int y = 0; y < SCREEN_H; y++)
  {
    _rowX0[y] = SCREEN_W;
    _rowX1[y] = -1;
  }

  _forceDraw = true;
  _reacting = false;
  _reaction = 0xFF;
  _morphDur = 0.0f;
  _t0 = 0.0f;

  // 随机序列每次上电都不一样：硬件随机数起种，再掺一点开机时刻的抖动
  // （刚上电时 esp_random() 的熵还不高，单独用会出现每次开机同一串）
  _rng = (esp_random() ^ micros() ^ 0x9E3779B9u) | 1u;
  // 上电先随机挑一张脸当起点（不过场：第一帧就该是稳定的表情）
  _expr = (uint8_t)(nextRand() % BLOUB_EXPRESSION_COUNT);
  startExpression(_expr, 0.0f, true);
  armIdle(0.0f, true);
}

void BloubFace::invalidate()
{
  const float now = millis() / 1000.0f;
  _t0 = now;
  _reacting = false;
  _reaction = 0xFF;
  _morphT0 = -100.0f;
  _morphDur = 0.0f;
  _blinkHideT0 = -100.0f;
  _lastDirty = {0, 0, -1, -1};
  _forceDraw = true;
  // 进来换一张新脸：每次进页面都是同一张会显得呆
  startExpression(pickRandomExpression(), 0.0f, true);
  // 注意这里传 0 而不是 now：_t0 刚被设成 now，tick() 里的 t 是相对量，
  // 混进绝对时间会让待机计时永远差 50 亿秒（也就是永远不触发）
  armIdle(0.0f, true);     // 刚进页面多等一会儿，别一进去就动
}

// mulberry32：和 bloub_data.h 里那 6 条轨道环同一套摇数器，够随机、够便宜
uint32_t BloubFace::nextRand()
{
  _rng += 0x6D2B79F5u;
  uint32_t z = _rng;
  z = (z ^ (z >> 15)) * (z | 1u);
  z ^= z + (z ^ (z >> 7)) * (z | 61u);
  return z ^ (z >> 14);
}

static inline float randUnit(uint32_t v)   // → [0, 1)
{
  return (v >> 8) * (1.0f / 16777216.0f);
}

void BloubFace::armIdle(float t, bool first)
{
  _idleT0 = t;
  const float lo = first ? AUTO_FIRST_MIN : AUTO_IDLE_MIN;
  const float hi = first ? AUTO_FIRST_MAX : AUTO_IDLE_MAX;
  _idleWait = lo + (hi - lo) * randUnit(nextRand());
}

// 从「现在播得出来」的反应里随机挑一个，并且不跟上一次重复
// （连着两次眨眼会显得像卡住了，随机里最难接受的就是这种重复）
uint8_t BloubFace::pickRandomReaction()
{
  uint8_t pool[REACTION_COUNT];
  uint8_t n = 0;
  for (uint8_t i = 0; i < REACTION_COUNT; i++)
  {
    if (!BODY_VISIBLE && REACTIONS[i].needsBody)
      continue;                 // 只靠轮廓表达的状态：身体不发光时跳过
    if (i == _lastReaction)
      continue;
    pool[n++] = i;
  }
  if (n == 0)                   // 理论上到不了（wink/wide/look/notify 一定在池子里）
    return _lastReaction == 0xFF ? 0 : _lastReaction;
  return pool[nextRand() % n];
}

// 换一张表情。instant = 不做过场（进页面时用：第一帧就该是稳定的脸）
void BloubFace::startExpression(uint8_t idx, float t, bool instant)
{
  _exprFrom = instant ? idx : _expr;
  _expr = idx;
  _exprT0 = t;
  _exprWait = EXPR_IDLE_MIN + (EXPR_IDLE_MAX - EXPR_IDLE_MIN) * randUnit(nextRand());
}

// 随机挑一张，避开现在这张（连着两次同一张表情等于没换）
uint8_t BloubFace::pickRandomExpression()
{
  if (BLOUB_EXPRESSION_COUNT < 2)
    return 0;
  const uint8_t v = (uint8_t)(nextRand() % (BLOUB_EXPRESSION_COUNT - 1));
  return (uint8_t)(v >= _expr ? v + 1 : v);
}

// 开始一次反应：戳屏和自动切换都走这里，保证两条路径的行为完全一致
void BloubFace::startReaction(uint8_t idx, float t)
{
  _reaction = idx;
  _reacting = true;
  _reactT0 = t;

  // 从「此刻屏幕上实际的样子」开始形变，连续、不会跳
  _from = _cur;
  _morphT0 = t;
  _morphDur = REACTIONS[idx].morph;
  if (REACTIONS[idx].blinkIn)
    _blinkHideT0 = t;
}

bool BloubFace::onTouch(int16_t x, int16_t y)
{
  (void)x;
  (void)y;
  const float t = millis() / 1000.0f - _t0;

  // 戳屏仍然是「按表往下轮一个」：确定、可复现，和自动切换的随机互补。
  // 下标从「上次实际演的那个」接着走，这样自动播完再戳不会跳回表头。
  // 身体不发光时跳过那些「只有轮廓」的反应（换过去只会看到一片黑）
  uint8_t next = (_reaction == 0xFF) ? _lastReaction : _reaction;
  for (int guard = 0; guard < REACTION_COUNT; guard++)
  {
    next = (uint8_t)((next + 1) % REACTION_COUNT);
    if (BODY_VISIBLE || !REACTIONS[next].needsBody)
      break;
  }
  startReaction(next, t);
  return true;
}

void BloubFace::tick()
{
  if (!_gfx)
    return;

  // ---- 帧节拍：先等面板帧首，再开始算姿势 ----
  //
  // 顺序很关键。要是「先算再等」，算的这 2~3ms 就白过了帧首，推屏起点被推到
  // 帧首之后 3ms；而一旦这一帧的算 + 推超过 16.7ms，等待本身又跨到下一个边沿，
  // 于是每帧都吃掉两个面板帧（白白腰斩到 30fps）。放在最前面等，算和推整段都
  // 落在帧首之后，节拍严格等于 FRAME_DIV 个面板帧，相位也恒定。
  //
  // 为什么不能用 millis 节流：33ms 和面板的 16.7ms 不是整数倍，每帧落盘的相位
  // 都漂一点 —— 漂到「推屏刚被扫描线追上」的那几帧就是横断层，隔几帧又来一次，
  // 所以症状是「一阵一阵的」而不是稳定的。跟着边沿走，相位不变。
  //
  // 强制帧（进页面 / 息屏唤醒）只等一个边沿：整屏推 434KB 要 18ms，比一个刷新
  // 周期还长，从半路开始写必然撕一条 —— 而那正是换页后的第一眼，最不该撕。
  if (teSyncActive())
  {
    const uint32_t n = _forceDraw ? 1 : FRAME_DIV;
    for (uint32_t i = 0; i < n; i++)
      if (!teSyncWait())
        break;    // 超时 / 中途被禁用：这一帧照画，别把动画卡住
  }
  else if (!_forceDraw && millis() - _lastFrameMs < FRAME_MS)
    return;

  // 时间戳必须在「等完帧首」之后再取。等之前取的话，这一帧的姿势时间会比真正
  // 推屏的时刻早 0~16.7ms，而且每帧早的量还不一样 —— 动画时间轴抖成一片，
  // 就是那种「明明 60fps 却看着一顿一顿」的怪现象。
  const uint32_t nowMs = millis();
  _lastFrameMs = nowMs;

  const float t = nowMs / 1000.0f - _t0;

  // 反应演完就回待机（回程同样是一次形变）
  if (_reacting && t - _reactT0 > REACTIONS[_reaction].duration)
  {
    _lastReaction = _reaction;   // 记下来，自动切换时避开它
    _reacting = false;
    _reaction = 0xFF;
    _from = _cur;
    _morphT0 = t;
    _morphDur = 0.40f;
    armIdle(t);                  // 演完重新排一次，保证两段反应之间留出空档
  }

  // 表情是「心情」，节奏比动画慢；正在演动画时不换，免得抢戏
  if (!_reacting && t - _exprT0 > _exprWait)
    startExpression(pickRandomExpression(), t);

  // 待机够久了就自己换一个。放在画之前：这一帧就能看见新反应的第一下
  if (AUTO_SWITCH && !_reacting && t - _idleT0 > _idleWait)
    startReaction(pickRandomReaction(), t);

  const bool full = _forceDraw;
  _forceDraw = false;
#if BLOUB_PROFILE
  const uint32_t tStart = micros();
#endif
  renderFrame(full);
#if BLOUB_PROFILE
  {
    static uint32_t acc = 0, cnt = 0, mx = 0;
    const uint32_t dt = micros() - tStart;
    acc += dt;
    if (dt > mx)
      mx = dt;
    if (++cnt >= 30)
    {
      Serial.printf("[BLOUB] frame avg %.1fms max %.1fms\n", acc / 30000.0f, mx / 1000.0f);
      acc = cnt = mx = 0;
    }
  }
#endif
}

void BloubFace::composePose(BloubPose &out, float t) const
{
  if (_reacting)
    REACTIONS[_reaction].fn(out, t - _reactT0);
  else
    composeIdle(out, t);

  if (_morphDur > 0.0f)
  {
    const float m = clampf((t - _morphT0) / _morphDur);
    if (m < 1.0f)
    {
      const BloubPose target = out;
      blendPose(out, _from, target, easeOutQuint(m));
    }
  }
}

// 待机 = 一张表情 + 那点「活着」（视线漂移 / 眨眼，见 applyLiveliness）
void BloubFace::composeIdle(BloubPose &out, float t) const
{
  setBase(out);

  const BloubExpression &to = BLOUB_EXPRESSIONS[_expr];
  if (_exprFrom == _expr)
  {
    applyExpression(out, to, to, 1.0f);
    return;
  }
  // 换表情的过渡：从上一张滑到这一张
  const float k = easeOutCubic(clampf((t - _exprT0) / EXPR_BLEND));
  applyExpression(out, BLOUB_EXPRESSIONS[_exprFrom], to, k);
}

// 待机的那点「活着」：视线漂移 + 眨眼（呼吸幅度量下来只有 0.5%，
// 整屏铺满时那点缩放看不见，干脆不做，免得屏幕边缘抖）
void BloubFace::applyLiveliness(BloubPose &p, float t) const
{
  float lid = blinkLid(t);
  if (t >= _blinkHideT0 && t < _blinkHideT0 + BLINK_DUR)
  {
    // 切状态时用一个眨眼盖住形变（原版的 blinkIn）
    const float k = (t - _blinkHideT0) / BLINK_DUR;
    lid = k < 0.45f ? 1.0f - k / 0.45f : (k - 0.45f) / 0.55f;
  }
  p.eyes[0].open *= lid;
  p.eyes[1].open *= lid;

  // 视线漂移对每个状态都叠加：只给待机加的话，切状态那一帧会看见眼睛「跳」一下
  p.yaw += loopNoise(t, 11.3f, 0.4f) * 5.5f + loopNoise(t, 3.7f, 2.1f) * 1.6f;
  p.pitch += loopNoise(t, 9.1f, 1.3f) * 4.2f + loopNoise(t, 4.3f, 0.7f) * 1.3f;
  p.roll += loopNoise(t, 13.7f, 3.2f) * 2.2f;

  // 收进安全半径：迭代两次就够（半径对角度是非线性的，但一次就接近了）
  for (int it = 0; it < 2; it++)
  {
    const float r = fmaxf(eyeRadius(p.yaw, p.pitch, p.roll, p.split, -1.0f),
                          eyeRadius(p.yaw, p.pitch, p.roll, p.split, 1.0f));
    if (r <= EYE_SAFE_R)
      break;
    const float k = EYE_SAFE_R / r;
    p.yaw *= k;
    p.pitch *= k;
  }
}

// 64 个半径 → 屏幕上的闭合多边形。
// 形状是星形（每个角度只有一个半径），所以任意两行之间只有一个区间，
// 扫描线只需要一对交点 —— 这也是原版「任意两个形状逐点插值就能形变」的前提。
void BloubFace::buildSilhouette(const BloubPose &p)
{
  const float cr = cosf(p.rot), sr = sinf(p.rot);
  float sx[BLOUB_SAMPLES], sy[BLOUB_SAMPLES];
  for (int i = 0; i < BLOUB_SAMPLES; i++)
  {
    const float th = (i / (float)BLOUB_SAMPLES) * TAU;
    const float r = p.radii[i] * BODY_R;
    const float x = r * cosf(th), y = r * sinf(th);
    // 整个轮廓绕圆心转，再乘缩放、加中心偏移
    sx[i] = SCREEN_W * 0.5f + (x * cr - y * sr) + p.cx * BODY_R;
    sy[i] = SCREEN_H * 0.5f + (x * sr + y * cr) + p.cy * BODY_R;
  }

  // 原版 SVG 走的是 Catmull-Rom（tension 1/6）→ 三次贝塞尔；这里按同一条曲线
  // 细分成 4 段/采样点，256 个点的多边形在 466px 上已经看不出折线
  const float tension = 1.0f / 6.0f;
  const int sub = SUB;
  int k = 0;
  for (int i = 0; i < BLOUB_SAMPLES; i++)
  {
    const int i0 = (i - 1 + BLOUB_SAMPLES) % BLOUB_SAMPLES;
    const int i2 = (i + 1) % BLOUB_SAMPLES;
    const int i3 = (i + 2) % BLOUB_SAMPLES;
    const float c1x = sx[i] + (sx[i2] - sx[i0]) * tension;
    const float c1y = sy[i] + (sy[i2] - sy[i0]) * tension;
    const float c2x = sx[i2] - (sx[i3] - sx[i]) * tension;
    const float c2y = sy[i2] - (sy[i3] - sy[i]) * tension;
    for (int j = 0; j < sub; j++)
    {
      const float u = (float)j / sub, mu = 1.0f - u;
      const float a = mu * mu * mu, b = 3.0f * mu * mu * u;
      const float c = 3.0f * mu * u * u, d = u * u * u;
      _px[k] = a * sx[i] + b * c1x + c * c2x + d * sx[i2];
      _py[k] = a * sy[i] + b * c1y + c * c2y + d * sy[i2];
      k++;
    }
  }
  _px[k] = _px[0];   // 收尾：最后一条边的终点
  _py[k] = _py[0];
}

void BloubFace::fillSilhouette(uint16_t color)
{
  const int n = BLOUB_SAMPLES * SUB;   // 边数（点数也是 n，末点重复了首点）

  float minY = 1e9f, maxY = -1e9f;
  for (int i = 0; i < n; i++)
  {
    if (_py[i] < minY)
      minY = _py[i];
    if (_py[i] > maxY)
      maxY = _py[i];
  }
  int y0 = (int)floorf(minY) - 1;
  int y1 = (int)ceilf(maxY) + 1;
  if (y0 < 0)
    y0 = 0;
  if (y1 > SCREEN_H - 1)
    y1 = SCREEN_H - 1;

  // 行边界默认「空」，眼睛裁剪靠它判断
  for (int y = y0; y <= y1; y++)
  {
    _rowX0[y] = SCREEN_W;
    _rowX1[y] = -1;
  }

  // 边按起始行分桶，扫描时只处理当前活跃的几条（否则每行都要过 256 条边）
  for (int y = y0; y <= y1 + 1; y++)
    s_head[y] = -1;
  for (int i = 0; i < n; i++)
  {
    const float ay = _py[i], by = _py[i + 1];
    if (ay == by)
      continue;
    const float top = ay < by ? ay : by;
    int row = (int)floorf(top);
    if (row < y0)
      row = y0;
    if (row > y1)
      continue;
    s_next[i] = s_head[row];
    s_head[row] = i;
  }

  int16_t act[32];
  int actN = 0;

  for (int y = y0; y <= y1; y++)
  {
    for (int e = s_head[y]; e >= 0; e = s_next[e])
    {
      if (actN < 32)
        act[actN++] = (int16_t)e;
    }

    int xmin = SCREEN_W, xmax = -1;

    for (int s = 0; s < SUB; s++)
    {
      const float py = y + (s + 0.5f) / SUB;

      // 扫过底边的边可以退出了
      for (int i = 0; i < actN; i++)
      {
        const int e = act[i];
        const float ay = _py[e], by = _py[e + 1];
        const float bot = ay > by ? ay : by;
        if (bot <= py)
        {
          act[i] = act[--actN];
          i--;
        }
      }
      if (actN < 2)
        continue;

      float xs[16];
      int xn = 0;
      for (int i = 0; i < actN && xn < 16; i++)
      {
        const int e = act[i];
        const float ax = _px[e], ay = _py[e], bx = _px[e + 1], by = _py[e + 1];
        if ((ay <= py && by > py) || (by <= py && ay > py))
          xs[xn++] = ax + (py - ay) * (bx - ax) / (by - ay);
      }
      if (xn < 2)
        continue;

      // 交点很少（星形一般 2 个），插入排序最省
      for (int i = 1; i < xn; i++)
      {
        const float v = xs[i];
        int j = i - 1;
        while (j >= 0 && xs[j] > v)
        {
          xs[j + 1] = xs[j];
          j--;
        }
        xs[j + 1] = v;
      }

      for (int i = 0; i + 1 < xn; i += 2)
      {
        float xa = xs[i], xb = xs[i + 1];
        if (xb <= 0.0f || xa >= SCREEN_W)
          continue;
        int ia = (int)floorf(xa), ib = (int)floorf(xb);
        if (ia < 0)
          ia = 0;
        if (ib > SCREEN_W - 1)
          ib = SCREEN_W - 1;
        if (ib < ia)
          continue;

        if (ia == ib)
        {
          float f = (xb - xa) * SUB;
          _cov[ia] += (uint8_t)(f > 16.0f ? 16.0f : f + 0.5f);
        }
        else
        {
          float f = (ia + 1 - xa) * SUB;      // 左边那格被覆盖的比例
          _cov[ia] += (uint8_t)(f > 16.0f ? 16.0f : f + 0.5f);
          for (int x = ia + 1; x < ib; x++)
            _cov[x] += SUB;
          f = (xb - ib) * SUB;                // 右边那格
          _cov[ib] += (uint8_t)(f > 16.0f ? 16.0f : f + 0.5f);
        }
        if (ia < xmin)
          xmin = ia;
        if (ib > xmax)
          xmax = ib;
      }
    }

    if (xmax < 0)
      continue;
    _rowX0[y] = (int16_t)xmin;
    _rowX1[y] = (int16_t)xmax;

    for (int x = xmin; x <= xmax; x++)
    {
      const uint8_t c = _cov[x];
      if (c)
        cjkBlendPixel(_surf, x, y, color, c > 16 ? 16 : c);
      _cov[x] = 0;
    }
  }
}

// 一只眼睛：球面切平面上的椭圆，按到边界的距离做覆盖率。
// lid 是眨眼系数（屏幕纵向压扁，不是沿胶囊轴缩短 —— 原版量出来就是这样）。
void BloubFace::drawEye(const float frame[6], float w, float h, float lid, float alpha)
{
  if (alpha <= 0.02f || w <= 0.0f || h <= 0.0f)
    return;

  const float k = 0.06f + 0.94f * clampf(lid);
  // 半轴用「球半径 = 1」为单位：切平面矩阵的列已经乘过 BODY_R，
  // 逆变换出来的 u/v 也就是球半径单位。这里再乘一次就会整屏变白。
  const float hw = w * 0.5f, hh = h * 0.5f;
  const float ax = frame[2] * BODY_R, bx = frame[3] * BODY_R;   // 沿眼宽
  const float cx = frame[4] * BODY_R, dx = frame[5] * BODY_R;   // 沿眼高
  const float det = ax * dx - cx * bx;
  if (fabsf(det) < 1e-4f)
    return;
  // 椭圆的每个像素原本要除两次 det、再除两次半轴；这些都提到循环外
  const float invDet = 1.0f / det;
  const float invHw2 = 1.0f / (hw * hw);
  const float invHh2 = 1.0f / (hh * hh);

  const float ex = SCREEN_W * 0.5f + frame[0] * BODY_R;
  const float ey = SCREEN_H * 0.5f + frame[1] * BODY_R;

  const float rx = sqrtf(ax * ax * hw * hw + cx * cx * hh * hh) + 2.0f;
  const float ry = (sqrtf(bx * bx * hw * hw + dx * dx * hh * hh)) * k + 2.0f;
  const float rmin = (hw < hh ? hw : hh) * BODY_R;   // 换算回像素，给覆盖率用

  int x0 = (int)(ex - rx), x1 = (int)(ex + rx) + 1;
  int y0 = (int)(ey - ry), y1 = (int)(ey + ry) + 1;
  if (x0 < 0)
    x0 = 0;
  if (y0 < 0)
    y0 = 0;
  if (x1 > SCREEN_W - 1)
    x1 = SCREEN_W - 1;
  if (y1 > SCREEN_H - 1)
    y1 = SCREEN_H - 1;

  for (int py = y0; py <= y1; py++)
  {
    const float pyc = py + 0.5f - ey;
    const float dy = pyc / k;
    const int rowA = _rowX0[py], rowB = _rowX1[py];
    for (int px = x0; px <= x1; px++)
    {
      if (BODY_VISIBLE && (px < rowA || px > rowB))   // 轮廓裁剪（身体看不见时不做）
        continue;
      const float pxc = px + 0.5f - ex;
      const float u = (dx * pxc - cx * dy) * invDet;
      const float v = (-bx * pxc + ax * dy) * invDet;
      const float q = u * u * invHw2 + v * v * invHh2;
      if (q > 1.0f)
        continue;
      // 到椭圆边界的近似距离，够抗锯齿用
      const float d = (1.0f - sqrtf(q)) * rmin;
      const uint8_t c = (uint8_t)(covOf(d) * alpha + 0.5f);
      if (c)
        cjkBlendPixel(_surf, px, py, COL_EYE, c);
    }
  }
  markDirty(ex - rx, ey - ry);
  markDirty(ex + rx, ey + ry);
}

void BloubFace::fillDisc(float cx, float cy, float r, uint16_t color, float alpha)
{
  if (alpha <= 0.02f || r <= 0.0f)
    return;
  const float r2 = (r + 0.5f) * (r + 0.5f);
  int x0 = (int)(cx - r - 1), x1 = (int)(cx + r + 1);
  int y0 = (int)(cy - r - 1), y1 = (int)(cy + r + 1);
  if (x0 < 0)
    x0 = 0;
  if (y0 < 0)
    y0 = 0;
  if (x1 > SCREEN_W - 1)
    x1 = SCREEN_W - 1;
  if (y1 > SCREEN_H - 1)
    y1 = SCREEN_H - 1;
  for (int y = y0; y <= y1; y++)
  {
    const float dy = y + 0.5f - cy;
    for (int x = x0; x <= x1; x++)
    {
      const float dx = x + 0.5f - cx;
      const float d2 = dx * dx + dy * dy;
      if (d2 > r2)
        continue;
      const uint8_t c = (uint8_t)(covOf(r - sqrtf(d2)) * alpha + 0.5f);
      if (c)
        cjkBlendPixel(_surf, x, y, color, c);
    }
  }
  markDirty(cx - r - 1, cy - r - 1);
  markDirty(cx + r + 1, cy + r + 1);
}

// 一段有宽度的线（轨道环用）：按点到线段的距离算覆盖率。
//
// 这是 bloub 里最烫的函数：轨道环一帧要画 ~144 段，每段都按包围盒逐像素算距离。
// 可 45° 的细线段，包围盒里只有中间一条 8px 宽的带是真的 —— 实测每帧 96k 次
// 像素测试，真正着墨的只有 33k，另外 63k 次全在做弃掉的活儿（每次还带一个
// sqrtf）。所以这里换成逐行求解，输出和包围盒版本逐像素相同：
//
//   1. 每行先解出「到直线的距离 <= 半宽+0.5」的 x 区间，只扫这一小段；
//   2. 区间中间那些距离 >= 半宽-0.5 的像素覆盖率恒为 16，直接写、不算 sqrt；
//   3. sqrt 只留在两侧的抗锯齿边（约 1 个像素宽）上。
//
// 顺带把 1/len2 提到循环外：原版每个像素都要除一次。
void BloubFace::strokeSeg(float x0, float y0, float x1, float y1, float width,
                          uint16_t color, float alpha)
{
  if (alpha <= 0.02f)
    return;

  const float half = width * 0.5f;
  const float ex = x1 - x0, ey = y1 - y0;
  const float len2 = ex * ex + ey * ey;
  if (len2 < 1e-4f)
    return;

  const float len = sqrtf(len2);
  const float invLen2 = 1.0f / len2;
  const float aa = half + 0.5f;                 // 再远就完全没有覆盖（covOf 的饱和点）
  const float aa2 = aa * aa;
  const float solid = half - 0.5f;              // 比这近就是满覆盖
  const float solid2 = solid > 0.0f ? solid * solid : -1.0f;
  const bool opaque = alpha >= 0.999f;          // 只有不透明时才敢直接写像素

  // 未归一化的法线 (-ey, ex)，它的长度正好是 len：
  //   法线方向距离 = |nx * dx + ny * dy| / len
  // 所以「距离 <= aa」等价于 |nx * dx + ny * dy| <= aa * len，解 x 就行。
  const float nx = -ey, ny = ex;
  const float aaN = aa * len;
  const bool solveX = fabsf(nx) > 1e-3f;
  const float invNx = solveX ? (1.0f / nx) : 0.0f;

  const float xlo = fminf(x0, x1) - aa;
  const float xhi = fmaxf(x0, x1) + aa;

  int ya = (int)floorf(fminf(y0, y1) - aa);
  int yb = (int)ceilf(fmaxf(y0, y1) + aa);
  if (ya < 0)
    ya = 0;
  if (yb > SCREEN_H - 1)
    yb = SCREEN_H - 1;

  uint16_t *fb = _surf.fb;

  int bx0 = SCREEN_W, by0 = SCREEN_H, bx1 = -1, by1 = -1;

  for (int py = ya; py <= yb; py++)
  {
    const float wy = py + 0.5f - y0;
    float lo = xlo, hi = xhi;
    if (solveX)
    {
      // nx * (pxc - x0) + ny * wy ∈ [-aaN, aaN]  →  解出 pxc 的区间
      const float c = ny * wy;
      const float a1 = (-aaN - c) * invNx;
      const float a2 = (aaN - c) * invNx;
      const float lx = x0 + (a1 < a2 ? a1 : a2);
      const float hx = x0 + (a1 < a2 ? a2 : a1);
      if (lx > lo)
        lo = lx;
      if (hx < hi)
        hi = hx;
      if (hi < lo)
        continue;
    }

    // lo / hi 是像素中心（px + 0.5）的区间，换算成下标要各偏 0.5；
    // 边界上那一列距离正好等于 aa、覆盖率为 0，所以取紧一点不会丢像素
    int px0 = (int)ceilf(lo - 0.5f), px1 = (int)floorf(hi - 0.5f);
    if (px0 < 0)
      px0 = 0;
    if (px1 > SCREEN_W - 1)
      px1 = SCREEN_W - 1;

    int rowX0 = SCREEN_W, rowX1 = -1;
    for (int px = px0; px <= px1; px++)
    {
      const float wx = px + 0.5f - x0;
      float t = (wx * ex + wy * ey) * invLen2;
      if (t < 0.0f)
        t = 0.0f;
      else if (t > 1.0f)
        t = 1.0f;
      const float ddx = wx - t * ex, ddy = wy - t * ey;
      const float d2 = ddx * ddx + ddy * ddy;
      if (d2 >= aa2)
        continue;

      if (d2 <= solid2)
      {
        // 满覆盖：covOf 一定给 16，不必算距离
        if (opaque && fb)
          fb[(size_t)py * SCREEN_W + px] = color;
        else
          cjkBlendPixel(_surf, px, py, color, (uint8_t)(16.0f * alpha + 0.5f));
      }
      else
      {
        const uint8_t c = (uint8_t)(covOf(half - sqrtf(d2)) * alpha + 0.5f);
        if (!c)
          continue;
        cjkBlendPixel(_surf, px, py, color, c);
      }

      if (px < rowX0)
        rowX0 = px;
      rowX1 = px;
    }

    if (rowX1 >= rowX0)
    {
      if (rowX0 < bx0)
        bx0 = rowX0;
      if (rowX1 > bx1)
        bx1 = rowX1;
      if (py < by0)
        by0 = py;
      by1 = py;
    }
  }

  if (bx1 >= bx0)
  {
    markDirty((float)bx0, (float)by0);
    markDirty((float)bx1, (float)by1);
  }
}

// 轨道环：3D 圆的正交投影，z < 0 的部分被身体挡住，所以分两趟画
void BloubFace::drawArcs(const BloubPose &p, float t, bool front)
{
  for (int r = 0; r < 6; r++)
  {
    const float op = p.arcAlpha[r];
    if (op <= 0.01f)
      continue;

    const BloubRing &s = BLOUB_RINGS[r];
    const float spin = s.phase + t * s.speed * TAU;
    const float cu = cosf(s.tilt), su = sinf(s.tilt);
    const float kz = sqrtf(fmaxf(0.0f, 1.0f - s.k * s.k));
    const int n = 24;
    const float span = s.sweep * TAU;

    float prevX = 0, prevY = 0, prevZ = 0;
    for (int i = 0; i <= n; i++)
    {
      const float th = spin + (i / (float)n) * span;
      const float ct = cosf(th), st = sinf(th);
      const float x = s.a * (ct * cu + st * -su * s.k) + s.cx;
      const float y = s.a * (ct * su + st * cu * s.k) + s.cy;
      const float z = s.a * st * kz;
      const float sx = SCREEN_W * 0.5f + x * ARC_R;
      const float sy = SCREEN_H * 0.5f + y * ARC_R;

      if (i > 0 && ((prevZ < 0.0f) == front))
      {
        const uint16_t col = hsl565(s.hue + s.hue_span * (i / (float)n));
        strokeSeg(prevX, prevY, sx, sy, fmaxf(1.5f, s.width * ARC_R), col, op);
      }
      prevX = sx;
      prevY = sy;
      prevZ = z;
    }
  }
}

void BloubFace::markDirty(float x, float y)
{
  const int ix = (int)x, iy = (int)y;
  if (_dirty.x1 < _dirty.x0)
  {
    _dirty.x0 = _dirty.x1 = (int16_t)ix;
    _dirty.y0 = _dirty.y1 = (int16_t)iy;
    return;
  }
  if (ix < _dirty.x0)
    _dirty.x0 = (int16_t)ix;
  if (ix > _dirty.x1)
    _dirty.x1 = (int16_t)ix;
  if (iy < _dirty.y0)
    _dirty.y0 = (int16_t)iy;
  if (iy > _dirty.y1)
    _dirty.y1 = (int16_t)iy;
}

void BloubFace::markDirtyRect(const Rect &r)
{
  markDirty(r.x0, r.y0);
  markDirty(r.x1, r.y1);
}

// 状态是不是「整屏那么大的球」：是的话身体不用重画，只擦上一帧的脏区就够
static bool isFullBall(const BloubPose &p)
{
  if (fabsf(p.cx) > 0.001f || fabsf(p.cy) > 0.001f)
    return false;
  for (int i = 0; i < BLOUB_SAMPLES; i++)
    if (fabsf(p.radii[i] - 1.0f) > 0.002f)
      return false;
  return true;
}

void BloubFace::renderFrame(bool full)
{
  const float t = millis() / 1000.0f - _t0;

  BloubPose p;
  composePose(p, t);
  _cur = p;              // 形变起点：存档的是「没加抖动的原始姿势」
  applyLiveliness(p, t);

  bool hasArcs = false;
  for (int i = 0; i < 6; i++)
    if (p.arcAlpha[i] > 0.01f)
      hasArcs = true;

  // 整屏铺满的球（待机 / 眨眼 / 瞪眼 / 通知）身体不动，只重画眼睛那一小块；
  // 其余状态（蛋形、六边形、三个点、小圆、三角 + 轨道）身体在变，整屏重画
  // 身体不发光时没有「轮廓」要维护：整屏只在进入页面 / 唤醒时清一次，
  // 之后每帧只要把上一帧的眼睛（和轨道环）用黑擦掉、再画新的
  const bool wholeScreen = full || (BODY_VISIBLE && (hasArcs || !isFullBall(p)));

  _dirty = {0, 0, -1, -1};

  if (wholeScreen)
  {
    if (_surf.fb)
      ui::fillRect(_surf, 0, 0, SCREEN_W, SCREEN_H, COL_BG);
    else
      _gfx->fillScreen(COL_BG);
    if (BODY_VISIBLE)
    {
      buildSilhouette(p);
      fillSilhouette(COL_INK);
    }
  }
  else if (_lastDirty.x1 >= _lastDirty.x0)
  {
    // 身体是均匀的墨色，用墨色把上一帧的眼睛 / 通知点盖回去就干净了
    const int16_t w = _lastDirty.x1 - _lastDirty.x0 + 1;
    const int16_t h = _lastDirty.y1 - _lastDirty.y0 + 1;
    if (_surf.fb)
      ui::fillRect(_surf, _lastDirty.x0, _lastDirty.y0, w, h, COL_INK);
    else
      _gfx->fillRect(_lastDirty.x0, _lastDirty.y0, w, h, COL_INK);
  }

  // 轨道环的后半圈：先画，再被身体挡住 —— 真实的深度排序，看起来才像「绕着转」
  if (hasArcs)
    drawArcs(p, t, false);

  const float scale = BODY_R;

  for (int i = 0; i < p.dotCount; i++)
    fillDisc(SCREEN_W * 0.5f + p.dots[i].x * scale, SCREEN_H * 0.5f + p.dots[i].y * scale,
             p.dots[i].r * scale, COL_INK, 1.0f);

  if (p.hasNotif)
  {
    const float nx = SCREEN_W * 0.5f + p.nx * scale * NOTIF_K;
    const float ny = SCREEN_H * 0.5f + p.ny * scale * NOTIF_K;
    fillDisc(nx, ny, p.notch * scale, COL_BG, 1.0f);   // 在身体上挖一个缺口
    fillDisc(nx, ny, p.nr * scale, COL_NOTIF, 1.0f);
  }

  if (hasArcs)
    drawArcs(p, t, true);

  if (p.eyeAlpha > 0.02f)
  {
    // 球面朝向 → 两只眼睛的切平面（外侧那只更窄更小，透视是算出来的）
    float f[3], right[3], down[3];
    headBasis(p.yaw, p.pitch, p.roll, f, right, down);
    for (int e = 0; e < 2; e++)
    {
      const float side = (e == 0) ? -1.0f : 1.0f;
      const float a = p.split * side * DEG;
      const float ca = cosf(a), sa = sinf(a);
      const float ef[3] = {f[0] * ca + right[0] * sa, f[1] * ca + right[1] * sa,
                           f[2] * ca + right[2] * sa};
      const float er[3] = {right[0] * ca - f[0] * sa, right[1] * ca - f[1] * sa,
                           right[2] * ca - f[2] * sa};

      // 这只眼自己的倾斜：在切平面内绕视线轴把 (er, down) 转一下，正 = 上端向右。
      // 这是原版里专门为表情加的一根杠杆 —— 只有头的 roll 的话，两只眼睛只能
      // 朝同一侧倒；而愤怒要「上端向中间收拢」、悲伤要「上端向外撇开」，
      // 是镜像的，单靠 roll 永远做不出来。
      const float ta = p.eyes[e].tilt * DEG;
      const float tc = cosf(ta), ts = sinf(ta);
      const float er2[3] = {er[0] * tc + down[0] * ts, er[1] * tc + down[1] * ts,
                            er[2] * tc + down[2] * ts};
      const float dn2[3] = {down[0] * tc - er[0] * ts, down[1] * tc - er[1] * ts,
                            down[2] * tc - er[2] * ts};

      const float frame[6] = {ef[0], ef[1], er2[0], er2[1], dn2[0], dn2[1]};
      drawEye(frame, p.eyes[e].w, p.eyes[e].h, p.eyes[e].open, p.eyeAlpha);
    }
  }

  if (wholeScreen)
  {
    // 整屏也走同一个出口：screen::push() 在 0° 下就是一次 writeAddrWindow +
    // 一次 writePixels（整段 fb 连续、零拷贝），和脏区路径共用同一套裁剪 /
    // 偶数对齐 / 方向重排规则。
    // （顺带记一笔：canvas->flush() 里是 draw16bitRGBBitmap，它内部是**逐像素
    //  write16**，不是整块 writePixels —— 以前这段注释写反了。）
    flushRect({0, 0, (int16_t)(SCREEN_W - 1), (int16_t)(SCREEN_H - 1)});
    // 整屏刚铺过底色，屏幕上已经没有任何「上一帧的眼睛」了。下一帧要擦的只是
    // 这一帧画出去的那些东西（_dirty 里正好是眼睛 / 轨道 / 蓝点的包围盒）。
    // 这里千万别沿用「整屏」—— 否则进页面后的第二帧就会再推一次 434KB，
    // 白白多花 18ms 才落到「只推一小块」的稳态。
    _lastDirty = _dirty;
  }
  else
  {
    // 推屏要覆盖「擦掉的」+「新画的」两块；但下一帧只需要再擦这一次画过的地方，
    // 所以先存一份 _dirty，别让并集越滚越大（否则每帧都会退化成整屏推）。
    const Rect cur = _dirty;
    markDirtyRect(_lastDirty);
    flushRect(_dirty);
    _lastDirty = cur;
  }
}

// 推屏。眼睛快速甩动时看得见的那条横断层，是两个原因叠出来的，这里各堵一个：
//
// 1) **推屏必须跑在面板扫描线前面**（等待本身放在 tick() 最前面，这里只负责推）。
//    CO5300 是边扫描边读 GRAM 的：写进去的像素要等扫描线走到那一行才会被看见。
//    如果在扫描线正经过眼睛时往里写，眼睛上半是新的、下半是旧的 —— 横着一条
//    断面。主页早就这么干了（HomeFace::flush 里的 teSyncWait），Bloub 之前漏了，
//    所以偏偏这一页的表情一动就露断层。从帧首开始写、并且写得比扫描线快，
//    整块就是「一帧之内换完」，看不见中间态。
//
// 2) **只推脏区那一块，不推整行**。以前一律按整行推，理由写的是「多推的列
//    每行只要 0.8µs，比 memcpy 便宜」—— 这个数算错了：466px×2B 走 80MHz QSPI
//    理论 23µs，实测有效带宽约 24MB/s（writePixels 每 2KB 重排一次再阻塞 DMA），
//    也就是约 39µs 一行，多推 300 列每行白扔 25µs。眼睛只占中间 170 列，
//    按整行推等于把 2.7 倍的字节灌进总线：一条 170×220 的脏区，按矩形推 3ms，
//    按整行推 8.5ms。推屏一慢，「跑在扫描线前面」这条前提就没了，断层又回来。
//    代价是 0° 下子矩形不能再零拷贝，得先在 screen::push 里重排进 _stage；
//    那一遍是逐行 memcpy（220 行 × 2~3µs ≈ 0.7ms），比省下的 5.5ms 便宜太多。
//    整屏那种情况（w == SCREEN_W）仍然走零拷贝；「几乎整行」的脏区在
//    screen::push 里也会被扩成整行，同样命中零拷贝。
void BloubFace::flushRect(const Rect &r)
{
  // 帧首已经在 tick() 里等过了，这里只管把像素推出去
  // 竖直 / 水平裁剪、四边补到偶数格、90/180/270 的重排全部由 screen::push() 负责
  // （为什么不用 draw16bitRGBBitmap、为什么不能按行反复调 writePixels，见 screen.cpp）。
#if BLOUB_PROFILE
  const uint32_t t1 = micros();
#endif
  screen::push(r.x0, r.y0, (int16_t)(r.x1 - r.x0 + 1), (int16_t)(r.y1 - r.y0 + 1));
#if BLOUB_PROFILE
  // 调试打点：这几个数就是「真在搬像素」的时间。一帧的总时间 = 算姿势 + 推屏
  // （见 tick() 里那行 frame avg），推屏约占一半时才是真的卡在带宽上。
  Serial.printf("[BLOUB]   push %luus %dx%d\n", (unsigned long)(micros() - t1),
                (int)(r.x1 - r.x0 + 1), (int)(r.y1 - r.y0 + 1));
#endif
}
