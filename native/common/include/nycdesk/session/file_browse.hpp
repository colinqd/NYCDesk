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
//   * 反斜杠、盘符/冒号（NTFS 数据流）、控制字符一律拒绝 —— 它们不是"另写一种分隔符"，
//     而是绕过 `/` 归一的入口（`..\..\Windows` 在按 `/` 切分时是一个普通名字）；
//   * 归一化后的 ".." 不许越过根：`a/../b` → `b` 合法，`../b` → 拒绝。

#ifndef NYCDESK_SESSION_FILE_BROWSE_HPP_
#define NYCDESK_SESSION_FILE_BROWSE_HPP_

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "nycdesk/protocol_gen.hpp"

namespace nycdesk {
namespace session {

// 一页最多 200 项。造价：一项约 80 B JSON，200 项 ≈ 16 KB，远低于 max_message_bytes(1 MiB)；
// 而 200 也正好是"手机上滚两屏"的量 —— 一次列几万项会让首屏等到整表编码完才出现。
inline constexpr std::size_t kBrowsePageItems = 200;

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
BrowsePathStatus NormalizeBrowsePath(std::string_view requested, std::string* normalized);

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

// 求一个目标（want_dir 决定要求目录还是文件）。三个公开入口都是它的薄壳；单独暴露它
// 是为了让"列目录"与"取文件"经**同一条**归一 + 符号链接检查，而不是各写一遍。
BrowseTarget ResolveBrowseTarget(const std::string& root, const std::string& path, bool want_dir);

// 列一页目录。root 必须非空且存在（宿主启动时判定一次；空串 = 这台机器拿不到主目录）。
BrowseListing ListBrowseDirectory(const std::string& root, const std::string& path,
                                  const std::string& page_token,
                                  std::size_t page_items = kBrowsePageItems);

// 求一个**文件**的绝对路径（file_get 用）：必须存在、是普通文件、且归一后在根内。
BrowseTarget ResolveBrowseFile(const std::string& root, const std::string& path);

// 求一个**目录**的绝对路径（上传落点用）：必须存在、是目录、且归一后在根内。
BrowseTarget ResolveBrowseDirectory(const std::string& root, const std::string& path);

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
