#pragma once

#include <Arduino_GFX_Library.h>

#include "bloub_data.h"
#include "board_pins.h"
#include "cjk_font.h"

// ============================================================
// bloub —— 会眨眼的小墨点（一个可进入的功能页）
//
// 形象来自 https://github.com/jeremy-prt/bloub （MIT）：一个填充的团块 + 两只
// 眼睛，没有别的。原项目里有**两套互不相干的东西**，这里照同样分法：
//
//   1. 表情（BLOUB_EXPRESSIONS，16 张）：**只靠眼睛**。头的朝向、两眼间距、
//      胶囊的宽高、每只眼自己的倾斜、睁开程度 —— 身体一个像素都不画。
//   2. 动画（REACTIONS，9 个）：身体在变形（蛋形 / 六边形 / 三个点 / 小球 /
//      三角 + 轨道环），眼睛跟着身体走。每个动画带自己量出来的脸，不套表情。
//
// 两套都满足「姿势是时间 t 的纯函数」：没有跨帧累积的状态，所以息屏唤醒、
// 切页回来、戳到手抖，都不会留下奇怪的中途姿态。
//
// 待机：自动随机换表情（几秒一张）+ 眨眼 + 视线漂移。
// 戳一下屏幕：演一个动画，演完回到待机（表情保持不变）。
//
// 三处和原版的差别（都是有意的）：
//   1. 团块半径 = 屏幕半径，**占满整屏**：屏幕边缘就是轮廓边缘。原版那张纸白
//      的底不存在了，背景是纯黑的，所以身体用近黑的墨色（#1c1c22）——看着是黑，
//      但轮廓和小形状（思考的三个点、休眠的小球）还分得出来。
//   2. 眼睛画成白色。原版是黑身体上挖的洞（洞里透纸色）；这里背景也是黑的，
//      洞里透出来什么都没有，所以直接把眼睛画白，效果一样。
//   3. 表情做成「自动随机轮换」，不搬原版那个时间线编辑器。
//
// 渲染上还有两条和原版对应的小机关：
//   - 眼睛是球面切平面上的椭圆投影（带透视：外侧那只更窄更小），不是贴图；
//   - 眼睛按轮廓逐行裁剪，身体缩成蛋形/六边形/三角形时自动被剪掉。
// ============================================================

// 姿势：单位是「静止时球体的半径 = 1」，和 bloub_data.h 的轮廓数据同一套坐标
struct BloubEyeCfg
{
  float w, h;   // 眼睛的局部宽 / 高
  float open;   // 1 = 睁开，0 = 闭上
  float tilt;   // 这只眼自己的倾斜（度，正 = 胶囊上端向右）
};

struct BloubDot
{
  float x, y, r;
};

struct BloubPose
{
  float radii[BLOUB_SAMPLES];   // 轮廓：64 个角度上的半径
  float rot, cx, cy;            // 轮廓的旋转与中心偏移
  float yaw, pitch, roll;       // 头的朝向（球面），度
  float split;                  // 两只眼的半间距，度
  BloubEyeCfg eyes[2];          // [0] 内侧眼，[1] 外侧眼
  float eyeAlpha;
  BloubDot dots[2];             // 思考 / 休眠时额外的点
  uint8_t dotCount;
  bool hasNotif;                // 通知的蓝点 + 身体上的缺口
  float nx, ny, nr, notch;
  float arcAlpha[6];            // 轨道环各自的透明度
};

class BloubFace
{
public:
  void begin(Arduino_GFX *panel, Arduino_Canvas *canvas);

  void tick();

  // 下一帧整屏重绘，并把动画复位到待机（进入页面 / 息屏唤醒后都走这里）
  void invalidate();

  // 圆屏任意位置点一下都算「戳它」：换下一个反应
  bool onTouch(int16_t x, int16_t y);

private:
  struct Rect
  {
    int16_t x0, y0, x1, y1;
  };

  void composePose(BloubPose &out, float t) const;
  void composeIdle(BloubPose &out, float t) const;
  void applyLiveliness(BloubPose &p, float t) const;

  // 开始一次反应（戳屏和自动切换共用这条路径）
  void startReaction(uint8_t idx, float t);
  // 重新排一次「待机多久后自己换一个」的计时
  void armIdle(float t, bool first = false);
  // 从当前能播的反应里随机挑一个，不和上一次重复
  uint8_t pickRandomReaction();
  // 换一张表情（和上一个不重复），并把形变计时重新排上
  void startExpression(uint8_t idx, float t, bool instant = false);
  uint8_t pickRandomExpression();
  uint32_t nextRand();

  void renderFrame(bool full);
  void buildSilhouette(const BloubPose &p);
  void fillSilhouette(uint16_t color);
  void drawEye(const float frame[6], float w, float h, float lid, float alpha);
  void fillDisc(float cx, float cy, float r, uint16_t color, float alpha);
  void strokeSeg(float x0, float y0, float x1, float y1, float width, uint16_t color,
                 float alpha);
  void drawArcs(const BloubPose &p, float t, bool front);

  void flushRect(const Rect &r);
  void markDirty(float x, float y);
  void markDirtyRect(const Rect &r);

  Arduino_GFX *_panel = nullptr;
  Arduino_GFX *_gfx = nullptr;
  Arduino_Canvas *_canvas = nullptr;
  CjkSurface _surf = {nullptr, 0, 0, nullptr};

  // 轮廓多边形：64 个采样点 → 4 倍细化的 Catmull-Rom，共 256 点（末点重复首点）
  float _px[BLOUB_SAMPLES * 4 + 1];
  float _py[BLOUB_SAMPLES * 4 + 1];
  uint8_t _cov[SCREEN_W];        // 一行像素的覆盖率累加（1/16 单位）
  int16_t _rowX0[SCREEN_H];      // 每行轮廓的左右边界（眼睛裁剪用）
  int16_t _rowX1[SCREEN_H];

  uint16_t *_stageBuf = nullptr; // 局部推屏暂存（PSRAM）

  BloubPose _cur;                // 当前姿势（不含抖动，供下一次形变当起点）
  BloubPose _from;               // 形变起点

  float _t0 = 0;                 // 进入页面的时刻（秒）
  float _reactT0 = 0;            // 本次反应开始的时刻
  float _morphT0 = -100.0f;      // 本次形变开始的时刻
  float _morphDur = 0.0f;
  float _blinkHideT0 = -100.0f;  // 形变被一个眨眼盖住的起始时刻
  uint8_t _reaction = 0xFF;      // 当前反应下标（0xFF = 待机）
  bool _reacting = false;

  float _idleT0 = 0;             // 这次待机从何时开始
  float _idleWait = 0;           // 这次待机要等多久才自己换一个（秒）
  uint8_t _lastReaction = 0xFF;  // 上一次演的是什么（随机时避开它，免得连着重复）

  // ---- 表情：和上面那套动画完全独立 ----
  // 动画是身体在变形（眼睛跟着走）；表情只动眼睛（头朝向 / 间距 / 宽高 / 倾斜 /
  // 睁开），一个像素的身体都不用画，所以纯黑底上照样成立。
  // 只有待机会套用表情：动画各自带视频里量出来的脸，那是动画的一部分。
  uint8_t _expr = 0;             // 现在这张脸
  uint8_t _exprFrom = 0;         // 上一张，用来做过渡
  float _exprT0 = -100.0f;       // 这次换表情从何时开始
  float _exprWait = 0;           // 隔多久换下一张
  uint32_t _rng = 0x2545F491u;   // mulberry32 的种子（begin 时用硬件随机数覆盖）

  Rect _dirty = {0, 0, -1, -1};      // 本帧画到的区域
  Rect _lastDirty = {0, 0, -1, -1};  // 上一帧的区域（非整屏重绘时要先擦掉）

  uint32_t _lastFrameMs = 0;
  bool _forceDraw = true;
};
