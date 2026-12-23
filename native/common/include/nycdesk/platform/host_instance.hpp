// 被控端宿主的**单实例所有权**（契约）：同一设备身份只能有一个生产宿主在跑。
//
// 为什么需要它：设备身份是每台机器一份的，两个宿主拿同一个 device_id 同时注册，
// 后注册的会把先前那条在线注册顶掉——先前那条的主人（可能正在远控）会毫无征兆掉线。
// 此前桌面壳靠 `tasklist` 猜"有没有别人在跑"，猜错就只能把红字丢给用户去杀进程。
//
// 三层分工：
//   * common（本文件 + host_instance_meta.cpp）：命名、元数据格式、参数摘要，纯字符串；
//   * 平台层（win_media / linux_media）：操作系统级互斥、进程存活核对、文件落盘；
//   * 桌面壳：读元数据决定「接管 / 一键重起」，不自己判断进程身份。
//
// 两条硬口径：
//   1. 锁名里的身份摘要由**身份作用域**（生产 = 身份目录）派生，不是 PID、不是端口；
//      换身份目录就是另一台"设备"，两者本就该能并存。
//   2. 测试档位（--profile test）用独立作用域，绝不写生产身份、绝不占生产锁；
//      并且生产宿主在跑时**拒绝启动**（测试台不该把人正在用的被控端顶掉）。

#ifndef NYCDESK_PLATFORM_HOST_INSTANCE_HPP_
#define NYCDESK_PLATFORM_HOST_INSTANCE_HPP_

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace nycdesk {
namespace platform {

enum class HostProfile {
  kProduction,
  kTest,
};

// 机读的档位名（"prod" / "test"）：日志、锁名、元数据三处必须用同一个串。
const char* HostProfileName(HostProfile profile);

// 一个宿主的身份盘点：谁在跑、跑的哪份二进制、哪套参数、占的哪个端口。
//
// 这些字段是桌面壳"接管"的唯一依据：路径+大小+修改时间相同才算同一份二进制，
// 参数摘要相同才算同一套配置。少任何一项，接管都可能接管到另一个东西。
struct HostInstanceOwner {
  int pid{0};
  // 起这个宿主的进程（`--parent-pid`）。0 = 没有生命周期绑定：命令行手工起的宿主，
  // 或 2026-12-02 之前没有这一位的旧版本。桌面壳据此判断"这个宿主还有没有主人" ——
  // 没有主人且启动它的那一头已经不在了，就是孤儿（见 duplicate_host_probe 的 orphan）。
  int parent_pid{0};
  // 进程创建时间（Windows = FILETIME，100ns 自 1601；Linux = /proc 的 starttime tick）。
  // 单独记它是因为 PID 会被复用：只按 PID 核对进程名，迟早杀错/接管错一个进程。
  std::uint64_t start_time{0};
  std::string profile;
  // 作用域摘要（16 hex）：与锁名同源，桌面壳不用它做判定，只用来对照日志。
  std::string scope_key;
  std::string exe_path;
  std::uint64_t exe_size{0};
  std::uint64_t exe_mtime_ms{0};
  std::uint16_t port{0};
  // 启动参数摘要（argv[1..] 以 0x1F 连接后 SHA-256 的小写 hex）。精确比较，
  // 别做"参数差不多就算同配置"；用摘要而不是原文，是因为 argv 里可能带口令类参数。
  std::string args_sha256;
};

struct HostInstanceRequest {
  HostProfile profile{HostProfile::kProduction};
  // 身份作用域原始串：生产 = 规范化后的身份目录；测试 = 独立派生标签。
  std::string scope;
  // 元数据落盘目录（本用户私有，桌面壳读同一份）。
  std::string metadata_directory;
  std::string exe_path;
  std::uint16_t port{0};
  std::string args_sha256;
  // 起这个宿主的进程（宿主壳的 `--parent-pid`）；0 = 没有绑定，照旧原样写进记录。
  int parent_pid{0};
};

struct HostInstanceResult {
  enum class Kind {
    kAcquired,     // 没有其他实例，锁已由本进程持有
    kAdopted,      // 抢到了一把无主锁（前任已死）；stale_pid 是那位前任
    kRefused,      // 有另一个实例（或不明的持有者）；owner 可能是它
    kUnavailable,  // 拿不到锁：环境问题（拿不到目录 / 系统调用失败）
  };

  Kind kind{Kind::kUnavailable};
  // 本进程 PID（kRefused 时 owner 是别人，日志里的 pid= 仍应是"我"）。
  int self_pid{0};
  // 当前持有者：acquired/adopted 时是自己，refused 时是那位持有者（可能为空）。
  HostInstanceOwner owner{};
  // adopted 时被接管的那位（已死的）前任 PID：日志里要留一条可查的痕迹。
  int stale_pid{0};
  // 机读原因，直接进日志：another_instance / production_running / holder_unverified /
  // held_without_metadata / already_acquired / no_app_data_directory / create_mutex_failed ...
  std::string reason;
};

// 取锁。**不等待**：另一个实例在跑时立刻返回 kRefused，由调用方决定接管还是报错。
//
// 测试档位在取自己的锁之前，会先扫同一目录下**所有**生产记录：只要有一个还活着就拒绝
// （production_running）。按"同一目录"而不是"同一个 scope"判，是因为测试台的意义就是
// 不碰生产身份——它连生产锁的名字都不该知道。
HostInstanceResult AcquireHostInstance(const HostInstanceRequest& request);

// 放锁并删掉自己的元数据。只能由持有者调用；进程异常退出时由操作系统回收互斥。
void ReleaseHostInstance();

// 读某作用域的元数据（不判断存活）。测试档位用它探生产；桌面壳另有自己的实现。
bool ReadHostInstanceOwner(const std::string& metadata_directory, HostProfile profile,
                           const std::string& scope, HostInstanceOwner* owner);

// 元数据里的那个进程是否还是它：PID 存在、镜像名是 nycdesk_host、创建时间对得上。
bool HostInstanceProcessMatches(const HostInstanceOwner& owner);

// 本进程的可执行文件全路径；拿不到时返回空串（元数据里那几项就留空，接管会因此拒绝）。
std::string SelfExecutablePath();

// ---------------------------------------------------------------------------
// 纯字符串层（common 实现，两个平台逐字节一致；单测钉住）
// ---------------------------------------------------------------------------

// 作用域 → 16 hex 摘要。FNV-1a 64：这里只需要"同一目录同一串、不同目录不同串"，
// 不需要抗碰撞，也就不必让锁名依赖平台层的密码学实现。
std::string HostInstanceScopeKey(const std::string& scope);

// 命名互斥的名字（不含 `Local\` 前缀，平台层自己加）。形如：
//   NYCDesk.Host.prod.<16 hex>
std::string HostInstanceLockName(const std::string& scope_key, HostProfile profile);

// 元数据文件名，形如 `host-instance-prod-<16 hex>.lock`。
// 文件是**记录**，不是互斥本身：真正的互斥是命名互斥体；记录让桌面壳知道该接管谁。
std::string HostInstanceMetadataFileName(const std::string& scope_key, HostProfile profile);

// argv[1..] → 0x1F 连接后 SHA-256（小写 hex）。桌面壳用同一段规则算出"我会传的参数"。
//
// 调用方要把**生命周期**参数（宿主壳的 `--parent-pid <pid>`）剔掉再传进来：壳每次启动
// 自己那一头的 PID 都不同，留在摘要里会让"本版本、同配置"永远不成立，接管就永远不可用。
// 两边各自的剔除点见 native/host/main.cpp 与 controlled_host.dart 的 argumentsDigest。
std::string HostInstanceArgumentsDigest(const std::vector<std::string>& arguments);

std::string FormatHostInstanceOwner(const HostInstanceOwner& owner);
bool ParseHostInstanceOwner(const std::string& text, HostInstanceOwner* owner);

// 元数据的目录内落盘/读取：读不到返回 false（不存在、损坏都算 false）。
// 实现放在 common（格式与文件读写都是同一份逻辑）；平台层只提供进程存活判定。
bool WriteHostInstanceOwner(const std::string& metadata_directory,
                            const std::string& file_name, const HostInstanceOwner& owner);
bool ReadHostInstanceOwnerFile(const std::string& metadata_directory,
                               const std::string& file_name, HostInstanceOwner* owner);
// 只删"属于这个 PID"的那份，避免误删接管者的记录。
void RemoveHostInstanceOwnerFile(const std::string& metadata_directory,
                                 const std::string& file_name, int pid);

// 当前进程持有锁后的元数据位置：平台层拿到锁后记下，ReleaseHostInstance 时按它删记录。
// 为什么放 common：两个平台的「记下目录/文件名/PID」与「只删属于自己的那份」逐字相同，
// 各写一份迟早有一份漏清。
void RememberHostInstanceMetadata(const HostInstanceRequest& request, const std::string& scope_key,
                                  int pid);
void ForgetHostInstanceMetadata();

// 同一目录里有没有活着的生产宿主（测试档位取锁前用）。`is_live` 由平台层提供：
// 记录读得对不对是 common 的事，进程还活着没有只有 OS 知道。
bool AnyLiveProductionOwner(const std::string& metadata_directory,
                            const std::function<bool(const HostInstanceOwner&)>& is_live,
                            HostInstanceOwner* owner);

// 把"本进程是谁"拼成记录：PID / 创建时间 / 可执行文件三项事实由平台层提供。
HostInstanceOwner MakeHostInstanceOwner(const HostInstanceRequest& request,
                                        const std::string& scope_key, int pid,
                                        std::uint64_t start_time,
                                        std::uint64_t exe_size,
                                        std::uint64_t exe_mtime_ms);

// 取到锁**之后**的共同收尾：查前任记录（死锁 → adopted）、写自己的记录、给出结果。
// 两个平台的这段顺序必须一模一样，否则"接管"在其中一个平台会静默退化成"新启动"。
HostInstanceResult CompleteHostInstanceAcquisition(
    const HostInstanceRequest& request, const std::string& scope_key, int pid,
    std::uint64_t start_time, std::uint64_t exe_size, std::uint64_t exe_mtime_ms,
    bool (*is_live)(const HostInstanceOwner&));

// 锁被另一个实例持有时的共同判定：读记录 → 核对存活 → 给出 kRefused 与机读原因。
// missing_reason 是"读不到记录"时的原因（Windows 上区分超时/等待失败，POSIX 只有前者）。
HostInstanceResult HostInstanceRefusedByHolder(const HostInstanceRequest& request,
                                               bool (*is_live)(const HostInstanceOwner&),
                                               const char* missing_reason);

// 取锁**之前**的三条共同前置：已经持有 / 实例目录或 scope 为空 / 测试档位被生产占用。
// 命中时填好 result 并返回 true（调用方立即 return result）。三条的顺序与措辞也是契约：
// "已持有"必须先于其它判断，否则第二次获取会用 "no_app_data_directory" 掩盖真实原因。
bool HostInstancePrecheck(const HostInstanceRequest& request, bool already_held,
                          bool (*is_live)(const HostInstanceOwner&), HostInstanceResult* result);

// 测试档位取锁**之前**的生产检查：同一实例目录里有活着的生产宿主就填好 result 并返回 true。
bool HostInstanceTestProfileBlocked(const HostInstanceRequest& request,
                                    bool (*is_live)(const HostInstanceOwner&),
                                    HostInstanceResult* result);

// 进程创建时间（与 HostInstanceOwner::start_time 同一口径）；取不到返回 0。
std::uint64_t ProcessStartTime(int pid);

// 拿到锁之后的最后一段：默认可执行路径 → 二进制事实 → 收尾（查前任记录 / 写自己 / 出结果）。
// 两端逐字相同，差别只有「文件大小与修改时间怎么取」（Windows 用句柄信息，POSIX 用 stat），
// 所以由平台把 exe_facts 交进来。这几项里任何一项漏填，接管都会静默退化成"新启动"。
//
// 为什么是 inline 定义在头里而不是 common 的 .cpp：common 至今不直接引用平台符号
// （CompleteHostInstanceAcquisition 的存活判定也是由调用方传进来的），把它放进归档会让
// 「只链 common、不带平台实现」的测试目标缺符号 —— 实测 nycdesk_tests.exe 链接失败。
// 头里的 inline 只在使用它的平台 TU 里实例化，依赖方向不变。
inline HostInstanceResult FinishHostInstanceAcquisition(
    const HostInstanceRequest& request, const std::string& scope_key, int pid,
    void (*exe_facts)(const std::string&, std::uint64_t*, std::uint64_t*)) {
  HostInstanceRequest effective = request;
  if (effective.exe_path.empty()) {
    effective.exe_path = SelfExecutablePath();
  }
  std::uint64_t exe_size = 0;
  std::uint64_t exe_mtime_ms = 0;
  exe_facts(effective.exe_path, &exe_size, &exe_mtime_ms);
  return CompleteHostInstanceAcquisition(effective, scope_key, pid, ProcessStartTime(pid), exe_size,
                                         exe_mtime_ms, &HostInstanceProcessMatches);
}

// RAII：函数任何一条返回路径都放锁。空对象（没取到锁）什么也不做。
class HostInstanceGuard {
 public:
  HostInstanceGuard() = default;
  HostInstanceGuard(const HostInstanceGuard&) = delete;
  HostInstanceGuard& operator=(const HostInstanceGuard&) = delete;
  ~HostInstanceGuard() { ReleaseHostInstance(); }
};

}  // namespace platform
}  // namespace nycdesk

#endif  // NYCDESK_PLATFORM_HOST_INSTANCE_HPP_
