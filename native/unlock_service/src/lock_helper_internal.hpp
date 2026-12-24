// lock_helper_win.cpp 内部共享声明：共享段读写、锁屏输入注入与桌面推进。
//
// 为什么单独一个头：lock_helper_win.cpp 拆成三个 TU（主循环 / 共享段读写 /
// 输入与桌面动作）之后的内部契约，不属于公开接口。

#ifndef NYCDESK_UNLOCK_LOCK_HELPER_INTERNAL_HPP_
#define NYCDESK_UNLOCK_LOCK_HELPER_INTERNAL_HPP_

#include <windows.h>

#include <cstdint>
#include <string>

#include "nycdesk/unlock/lock_share.hpp"
#include "nycdesk/unlock/platform.hpp"

namespace nycdesk {
namespace unlock {
namespace lock_helper_detail {

// 合成路径（DDA / PrintWindow）出来的帧低于这个亮度就当「没拿到」，退回下一条路径。
// 与宿主侧 capture_black 的阈值同一口径：真机解锁界面的实测亮度是 35.3，纯黑是 0.0。
constexpr double kMinCompositedLuma = 8.0;

// DDA 初始化失败后的重试间隔：D3D11 设备创建是毫秒级的，每拍重试会把采集循环拖垮。
constexpr ULONGLONG kDupInitRetryMs = 1000;

constexpr DWORD kFrameIntervalMs = 66;  // 15fps：登录界面是静态的，足够跟手又不烧 CPU
// 掀幕布之后等界面画完再点第二下：锁屏界面重绘是本地操作，600ms 够它把密码框画出来。
constexpr DWORD kAdvanceSettleMs = 600;
// 解锁退出后心跳再撑多久：宿主确认解锁要等 3 秒（过滤切桌面造成的假解锁事件），
// 这 3 秒里助手若立刻停心跳，宿主会把正常解锁判成 helper_stale / acquire_fault。
// 5 秒 = 3 秒确认窗口 + 余量；宿主 Stop() 会提前置 stop_event 让助手立刻退出。
constexpr ULONGLONG kUnlockHeartbeatGraceMs = 5000;
// 推进失败后的重试间隔与次数上限：失败一次就放弃会让界面永远停在壁纸屏
// （2026-12-22 11:24 现场：`ok=0 err=5` 之后再也没有第二次推进，`.7` 冻在壁纸上）。
constexpr DWORD kAdvanceRetryMs = 500;
constexpr std::uint32_t kAdvanceMaxAttempts = 20;
// 全黑帧判据：标准差低于这个值就是「整屏一个颜色」。真实锁屏（头像 + 文字 + 按钮）
// 实测标准差在 20 以上，全黑帧接近 0 —— 两者差一个数量级，不会混。
constexpr double kBlackFrameSpread = 3.0;
// 连续多少拍全黑才判定「这条采集路真的拿不到内容」：单拍可能是切换瞬间。
constexpr std::uint32_t kBlackFrameLimit = 10;
// 静止画面下强制发帧的间隔（见 PublishFrame 的 force）。
constexpr ULONGLONG kForcePublishMs = 2000;
// 空闲抑制的间隔。Windows 的锁屏空闲超时约 4 分钟，60 秒一次留足余量。
constexpr ULONGLONG kKeepAliveMs = 60000;
// 「退回壁纸屏」的亮度判据：密码框那一屏与壁纸屏的整屏平均亮度差远超这个值。
constexpr double kStageLumaDelta = 8.0;
constexpr ULONGLONG kBindTimeoutMs = 6000;

struct Share {
  HANDLE mapping{nullptr};
  LockShareHeader* header{nullptr};
  std::uint8_t* base{nullptr};
  HANDLE frame_event{nullptr};
  HANDLE input_event{nullptr};
  HANDLE stop_event{nullptr};
  HANDLE ready_event{nullptr};
  LockShareLayout layout{};
  LockInputRecord* ring{nullptr};
  std::uint8_t* frames{nullptr};
  std::uint32_t max_width{0};
  std::uint32_t max_height{0};
  // OpenShare 时校验过的输入环容量缓存：消费循环只用它，不每次重读共享内存
  // （NYCD-352 F-07：共享内存里的 input_capacity 同会话可写）。
  std::uint32_t input_capacity{0};
};

void LogHelper(int session_id, const std::string& text);
void CloseShare(Share* share);
bool OpenShare(const LockScreenHelperOptions& options, Share* share, std::string* detail);
std::string InputDesktopName(HDESK* out_desktop);
void FillHeader(Share* share, const LockScreenStart& target, std::uint32_t width,
                std::uint32_t height);
bool PublishFrame(Share* share, const void* pixels, std::uint32_t width, std::uint32_t height,
                  bool force = false);
int CountVisibleWindows();
bool RevealCurtain(std::string* detail);
bool ClickLogonUIWindow(std::string* detail);
bool AdvanceToPasswordScreen(std::string* detail);
bool NudgeIdle();
void DrainInput(Share* share, bool inject, std::uint32_t* skipped, int session_id);

}  // namespace lock_helper_detail
}  // namespace unlock
}  // namespace nycdesk

#endif  // NYCDESK_UNLOCK_LOCK_HELPER_INTERNAL_HPP_
