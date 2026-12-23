// 剪贴板（schema_rev 34，NYCD-328 阶段二）：平台接口 + 延迟渲染状态机。
//
// 为什么是延迟渲染（用户拍板"文本+图片"，本文件是它的实现口径）：
//   用户复制一段密码、一张截图，**多数时候并不会粘贴到远端**。全量推送等于把每一次
//   Ctrl+C 都变成一次跨网传输；而 4K 截图（PNG 1~3 MB、DIB 33 MB）走会话通道会挤掉
//   输入/控制消息的队列 —— rev 33 把文件字节挪到独立连接是同一条理由，只是这里连
//   "小内容"也不预先搬。
//   所以 clipboard(65) 只推「有哪些格式 + 提示尺寸」，对端真正要粘贴时才发
//   clipboard_get(66) 拉一次内容，clipboard_data(67) 是那一次拉取的应答。
//
// 分层（与 host_mute / session_control 同一条纪律）：
//   * 平台层（native/win_media/clipboard_win.cpp）只碰 OS 剪贴板 API，认的是本文件的
//     ClipboardKind，**不认识** protocol::ClipboardFormat、错误码字符串或 JSON；
//   * 本层持有"有哪些格式""要不要现在传""失败该报哪个错误码"。
//   两份枚举而不是共用一份：平台层一旦认识协议枚举，加一种格式就要改三个平台的实现。
//
// 一致性凭据是 seq，不是"最新内容"：
//   延迟渲染的固有风险是"通知发出时内容还在，对端来拉时已经没了"。seq 是**本端剪贴板
//   序号**（Windows 是 GetClipboardSequenceNumber），内容一变它就变。对端在
//   clipboard_get 里带上它要的那一版，本层比对不上就回 CLIPBOARD_STALE —— 让用户重新
//   粘贴一次，而不是把用户已经改掉的那一版贴进去。
//
// 剪贴板里的文件（Files 格式）不在这里读字节：
//   平台层只给出**本机绝对路径**，本层用注入的 PathMapper 换成浏览根相对路径，接收端
//   逐条走 rev 30 的 file_get 下载。越界判定只有 FileBrowser 一份 —— 剪贴板另开一条
//   取文件的路径，就等于把"能不能读到这个文件"变成两个事实。

#ifndef NYCDESK_SESSION_CLIPBOARD_CHANNEL_HPP_
#define NYCDESK_SESSION_CLIPBOARD_CHANNEL_HPP_

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include "nycdesk/common/status.hpp"
#include "nycdesk/errors_gen.hpp"
#include "nycdesk/protocol_gen.hpp"

namespace nycdesk {
namespace session {

// 文本上限。1 MiB 的纯文本已经远超"人复制一段话"的量级；再大就是有人在复制日志文件，
// 那种内容该走文件传输（界面的提示直接指向它）。
inline constexpr std::uint64_t kClipboardMaxTextBytes = 1024ull * 1024;
// PNG 上限。8 MiB 覆盖 4K 截图（PNG 通常 1~3 MB）。
inline constexpr std::uint64_t kClipboardMaxImageBytes = 8ull * 1024 * 1024;
// DIB 上限单独一档。DIB 是**未压缩**位图：3840×2160×4 ≈ 33 MB，用 PNG 的尺子量它等于
// 把 Paint / 老应用的截图全拒掉，而它们只提供 CF_DIB。48 MiB 覆盖到 5K 单屏。
inline constexpr std::uint64_t kClipboardMaxDibBytes = 48ull * 1024 * 1024;
// 一次粘贴最多带几个文件。超出回 CLIPBOARD_TOO_LARGE 而不是静默截断：少掉的文件在
// 界面上不存在，用户会以为它们没被复制。
inline constexpr std::uint8_t kClipboardMaxFiles = 16;
// 每块载荷上限。64 KiB 与 rev 21 的 file_chunk 同一个量级：base64 后 87384 字符，
// 仍在 JSON 层的单字符串上限（128 KiB）以内。再大就会撞上解析层，表现为"大图传一半
// 就断"，而错误只出现在解析层，离原因很远。
inline constexpr std::uint32_t kClipboardChunkBytes = 64 * 1024;
// 本端剪贴板轮询间隔。Windows 的 GetClipboardSequenceNumber 是纯读，250ms 一次的开销
// 可以忽略；再密没有意义（人不会在 250ms 内复制两次并期望两次都同步）。
inline constexpr std::uint32_t kClipboardPollIntervalMs = 250;

// 平台层的格式分类（**不是**协议枚举，见文件头）。
enum class ClipboardKind : std::uint8_t {
  Text = 0,
  Png = 1,
  // Windows 原生 DIB（BITMAPINFOHEADER + 像素）。接收端是 Windows 时可以直接
  // SetClipboardData(CF_DIB)，不需要解码；非 Windows 端必须自己转码，转不了就如实报
  // CLIPBOARD_UNAVAILABLE —— 显示一张坏图比说"这个格式我这边用不了"更糟。
  Dib = 2,
  Files = 3,
};

const char* ClipboardKindName(ClipboardKind kind) noexcept;
// 平台分类 ⇄ 协议枚举。两份枚举的互译只在这一处，别处不许再写一遍。
protocol::ClipboardFormat ToProtocolFormat(ClipboardKind kind) noexcept;
bool FromProtocolFormat(protocol::ClipboardFormat format, ClipboardKind* out) noexcept;

// 本端剪贴板的"有什么"（不含内容）。
struct ClipboardDescription {
  std::uint32_t seq{0};
  std::vector<ClipboardKind> kinds;
  std::uint32_t text_bytes{0};
  std::uint32_t image_width{0};
  std::uint32_t image_height{0};
  std::uint8_t file_count{0};
  // 源应用要求"不要同步到别处"（Windows 的 CanIncludeInClipboardHistory=0 /
  // ExcludeClipboardContentFromMonitorProcessing）。本层仍然推通知，界面负责标出来。
  bool sensitive{false};
};

// 一份剪贴板内容。三种载荷按 kind 选一个（与 clipboard_data 的三个字段一一对应）。
struct ClipboardPayload {
  ClipboardKind kind{ClipboardKind::Text};
  std::string text;
  std::vector<std::uint8_t> bytes;
  // 平台层给的是**本机绝对路径**；换成 wire 上的浏览根相对路径由 PathMapper 负责。
  std::vector<std::string> files;
};

// 平台剪贴板后端。**只碰 OS API**：不出现协议枚举、错误码字符串、JSON。
class ClipboardBackend {
 public:
  virtual ~ClipboardBackend() = default;

  // 剪贴板序号。内容变了它就变，是延迟渲染的一致性凭据。
  // 返回 0 = 本平台没有这个概念（本版 Linux 未实现）。
  virtual std::uint32_t SequenceNumber() = 0;

  // 当前有哪些格式。**不读内容** —— 这是延迟渲染的关键。
  // 返回 NotSupported = 本平台这一版没有剪贴板能力（调用方如实降级，不报错）。
  // 返回 Busy = 剪贴板被别的进程用 OpenClipboard 占着（可重试）。
  virtual Status Describe(ClipboardDescription* out) = 0;

  // 读某一格式的内容。kind 不在 Describe 报的集合里时返回 NotFound（内容已经变了）。
  // 超过本文件的上限时返回 InvalidArgument，调用方据此回 CLIPBOARD_TOO_LARGE。
  virtual Status Read(ClipboardKind kind, ClipboardPayload* out) = 0;

  // 把对端的内容写进本机剪贴板（用户点了"粘贴到本机"）。
  virtual Status Write(const ClipboardPayload& payload) = 0;
};

// 平台工厂（每个平台一份实现，链接期必须都有定义）。
// Windows：Ok + 后端。Linux：NotSupported + nullptr（本版未实现）——**不能**返回
// Ok + nullptr：那会被读成"有剪贴板但此刻是空的"，而这里真正的意思是"这一层还没有"。
Status CreateClipboardBackend(ClipboardBackend** out);

// 延迟渲染状态机。两端各持一个（宿主与主控端）。
//
// 线程模型：**不是线程安全的**。宿主在主循环里调 Poll()/OnGet()，主控端在自己的会话
// 循环里调同一组函数；跨线程的入口（UI 点了"粘贴到本机"）由调用方排队到那条循环上。
// 与 FileChannelSession 不同，这里没有工作线程 —— 剪贴板没有"长任务"，一次读写是
// 毫秒级的，为它开线程只会多一处竞态。
class ClipboardChannel {
 public:
  using NoticeSink = std::function<void(const protocol::Clipboard&)>;
  // 拼好的完整内容（分块在内部收齐之后才回调一次）。
  using DataSink = std::function<void(const protocol::ClipboardData&)>;
  // 分块应答的出口：一次 clipboard_get 可能产生多条 clipboard_data（大图 128 块）。
  using SendSink = std::function<void(const protocol::ClipboardData&)>;
  // 绝对路径 → 浏览根相对路径。返回 false = 越界（该文件不在浏览根里，不传）。
  using PathMapper = std::function<bool(const std::string& absolute, std::string* relative)>;

  explicit ClipboardChannel(ClipboardBackend* backend);

  ClipboardChannel(const ClipboardChannel&) = delete;
  ClipboardChannel& operator=(const ClipboardChannel&) = delete;

  // 换后端并清空全部状态。桥在 Attach 时用它把"壳注入的后端"接上 ——
  // ClipboardChannel 不可拷贝（它持有 sink 与拼装状态），所以只能就地重置。
  void Reset(ClipboardBackend* backend);

  void set_notice_sink(NoticeSink sink) { notice_sink_ = std::move(sink); }
  void set_data_sink(DataSink sink) { data_sink_ = std::move(sink); }
  void set_send_sink(SendSink sink) { send_sink_ = std::move(sink); }
  void set_path_mapper(PathMapper mapper) { path_mapper_ = std::move(mapper); }

  // 每拍调用：本端剪贴板序号变了就发一条 clipboard 通知。返回 true = 发了。
  // 第一次调用只记下基线，**不**发通知 —— 会话刚建立就把用户几小时前复制的东西推过去
  // 是错的（那不是"变化"）。
  bool Poll(std::uint64_t now_ms);

  // 收到对端的 clipboard 通知：**只记下来**，不拉内容（延迟渲染）。
  void OnNotice(const protocol::Clipboard& notice);
  // 收到对端的 clipboard_get：读本端剪贴板，按块调 send_sink_（应答恒发，请求方在等）。
  void OnGet(const protocol::ClipboardGet& request);
  // 收到对端的 clipboard_data：分块累积，收齐后调一次 data_sink_。
  void OnData(const protocol::ClipboardData& data);

  // UI 动作：请求对端某一版的内容。返回的 clipboard_get 由调用方发出去。
  // 对端还没有通知过时返回 false（没有可要的版本）。
  bool BuildRequest(protocol::ClipboardFormat format, protocol::ClipboardGet* out) const;
  // 对称于 Android ClipboardChannel.pasteRemote()：按 Text → Png → Dib 挑一个远端公告里
  // 有的格式，构造一条 clipboard_get。没有远端公告、或公告里一个可拉的格式都没有时返回
  // false —— 不发 seq=0 的请求（对端会回 CLIPBOARD_STALE，用户看到的是"剪贴板坏了"）。
  bool BuildPasteRequest(protocol::ClipboardGet* out) const;
  // UI 动作：把拼好的内容写进本机剪贴板。Files 格式不写剪贴板（它要逐条 file_get），
  // 返回 NotSupported 让调用方走文件那条路。
  Status ApplyRemote(const protocol::ClipboardData& data);

  // 本端主动推一次（用户点了"发送本机剪贴板"）。返回 false = 本端剪贴板读不出来。
  bool PushLocal(std::uint64_t now_ms);

  // 对端最近一次通知（界面据此显示"远端剪贴板：文本 1.2 KB"）。
  const protocol::Clipboard& remote() const { return remote_; }
  bool has_remote() const { return has_remote_; }
  // 本端最近一次推出去的序号（0 = 还没推过）。
  std::uint32_t local_seq() const { return local_seq_; }
  // 本端剪贴板后端是否可用（Linux 本版为 false）。
  bool available() const { return backend_ != nullptr; }
  // 正在收的那一份的进度（0/0 = 没有在收）。界面用它显示"接收中 3/8"。
  std::uint32_t assembling_total() const { return assembly_.total; }
  std::uint32_t assembling_received() const { return assembly_.received; }

 private:
  // 分块累积状态。seq 或 format 一变就整份丢弃 —— 半份旧内容拼上新的半份，
  // 得到的是一份**看起来完整**的坏数据（sha 无从校验，图片会显示成花屏）。
  struct Assembly {
    bool active{false};
    std::uint32_t seq{0};
    protocol::ClipboardFormat format{protocol::ClipboardFormat::Text};
    std::uint32_t total{0};
    std::uint32_t received{0};
    std::string text;
    std::vector<std::uint8_t> bytes;
  };

  // 读本端剪贴板并填一条通知。失败时返回 false 且 *out 不动。
  bool DescribeLocal(protocol::Clipboard* out);
  // 把一份内容按 kClipboardChunkBytes 切块发出去。
  void EmitChunked(std::uint32_t seq, protocol::ClipboardFormat format, std::string_view text,
                   const std::vector<std::uint8_t>& bytes);
  void EmitError(std::uint32_t seq, protocol::ClipboardFormat format, protocol::ErrorCode code,
                 std::string message);
  // 本端拼装失败（块不连续）：回给**本端**上层，不是发给对端。
  void DeliverError(std::uint32_t seq, protocol::ClipboardFormat format,
                    protocol::ErrorCode code, std::string message);

  ClipboardBackend* backend_{nullptr};
  NoticeSink notice_sink_;
  DataSink data_sink_;
  SendSink send_sink_;
  PathMapper path_mapper_;

  protocol::Clipboard remote_{};
  bool has_remote_{false};
  std::uint32_t local_seq_{0};
  // 上一次看到的序号。0 = 还没建立基线（第一次 Poll 只记基线）。
  std::uint32_t seen_seq_{0};
  std::uint64_t last_poll_ms_{0};
  Assembly assembly_{};
};

// 人类可读的提示（"文本 1.2 KB" / "图片 1920×1080" / "3 个文件"）。
// 放在本层而不是各端 UI：两端显示的必须是同一句话，否则同一个剪贴板在两边看起来
// 像两种东西。
std::string ClipboardHint(const protocol::Clipboard& notice);

}  // namespace session
}  // namespace nycdesk

#endif  // NYCDESK_SESSION_CLIPBOARD_CHANNEL_HPP_
