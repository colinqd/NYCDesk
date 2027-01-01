// 远端目录浏览与下载/上传的落点解析（schema_rev 30，NYCD-234）。
//
// 这一层解决的是**同一个问题**：协议里的 `path`（file_list.path / file_get.path /
// file_offer.target_dir）怎么变成一个"一定在被控端允许的根里面"的绝对路径。三处各写一套
// 一定会漂：一处放宽一个字符，另一处漏一次符号链接解析，表现都是"目录列表在某个角落能
// 越过根"，而它是最贵的一种错（不是体验问题，是边界问题）。
//
// 分成两半，理由与 platform/file_ops.hpp 同：
//   * `NormalizeBrowsePath` 是**纯函数**（零 IO）：只做词法归一与非法字符拒绝。逃逸
//     （`..` 从根上方出去）在这一步就能判掉，所以它可以在单测里跑几千个恶意串；
//   * `ResolveBrowsePath` 做 IO：把相对路径接到根上，再用 weakly_canonical 解析符号链接，
//     最后按路径分量（Windows 大小写不敏感）检查仍在根内。符号链接只能在这一半步里判。
//
// 路径口径（三处协议字段共用，客户端不得自行拼绝对路径）：
//   * 相对被控端允许的根，分隔符固定 `/`；"." = 根；
//   * **空 root = 整机（默认）**：Windows 上是「此电脑」虚拟根 —— "." 列出全部逻辑盘符，
//     路径首段是盘符（`C:` / `C:/Users/...`）；POSIX 上根就是 "/"。
//   * 非空 root = 显式 `--browse-root` 限制到该目录（兼容旧口径与隔离测试）：此时反斜杠、
//     盘符/冒号（NTFS 数据流）、控制字符一律拒绝 —— 它们不是"另写一种分隔符"，而是绕过
//     `/` 归一的入口（`..\..\Windows` 在按 `/` 切分时是一个普通名字）；盘符只在整机根模式下
//     允许作为首段，其余位置（含 NTFS 数据流 `a.txt:stream`）仍拒绝；
//   * 归一化后的 ".." 不许越过根：`a/../b` → `b` 合法，`../b` → 拒绝；
//   * 整机根模式下每个盘根（`C:`）与显式根等价：拒绝删除/改名/移动/复制它本身。

#ifndef NYCDESK_SESSION_FILE_BROWSE_HPP_
#define NYCDESK_SESSION_FILE_BROWSE_HPP_

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "nycdesk/errors_gen.hpp"
#include "nycdesk/protocol_gen.hpp"

namespace nycdesk {
namespace session {

// 一页最多 200 项。造价：一项约 80 B JSON，200 项 ≈ 16 KB，远低于 max_message_bytes(1 MiB)；
// 而 200 也正好是"手机上滚两屏"的量 —— 一次列几万项会让首屏等到整表编码完才出现。
inline constexpr std::size_t kBrowsePageItems = 200;
// 归一后的相对路径总长上限（字节）。单段 255 只挡住单个名字，几百段拼起来仍能造出
// 远超平台路径上限的串；4096 覆盖 Windows 长路径与常见 Linux PATH_MAX，同时让协议层
// 在进入 OS 之前就拒绝。
inline constexpr std::size_t kBrowsePathMaxBytes = 4096;

enum class BrowsePathStatus : std::uint8_t {
  Ok = 0,
  Empty,
  Absolute,
  IllegalChar,
  Escape,
};

const char* BrowsePathStatusName(BrowsePathStatus status) noexcept;

// 纯函数（零 IO）：把协议路径归一成"相对根的规范串"（根 = "."）。
// 成功时 *normalized 不含前导/尾随 '/'，不含 "." 与 ".." 分量。
// allow_drive_prefix=true 时允许首段是 `X:`（Windows 整机根的盘符；规范化为大写），
// 其余段的冒号仍按 NTFS 数据流拒绝。
BrowsePathStatus NormalizeBrowsePath(std::string_view requested, std::string* normalized,
                                     bool allow_drive_prefix = false);

// 归一后的相对路径是否指向某个允许根本身（"." 或盘符根 "C:"）。
// 删除/改名/移动/复制都必须拒绝这些目标：盘根不是普通目录。
bool IsBrowseRootPath(const std::string& normalized_relative);

// 失败分档的依据是**用户的下一步动作**（与 errors.toml 的 FILE_* 一一对应）：
//   Disabled     —— 被控端没开文件通道：去开开关，重试无用；
//   NotFound     —— 名字不在：换一个；
//   AccessDenied —— 越界（含符号链接跳出）或无权限：不要再试；
//   IsDirectory  —— file_get 指到目录：点进去；
//   NotDirectory —— 要列的目标不是目录：客户端导航出错。
enum class BrowseFailure : std::uint8_t {
  None = 0,
  Disabled,
  NotFound,
  AccessDenied,
  IsDirectory,
  NotDirectory,
};

const char* BrowseFailureName(BrowseFailure failure) noexcept;

// 失败 → wire 错误码。公开的理由：schema_rev 31 的写操作与浏览走**同一套**边界判定，
// 两份映射表一定会在某一个分支上漂（一处把越界说成无权限，另一处说成不存在），
// 而用户看到的动作提示会因此相反。
protocol::ErrorCode BrowseFailureCode(BrowseFailure failure) noexcept;

struct BrowseListing {
  BrowseFailure failure{BrowseFailure::None};
  std::string path{"."};  // 归一后的相对路径；请求方据此确认"列的是哪"
  std::string root;       // 根的绝对路径（仅用于显示）
  std::vector<protocol::FileEntry> entries;
  std::string next_page_token;  // 空 = 没有下一页
  std::string detail;           // 失败原因（人类可读；成功时为空）
};

struct BrowseTarget {
  BrowseFailure failure{BrowseFailure::None};
  std::string relative;
  std::string absolute;
  std::string detail;
};

// 一个**已存在**条目的两套路径（schema_rev 31 的写操作用）。
//
// 为什么必须同时给词法路径与解析后路径：删除/改名/移动作用的是**目录项本身**，
// 不是链接目标。只用解析后路径会让「删一个指向目录的快捷方式」变成「删掉那个目录」——
// 这是本功能最贵的一种错法。解析后路径只用来做**根内判定**（跳根一律拒）。
struct BrowseEntryTarget {
  BrowseFailure failure{BrowseFailure::None};
  std::string relative;   // 归一后的相对路径
  std::string absolute;   // 词法绝对路径（root + relative；不解析最后一段的链接）
  std::string resolved;   // 解析后的绝对路径（用于根内判定与类型）
  bool is_dir{false};
  bool is_regular{false};
  std::string detail;
};

// 一个**尚不存在**的目标（mkdir / 复制落点 / 移动目标）。
//
// 只允许最后一段是新的：父目录必须已存在、是目录、且在根内。不做隐式 mkdir -p——
// file_mkdir 是唯一建目录的入口，而「复制时悄悄帮用户建了三层目录」无法回滚。
struct BrowseNewTarget {
  BrowseFailure failure{BrowseFailure::None};
  std::string relative;   // 归一后的完整目标路径
  std::string absolute;   // 词法绝对路径
  std::string parent_relative;  // 父目录（归一后；根 = "."）
  std::string base;             // 最后一段（已通过非法字符检查）
  std::string detail;
};

// 浏览根对应的"允许范围"：一个显式目录根，或整机（Windows 全部盘符 / POSIX "/"）。
// 复制/跨卷移动要在枚举每个子项时做同一条边界判定，解析一次根后复用这份结果。
struct BrowseRootScope {
  bool whole_machine{false};
  std::vector<std::string> roots;  // 已解析（符号链接展开）的允许根绝对路径
};

BrowseFailure ResolveBrowseRootScope(const std::string& root, BrowseRootScope* scope,
                                     std::string* detail);
bool BrowseScopeContains(const BrowseRootScope& scope, const std::string& absolute);

// 求一个目标（want_dir 决定要求目录还是文件）。三个公开入口都是它的薄壳；单独暴露它
// 是为了让"列目录"与"取文件"经**同一条**归一 + 符号链接检查，而不是各写一遍。
BrowseTarget ResolveBrowseTarget(const std::string& root, const std::string& path, bool want_dir);

// 列一页目录。root 空串 = 整机根（Windows 盘符列表 / POSIX "/"）；非空 = 显式目录根。
BrowseListing ListBrowseDirectory(const std::string& root, const std::string& path,
                                  const std::string& page_token,
                                  std::size_t page_items = kBrowsePageItems);

// 绝对路径 → 浏览根相对路径（schema_rev 34，剪贴板里的文件用）。
//
// 为什么必须走这里而不是在剪贴板层自己拼字符串：越界判定只有一份（ResolveInsideRoot
// 的同一套归一 + 符号链接解析）。剪贴板另写一份的代价是"同一条路径在文件管理器里被拒、
// 在剪贴板里被接受" —— 而后者会把根外的文件内容送到对端。
//
// 返回 false = 不在根内（或根不可用）。调用方据此**跳过**这个文件，而不是报错整份失败：
// 用户复制了三个文件、其中一个在根外时，传那两个是对的。
bool BrowseRelativeOf(const std::string& root, const std::string& absolute,
                      std::string* relative);

// 求一个**文件**的绝对路径（file_get 用）：必须存在、是普通文件、且归一后在根内。
BrowseTarget ResolveBrowseFile(const std::string& root, const std::string& path);

// 求一个**目录**的绝对路径（上传落点用）：必须存在、是目录、且归一后在根内。
BrowseTarget ResolveBrowseDirectory(const std::string& root, const std::string& path);

// target 是否等于 parent 或在其下（逐分量比较，Windows 大小写不敏感）。
// "移动 a 到 a/b" 这类会把自己搬进自己的操作必须靠它拦住。
bool BrowsePathWithin(const std::string& parent, const std::string& target);

// 一个已存在条目的词法路径 + 解析后路径（file_delete / file_move / file_rename 用）。
BrowseEntryTarget ResolveBrowseEntry(const std::string& root, const std::string& path);

// 一个尚不存在的目标（file_mkdir / 复制落点 / 移动目标用）。父目录必须已存在且在根内。
BrowseNewTarget ResolveBrowseNewTarget(const std::string& root, const std::string& path,
                                        bool allow_missing_parents = false);

// 把浏览器接进会话：填协议应答（含错误码翻译）。宿主与单测共用这一份 ——
// 单测若自己再写一遍"失败 → 错误码"的映射，映射改了一处就不会红。
class FileBrowser {
 public:
  FileBrowser(std::string root, bool enabled);

  void OnList(const protocol::FileList& request, protocol::FileList* response) const;
  // 返回 true = 这个文件可以发，*absolute 是它的绝对路径（调用方拿去起 file_offer）；
  // false = response 里已经填好 error_code（成功时**不动** response：那条 file_offer
  // 才是应答，多回一条空包会让客户端收到第三种状态）。
  bool OnGet(const protocol::FileGet& request, protocol::FileGet* response,
             std::string* absolute) const;

  // 上传落点：target_dir 为空 = 用接收端的默认目录（返回 true、*absolute 置空）。
  // 失败时 *reason 是 file_reject 要用的枚举（协议里那五个原因之外的细节进 *detail）。
  bool ResolveUploadTarget(const std::string& target_dir, std::string* absolute,
                           protocol::FileRejectReason* reason, std::string* detail) const;

  const std::string& root() const noexcept { return root_; }
  bool enabled() const noexcept { return enabled_; }

 private:
  std::string root_;
  bool enabled_{false};
};

}  // namespace session
}  // namespace nycdesk

#endif  // NYCDESK_SESSION_FILE_BROWSE_HPP_
