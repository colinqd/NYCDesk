// 会话消息（裸 JSON、无信封）的形状判别：手写、共享，紧挨生成物。
//
// 为什么需要这一层：会话消息线上没有 id 字段，消费方只能按「有哪些键」嗅探
// （`session.input` 有 kind、`session.text` 有 text、`session.grant` 有 grant_id …）。
// 一旦多个消费方各写一份判据，判据就会漂移，而漂移的代价不是一条日志难看：
// `session.input_stats` 上线时就踩过一次——生成的解码器把所有字段都当可选
// （schema 刻意如此，见 protocol.toml 里那条注释），只要 IsObject() 就解码成功，
// 于是 `{}`、`session.bye`、带 kind 的 `session.input` 全被判成「全零统计」吞掉，
// 输入回显通道整条消失。所以判别必须只有一个实现，且必须比「解码成功」更严。
//
// 为什么不在 protocol/codegen 里生成判别函数：那要改生成器的消息模型（给字段加
// 「至少一个」约束），会连带重新生成 Go/Dart 两侧产物与 manifest——超出本条修复
// 的范围，且会把「所有字段可缺省」这条刻意的兼容性约定挤出 schema。见报告建议。

#ifndef NYCDESK_PROTOCOL_DISPATCH_HPP_
#define NYCDESK_PROTOCOL_DISPATCH_HPP_

#include <string_view>

#include "nycdesk/common/status.hpp"
#include "nycdesk/json/json.hpp"
#include "nycdesk/protocol_gen.hpp"

namespace nycdesk {
namespace protocol {

// input_stats 专有的键：它们不出现在任何其它会话消息里，所以命中任一即可
// 认定「这条只可能是 input_stats」。
//
// 为什么用「至少命中一个」而不是「applied 与 rejected 同时存在」：字段全可选是
// 刻意的（缺字段 = 该计数未知），一个将来只发 rejected 的发送方不该被静默丢弃。
// 反过来，多判一个键不会放宽识别边界——这些键名在本协议里没有第二处使用者。
//
// 为什么要显式排除 kind：`session.input` 是热路径、且判据最宽（带 kind 即输入）。
// 把它挡在统计通道之外，才能保证「先判统计、再判输入」这个顺序永远安全。
inline bool IsInputStatsJson(const json::Value& root) noexcept {
  if (!root.IsObject()) {
    return false;
  }
  if (root.Find("kind") != nullptr) {
    return false;
  }
  return root.Find("applied") != nullptr || root.Find("dropped_stale") != nullptr ||
         root.Find("rejected") != nullptr || root.Find("delivery_errors") != nullptr ||
         root.Find("text_applied") != nullptr || root.Find("text_rejected") != nullptr ||
         root.Find("release_all_count") != nullptr;
}

// input_ack（id=14）专有的键：`host_recv_us` 不出现在任何其它会话消息里。
//
// 为什么不能只看 `seq`：`session.input` 也带 seq（而且 host 的回显通道会把它原样
// 发回来）。用 seq 判会把握手/回显里的输入当成 ack，延迟数字直接变成垃圾。
// 为什么也排除 kind：与 IsInputStatsJson 同一条理由——input 的判据最宽（带 kind
// 即输入），把它挡在 ack 通道之外，「先判 ack、再判 input」的顺序才永远安全。
inline bool IsInputAckJson(const json::Value& root) noexcept {
  if (!root.IsObject() || root.Find("kind") != nullptr) {
    return false;
  }
  return root.Find("host_recv_us") != nullptr;
}

// keyframe_request（id=7）的判别：**必须排除 bye**。
//
// 两条消息共用 `reason` 键：session.bye 的 reason 是人类可读自由文本，keyframe_request 的
// reason 是 KeyframeReason 枚举 wire 名（Gap/Nack/...）。可能踩的两边都很贵：
//   * 把请求当 bye：对端一发「我要关键帧」，本端立刻进入 Closed 并释放两个方向 ——
//     现象是「丢一次包，会话就断了」；
//   * 把 bye 当请求：对端已经退出，本端还在等下一帧 —— 现象是「对端退了我这边不退出」。
// 所以判据取三者的交集：没有 code（bye 专有，也是 runner 侧「有 code 就一定是 bye」的现行口径）、
// 有 reason、且 reason 能按枚举名解析。自由文本 reason 解析必然失败，天然留在 bye 分支。
inline bool IsKeyframeRequestJson(const json::Value& root) noexcept {
  if (!root.IsObject() || root.Find("code") != nullptr) {
    return false;
  }
  const json::Value* reason = root.Find("reason");
  if (reason == nullptr) {
    return false;
  }
  std::string_view text;
  if (!reason->AsString(&text)) {
    return false;
  }
  KeyframeReason parsed{};
  return ParseKeyframeReason(text, &parsed);
}

// session.error（id=10）与 session.bye（id=9）的判别。
//
// 为什么必须分开判（NYCD-87）：两条消息的键集合相交 —— bye 的 code/reason 全可选，
// error 的 code 必填。历史实现把末尾那条 bye 判据写成「有 code 或 reason」，于是一条
// **非致命**的 session.error（例如 session.config 超能力时回的 CAPABILITY_UNSUPPORTED，
// fatal=false）被读成「对端要结束会话」，整条会话被杀。判据不能是「有没有 code 字段」，
// 必须是「这是哪条消息」。
//
// error 的专有键：fatal / retry_after_ms / message。本端编码器总是写 fatal 与
// retry_after_ms（见 EncodeError），所以自家发出的 error 一定带其中之一；bye 的编码器
// 只写 code/reason，永远不带这三个键。
// 剩下的线上形态是「只有 code 的 error」—— 它与「只有 code 的 bye」在 JSON 上无法区分，
// 按既有口径归 bye（老对端的 bye 正是这个形状）。
inline bool IsErrorJson(const json::Value& root) noexcept {
  if (!root.IsObject() || root.Find("code") == nullptr) {
    return false;
  }
  return root.Find("fatal") != nullptr || root.Find("retry_after_ms") != nullptr ||
         root.Find("message") != nullptr;
}

// bye 的判别：**正面**判据 —— 键集合 ⊆ {code, reason}。
//
// 为什么必须是正面判据（2026-12-03，审查 3.1）：老写法是「有 code 或 reason，且不是
// error / 不是 keyframe_request」，也就是把 bye 当成「前面所有分支都没认领」的兜底。
// 于是**下一条带自由文本 reason 的新消息**（已经设计好的 cursor_fallback{baked, reason}
// 就是那个形状）发给老对端时，老对端 phase=Closed + FireBoth(Bye)，一次功能消息把整条
// 会话关掉 —— 等价于「升级一端就断线」。这条路在本文件里已经踩过三次（viewport_ack、
// keyframe_request、error），每加一条消息都要记得插在 bye 之前，而这条隐式约定没有任何
// 地方能强制。
//
// 正面判据不需要那个记性：bye 的 schema 只有 code / reason 两个可选字段
// （protocol.toml 的 [session.bye.fields]），多出任何键的消息都不可能是 bye。
// 对老对端完全向后兼容：envelope 里没有任何一条既有 bye 形状会因此改判。
//
// 仍然自足：不依赖调用方先判 error —— error 一定带 fatal / retry_after_ms / message
// 之一（本端编码器总是写前两个），那些键不在 {code, reason} 里，正面判据自然排除它。
inline bool IsByeJson(const json::Value& root) noexcept {
  if (!root.IsObject()) {
    return false;
  }
  // 空对象不是 bye（与今天一致）：没有任何一个 bye 专有键。
  if (root.Find("code") == nullptr && root.Find("reason") == nullptr) {
    return false;
  }
  for (std::size_t index = 0; index < root.size(); ++index) {
    std::string_view key;
    const json::Value* value = nullptr;
    if (!root.TryEntry(index, &key, &value)) {
      return false;
    }
    if (key != "code" && key != "reason") {
      return false;
    }
  }
  // 唯一保留的例外：`{"reason":"Gap"}` 这种「只有 reason、且 reason 恰好是一个枚举名」
  // 的形状同时满足 keyframe_request（schema 里 reason 必填、frame_id/stream_id 可选，
  // 见 protocol.toml:497-500）。按 bye 读它 = 把一条丢包恢复请求当成"对端退出"，
  // 代价与 3.1 修掉的病同侧。因此 keyframe_request 在这里仍然赢，而且这是**形状**判据，
  // 不是分派顺序 —— 调用方把 bye 判在 keyframe 之前也不会错。
  return !IsKeyframeRequestJson(root);
}

// session.config（id=5）的判别：唯一键是 `profile`。
//
// 为什么要排除 session_id / role：session.start **也**必带 profile，而 start 的判据
// （session_id + role）在分派顺序上更早，所以这里只需把「带 session_id/role 的」挡掉，
// 就能保证 CONFIG 不会被 START 的分支吃掉、也不会反过来抢 START。
inline bool IsConfigJson(const json::Value& root) noexcept {
  if (!root.IsObject() || root.Find("kind") != nullptr) {
    return false;
  }
  if (root.Find("session_id") != nullptr || root.Find("role") != nullptr) {
    return false;
  }
  return root.Find("profile") != nullptr;
}

// video_feedback（id=25，schema_rev 18）的判别：专有键 `recv_bytes` + `interval_ms`。
//
// 为什么两个键都要：`recv_bytes` 单独出现在未来的统计消息里是可能的，而
// `interval_ms` + `recv_bytes` 的组合表达的是「一段区间里我收到多少字节」这个
// 只有接收端反馈才有的语义。判据必须是**结构**，不是「看起来像」。
inline bool IsVideoFeedbackJson(const json::Value& root) noexcept {
  if (!root.IsObject() || root.Find("kind") != nullptr) {
    return false;
  }
  return root.Find("recv_bytes") != nullptr && root.Find("interval_ms") != nullptr;
}

// 剪贴板族（schema_rev 34，NYCD-328 阶段二）：三条消息都没有 id，只能按键集合判。
//
// 为什么必须单独一个分类函数而不是塞进 ClassifyFileMessage：剪贴板族**没有**
// transfer_id，而 ClassifyFileMessage 的第一句就是"没有 transfer_id 就返回 None"。
// 塞进去等于把那个函数的第一个前提改掉，而它守着六条文件消息的分流。
//
// 判别顺序（键集合互斥，顺序只影响可读性）：
//   formats  —— clipboard 独有（本族唯一带"有哪些格式"的消息）
//   final    —— clipboard_data 独有（分块应答恒带 final；clipboard_get 不带）
//   seq+format —— 剩下的就是 clipboard_get
enum class ClipboardMessageKind : std::uint8_t {
  None = 0,
  Notice,
  Get,
  Data,
};

inline ClipboardMessageKind ClassifyClipboardMessage(const json::Value& root) noexcept {
  if (!root.IsObject()) {
    return ClipboardMessageKind::None;
  }
  if (root.Find("formats") != nullptr) {
    return ClipboardMessageKind::Notice;
  }
  if (root.Find("is_final") != nullptr) {
    return ClipboardMessageKind::Data;
  }
  if (root.Find("seq") != nullptr && root.Find("format") != nullptr) {
    return ClipboardMessageKind::Get;
  }
  return ClipboardMessageKind::None;
}

// 文件互传族（schema_rev 21）：六条消息共用 `transfer_id`，其余键互斥。
//
// 为什么判别必须放在一个函数里：六条消息全是"一次传输的一部分"，按出现顺序猜 = 同一个
// 会话里 offer 与 done 只差一个 ok 键，判错一次就是"把结束当成开始"（再传一遍）或
// "把开始当成结束"（直接删 .part）。键集合是唯一稳定的结构判据。
enum class FileMessageKind : std::uint8_t {
  None = 0,
  Offer,
  Accept,
  Reject,
  Chunk,
  Done,
  Cancel,
  // schema_rev 33（独立文件通道）：续传请求、任务状态、暂停/继续。
  Resume,
  TaskStatus,
  TaskControl,
};

inline FileMessageKind ClassifyFileMessage(const json::Value& root) noexcept {
  if (!root.IsObject() || root.Find("transfer_id") == nullptr) {
    return FileMessageKind::None;
  }
  // chunk 的 crc32c、done 的 ok、accept 的 window_bytes 都是各自独有；先判它们，
  // 再判 offer（direction+name），最后才是靠 reason 区分 reject / cancel。
  if (root.Find("crc32c") != nullptr) {
    return FileMessageKind::Chunk;
  }
  // schema_rev 33：state 必须排在 direction+name 之前 —— file_task_status 同时带
  // direction 与 name，先判 offer 会把一条状态读成一次新的传输（接收端会去开 .part）。
  if (root.Find("state") != nullptr) {
    return FileMessageKind::TaskStatus;
  }
  if (root.Find("action") != nullptr) {
    return FileMessageKind::TaskControl;
  }
  if (root.Find("ok") != nullptr) {
    return FileMessageKind::Done;
  }
  if (root.Find("window_bytes") != nullptr) {
    return FileMessageKind::Accept;
  }
  if (root.Find("direction") != nullptr && root.Find("name") != nullptr) {
    return FileMessageKind::Offer;
  }
  // file_resume 的唯一键是 offset（file_chunk 也带 offset，但它在最前面就被 crc32c 分走了）。
  // file_resume 保留未实现：识别出来只为了走 Resume 分支丢弃，不建任务。
  if (root.Find("offset") != nullptr) {
    return FileMessageKind::Resume;
  }
  const json::Value* reason = root.Find("reason");
  if (reason != nullptr) {
    std::string_view text;
    if (reason->AsString(&text)) {
      FileRejectReason parsed{};
      if (ParseFileRejectReason(text, &parsed)) {
        return FileMessageKind::Reject;
      }
      return FileMessageKind::Cancel;
    }
  }
  return FileMessageKind::None;
}

// 文件管理器（schema_rev 30，NYCD-234）：file_list 的请求与应答共用一条消息，file_get 的
// 失败回包也复用请求那一条 —— 四类帧必须能被结构判据分开，否则客户端会把"我要列目录"
// 读成"这是列目录的结果"（空表）或把错误读成成功。
//
// 判据（按判定顺序，每一步都是"这个键只可能属于这一类"）：
//   1. 带 transfer_id → 不是本族（那是 rev 21 的六条；file_chunk 也带 offset，靠这一条先挡掉）；
//   2. reply=true     → 应答：再按 entries / offset 分成"目录应答"与"下载失败回包"；
//   3. offset         → file_get 请求（必填 u64，0 也会写出）；
//   4. 只剩 path       → file_list 请求（第一页；续页额外带 page_token）。
//
// 为什么判别必须靠 reply 而不是"有没有 entries"：生成器对**所有**列表恒写出（空目录也写
// []，见 model.omits_when_empty），于是 file_list 的请求编码出来同样带 "entries":[] ——
// 两类帧逐字节相同。第一版正是这么写的，peer_session 的单测当场抓到"处理器一次都没被调用"。
// reply 是 required bool：恒写出、取值唯一，请求与应答不可能再撞。
enum class FileBrowseKind : std::uint8_t {
  None = 0,
  ListRequest,
  ListResponse,
  GetRequest,
  GetFailure,
};

inline FileBrowseKind ClassifyFileBrowseMessage(const json::Value& root) noexcept {
  if (!root.IsObject() || root.Find("transfer_id") != nullptr) {
    return FileBrowseKind::None;
  }
  // schema_rev 31 的写操作也带 path/reply，先按它们**独有**的判别键排除，否则 file_rename
  // （path+name）会被读成一次列目录请求。判别键表见 ClassifyFileOpMessage。
  if (root.Find("parents") != nullptr || root.Find("recursive") != nullptr ||
      root.Find("from") != nullptr || root.Find("name") != nullptr ||
      root.Find("paths") != nullptr || root.Find("stats") != nullptr ||
      root.Find("sources") != nullptr || root.Find("copy_id") != nullptr ||
      root.Find("failures") != nullptr || root.Find("current") != nullptr) {
    return FileBrowseKind::None;
  }
  const json::Value* reply = root.Find("reply");
  if (reply != nullptr) {
    bool is_reply = false;
    if (reply->AsBool(&is_reply) && is_reply) {
      // 两类应答：file_list 带 entries（恒写出），file_get 的失败回包带 offset。
      if (root.Find("entries") != nullptr) {
        return FileBrowseKind::ListResponse;
      }
      return root.Find("offset") != nullptr ? FileBrowseKind::GetFailure
                                            : FileBrowseKind::None;
    }
  }
  if (root.Find("offset") != nullptr) {
    return root.Find("path") != nullptr ? FileBrowseKind::GetRequest : FileBrowseKind::None;
  }
  if (root.Find("path") != nullptr) {
    return FileBrowseKind::ListRequest;
  }
  return FileBrowseKind::None;
}

// 文件管理器的写操作（schema_rev 31，NYCD-264）：八条消息靠**各自独有的 required 键**判别。
// 与浏览族一样，先排除 rev 21 的文件族（带 transfer_id），因为 file_offer 也带 name。
//   parents                 -> file_mkdir（请求与应答同键）
//   recursive + permanent   -> file_delete（两个都是 required bool，应答原样回显）
//   from + to               -> file_move
//   name + path（无 transfer_id）-> file_rename
//   paths / stats           -> file_stat（请求 paths、应答 stats；list 恒写出，空表也会出现）
//   sources                 -> file_copy_start（请求与受理应答同键）
//   copy_id + current       -> file_copy_progress
//   copy_id + failures      -> file_copy_done（failures 恒写出；先判它，避免与进度互相吃掉）
enum class FileOpKind : std::uint8_t {
  None = 0,
  Mkdir,
  Delete,
  Move,
  Rename,
  Stat,
  CopyStart,
  CopyProgress,
  CopyDone,
};

inline FileOpKind ClassifyFileOpMessage(const json::Value& root) noexcept {
  if (!root.IsObject() || root.Find("transfer_id") != nullptr) {
    return FileOpKind::None;
  }
  if (root.Find("parents") != nullptr) {
    return FileOpKind::Mkdir;
  }
  if (root.Find("recursive") != nullptr && root.Find("permanent") != nullptr) {
    return FileOpKind::Delete;
  }
  if (root.Find("from") != nullptr && root.Find("to") != nullptr) {
    return FileOpKind::Move;
  }
  if (root.Find("name") != nullptr && root.Find("path") != nullptr) {
    return FileOpKind::Rename;
  }
  if (root.Find("paths") != nullptr || root.Find("stats") != nullptr) {
    return FileOpKind::Stat;
  }
  if (root.Find("sources") != nullptr) {
    return FileOpKind::CopyStart;
  }
  if (root.Find("copy_id") != nullptr) {
    if (root.Find("failures") != nullptr) {
      return FileOpKind::CopyDone;
    }
    return root.Find("current") != nullptr ? FileOpKind::CopyProgress : FileOpKind::None;
  }
  return FileOpKind::None;
}

// 摄像头族（schema_rev 21）。四条消息的判别键刻意不重叠，而且都**不依赖可选键存在**：
//   * camera_list  —— `cameras`（本协议里唯一的摄像头表键）；
//   * camera_state —— `state` 的**取值**能按 CameraStreamState 解析。session.lock_state 也带
//     `state`，但两组 wire 名不相交（Locked/Unlocked vs Starting/Streaming/Stopped/Denied/
//     Error），所以这不是"看起来像"，而是穷举后的唯一解释；
//   * camera_start —— `width` + `height` 同现，且**排除 session.start**（它同样带 width/height，
//     是会话建立时描述采集尺寸）。漏了这条排除，START 会被当 camera_start 吃掉，
//     主控端从此收不到 cursor_baked/屏表，摄像头请求也根本没有处理器 —— 两边都静默。
//   * camera_stop  —— 带 `camera_id` 且**没有** width/height。判据与 start 互斥。
//
// 为什么 camera_start.camera_id 不能参与判别：它是可选的（空 = 任选第一台），而生成器
// 对空字符串**直接省略该键**。用「有没有 camera_id」判会让「任选第一台」这条最常见的
// 请求在线上消失（宿主侧表现为收到了却又"不是任何消息"）。
inline bool IsCameraListJson(const json::Value& root) noexcept {
  return root.IsObject() && root.Find("cameras") != nullptr;
}

inline bool IsCameraStateJson(const json::Value& root) noexcept {
  if (!root.IsObject()) {
    return false;
  }
  // schema_rev 24：audio_state 与本消息的 state 取值**同名**（两条流描述的是同一件事），
  // 所以这里必须显式排除麦克风状态 —— 不排除的话麦克风的状态会被当成摄像头状态处理，
  // 主控端看到的「对方没允许开麦克风」会变成「摄像头被拒绝」。
  // 排除判据取 audio_state 独有、且**总是写出**的数值键（`sample_rate`）：不取 audio_id，
  // 因为它在设备未定时会被生成器省略（见 IsAudioStateJson 的注释，实测踩过）。
  if (root.Find("sample_rate") != nullptr || root.Find("audio_id") != nullptr) {
    return false;
  }
  const json::Value* state = root.Find("state");
  if (state == nullptr) {
    return false;
  }
  // state 必须是 CameraStreamState 的 wire 名：自由文本（未来某条别的状态消息）留在别处。
  std::string_view text;
  if (!state->AsString(&text)) {
    return false;
  }
  CameraStreamState parsed{};
  return ParseCameraStreamState(text, &parsed);
}

inline bool IsCameraStartJson(const json::Value& root) noexcept {
  if (!root.IsObject()) {
    return false;
  }
  // session.start 也带 width/height（会话建立时描述采集尺寸）：必须按它的必填键排除，
  // 否则 START 会被这条吃掉（实测：主控端再也收不到 cursor_baked 与屏表）。
  if (root.Find("session_id") != nullptr || root.Find("role") != nullptr ||
      root.Find("profile") != nullptr) {
    return false;
  }
  // session.viewport（schema_rev 22）也带 width/height，而它**没有** session_id/role/profile
  // —— 不加这条排除，一条可视区上报会长得和 camera_start 一模一样（实测在分派顺序里靠
  // "viewport 先判"侥幸避开了，但那是顺序的巧合，不是判据的正确）。left 是全协议里只属于
  // viewport 的键，用它排除最稳。
  if (root.Find("left") != nullptr || root.Find("top") != nullptr) {
    return false;
  }
  // camera_state 同样带 width/height/kbps（状态推送里描述当前流），而它必带 `state`
  // （required enum，生成器恒写出），start 没有这个键。不排除的话状态推送会被当成
  // 「本端发起摄像头请求」——今天只靠 peer_session 先判 state 侥幸不炸，那是顺序的巧合。
  if (root.Find("state") != nullptr) {
    return false;
  }
  return root.Find("width") != nullptr && root.Find("height") != nullptr;
}

inline bool IsCameraStopJson(const json::Value& root) noexcept {
  if (!root.IsObject() || root.Find("camera_id") == nullptr) {
    return false;
  }
  return root.Find("width") == nullptr && root.Find("height") == nullptr;
}

// 麦克风（schema_rev 24，NYCD-154）：audio_list(38) / audio_start(39) / audio_stop(40) /
// audio_state(41)。与摄像头族同构，但判别有两条**必须**写死的规则，否则两条流互相吃：
//
//   1. `AudioStreamState` 与 `CameraStreamState` 的 wire 名是**同一组**（Starting/Streaming/
//      Stopped/Denied/Error，这是刻意的：它们描述的是同一件事的两条流）。所以 audio_state
//      不能靠 state 的取值与 camera_state 区分，只能靠 `audio_id` 这个键 —— 反过来，
//      IsCameraStateJson 也必须显式排除「带 audio_id」的消息。
//   2. `audio_start.audio_id` 为空时生成器**省略该键**（空串不写），所以「有没有 audio_id」
//      不是 start 的判据。start 的判据是 `kbps`（u32，必写）且没有 width/height/detail/state；
//      stop 的判据是「有 audio_id 且没有 kbps」。两条互斥，且都不与 camera_* 相交：
//      camera_start 必有 width+height，camera_stop 必有 camera_id。
//      `state` 必须排除：audio_state 也带 kbps（数值字段恒写出），不排除就会被当成 start。
inline bool IsAudioListJson(const json::Value& root) noexcept {
  return root.IsObject() && root.Find("devices") != nullptr &&
         root.Find("cameras") == nullptr;
}

inline bool IsAudioStateJson(const json::Value& root) noexcept {
  if (!root.IsObject()) {
    return false;
  }
  // ★ 判别键是 `sample_rate`，**不是** `audio_id`。这一条是实测踩出来的：
  //   audio_id 是可选字符串，生成器对空串**直接省略该键**，而 denied / 无设备的 audio_state
  //   恰恰没有具体设备可报 —— 用 audio_id 判会让「对方没允许开麦克风」这条最该被用户看到的
  //   状态在线上消失（宿主发了、客户端不认，实测 host_audio 用例红）。
  //   sample_rate / channels / kbps / frame_ms 是数值字段，生成器**总是写出**；
  //   `sample_rate` 在全协议里只属于本消息，`width/height` 只属于 camera_state ——
  //   两侧互斥，所以这是穷举后的唯一解释，不是"看起来像"。
  if (root.Find("sample_rate") == nullptr) {
    return false;
  }
  if (root.Find("width") != nullptr || root.Find("height") != nullptr) {
    return false;
  }
  const json::Value* state = root.Find("state");
  if (state == nullptr) {
    return false;
  }
  std::string_view text;
  if (!state->AsString(&text)) {
    return false;
  }
  AudioStreamState parsed{};
  return ParseAudioStreamState(text, &parsed);
}

inline bool IsAudioStartJson(const json::Value& root) noexcept {
  if (!root.IsObject() || root.Find("kbps") == nullptr) {
    return false;
  }
  if (root.Find("width") != nullptr || root.Find("height") != nullptr ||
      root.Find("detail") != nullptr || root.Find("kind") != nullptr ||
      root.Find("session_id") != nullptr || root.Find("role") != nullptr ||
      root.Find("profile") != nullptr) {
    return false;
  }
  // audio_state 必带 `state`（required enum，恒写出）且同样带 kbps；start 没有 state。
  if (root.Find("state") != nullptr) {
    return false;
  }
  return true;
}

inline bool IsAudioStopJson(const json::Value& root) noexcept {
  if (!root.IsObject() || root.Find("audio_id") == nullptr) {
    return false;
  }
  return root.Find("kbps") == nullptr && root.Find("width") == nullptr &&
         root.Find("height") == nullptr;
}

// 可视区（schema_rev 22）：viewport(36) / viewport_ack(37)。
//
// 判别只能看键结构（线上消息没有 id），而这一对里 ack 带 `reason` —— 与 bye / keyframe_request
// 共用同一个键名。所以两条判据都必须比「有 reason」更严：
//   * viewport     : 有 left + top（这两个键在全协议里只属于它），且没有 crop_x；
//   * viewport_ack : 有 crop_x + out_width（crop_x 是 ack 独有），且没有 kind。
// 调用方（PeerSession::HandleJson）还必须把这两条排在 bye 之前判定：判据再严，只要
// 顺序在后，一个带 reason 的 ack 就会先被 bye 分支吃成「对端要结束会话」。
inline bool IsViewportJson(const json::Value& root) noexcept {
  if (!root.IsObject() || root.Find("kind") != nullptr) {
    return false;
  }
  if (root.Find("crop_x") != nullptr || root.Find("out_width") != nullptr) {
    return false;
  }
  return root.Find("left") != nullptr && root.Find("top") != nullptr;
}

inline bool IsViewportAckJson(const json::Value& root) noexcept {
  if (!root.IsObject() || root.Find("kind") != nullptr) {
    return false;
  }
  if (root.Find("left") != nullptr) {
    return false;
  }
  return root.Find("crop_x") != nullptr && root.Find("out_width") != nullptr;
}

// 光标通道（schema_rev 26）：cursor(42) / cursor_shape(43) / cursor_shape_request(44)。
//
// 三者的判别键互斥，且都必须**排除 bye / keyframe_request**：
//   * cursor        : 有 `pts_us`（全协议里只有它用这个键）且没有 `pixels`；
//   * cursor_shape  : 有 `pixels`（形状位图，全协议唯一）—— 它的 pixels 与 file_chunk 的
//                     data 是两回事，判据不靠长度猜；
//   * cursor_shape_request : 键集合只有 `shape_id` 一个。cursor 也带 shape_id，所以这条
//                     必须排在 cursor 之后判（顺序在这里是判据的一部分，已写死在下标里）。
//
// 为什么 cursor 不能只看 `shape_id`：cursor 与 request 共用这个键，而 request 没有 seq /
// 位置 —— 按 shape_id 判会把 request 读成一条"位置 (0,0) 的 cursor"，主控端的指针会跳到左上角。
inline bool IsCursorShapeJson(const json::Value& root) noexcept {
  if (!root.IsObject() || root.Find("kind") != nullptr) {
    return false;
  }
  return root.Find("pixels") != nullptr && root.Find("shape_id") != nullptr;
}

inline bool IsCursorJson(const json::Value& root) noexcept {
  if (!root.IsObject() || root.Find("kind") != nullptr) {
    return false;
  }
  if (root.Find("pixels") != nullptr) {
    return false;
  }
  return root.Find("pts_us") != nullptr && root.Find("seq") != nullptr;
}

inline bool IsCursorShapeRequestJson(const json::Value& root) noexcept {
  if (!root.IsObject() || root.size() != 1) {
    return false;
  }
  return root.Find("shape_id") != nullptr;
}

// 被控端外放静音（schema_rev 29，COL-255）：host_audio(46) / host_audio_state(47)。
//
// 两条的判别键各自唯一，且与既有控制消息不相交：
//   * host_audio       : `action` 能解析成 **HostAudioAction**（Mute/Unmute）。必须按取值判，
//                        不能按"有 action"判 —— unlock_ack 也带 action（ControlAction::Unlock），
//                        按键判会把一条解锁回执读成"请静音"。
//   * host_audio_state : `muted`（required bool，生成器恒写出，全协议只有这一条带它）+ `ok`。
//                        不靠 ok 单独判：lock_screen_ack / privacy_screen_ack 也带 ok，
//                        它们与 muted 的组合不存在，所以 muted 是充分判据。
inline bool IsHostAudioJson(const json::Value& root) noexcept {
  if (!root.IsObject() || root.Find("muted") != nullptr) {
    return false;
  }
  const json::Value* action = root.Find("action");
  if (action == nullptr) {
    return false;
  }
  std::string_view text;
  if (!action->AsString(&text)) {
    return false;
  }
  HostAudioAction parsed{};
  return ParseHostAudioAction(text, &parsed);
}

inline bool IsHostAudioStateJson(const json::Value& root) noexcept {
  return root.IsObject() && root.Find("muted") != nullptr && root.Find("ok") != nullptr;
}

// 画面开关（schema_rev 36，NYCD-433 任务 B）：video_enable(68)。
//
// 判别 = `enabled`（required bool，生成器恒写出）在场且 `action` 不在场。privacy_screen
// 的请求/ack 与 unlock_service_set 也带 `enabled`，但它们都带 `action`（ControlAction 键）
// ——排除 action 键之后键集不相交，且本条在它们的判别之前或独立成立都不冲突。
// detail（人类可读）可有可无，不参与判别。
inline bool IsVideoEnableJson(const json::Value& root) noexcept {
  return root.IsObject() && root.Find("enabled") != nullptr && root.Find("action") == nullptr;
}

// 运行期回退（schema_rev 27，COL-228）：cursor_fallback(45)。
//
// 判别键是 baked + reason + timestamp_us 这三把键同时在场。为什么不用单一的 reason：
// session.bye 与 session.keyframe_request 都带 reason，而 cursor 带 seq/shape_id。
// 三者的交集为空，但**顺序仍是判据的一部分**：这条要排在 bye 之前判（都带 reason），
// 所以额外显式排除 bye 的 code 键，不靠"bye 的正面判据本来只认 code"来兜。
inline bool IsCursorFallbackJson(const json::Value& root) noexcept {
  if (!root.IsObject() || root.Find("kind") != nullptr) {
    return false;
  }
  if (root.Find("code") != nullptr) {
    return false;
  }
  return root.Find("baked") != nullptr && root.Find("reason") != nullptr &&
         root.Find("timestamp_us") != nullptr;
}

// 统计/控制/ACK 各类推送在「只等某一条回包」的循环里要能跳过（见 client_runner 的探针循环）。
inline bool LooksLikeViewportAck(std::string_view text) {
  json::Value root;
  if (!IsOk(json::Parse(text, &root))) {
    return false;
  }
  return IsViewportAckJson(root);
}

// stats（id=8）的判别：`fps` + `bitrate_kbps` 同现，且**排除** input_stats
// （后者带 applied / dropped_stale，见 IsInputStatsJson）与视频反馈。
//
// 为什么要排除 input_stats：它的历史形态是 `{"applied":..}`，但老版本也发过
// fps/bitrate；两条都带统计味儿的消息一旦按「像统计」判，就会互相吃。
inline bool IsStatsJson(const json::Value& root) noexcept {
  if (!root.IsObject() || root.Find("kind") != nullptr) {
    return false;
  }
  if (IsVideoFeedbackJson(root) || IsInputStatsJson(root)) {
    return false;
  }
  // 必须排除 session.config（id=5）：它也带 fps 与 bitrate_kbps，而且是在会话建立时发的
  // —— 漏这条的话，主控端第一次 CONFIG 会被当成一条统计吃掉，能力协商随之永不发生
  // （peer_session_capability_unsupported_on_config 就是这么红起来的）。
  if (root.Find("profile") != nullptr || root.Find("session_id") != nullptr ||
      root.Find("role") != nullptr) {
    return false;
  }
  return root.Find("fps") != nullptr && root.Find("bitrate_kbps") != nullptr;
}

// 会话控制族（schema_rev 12）：lock_screen / privacy_screen 及其两条 ack。
//
// 判别靠 action（[enums].ControlAction 的 wire 名）+ ok 是否出现：
//   * lock_screen        : action=LockScreen，无 ok
//   * lock_screen_ack    : action=LockScreen，有 ok
//   * privacy_screen     : action=PrivacyScreen，无 ok
//   * privacy_screen_ack : action=PrivacyScreen，有 ok
// 为什么必须有 action 这个「恒等于消息名」的键：会话消息线上没有 id，判别只能看键。
// lock_screen 一个业务参数都没有，不带 action 时线上就是 `{}`，与任何未来消息不可区分
// （这条与 IsInputStatsJson 里「只认专有键」是同一条纪律：判据必须是**结构**，不是猜测）。
// 为什么用 ok 区分请求与应答：ok 是 required bool，三语言生成器都不省略 bool
// （model.omits_when_empty 只省略可选空字符串/bytes），所以这一位在三端都稳定存在。
inline bool ControlActionOf(const json::Value& root, ControlAction* out) noexcept {
  if (!root.IsObject()) {
    return false;
  }
  const json::Value* action = root.Find("action");
  if (action == nullptr) {
    return false;
  }
  std::string_view text;
  if (!action->AsString(&text)) {
    return false;
  }
  return ParseControlAction(text, out);
}

inline bool IsLockScreenJson(const json::Value& root) noexcept {
  ControlAction action{};
  return ControlActionOf(root, &action) && action == ControlAction::LockScreen &&
         root.Find("seq") != nullptr && root.Find("ok") == nullptr;
}

inline bool IsLockScreenAckJson(const json::Value& root) noexcept {
  ControlAction action{};
  return ControlActionOf(root, &action) && action == ControlAction::LockScreen &&
         root.Find("ok") != nullptr;
}

inline bool IsPrivacyScreenJson(const json::Value& root) noexcept {
  ControlAction action{};
  return ControlActionOf(root, &action) && action == ControlAction::PrivacyScreen &&
         root.Find("seq") != nullptr && root.Find("ok") == nullptr;
}

inline bool IsPrivacyScreenAckJson(const json::Value& root) noexcept {
  ControlAction action{};
  return ControlActionOf(root, &action) && action == ControlAction::PrivacyScreen &&
         root.Find("ok") != nullptr;
}

// 会话锁状态推送（id=19，schema_rev 13）：被控端 → 主控端。
// 判据是 action=LockState 且带 state —— **不**看 ok，因为它没有请求/应答之分（单向推送）。
// 宿主侧也要认得它：客户端不会发这条，但认不得就会落到兜底分支回一条 VERSION_UNSUPPORTED，
// 两端从此互刷错误。宁可安静地吃掉它。
inline bool IsLockStateJson(const json::Value& root) noexcept {
  ControlAction action{};
  return ControlActionOf(root, &action) && action == ControlAction::LockState &&
         root.Find("state") != nullptr;
}

// 同 LooksLikeInputStats 的文本入口：回声通道里它和统计、ack 一样会混进 rx 队列。
//
// 为什么这条必须存在（2026-11-28，ffi_smoke 实测）：会话一建立宿主就推一条
// `{"action":"LockState","seq":1,"state":"Unlocked"}`（49 字节），而回声通道只会
// DecodeInput。判别不出来时整条会话被判「回声无法解码」而失败——实测 8 次里红 2~3 次，
// 是**间歇红**，正属于「日志看起来通过、其实靠运气」那一类。
inline bool LooksLikeLockState(std::string_view text) {
  json::Value root;
  if (!IsOk(json::Parse(text, &root))) {
    return false;
  }
  return IsLockStateJson(root);
}

// 锁屏画面共享的状态推送（id=58，schema_rev 32）：被控端 → 主控端。
// 判据是 action=LockShareState 且带 state —— 与 lock_state 同一形态（单向推送，没有 ok）。
// 为什么不用「只有 state」判：camera_state 也只带 state，靠取值不相交才能分开；带 action
// 之后这条判别不依赖两个枚举永远不撞名。宿主的接收路径同样要认得它：认不得就会落到
// 兜底分支回一条 VERSION_UNSUPPORTED，两端从此互刷错误。
inline bool IsLockShareStateJson(const json::Value& root) noexcept {
  ControlAction action{};
  return ControlActionOf(root, &action) && action == ControlAction::LockShareState &&
         root.Find("state") != nullptr;
}

// 远程解锁族（schema_rev 14）：unlock / unlock_ack / unlock_service_get /
// unlock_service_set / unlock_service_state。
//
// 判别仍然只靠 action + 结构，不靠「有没有 password 键」：口令字段可以被空字符串顶掉，
// 而 `ok` 是 required bool，三端生成器都必然写出来，请求与应答才能稳定分开。
inline bool IsUnlockJson(const json::Value& root) noexcept {
  ControlAction action{};
  return ControlActionOf(root, &action) && action == ControlAction::Unlock &&
         root.Find("seq") != nullptr && root.Find("ok") == nullptr;
}

inline bool IsUnlockAckJson(const json::Value& root) noexcept {
  ControlAction action{};
  return ControlActionOf(root, &action) && action == ControlAction::Unlock &&
         root.Find("ok") != nullptr;
}

inline bool IsUnlockServiceGetJson(const json::Value& root) noexcept {
  ControlAction action{};
  return ControlActionOf(root, &action) && action == ControlAction::UnlockServiceGet &&
         root.Find("seq") != nullptr;
}

inline bool IsUnlockServiceSetJson(const json::Value& root) noexcept {
  ControlAction action{};
  return ControlActionOf(root, &action) && action == ControlAction::UnlockServiceSet &&
         root.Find("seq") != nullptr && root.Find("enabled") != nullptr;
}

// 状态回包：get 与 set 共用这一条，所以「谁问的」要看收到的 seq 与客户端自己记的请求，
// 判定表在客户端（服务端只负责如实回）。带 running+available 才算状态，缺一不可：
// 只有 running 的帧与 set 请求不可区分（镜像方向也不该被猜）。
inline bool IsUnlockServiceStateJson(const json::Value& root) noexcept {
  ControlAction action{};
  return ControlActionOf(root, &action) && action == ControlAction::UnlockServiceState &&
         root.Find("running") != nullptr && root.Find("available") != nullptr;
}

// 会话控制族整体判别（schema_rev 12 的 lock_screen/privacy_screen + 13 的 lock_state
// + 14 的 unlock 族）。
//
// 为什么要有"整族"这一层：回声通道（RunClient 的 count 模式）只关心 Input 回声，
// 而宿主会在会话一开始就推一条 lock_state。逐条加白名单的话，每加一条控制消息都会
// 让回声会话红一次（实测：schema_rev 13 落地后 ffi_smoke 的 count 用例被这条推送
// 判成"回声无法解码"并提前结束）。判据归一到这里，以后新增控制消息只需要改这一处。
inline bool IsSessionControlJson(const json::Value& root) noexcept {
  return IsLockScreenJson(root) || IsLockScreenAckJson(root) || IsPrivacyScreenJson(root) ||
         IsPrivacyScreenAckJson(root) || IsLockStateJson(root) || IsUnlockJson(root) ||
         IsUnlockAckJson(root) || IsUnlockServiceGetJson(root) || IsUnlockServiceSetJson(root) ||
         IsUnlockServiceStateJson(root) || IsHostAudioJson(root) || IsHostAudioStateJson(root) ||
         IsLockShareStateJson(root);
}

// 只有 wire 文本、还没解析的消费方用这个入口。
//
// 代价是统计消息被解析两次（判别一次 + DecodeInputStats 一次）。这个取舍是刻意的：
// 唯一的替代品是手写一遍字段提取，那等于在生成物之外再维护一份消息结构，违反
// 「一份协议」纪律；而统计消息在 host 侧已按 1s/20 条节流，一次多解析的绝对量可忽略。
inline bool LooksLikeInputStats(std::string_view text) {
  json::Value root;
  if (!IsOk(json::Parse(text, &root))) {
    return false;
  }
  return IsInputStatsJson(root);
}

// 同上，用于 session.input_ack。回声通道（RunClient 的 count 模式）里它和 input_stats
// 一样会混进 rx 队列，必须先认出来再跳过 —— 否则一条 ack 会被当成"回声无法解码"，
// 把整条会话判成失败（实测：host 每 kAckSample 条输入推一条，count 过百必红）。
inline bool LooksLikeInputAck(std::string_view text) {
  json::Value root;
  if (!IsOk(json::Parse(text, &root))) {
    return false;
  }
  return IsInputAckJson(root);
}

// 同上，用于整族会话控制消息（lock_screen / privacy_screen / lock_state 及其 ack）。
inline bool LooksLikeSessionControl(std::string_view text) {
  json::Value root;
  if (!IsOk(json::Parse(text, &root))) {
    return false;
  }
  return IsSessionControlJson(root);
}

// 回声探针的**回包类型判别**，只问「action 是不是 unlock_service_state」。
//
// 为什么要与 Decode 分开（NYCD-150）：探针路径对"不是回包"的消息一律跳过并计数，
// 只有这一条既 action 对得上、字段又解不出来时才是真的坏了（截断/类型错），
// 必须当场判失败。两者混用只有一个后果：一条截断的回包被"未知就跳过"洗成一次超时。
inline bool LooksLikeUnlockServiceState(std::string_view text) {
  json::Value root;
  if (!IsOk(json::Parse(text, &root))) {
    return false;
  }
  return IsUnlockServiceStateJson(root);
}

}  // namespace protocol
}  // namespace nycdesk

#endif  // NYCDESK_PROTOCOL_DISPATCH_HPP_
