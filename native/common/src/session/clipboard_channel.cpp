// 剪贴板延迟渲染状态机（schema_rev 34，NYCD-328 阶段二）。
//
// 本文件只做三件事：把平台层的"有什么"翻译成 clipboard(65)、把 clipboard_get(66) 变成
// 一串按块切好的 clipboard_data(67)、把收到的块拼回一份完整内容。**不碰 OS API**，
// 也不认识 Windows 的 CF_* 常量 —— 那些在 native/win_media/clipboard_win.cpp。
//
// 为什么分块逻辑放在本层而不是平台层：分块的上限来自 JSON 层的单字符串上限（128 KiB），
// 那是**协议事实**，三个平台的实现都该受同一个数约束。放到平台层就会出现"Windows 按
// 64 KiB 切、Linux 按 96 KiB 切"，而 96 KiB 的 base64 是 131072 字符 —— 正好撞上限，
// 表现为 Linux 端的大图永远传不完。

#include "nycdesk/session/clipboard_channel.hpp"

#include <algorithm>
#include <cstdio>

namespace nycdesk {
namespace session {
namespace {

// UTF-8 续字节（10xxxxxx）。切点必须避开它们：一块以续字节开头的文本本身就不是合法
// UTF-8，JSON 解析层会直接拒收整条消息。
bool IsUtf8Continuation(char byte) {
  return (static_cast<unsigned char>(byte) & 0xC0u) == 0x80u;
}

// 把 [offset, offset+limit) 往前退到一个字符边界。offset 已经是边界时原样返回。
std::size_t AlignToCharBoundary(std::string_view text, std::size_t offset) {
  while (offset > 0 && offset < text.size() && IsUtf8Continuation(text[offset])) {
    --offset;
  }
  return offset;
}

std::string FormatBytes(std::uint64_t bytes) {
  char buffer[32];
  if (bytes < 1024) {
    std::snprintf(buffer, sizeof(buffer), "%llu B", static_cast<unsigned long long>(bytes));
  } else if (bytes < 1024ull * 1024) {
    std::snprintf(buffer, sizeof(buffer), "%.1f KB", static_cast<double>(bytes) / 1024.0);
  } else {
    std::snprintf(buffer, sizeof(buffer), "%.1f MB",
                  static_cast<double>(bytes) / (1024.0 * 1024.0));
  }
  return buffer;
}

}  // namespace

const char* ClipboardKindName(ClipboardKind kind) noexcept {
  switch (kind) {
    case ClipboardKind::Text:
      return "text";
    case ClipboardKind::Png:
      return "png";
    case ClipboardKind::Dib:
      return "dib";
    case ClipboardKind::Files:
      return "files";
  }
  return "unknown";
}

protocol::ClipboardFormat ToProtocolFormat(ClipboardKind kind) noexcept {
  switch (kind) {
    case ClipboardKind::Text:
      return protocol::ClipboardFormat::Text;
    case ClipboardKind::Png:
      return protocol::ClipboardFormat::Png;
    case ClipboardKind::Dib:
      return protocol::ClipboardFormat::Dib;
    case ClipboardKind::Files:
      return protocol::ClipboardFormat::Files;
  }
  return protocol::ClipboardFormat::Text;
}

bool FromProtocolFormat(protocol::ClipboardFormat format, ClipboardKind* out) noexcept {
  if (out == nullptr) {
    return false;
  }
  switch (format) {
    case protocol::ClipboardFormat::Text:
      *out = ClipboardKind::Text;
      return true;
    case protocol::ClipboardFormat::Png:
      *out = ClipboardKind::Png;
      return true;
    case protocol::ClipboardFormat::Dib:
      *out = ClipboardKind::Dib;
      return true;
    case protocol::ClipboardFormat::Files:
      *out = ClipboardKind::Files;
      return true;
  }
  return false;
}

std::string ClipboardHint(const protocol::Clipboard& notice) {
  if (notice.formats.empty()) {
    return "空";
  }
  // 优先级与界面一致：图片 > 文件 > 文本。用户复制一张截图时最想看到的是"图片"，
  // 而截图通常同时带一个文本格式（某些应用会附带文件名），先说文本会误导。
  for (const protocol::ClipboardFormat format : notice.formats) {
    if (format == protocol::ClipboardFormat::Png || format == protocol::ClipboardFormat::Dib) {
      if (notice.image_width != 0 && notice.image_height != 0) {
        char buffer[64];
        std::snprintf(buffer, sizeof(buffer), "图片 %ux%u", static_cast<unsigned>(notice.image_width),
                      static_cast<unsigned>(notice.image_height));
        return buffer;
      }
      return "图片";
    }
  }
  for (const protocol::ClipboardFormat format : notice.formats) {
    if (format == protocol::ClipboardFormat::Files) {
      char buffer[64];
      std::snprintf(buffer, sizeof(buffer), "%u 个文件", static_cast<unsigned>(notice.file_count));
      return buffer;
    }
  }
  for (const protocol::ClipboardFormat format : notice.formats) {
    if (format == protocol::ClipboardFormat::Text) {
      return "文本 " + FormatBytes(notice.text_bytes);
    }
  }
  return "内容";
}

ClipboardChannel::ClipboardChannel(ClipboardBackend* backend) : backend_(backend) {}

void ClipboardChannel::Reset(ClipboardBackend* backend) {
  backend_ = backend;
  remote_ = protocol::Clipboard{};
  has_remote_ = false;
  local_seq_ = 0;
  seen_seq_ = 0;
  last_poll_ms_ = 0;
  assembly_ = Assembly{};
}

bool ClipboardChannel::DescribeLocal(protocol::Clipboard* out) {
  if (backend_ == nullptr || out == nullptr) {
    return false;
  }
  ClipboardDescription description{};
  if (!IsOk(backend_->Describe(&description))) {
    return false;
  }
  protocol::Clipboard notice{};
  notice.seq = description.seq;
  notice.formats.reserve(description.kinds.size());
  for (const ClipboardKind kind : description.kinds) {
    notice.formats.push_back(ToProtocolFormat(kind));
  }
  notice.text_bytes = description.text_bytes;
  notice.image_width = description.image_width;
  notice.image_height = description.image_height;
  notice.file_count = description.file_count;
  notice.sensitive = description.sensitive;
  *out = std::move(notice);
  return true;
}

bool ClipboardChannel::Poll(std::uint64_t now_ms) {
  if (backend_ == nullptr) {
    return false;
  }
  // 节流：GetClipboardSequenceNumber 很便宜，但宿主主循环一拍可能只有几毫秒，
  // 不节流就变成每秒几百次系统调用。
  if (last_poll_ms_ != 0 && now_ms >= last_poll_ms_ &&
      now_ms - last_poll_ms_ < kClipboardPollIntervalMs) {
    return false;
  }
  last_poll_ms_ = now_ms;

  const std::uint32_t seq = backend_->SequenceNumber();
  if (seen_seq_ == 0) {
    // 第一次：只建立基线。会话刚建立就把用户几小时前复制的东西推过去是错的。
    seen_seq_ = seq;
    return false;
  }
  if (seq == seen_seq_) {
    return false;
  }
  seen_seq_ = seq;
  return PushLocal(now_ms);
}

bool ClipboardChannel::PushLocal(std::uint64_t /*now_ms*/) {
  protocol::Clipboard notice{};
  if (!DescribeLocal(&notice)) {
    return false;
  }
  local_seq_ = notice.seq;
  if (notice_sink_) {
    notice_sink_(notice);
  }
  return true;
}

void ClipboardChannel::OnNotice(const protocol::Clipboard& notice) {
  // 迟到的旧通知直接丢：seq 是单调的，比手上这份小的说明它先发出、后到达。
  // 不丢的后果是界面在"文本 A"与"文本 B"之间来回跳。
  if (has_remote_ && notice.seq < remote_.seq) {
    return;
  }
  remote_ = notice;
  has_remote_ = true;
}

namespace {

// 失败应答的形状（两个方向共用）：不分块、is_final、错误码走字符串。
protocol::ClipboardData MakeErrorData(std::uint32_t seq, protocol::ClipboardFormat format,
                                      protocol::ErrorCode code, std::string message) {
  protocol::ClipboardData data{};
  data.seq = seq;
  data.format = format;
  data.offset = 0;
  data.total = 0;
  data.is_final = true;
  data.error_code = std::string(protocol::ErrorCodeName(code));
  data.message = std::move(message);
  return data;
}

}  // namespace

void ClipboardChannel::EmitError(std::uint32_t seq, protocol::ClipboardFormat format,
                                 protocol::ErrorCode code, std::string message) {
  if (send_sink_) {
    send_sink_(MakeErrorData(seq, format, code, std::move(message)));
  }
}

void ClipboardChannel::DeliverError(std::uint32_t seq, protocol::ClipboardFormat format,
                                    protocol::ErrorCode code, std::string message) {
  if (data_sink_) {
    data_sink_(MakeErrorData(seq, format, code, std::move(message)));
  }
}

void ClipboardChannel::EmitChunked(std::uint32_t seq, protocol::ClipboardFormat format,
                                   std::string_view text,
                                   const std::vector<std::uint8_t>& bytes) {
  const bool is_text = !text.empty() || bytes.empty();
  const std::size_t total = is_text ? text.size() : bytes.size();
  std::size_t offset = 0;
  do {
    std::size_t end = offset + kClipboardChunkBytes;
    if (end > total) {
      end = total;
    }
    if (is_text) {
      end = AlignToCharBoundary(text, end);
      // 极端情形：一个字符比块还大（不可能，UTF-8 最多 4 字节），或者对齐把 end 退到了
      // offset —— 后者只会在 offset 本身不在边界上时发生，而 offset 永远是上一次的 end。
      if (end <= offset) {
        end = std::min(total, offset + kClipboardChunkBytes);
      }
    }
    protocol::ClipboardData data{};
    data.seq = seq;
    data.format = format;
    data.offset = static_cast<std::uint32_t>(offset);
    data.total = static_cast<std::uint32_t>(total);
    data.is_final = end >= total;
    if (is_text) {
      data.text = std::string(text.substr(offset, end - offset));
    } else {
      data.bytes.assign(bytes.begin() + static_cast<std::ptrdiff_t>(offset),
                        bytes.begin() + static_cast<std::ptrdiff_t>(end));
    }
    if (send_sink_) {
      send_sink_(data);
    }
    offset = end;
  } while (offset < total);
}

void ClipboardChannel::OnGet(const protocol::ClipboardGet& request) {
  if (backend_ == nullptr) {
    EmitError(request.seq, request.format, protocol::ErrorCode::ClipboardUnavailable,
              "this side has no clipboard backend");
    return;
  }
  // seq 对不上就是 CLIPBOARD_STALE：用户已经复制了别的东西。**不能**"那就给最新的"——
  // 那会把用户以为自己在粘贴的旧内容换成另一份内容，而界面上没有任何迹象。
  const std::uint32_t current = backend_->SequenceNumber();
  if (request.seq != 0 && current != 0 && request.seq != current) {
    EmitError(request.seq, request.format, protocol::ErrorCode::ClipboardStale,
              "clipboard changed since the notice");
    return;
  }

  ClipboardKind kind{ClipboardKind::Text};
  if (!FromProtocolFormat(request.format, &kind)) {
    EmitError(request.seq, request.format, protocol::ErrorCode::ClipboardUnavailable,
              "unsupported clipboard format");
    return;
  }

  ClipboardPayload payload{};
  const Status read = backend_->Read(kind, &payload);
  if (read == Status::NotFound) {
    // 内容在通知与请求之间消失了（用户清空剪贴板、或源应用撤回了格式）。
    EmitError(request.seq, request.format, protocol::ErrorCode::ClipboardStale,
              "clipboard no longer offers this format");
    return;
  }
  if (read == Status::InvalidArgument) {
    EmitError(request.seq, request.format, protocol::ErrorCode::ClipboardTooLarge,
              "clipboard content exceeds the size limit");
    return;
  }
  if (!IsOk(read)) {
    EmitError(request.seq, request.format, protocol::ErrorCode::ClipboardUnavailable,
              std::string("cannot read clipboard: ") + StatusName(read));
    return;
  }

  if (kind == ClipboardKind::Files) {
    // 文件不分块：路径表本身很小，而字节由接收端逐条 file_get 去取。
    protocol::ClipboardData data{};
    data.seq = request.seq;
    data.format = request.format;
    data.offset = 0;
    data.total = 0;
    data.is_final = true;
    data.files.reserve(payload.files.size());
    for (const std::string& absolute : payload.files) {
      std::string relative;
      if (path_mapper_ && path_mapper_(absolute, &relative)) {
        data.files.push_back(std::move(relative));
      }
    }
    // 一个都映射不出来时如实报错：回一张空表会让接收端显示"0 个文件"，
    // 而用户明明复制了三个 —— 真正的原因是它们不在浏览根里。
    if (data.files.empty()) {
      EmitError(request.seq, request.format, protocol::ErrorCode::ClipboardUnavailable,
                "clipboard files are outside the browse root");
      return;
    }
    if (send_sink_) {
      send_sink_(data);
    }
    return;
  }

  if (kind == ClipboardKind::Text) {
    if (payload.text.size() > kClipboardMaxTextBytes) {
      EmitError(request.seq, request.format, protocol::ErrorCode::ClipboardTooLarge,
                "clipboard text exceeds " + FormatBytes(kClipboardMaxTextBytes));
      return;
    }
    EmitChunked(request.seq, request.format, payload.text, {});
    return;
  }

  const std::uint64_t limit =
      kind == ClipboardKind::Dib ? kClipboardMaxDibBytes : kClipboardMaxImageBytes;
  if (payload.bytes.size() > limit) {
    EmitError(request.seq, request.format, protocol::ErrorCode::ClipboardTooLarge,
              "clipboard image exceeds " + FormatBytes(limit));
    return;
  }
  EmitChunked(request.seq, request.format, {}, payload.bytes);
}

void ClipboardChannel::OnData(const protocol::ClipboardData& data) {
  // 失败应答不分块，直接交给上层。
  if (!data.error_code.empty()) {
    assembly_ = Assembly{};
    if (data_sink_) {
      data_sink_(data);
    }
    return;
  }

  if (data.format == protocol::ClipboardFormat::Files) {
    assembly_ = Assembly{};
    if (data.files.size() > kClipboardMaxFiles) {
      DeliverError(data.seq, data.format, protocol::ErrorCode::ClipboardTooLarge,
                   "too many clipboard files");
      return;
    }
    if (data_sink_) {
      data_sink_(data);
    }
    return;
  }

  ClipboardKind kind{ClipboardKind::Text};
  if (!FromProtocolFormat(data.format, &kind)) {
    assembly_ = Assembly{};
    DeliverError(data.seq, data.format, protocol::ErrorCode::ClipboardUnavailable,
                 "unsupported clipboard format");
    return;
  }
  const std::uint64_t limit =
      kind == ClipboardKind::Text ? kClipboardMaxTextBytes
      : kind == ClipboardKind::Dib ? kClipboardMaxDibBytes
                                    : kClipboardMaxImageBytes;
  if (static_cast<std::uint64_t>(data.total) > limit) {
    assembly_ = Assembly{};
    DeliverError(data.seq, data.format, protocol::ErrorCode::ClipboardTooLarge,
                 "clipboard data exceeds " + FormatBytes(limit));
    return;
  }
  // seq 或 format 变了：整份丢弃。半份旧内容拼上新的半份，得到的是一份**看起来完整**
  // 的坏数据 —— 图片会显示成花屏，而没有任何一处能校验出来。
  if (assembly_.active &&
      (assembly_.seq != data.seq || assembly_.format != data.format)) {
    assembly_ = Assembly{};
  }
  if (assembly_.active && assembly_.total != data.total) {
    assembly_ = Assembly{};
    DeliverError(data.seq, data.format, protocol::ErrorCode::ClipboardUnavailable,
                 "clipboard total changed mid-transfer");
    return;
  }
  if (!assembly_.active) {
    assembly_.active = true;
    assembly_.seq = data.seq;
    assembly_.format = data.format;
    assembly_.total = data.total;
    assembly_.received = 0;
  }
  if (data.offset != assembly_.received) {
    // 偏移不连续：中间丢了一块。丢掉整份而不是"接着拼"—— 接着拼出来的内容长度对、
    // 内容错，比直接失败更难发现。
    //
    // **必须**回一条失败：只丢不报的话，请求方永远等不到 data_sink_，界面上是
    // "已请求、一直在转"，而没有任何一处能看出这块内容已经不可能到齐了。
    assembly_ = Assembly{};
    DeliverError(data.seq, data.format, protocol::ErrorCode::ClipboardUnavailable,
                 "clipboard chunk gap at offset " + std::to_string(data.offset));
    return;
  }

  const bool is_text = kind == ClipboardKind::Text;
  const std::uint64_t chunk_bytes = static_cast<std::uint64_t>(
      is_text ? data.text.size() : data.bytes.size());
  const std::uint64_t end = static_cast<std::uint64_t>(data.offset) + chunk_bytes;
  if (end > data.total) {
    assembly_ = Assembly{};
    DeliverError(data.seq, data.format, protocol::ErrorCode::ClipboardUnavailable,
                 "clipboard chunk beyond declared total");
    return;
  }
  if (end > limit) {
    assembly_ = Assembly{};
    DeliverError(data.seq, data.format, protocol::ErrorCode::ClipboardTooLarge,
                 "clipboard data exceeds " + FormatBytes(limit));
    return;
  }
  if (is_text) {
    assembly_.text += data.text;
  } else {
    assembly_.bytes.insert(assembly_.bytes.end(), data.bytes.begin(), data.bytes.end());
  }
  assembly_.received = static_cast<std::uint32_t>(end);

  if (!data.is_final) {
    return;
  }
  if (assembly_.received != assembly_.total) {
    const std::uint32_t got = assembly_.received;
    const std::uint32_t total = assembly_.total;
    assembly_ = Assembly{};
    DeliverError(data.seq, data.format, protocol::ErrorCode::ClipboardUnavailable,
                 "clipboard data truncated: got " + std::to_string(got) + " of " +
                     std::to_string(total));
    return;
  }

  protocol::ClipboardData assembled{};
  assembled.seq = assembly_.seq;
  assembled.format = assembly_.format;
  assembled.offset = 0;
  assembled.total = assembly_.total;
  assembled.is_final = true;
  assembled.text = std::move(assembly_.text);
  assembled.bytes = std::move(assembly_.bytes);
  assembly_ = Assembly{};
  if (data_sink_) {
    data_sink_(assembled);
  }
}

bool ClipboardChannel::BuildRequest(protocol::ClipboardFormat format,
                                    protocol::ClipboardGet* out) const {
  if (!has_remote_ || out == nullptr) {
    return false;
  }
  out->seq = remote_.seq;
  out->format = format;
  return true;
}

bool ClipboardChannel::BuildPasteRequest(protocol::ClipboardGet* out) const {
  if (!has_remote_ || out == nullptr) {
    return false;
  }
  // 与 Android pasteRemote() 同一顺序：文本最常见、也最不会出错；图片其次。
  static constexpr protocol::ClipboardFormat kOrder[] = {
      protocol::ClipboardFormat::Text,
      protocol::ClipboardFormat::Png,
      protocol::ClipboardFormat::Dib,
  };
  for (const protocol::ClipboardFormat wanted : kOrder) {
    for (const protocol::ClipboardFormat offered : remote_.formats) {
      if (offered == wanted) {
        out->seq = remote_.seq;
        out->format = wanted;
        return true;
      }
    }
  }
  return false;
}

Status ClipboardChannel::ApplyRemote(const protocol::ClipboardData& data) {
  if (backend_ == nullptr) {
    return Status::NotSupported;
  }
  if (!data.error_code.empty()) {
    return Status::Internal;
  }
  ClipboardKind kind{ClipboardKind::Text};
  if (!FromProtocolFormat(data.format, &kind)) {
    return Status::InvalidArgument;
  }
  if (kind == ClipboardKind::Files) {
    // 文件不走剪贴板写入：接收端要逐条 file_get 落盘，落完之后再决定贴什么。
    return Status::NotSupported;
  }
  ClipboardPayload payload{};
  payload.kind = kind;
  payload.text = data.text;
  payload.bytes = data.bytes;
  const Status written = backend_->Write(payload);
  if (IsOk(written)) {
    // 写本机剪贴板会让序号前进。**必须**把它记成"已看过"，否则下一拍 Poll 会把我们
    // 自己刚写进去的内容当成"用户复制了新东西"再推回对端 —— 一条无意义的回声，
    // 而它会让对端的界面闪一下"远端剪贴板已更新"。
    seen_seq_ = backend_->SequenceNumber();
  }
  return written;
}

}  // namespace session
}  // namespace nycdesk
