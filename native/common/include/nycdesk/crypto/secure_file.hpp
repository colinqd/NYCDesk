// 安全落盘小工具：原子写、跨进程首次创建互斥、文件权限收窄。
//
// 为什么单独成模块：pin（pin_store）与 SRP verifier（verifier_store）都需要
// 「临时文件 + 替换 + 仅当前用户可读」这套动作。各写一份必然漂移，而这类错误
// 是**静默的安全缺陷**（半成品被当成有效文件、Everyone 可读却没人发现）。
//
// 平台差异只出现在 secure_file.cpp 的 #if 分支里（与 crypto/random.cpp 同一模式）：
//   Windows：显式 DACL（本文件所有者 FULL、SYSTEM FULL、Administrators 只读），
//            用 SetNamedSecurityInfoW 设置且禁止继承父目录 ACE（D:P）。
//   Linux  ：chmod 0600。
// 磁盘不支持 ACL（FAT/exFAT）时 Windows 路径返回 IoError，**不静默放行**：
// pin/verifier 必须放在 NTFS 上。
//
// 失败语义：所有函数返回 Status，不抛异常；失败时不留下半成品（临时文件会被删除）。

#ifndef NYCDESK_CRYPTO_SECURE_FILE_HPP_
#define NYCDESK_CRYPTO_SECURE_FILE_HPP_

#include <cstdint>
#include <string>
#include <string_view>

#include "nycdesk/common/status.hpp"

namespace nycdesk {
namespace crypto {

// 读整个文件。不存在 → NotFound；权限/IO 失败 → IoError。
Status ReadWholeFile(const std::string& path, std::string* out);

// 原子写：同目录临时文件 → 收窄权限 → rename 覆盖目标。
// 任何一步失败都会删除临时文件并返回错误；成功时目标要么是旧内容、要么是完整新内容。
// 并发写同一路径由调用方用 FileLock 串行化（本函数自身不取锁）。
Status WriteFileAtomically(const std::string& path, std::string_view content);

// 跨进程互斥锁：在目标同目录下创建 `<path>.lock` 目录。
// 目录创建是原子的，因此「谁先建目录谁先进入」；等待者按固定间隔轮询到 timeout_ms。
// 进程崩溃会残留空目录，超过 kStaleLockAge 视为陈旧并清理（清理本身也是原子的）。
// 超时返回 Status::Busy（调用方稍后重试），不静默跳过互斥。
class FileLock {
 public:
  static constexpr std::uint32_t kStaleLockAgeMs = 30000;

  FileLock() = default;
  FileLock(const FileLock&) = delete;
  FileLock& operator=(const FileLock&) = delete;
  ~FileLock();

  Status Acquire(const std::string& target_path, std::uint32_t timeout_ms);
  void Release();
  bool held() const noexcept { return held_; }

 private:
  std::string lock_path_;
  bool held_{false};
};

}  // namespace crypto
}  // namespace nycdesk

#endif  // NYCDESK_CRYPTO_SECURE_FILE_HPP_
