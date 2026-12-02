#include "shake_detect.h"

#include <Wire.h>

#include <SensorQMI8658.hpp>

#include "board_pins.h"

// ---- 节拍与滤波参数 ----
// 100Hz 一拍：手臂甩动的主峰在 5~15Hz，再低的采样率会漏峰。
#define SHAKE_TICK_MS 10
// 一阶低通系数 @100Hz：时间常数约 0.1s。重力（准静态）被滤走，
// 甩动频段的成分几乎完整保留 —— 这就是「免调零」的核心。
#define SHAKE_LP_ALPHA 0.90f

// ---- 判定参数 ----
// 第一峰（加速）阈值：比步行/桌面磕碰的常规冲击高，比用力一甩低。
// 太低的话拿着设备走两步就自己翻页，太高了轻甩没反应，实测再调。
#define SHAKE_PEAK_G 0.45f
// 第二峰（减速收势）阈值：物理上必然出现，但幅度随收势轻重而变，放宽。
#define SHAKE_PEAK2_G 0.25f
// 两峰最大间隔：一次完整甩动不超过 300ms，超过就不是同一次动作。
#define SHAKE_PEAK2_MS 300
// 触发后的锁存：主页翻页动画约 300ms+，锁存挡住动画收尾时的余震二次触发。
#define SHAKE_LOCKOUT_MS 600
// 长时间没轮询（刚回到主页）后，滤波器重新收敛前不判甩动。
#define SHAKE_WARMUP_MS 400

bool ShakeDetect::begin()
{
  if (_imu)
    return true;

  _imu = new SensorQMI8658();
  // Wire 已由触摸拉起；这里再传一次引脚号是无害的（Wire.begin 幂等）。
  if (!_imu->begin(Wire, QMI8658_L_SLAVE_ADDRESS, IIC_SDA, IIC_SCL))
  {
    Serial.println("[IMU] QMI8658 not found, 晃动翻页不可用（查 I2C 扫描有没有 0x6B）");
    delete _imu;
    _imu = nullptr;
    return false;
  }

  // 只开加速度计：±8g 用力甩也不会削顶；LPF_OFF 是让芯片端低通别把峰
  // 抹平 —— 我们要做自己的高通，前级再叠一层低通会把 5~15Hz 的主峰吃掉一截。
  if (!_imu->configAccelerometer(SensorQMI8658::ACC_RANGE_8G,
                                 SensorQMI8658::ACC_ODR_250Hz, SensorQMI8658::LPF_OFF))
  {
    Serial.println("[IMU] QMI8658 accel config FAILED, 晃动翻页不可用");
    delete _imu;
    _imu = nullptr;
    return false;
  }

  // configAccelerometer 只在「进入前已使能」时才会在末尾重新使能
  // （源码是 if (en) enableAccelerometer()），出厂复位后 accel 是关的，
  // 它照样返回 true。不显式使能的话 getAccelerometer() 会在
  // 「_accel_enabled == false」处直接返回，一次 I2C 都不发 —— 症状就是
  // 初始化全绿但读不到任何数据。
  if (!_imu->enableAccelerometer())
  {
    Serial.println("[IMU] QMI8658 enableAccelerometer FAILED, 晃动翻页不可用");
    delete _imu;
    _imu = nullptr;
    return false;
  }

  // 自检读一帧：静默失败最难查 —— 读不到数时 poll() 每次都提前返回，界面上毫无痕迹。
  // 正常不打印，只有异常才报出来并放弃初始化。
  float tx, ty, tz;
  if (!_imu->getAccelerometer(tx, ty, tz))
  {
    Serial.println("[IMU] QMI8658 self-read FAILED, 数据通路异常，晃动翻页不可用");
    delete _imu;
    _imu = nullptr;
    return false;
  }

  Serial.println("[IMU] QMI8658 ready, accel-only ±8g @250Hz"); // 开机一行状态，和其他模块一致

  _warmupUntil = millis() + SHAKE_WARMUP_MS;
  return true;
}

int8_t ShakeDetect::poll()
{
  if (!_imu)
    return 0;

  const uint32_t now = millis();
  if (_lastTickMs && now - _lastTickMs < SHAKE_TICK_MS)
    return 0;
  _lastTickMs = now;

  float ax, ay, az;
  if (!_imu->getAccelerometer(ax, ay, az))
    return 0; // 偶发读失败直接丢掉这一拍，下一拍照常
  const float a[3] = {ax, ay, az};

  // 刚回到主页（或首拍）：低通里的旧重力估计已经不可信，直接拿当前读数
  // 当基准。不需要静止配合 —— 就算这一拍设备在动，WARMUP 期间不判甩动，
  // 低通几百毫秒内自然跟上。
  if (!_lastPollMs || now - _lastPollMs > 1000)
  {
    for (int i = 0; i < 3; i++)
      _gv[i] = a[i];
    _warmupUntil = now + SHAKE_WARMUP_MS;
    _state = S_IDLE;
  }
  _lastPollMs = now;

  // 高通差分：零偏在 a 与 lpf(a) 里同时存在，相减即消，这就是免调零的来源。
  // 先取差分再更新低通，差分用的是上一拍的重力估计（差一拍不影响峰形）。
  const float linX = a[0] - _gv[0];
  const float linY = a[1] - _gv[1];
  const float linZ = a[2] - _gv[2];
  for (int i = 0; i < 3; i++)
    _gv[i] += SHAKE_LP_ALPHA * (a[i] - _gv[i]);

#if SHAKE_DEBUG_LOG
  if (fabsf(linX) > 0.2f || fabsf(linY) > 0.2f || fabsf(linZ) > 0.2f)
    Serial.printf("[SHAKE] lin x=%+.2f y=%+.2f z=%+.2f (up=axis%d)\n",
                  linX, linY, linZ, SHAKE_UP_AXIS);
#endif

  // 只看映射到「屏幕上方向」的那一根轴：单一手势只挑一根轴判定，
  // 比三轴合矢量阈值更抗走路/背包里的杂乱晃动。
  const float linRaw = (SHAKE_UP_AXIS == 0) ? linX
                       : (SHAKE_UP_AXIS == 1) ? linY
                                              : linZ;
  const float lin = (SHAKE_UP_SIGN > 0) ? linRaw : -linRaw;

  if (now < _warmupUntil)
    return 0;

  switch (_state)
  {
  case S_IDLE:
    if (fabsf(lin) > SHAKE_PEAK_G)
    {
      _state = S_ARMED;
      _stateMs = now;
      _dir = (lin > 0) ? +1 : -1;
    }
    break;

  case S_ARMED:
    // 等反向减速峰：甩出去（+）之后手必然把它收住（−），两峰都齐才算一次
    // 完整甩动。等不到就超时放弃 —— 磕碰往往只有孤立的单峰。
    if (lin * _dir < -SHAKE_PEAK2_G)
    {
      _state = S_IDLE;
      if (now - _lastTrigMs >= SHAKE_LOCKOUT_MS)
      {
        _lastTrigMs = now;
        return _dir;
      }
    }
    else if (now - _stateMs > SHAKE_PEAK2_MS)
    {
      _state = S_IDLE;
    }
    break;
  }

  return 0;
}
