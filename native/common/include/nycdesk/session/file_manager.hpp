// 远端文件管理器的写操作（schema_rev 31，NYCD-264）。
//
// 这一层只做**命名空间操作**：建目录、删除、移动、改名、批量 stat、复制。字节仍然只走
// rev 21 的 file_offer/chunk/done；复制是宿主自己读自己写，"下载再上传"没有出现在任何
// 一条路径上。
//
// 分成三个可独立验证的部分：
//   * 路径：全部复用 file_browse 的归一 + 根内解析。写操作与浏览走同一条边界判定，
//     否则"能看见但删不掉"或更贵的"能删根外"迟早出现；
//   * 单步操作（mkdir/delete/move/rename/stat）：同步完成，结果直接填应答；
//   * 复制：枚举条目 → 由宿主循环 PumpCopy 推进。为什么要 Pump 而不是一次性复制：
//     一次复制 1000 个文件会把会话线程占住几十秒，视频与输入全部停摆；进度也必须
//     从**真实完成量**产生，不能是客户端自己爬的假进度。
//
// 线程纪律：宿主会话线程独占调用（处理器与 PumpCopy 不并发）。事件经回调送出，
// 回调里只做入队，不阻塞。

#ifndef NYCDESK_SESSION_FILE_MANAGER_HPP_
#define NYCDESK_SESSION_FILE_MANAGER_HPP_

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "nycdesk/common/status.hpp"
#include "nycdesk/errors_gen.hpp"
#include "nycdesk/protocol_gen.hpp"

namespace nycdesk {
namespace session {

// 一次 stat 请求最多查多少条。一条约 100 B，4096 条约 400 KB，仍在 max_message_bytes 内；
// 超过就整条拒绝而不是截断 —— 截断会让客户端以为"后面那些我查过了"，排序会静默出错。
inline constexpr std::size_t kStatBatchMax = 4096;

// 复制进度节流：最快 200ms 一条。更密只会让链路与 UI 都白忙，而 200ms 已经足够让用户
// 判断"在动"；条目完成时另有强制一条，所以小文件批不会看起来卡住。
inline constexpr std::uint64_t kCopyProgressIntervalMs = 200;

// 单次 PumpCopy 默认最多搬多少字节（即使时间预算还有剩余）。两个上限都要有：时间预算
// 防止占住会话线程，字节上限防止"一次 read/write 很快"时把一整秒的时间花在磁盘上。
inline constexpr std::uint64_t kCopyPumpBytes = 4ull * 1024ull * 1024ull;

class FileManager {
 public:
  using ProgressSink = std::function<void(const protocol::FileCopyProgress&)>;
  using DoneSink = std::function<void(const protocol::FileCopyDone&)>;

  FileManager(std::string root, bool enabled);
  ~FileManager();

  FileManager(const FileManager&) = delete;
  FileManager& operator=(const FileManager&) = delete;

  void OnMkdir(const protocol::FileMkdir& request, protocol::FileMkdir* response) const;
  void OnDelete(const protocol::FileDelete& request, protocol::FileDelete* response) const;
  void OnMove(const protocol::FileMove& request, protocol::FileMove* response) const;
  void OnRename(const protocol::FileRename& request, protocol::FileRename* response) const;
  void OnStat(const protocol::FileStat& request, protocol::FileStat* response) const;

  // 返回 true = 受理；false 时 response 已经带 error_code/message。受理后由 PumpCopy 推进。
  bool OnCopyStart(const protocol::FileCopyStart& request,
                   protocol::FileCopyStart* response);

  // 会话线程每拍调用。now_ms 用会话时钟（与其它超时同源），budget_us 是本拍时间预算。
  void PumpCopy(std::uint64_t now_ms, std::uint64_t budget_us,
                const ProgressSink& on_progress, const DoneSink& on_done);

  // 取消在途复制（会话结束 / 对端断开）。已完成条目保留，发一条 partial 的 done。
  void CancelCopy(const ProgressSink& on_progress, const DoneSink& on_done,
                  std::uint64_t now_ms);

  bool copy_active() const noexcept { return job_ != nullptr; }
  const std::string& root() const noexcept { return root_; }
  bool enabled() const noexcept { return enabled_; }

 private:
  struct CopyItem {
    std::string source_absolute;  // 词法绝对路径
    std::string relative;         // 相对根（报告与进度用）
    std::string dest_suffix;      // 相对顶层目标根的路径（根项为空）
    std::uint32_t group{0};       // 属于哪个源（roots 的下标）
    bool is_root{false};
    bool is_dir{false};
    std::uint64_t size{0};
    // 枚举阶段就确定的失败（符号链接指向目录/根外）：留到 StartItem 时如实上报，
    // 这样总条目数（entries_total）从第一条进度起就是真的。
    std::string failure_code;
    std::string failure_message;
  };

  struct CopyRoot {
    std::string source_absolute;
    std::string relative;
    std::string name;
    std::string dest_absolute;  // 冲突策略解析后的最终目标（StartItem 时才定）
    bool resolved{false};
    bool blocked{false};        // 整个源被跳过/拒绝（目录已存在且策略为 Fail/Skip）
    bool blocked_is_failure{false};
  };

  struct CopyJob {
    std::string id;
    std::string dest_dir_absolute;
    protocol::FileConflictPolicy conflict{protocol::FileConflictPolicy::Fail};
    std::vector<CopyItem> items;
    std::vector<CopyRoot> roots;
    // 嵌套目录改名时的前缀重映射（长前缀优先）。条目按先序枚举，父目录先于子项，
    // 所以子项一定能看到父目录刚写进来的映射。
    std::vector<std::pair<std::string, std::string>> remaps;
    // 失败目录的子树不再逐条尝试（每条都撞同一个错误只会刷屏）；这些条目仍计入已处理。
    std::vector<std::string> skip_prefixes;
    std::size_t index{0};
    std::uint32_t entries_done{0};
    std::uint32_t failed{0};
    // 待复制总字节：枚举结束一次算定，进度/结束消息直接取用（不能每条进度重算）。
    std::uint64_t bytes_total{0};
    std::uint64_t bytes_done{0};
    std::uint64_t last_progress_ms{0};
    bool progress_forced{false};

    std::FILE* input{nullptr};
    std::FILE* output{nullptr};
    // 64 KiB 拷贝缓冲放进 job 复用：每次 PumpCurrentFile 都新建一块是每拍一次堆分配。
    std::vector<char> copy_buffer;
    std::string current_relative;
    std::string current_dest;
    std::uint64_t current_file_bytes{0};
    bool current_write_failed{false};
    std::vector<protocol::FileOpFailure> failures;
  };

  bool BeginCopyJob(const protocol::FileCopyStart& request, std::string* detail);
  bool EnumerateSources(const protocol::FileCopyStart& request,
                        const std::string& dest_dir_absolute,
                        protocol::ErrorCode* failure_code, std::string* detail);
  // absolute 是词法绝对路径；root_final 是浏览根解析后的路径，逐条符号链接用它判是否越界
  // （枚举直接递归子项，不经过 file_browse 的边界检查，所以这条判定只能在这里做）。
  bool EnumerateTree(const std::string& absolute, const std::string& relative,
                     const std::string& dest_suffix, bool is_root, std::uint32_t group,
                     const std::string& root_final, std::size_t depth, std::string* detail);
  std::string ResolveDestSuffix(const std::string& suffix) const;
  bool SuffixSkipped(const std::string& suffix) const;
  std::string UniqueDest(const std::string& absolute, bool is_dir) const;
  void StartItem(std::uint64_t now_ms);
  bool PumpCurrentFile(std::uint64_t max_bytes);
  bool CloseInFlightFile();
  void FinishCurrentItem(bool success, const std::string& error_code, const std::string& detail);
  void EmitProgress(std::uint64_t now_ms, bool force, const ProgressSink& on_progress);
  void FinishJob(const DoneSink& on_done, bool ok, bool partial);

  // 单步操作的共享实现。
  bool MoveEntry(const std::string& from_relative, const std::string& to_relative,
                 protocol::FileMoveMode* mode, protocol::ErrorCode* failure_code,
                 std::string* detail) const;

  std::string root_;
  bool enabled_{false};
  std::unique_ptr<CopyJob> job_;
};

namespace detail {

// 跨卷移动的退化路径（复制整棵树再删源），实现见 file_manager.cpp。单独暴露给单测：
// 单卷测试机造不出 ERROR_NOT_SAME_DEVICE，而 MinGW 上目录链接被跟随的缺陷只有这条
// 路径会踩到。root 是浏览根，from/to 都是绝对路径；返回非 Ok 时 detail 写原因。
Status MoveTreeAcrossVolumes(const std::string& root, const std::string& from_absolute,
                             const std::string& to_absolute, std::string* detail);

// 把输出流刷盘并关闭；返回 false 表示刷盘/关闭失败（*error_number 是 errno）。
// 单独暴露给单测：/dev/full 能让小写入在 fflush/fclose 才失败，而 FileManager 的目标
// 路径在 Windows 上造不出这种失败。
bool FlushAndCloseOutput(std::FILE* output, int* error_number);

}  // namespace detail

}  // namespace session
}  // namespace nycdesk

#endif  // NYCDESK_SESSION_FILE_MANAGER_HPP_
