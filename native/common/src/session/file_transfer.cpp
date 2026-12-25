// 双向文件互传实现。口径与理由见头文件。

#include "nycdesk/session/file_transfer.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include "nycdesk/common/crc32c.hpp"
#include "nycdesk/common/hex.hpp"
#include "nycdesk/crypto/random.hpp"
#include "nycdesk/crypto/sha2.hpp"
#include "nycdesk/platform/file_ops.hpp"
#include "nycdesk/protocol_codec_gen.hpp"
#include "nycdesk/session/peer_session.hpp"

namespace nycdesk {
namespace session {
namespace {

namespace fs = std::filesystem;

fs::path PathFromUtf8(const std::string& text) { return fs::u8path(text); }

std::string PathToUtf8(const fs::path& path) { return path.u8string(); }

bool ParseHexDigest(std::string_view hex, std::array<std::uint8_t, 32>* out) {
  if (hex.size() != out->size() * 2) {
    return false;
  }
  for (std::size_t index = 0; index < out->size(); ++index) {
    const int high = HexDigit(hex[index * 2]);
    const int low = HexDigit(hex[index * 2 + 1]);
    if (high < 0 || low < 0) {
      return false;
    }
    (*out)[index] = static_cast<std::uint8_t>((high << 4) | low);
  }
  return true;
}

// UUID v4 文本。用 CSPRNG 而不是自增/时间：撞号的表现是"对方的块写进我的文件"，
// 是数据损坏而不是一个错误码，而这个代价远大于 122 bit 随机数。
std::string NewTransferId() {
  std::array<std::uint8_t, 16> bytes{};
  if (!IsOk(crypto::RandomBytes(bytes.data(), bytes.size()))) {
    // 拿不到 CSPRNG 时不能退回弱随机：宁可整条传输失败（Offer 返回 Internal），
    // 也不要在撞号上赌一把。这里返回空串，调用方会拒绝启动传输。
    return std::string();
  }
  bytes[6] = static_cast<std::uint8_t>((bytes[6] & 0x0Fu) | 0x40u);
  bytes[8] = static_cast<std::uint8_t>((bytes[8] & 0x3Fu) | 0x80u);
  static const char kHex[] = "0123456789abcdef";
  std::string out;
  out.reserve(36);
  for (std::size_t index = 0; index < bytes.size(); ++index) {
    if (index == 4 || index == 6 || index == 8 || index == 10) {
      out.push_back('-');
    }
    out.push_back(kHex[bytes[index] >> 4]);
    out.push_back(kHex[bytes[index] & 0x0Fu]);
  }
  return out;
}

bool IsReservedBaseName(std::string_view stem) {
  std::string upper;
  upper.reserve(stem.size());
  for (const char character : stem) {
    upper.push_back(static_cast<char>(character >= 'a' && character <= 'z' ? character - 32
                                                                          : character));
  }
  if (upper == "CON" || upper == "PRN" || upper == "AUX" || upper == "NUL") {
    return true;
  }
  if (upper.size() == 4 && (upper.rfind("COM", 0) == 0 || upper.rfind("LPT", 0) == 0) &&
      upper[3] >= '1' && upper[3] <= '9') {
    return true;
  }
  return false;
}

std::string StemOf(const std::string& name) {
  const std::size_t dot = name.find_last_of('.');
  if (dot == std::string::npos || dot == 0) {
    return name;
  }
  return name.substr(0, dot);
}

std::string ExtensionOf(const std::string& name) {
  const std::size_t dot = name.find_last_of('.');
  if (dot == std::string::npos || dot == 0) {
    return std::string();
  }
  return name.substr(dot);
}

class DiskPartFileSink final : public PartFileSink {
 public:
  ~DiskPartFileSink() override { Close(); }

  // 打开或创建 .part。续传起点**只能**来自这次打开：旧实现先 fs::exists+file_size
  // 问大小、再 fstream 以 trunc 打开，于是「问大小」失败时被当成 0 字节，接着把
  // 上一轮已经收到的内容截掉（那段 `&& !error` 在两条 STL 上都是死代码，见
  // platform/file_ops.hpp 的说明）。现在只有一个系统调用，不存在两个答案。
  Status Open(const std::string& path, std::uint64_t* size) override {
    Close();
    std::FILE* file = nullptr;
    std::uint64_t existing = 0;
    const Status opened =
        platform::OpenFile(path, platform::FileOpenMode::ReadWrite, &file, &existing);
    if (!IsOk(opened)) {
      // 权限 / 被占用 / 未知：原样上抛。绝不当成「0 字节」继续写。
      return opened;
    }
    file_ = file;
    if (size != nullptr) {
      *size = existing;
    }
    return Status::Ok;
  }

  Status Write(ByteSpan data) override {
    if (file_ == nullptr || IsEmpty(data)) {
      return Status::IoError;
    }
    const std::size_t written = std::fwrite(data.data, 1, data.size, file_);
    // 每块 flush：磁盘满必须在**这一块**失败，而不是等到 Close 才露出一句"写失败"，
    // 那时已经白传了几十 MB。
    const bool flushed = std::fflush(file_) == 0;
    if (written != data.size || !flushed) {
      return Status::IoError;
    }
    return Status::Ok;
  }

  void Close() override {
    if (file_ != nullptr) {
      std::fclose(file_);
      file_ = nullptr;
    }
  }

  void Remove(const std::string& path) override {
    Close();
    std::error_code error;
    fs::remove(PathFromUtf8(path), error);
  }

 private:
  std::FILE* file_{nullptr};
};

// 把 .part 改名到下载目录里一个**当前没被占用**的名字。成功时 *final_path 是最终路径。
//
// 为什么不能「先查名字、再改名」：fs::rename 在两个平台上都是静默替换，而查与改名
// 之间用户可以新建同名文件——实测就是这么丢的（NYCD-86 报告里那条输出：
// before=[user's own file] after=[freshly received bytes]）。这里把「名字空不空」
// 交给改名本身回答：目标存在即 AlreadyExists，源文件不动，换下一个后缀即可。
Status PlacePartFile(const std::string& directory, const std::string& name,
                     const std::string& transfer_id, const std::string& part_path,
                     std::string* final_path) {
  const fs::path dir = PathFromUtf8(directory);
  const std::string stem = StemOf(name);
  const std::string extension = ExtensionOf(name);
  for (int index = 0; index < 10000; ++index) {
    const std::string candidate =
        index == 0 ? name : stem + " (" + std::to_string(index) + ")" + extension;
    const std::string target = PathToUtf8(dir / PathFromUtf8(candidate));
    const Status moved = platform::MoveFileNoReplace(part_path, target);
    if (IsOk(moved)) {
      *final_path = target;
      return Status::Ok;
    }
    if (moved != Status::AlreadyExists) {
      // 权限 / 被占用 / 未知：别继续拿 9999 个后缀试同一个错误。
      return moved;
    }
  }
  // 9999 个同名文件之后不再尝试：带上 transfer_id 保证唯一且可追（transfer_id 是 hex+dash）。
  // 仍然走「不覆盖」的改名：它也可能已被占用，那就如实失败，绝不覆盖。
  const std::string fallback = PathToUtf8(dir / PathFromUtf8(stem + "-" + transfer_id + extension));
  const Status moved = platform::MoveFileNoReplace(part_path, fallback);
  if (!IsOk(moved)) {
    return moved;
  }
  *final_path = fallback;
  return Status::Ok;
}

}  // namespace

const char* FileDirectionWireName(FileDirection direction) noexcept {
  switch (direction) {
    case FileDirection::ClientToHost:
      return "client_to_host";
    case FileDirection::HostToClient:
      return "host_to_client";
  }
  return "client_to_host";
}

bool ParseFileDirection(std::string_view text, FileDirection* out) noexcept {
  if (text == "client_to_host") {
    if (out != nullptr) {
      *out = FileDirection::ClientToHost;
    }
    return true;
  }
  if (text == "host_to_client") {
    if (out != nullptr) {
      *out = FileDirection::HostToClient;
    }
    return true;
  }
  return false;
}

std::unique_ptr<PartFileSink> MakeDiskPartFileSink() {
  return std::unique_ptr<PartFileSink>(new DiskPartFileSink());
}

bool IsSafeFileName(std::string_view name) {
  if (name.empty() || name.size() > 255) {
    return false;
  }
  if (name == "." || name == "..") {
    return false;
  }
  for (const char character : name) {
    const unsigned char value = static_cast<unsigned char>(character);
    if (value < 0x20 || value == 0x7F) {
      return false;  // 控制字符：会把日志与终端的呈现弄坏
    }
    if (character == '/' || character == '\\' || character == ':') {
      return false;  // 路径成分（盘符也算）：只允许基名
    }
    if (character == '*' || character == '?' || character == '"' || character == '<' ||
        character == '>' || character == '|') {
      return false;  // Windows 非法字符：留着只会让 rename 在最后一刻失败
    }
  }
  if (name.back() == ' ' || name.back() == '.') {
    return false;  // Windows 会静默去掉尾部空格/点，结果与日志里的名字不一致
  }
  return !IsReservedBaseName(StemOf(std::string(name)));
}

void LogFileProgress(const char* direction, std::uint64_t done, std::uint64_t* reported) {
  if (reported == nullptr) {
    return;
  }
  if (done != 0 && done < *reported + 4u * 1024u * 1024u) {
    return;
  }
  *reported = done;
  std::printf("file_progress dir=%s bytes=%llu\n", direction,
              static_cast<unsigned long long>(done));
  std::fflush(stdout);
}

void LogFileTransferSummary(bool send_ok, bool recv_ok, const FileSendStats& sent,
                            const FileRecvStats& received) {
  std::printf(
      "file_transfer_result send_ok=%d send_chunks=%llu send_bytes=%llu recv_ok=%d "
      "recv_files=%llu recv_chunks=%llu recv_bytes=%llu recv_resumed=%llu "
      "send_rounds=%llu send_pumps=%llu send_busy_ms=%llu credit_rounds=%llu "
      "recv_accepts=%llu recv_write_ms=%llu recv_verify_ms=%llu\n",
      send_ok ? 1 : 0, static_cast<unsigned long long>(sent.chunks_sent),
      static_cast<unsigned long long>(sent.bytes_sent), recv_ok ? 1 : 0,
      static_cast<unsigned long long>(received.accepted),
      static_cast<unsigned long long>(received.chunks),
      static_cast<unsigned long long>(received.bytes),
      static_cast<unsigned long long>(received.resumed),
      static_cast<unsigned long long>(sent.send_rounds),
      static_cast<unsigned long long>(sent.pumps),
      static_cast<unsigned long long>(sent.busy_us / 1000u),
      static_cast<unsigned long long>(sent.credit_rounds),
      static_cast<unsigned long long>(received.accepts_sent),
      static_cast<unsigned long long>(received.write_us / 1000u),
      static_cast<unsigned long long>(received.verify_us / 1000u));
  std::fflush(stdout);
}

void LogFileSendResult(const FileSendResult& result, std::string_view prefix) {
  if (result.ok) {
    std::printf("%.*s_send_done name=%s size=%llu sha256=%s\n", static_cast<int>(prefix.size()),
                prefix.data(), result.name.c_str(),
                static_cast<unsigned long long>(result.size), result.sha256_hex.c_str());
  } else {
    std::printf("%.*s_send_failed name=%s error=%s\n", static_cast<int>(prefix.size()),
                prefix.data(), result.name.c_str(), result.error.c_str());
  }
  std::fflush(stdout);
}

void LogFileReceiveResult(const FileReceiveResult& result, std::string_view prefix) {
  if (result.ok) {
    std::printf("%.*s_recv_done name=%s path=%s size=%llu sha256=%s resume_from=%llu\n",
                static_cast<int>(prefix.size()), prefix.data(), result.name.c_str(),
                result.path.c_str(), static_cast<unsigned long long>(result.size),
                result.sha256_hex.c_str(),
                static_cast<unsigned long long>(result.resume_from));
  } else if (result.error.rfind("rejected:", 0) == 0) {
    // 拒绝必须留一行：这是"宿主没有 --allow-file-transfer"与"磁盘满/名字非法"的线上证据。
    std::printf("%.*s_reject name=%s detail=%s\n", static_cast<int>(prefix.size()),
                prefix.data(), result.name.c_str(), result.error.c_str());
  } else {
    // 失败不能叫 _done：E2E 的判据是"file_channel_recv_done 次数 = 传输次数"，
    // 而一次被放弃的接收（断链）也打 _done 会把那个数打成 2。
    std::printf("%.*s_recv_failed name=%s error=%s\n", static_cast<int>(prefix.size()),
                prefix.data(), result.name.c_str(), result.error.c_str());
  }
  std::fflush(stdout);
}

void WireFileTransferHandlers(PeerSession& session, FileTransferSender& sender,
                              FileTransferReceiver& receiver) {
  session.SetFileOfferHandler([&receiver](const protocol::FileOffer& offer) { receiver.OnOffer(offer); });
  session.SetFileChunkHandler([&receiver](const protocol::FileChunk& chunk) { receiver.OnChunk(chunk); });
  session.SetFileDoneHandler([&receiver](const protocol::FileDone& done) { receiver.OnDone(done); });
  session.SetFileAcceptHandler([&sender](const protocol::FileAccept& accept) { sender.OnAccept(accept); });
  session.SetFileRejectHandler([&sender](const protocol::FileReject& reject) { sender.OnReject(reject); });
  session.SetFileCancelHandler([&receiver, &sender](const protocol::FileCancel& cancel) {
    // cancel 可能属于任一方向的传输：两端各自按 transfer_id 忽略不属于自己的。
    receiver.OnCancel(cancel);
    sender.OnCancel(cancel);
  });
}

Status HashFileSha256(const std::string& path, std::string* sha256_hex, std::uint64_t* size) {
  std::FILE* file = nullptr;
  std::uint64_t file_size = 0;
  // 打不开时把原因原样上抛：这里以前一律 NotFound，于是「发送端没有读权限」
  // 与「路径写错了」在用户那里长得一模一样（NYCD-86）。
  const Status opened = platform::OpenFile(path, platform::FileOpenMode::Read, &file, &file_size);
  if (!IsOk(opened)) {
    return opened;
  }
  crypto::Sha256Hasher hasher;
  std::vector<std::uint8_t> buffer(1024u * 1024u);
  std::uint64_t total = 0;
  // 按打开时的字节数读满：这既是对端要校验的那一份内容，也避免「读数期间文件被追加」
  // 变成哈希与实际发送长度不一致（多出来的字节本来也不在这次传输范围内）。
  while (total < file_size) {
    const std::uint64_t remaining = file_size - total;
    const std::size_t want = static_cast<std::size_t>(
        remaining < static_cast<std::uint64_t>(buffer.size()) ? remaining : buffer.size());
    const std::size_t got = std::fread(buffer.data(), 1, want, file);
    if (got == 0) {
      break;
    }
    hasher.Update(MakeSpan(buffer.data(), got));
    total += static_cast<std::uint64_t>(got);
  }
  std::fclose(file);
  if (total != file_size) {
    // 读不满：介质错误，或者文件在读数期间被截短了。
    return Status::IoError;
  }
  const crypto::Sha256Digest digest = hasher.Finish();
  if (sha256_hex != nullptr) {
    *sha256_hex = HexLower(MakeSpan(digest.data(), digest.size()));
  }
  if (size != nullptr) {
    *size = total;
  }
  return Status::Ok;
}

// ---------------------------------------------------------------------------
// 发送端
// ---------------------------------------------------------------------------

FileTransferSender::FileTransferSender(transport::MessageSink& sink, Clock& clock)
    : sink_(sink), clock_(clock) {}

FileTransferSender::~FileTransferSender() {
  if (file_.is_open()) {
    file_.close();
  }
}

Status FileTransferSender::Offer(const std::string& path, FileDirection direction,
                                 std::uint64_t resume_from, const std::string& target_dir,
                                 const std::string& name_override) {
  if (state_ != State::Idle) {
    return Status::InvalidArgument;
  }
  if (!name_override.empty() && !IsSafeFileName(name_override)) {
    return Status::InvalidArgument;
  }
  const fs::path source = PathFromUtf8(path);
  // 不再单独 fs::is_regular_file：它对权限/占用错误只会返回 false，于是「打不开」
  // 被折叠成「不存在」。打开与分类都在 HashFileSha256 里一次做完。
  std::string hex;
  std::uint64_t size = 0;
  const Status hashed = HashFileSha256(path, &hex, &size);
  if (!IsOk(hashed)) {
    return hashed;
  }
  std::array<std::uint8_t, 32> digest{};
  if (!ParseHexDigest(hex, &digest)) {
    return Status::Internal;
  }
  std::string transfer_id = NewTransferId();
  if (transfer_id.empty()) {
    return Status::Internal;  // 拿不到 CSPRNG：绝不退回弱随机
  }
  file_.open(source, std::ios::binary);
  if (!file_.is_open()) {
    return Status::IoError;
  }

  transfer_id_ = std::move(transfer_id);
  path_ = path;
  name_ = name_override.empty() ? PathToUtf8(source.filename()) : name_override;
  size_ = size;
  sha256_hex_ = hex;
  sha256_bytes_.assign(digest.begin(), digest.end());
  next_offset_ = 0;
  credit_from_ = 0;
  credit_window_ = 0;
  stats_ = FileSendStats{};

  protocol::FileOffer offer{};
  offer.transfer_id = transfer_id_;
  offer.direction = FileDirectionWireName(direction);
  offer.name = name_;
  offer.size = size_;
  offer.sha256 = sha256_bytes_;
  // 只作提示：接不认可由接收端在 file_accept 里说（它才知道自己的 .part 有多长）。
  offer.resume_from = resume_from <= size_ ? resume_from : 0;
  offer.target_dir = target_dir;

  const std::string body = protocol::EncodeFileOffer(offer);
  // offer 走 Reliable：它必须排在本次传输的块之前，而 File 类在队列里排在 Reliable 之后。
  const Status sent = sink_.Send(transport::SendClass::Reliable,
                                 MakeSpan(reinterpret_cast<const std::uint8_t*>(body.data()),
                                          body.size()));
  if (!IsOk(sent)) {
    file_.close();
    transfer_id_.clear();
    return sent;
  }
  state_ = State::Offering;
  return Status::Ok;
}

void FileTransferSender::Reset() {
  if (active()) {
    return;
  }
  if (file_.is_open()) {
    file_.close();
  }
  state_ = State::Idle;
  transfer_id_.clear();
  path_.clear();
  name_.clear();
  size_ = 0;
  sha256_hex_.clear();
  sha256_bytes_.clear();
  next_offset_ = 0;
  credit_from_ = 0;
  credit_window_ = 0;
  stats_ = FileSendStats{};
}

void FileTransferSender::OnAccept(const protocol::FileAccept& accept) {
  if (transfer_id_.empty() || accept.transfer_id != transfer_id_) {
    return;
  }
  ++stats_.credit_rounds;
  if (state_ == State::AwaitVerify) {
    // window_bytes == 0 是接收端"已校验并落盘"的唯一标记（正常信用窗口恒 >= 1）。
    if (accept.window_bytes == 0 && accept.resume_from >= size_) {
      Finish(true, std::string());
    }
    return;
  }
  if (state_ != State::Offering && state_ != State::Streaming) {
    return;
  }
  // Offering 阶段的 resume_from 是**合法的前移**（接收端 .part 里已有更多字节）；
  // 一旦进入 Streaming，再往前跳就意味着中间有缺口，继续只会写出错位的文件。
  if (state_ == State::Streaming && accept.resume_from > next_offset_) {
    Cancel("peer resume offset beyond sent bytes");
    return;
  }
  if (state_ == State::Offering && accept.resume_from > 0) {
    next_offset_ = accept.resume_from;
    file_.clear();
    file_.seekg(static_cast<std::streamoff>(next_offset_), std::ios::beg);
    if (!file_) {
      Finish(false, "seek to resume offset failed");
      return;
    }
  }
  credit_from_ = accept.resume_from;
  credit_window_ = accept.window_bytes;
  state_ = State::Streaming;
  stream_deadline_ms_ = clock_.NowUs() / 1000u + kFileStreamTimeoutMs;
}

void FileTransferSender::OnReject(const protocol::FileReject& reject) {
  if (transfer_id_.empty() || reject.transfer_id != transfer_id_) {
    return;
  }
  Finish(false, std::string("rejected:") + std::string(protocol::FileRejectReasonName(reject.reason)));
}

void FileTransferSender::OnCancel(const protocol::FileCancel& cancel) {
  if (transfer_id_.empty() || cancel.transfer_id != transfer_id_) {
    return;
  }
  Finish(false, "peer_cancel:" + cancel.reason);
}

void FileTransferSender::ResetStreamTimeout() {
  if (state_ == State::Streaming) {
    stream_deadline_ms_ = clock_.NowUs() / 1000u + kFileStreamTimeoutMs;
  }
}

void FileTransferSender::Cancel(std::string_view reason) {
  if (state_ != State::Offering && state_ != State::Streaming && state_ != State::AwaitVerify) {
    return;
  }
  protocol::FileCancel cancel{};
  cancel.transfer_id = transfer_id_;
  cancel.reason = std::string(reason.empty() ? "cancelled" : reason);
  const std::string body = protocol::EncodeFileCancel(cancel);
  (void)sink_.Send(transport::SendClass::Reliable,
                   MakeSpan(reinterpret_cast<const std::uint8_t*>(body.data()), body.size()));
  if (file_.is_open()) {
    file_.close();
  }
  Finish(false, cancel.reason);
}

bool FileTransferSender::WindowOpen() const {
  return next_offset_ < credit_from_ + credit_window_;
}

Status FileTransferSender::Pump() {
  // 两件事在同一段作用域里量：忙时间（读盘 + 编码 + 入队）与"这一拍有没有产出"。
  // busy/pumps 回答"发送端是不是瓶颈"，send_rounds 回答"多少拍是无功而返"：
  // 窗口耗尽或发送口满都会中途返回，只有 offset 真前进过才算一轮。
  ++stats_.pumps;
  const std::uint64_t pump_start_us = clock_.NowUs();
  struct PumpScope {
    Clock& clock;
    std::uint64_t start_us;
    std::uint64_t start_offset;
    FileSendStats& stats;
    const std::uint64_t& offset;
    ~PumpScope() {
      stats.busy_us += clock.NowUs() - start_us;
      if (offset != start_offset) {
        ++stats.send_rounds;
      }
    }
  } pump_scope{clock_, pump_start_us, next_offset_, stats_, next_offset_};
  if (state_ == State::AwaitVerify) {
    // 接收端在这段时间里算整文件 sha256 并改名；大文件在慢盘上要走几十秒，所以宽限 60s。
    const std::uint64_t now_ms = clock_.NowUs() / 1000u;
    if (now_ms >= verify_deadline_ms_) {
      Finish(false, "verify ack timeout");
    }
    return Status::Ok;
  }
  if (state_ != State::Streaming) {
    return Status::Ok;
  }
  // 只在等待信用/进度时计时；发送口背压（Busy）由通道心跳与 TCP 负责，不能把慢链路误判死。
  if (stream_deadline_ms_ != 0 && clock_.NowUs() / 1000u >= stream_deadline_ms_) {
    Cancel("stream timeout");
    return Status::Ok;
  }
  for (;;) {
    if (next_offset_ >= size_) {
      protocol::FileDone done{};
      done.transfer_id = transfer_id_;
      done.size = size_;
      done.sha256 = sha256_bytes_;
      done.ok = true;
      const std::string body = protocol::EncodeFileDone(done);
      const Status sent = sink_.Send(
          transport::SendClass::File,
          MakeSpan(reinterpret_cast<const std::uint8_t*>(body.data()), body.size()));
      if (sent == Status::Busy) {
        ++stats_.sink_busy;
        stream_deadline_ms_ = clock_.NowUs() / 1000u + kFileStreamTimeoutMs;
        return Status::Ok;
      }
      if (!IsOk(sent)) {
        Finish(false, std::string("file_done send failed:") + StatusName(sent));
        return sent;
      }
      state_ = State::AwaitVerify;
      verify_deadline_ms_ = clock_.NowUs() / 1000u + kFileVerifyTimeoutMs;
      return Status::Ok;
    }
    if (!WindowOpen()) {
      ++stats_.window_waits;
      return Status::Ok;
    }
    const Status sent = SendChunk();
    if (sent == Status::Busy) {
      stream_deadline_ms_ = clock_.NowUs() / 1000u + kFileStreamTimeoutMs;
      if (rate_blocked_) {
        // 限速不是"发送口满"：混在一起会让 sink_busy 这个诊断数失去意义。
        rate_blocked_ = false;
        return Status::Ok;
      }
      ++stats_.sink_busy;
      return Status::Ok;
    }
    if (!IsOk(sent)) {
      Finish(false, std::string("chunk send failed:") + StatusName(sent));
      return sent;
    }
  }
}

std::size_t FileTransferSender::ChunkBytes() const {
  const std::uint64_t rate = sink_.link_bytes_per_second();
  if (rate == 0) {
    // 还不知道速率时**按最小块起步**，不是按上限。上限起步的代价实测过：24 KB/s 的链路上
    // 第一个 64 KB 块编码成 87 KB，一次 `FlushLocked` 就阻塞 3.6 s，整条会话循环冻住
    // （20 s 窗口里只跑了 13 拍、注入 14 条输入）。快链路上多付几个小块的编码开销
    // 只要 200 ms 就能被速率估计纠正，慢链路上却要一直冻结到窗口结束。
    return kFileMinChunkBytes;
  }
  const std::uint64_t by_budget = rate * kFileChunkBudgetMs / 1000u;
  if (by_budget < kFileMinChunkBytes) {
    return kFileMinChunkBytes;
  }
  return static_cast<std::size_t>(
      (std::min<std::uint64_t>)(by_budget, static_cast<std::uint64_t>(kFileChunkBytes)));
}

void FileTransferSender::set_rate_limit(std::uint64_t bytes_per_second) {
  rate_limit_bps_ = bytes_per_second;
  // 换速率时把桶清空重来：留着旧速率的余额会让"刚设成 64 KB/s 的第一拍"按旧速率放行。
  rate_tokens_ = 0;
  rate_last_ms_ = 0;
}

bool FileTransferSender::RateAllows(std::size_t want) {
  if (rate_limit_bps_ == 0) {
    return true;
  }
  const std::uint64_t now_ms = clock_.NowUs() / 1000u;
  if (rate_last_ms_ == 0) {
    // 第一次：桶里先给一秒的量，否则起步要等满 1 秒才发第一块。
    rate_last_ms_ = now_ms;
    rate_tokens_ = rate_limit_bps_;
  } else if (now_ms > rate_last_ms_) {
    const std::uint64_t elapsed_ms = now_ms - rate_last_ms_;
    rate_last_ms_ = now_ms;
    // 上限压在一秒的量：长时间空闲（窗口等待、暂停）之后不该攒出一大笔额度，
    // 那会让"继续"的瞬间打出一整秒的突发流量。
    const std::uint64_t refill = elapsed_ms * rate_limit_bps_ / 1000u;
    rate_tokens_ = (std::min<std::uint64_t>)(rate_limit_bps_, rate_tokens_ + refill);
  }
  return rate_tokens_ >= want;
}

Status FileTransferSender::SendChunk() {
  const std::uint64_t remaining = size_ - next_offset_;
  const std::size_t want = static_cast<std::size_t>(
      (std::min<std::uint64_t>)(remaining, static_cast<std::uint64_t>(ChunkBytes())));
  if (!RateAllows(want)) {
    // 限速：这一拍不发。位置不前进，下一拍重新算额度。
    rate_blocked_ = true;
    return Status::Busy;
  }
  std::vector<std::uint8_t> data(want);
  file_.clear();
  file_.seekg(static_cast<std::streamoff>(next_offset_), std::ios::beg);
  if (!file_) {
    return Status::IoError;
  }
  file_.read(reinterpret_cast<char*>(data.data()), static_cast<std::streamsize>(want));
  const std::streamsize got = file_.gcount();
  if (got <= 0) {
    return Status::IoError;  // 文件在传输中被截断：如实失败，不补零
  }
  data.resize(static_cast<std::size_t>(got));

  protocol::FileChunk chunk{};
  chunk.transfer_id = transfer_id_;
  chunk.offset = next_offset_;
  chunk.data = data;
  chunk.crc32c = Crc32c(MakeSpan(data.data(), data.size()));
  const std::string body = protocol::EncodeFileChunk(chunk);
  const Status sent = sink_.Send(
      transport::SendClass::File,
      MakeSpan(reinterpret_cast<const std::uint8_t*>(body.data()), body.size()));
  if (sent == Status::Busy) {
    return Status::Busy;  // 位置不前进，下一拍重读同一块
  }
  if (!IsOk(sent)) {
    return sent;
  }
  if (rate_limit_bps_ != 0) {
    // 按**实际发出去**的字节扣（data 可能被 gcount 截短）。
    const std::uint64_t spent = static_cast<std::uint64_t>(data.size());
    rate_tokens_ = rate_tokens_ > spent ? rate_tokens_ - spent : 0;
  }
  next_offset_ += static_cast<std::uint64_t>(data.size());
  stream_deadline_ms_ = clock_.NowUs() / 1000u + kFileStreamTimeoutMs;
  ++stats_.chunks_sent;
  stats_.bytes_sent += static_cast<std::uint64_t>(data.size());
  if (progress_handler_) {
    try {
      progress_handler_(next_offset_, size_);
    } catch (...) {
    }
  }
  return Status::Ok;
}

bool FileTransferSender::active() const noexcept {
  return state_ == State::Offering || state_ == State::Streaming ||
         state_ == State::AwaitVerify;
}

void FileTransferSender::Finish(bool ok, std::string error) {
  if (file_.is_open()) {
    file_.close();
  }
  state_ = ok ? State::Completed : (error.rfind("peer_cancel", 0) == 0 || error == "cancelled"
                                        ? State::Cancelled
                                        : State::Failed);
  if (result_handler_) {
    FileSendResult result;
    result.ok = ok;
    result.name = name_;
    result.size = size_;
    result.sha256_hex = sha256_hex_;
    result.error = std::move(error);
    try {
      result_handler_(result);
    } catch (...) {
    }
  }
}

// ---------------------------------------------------------------------------
// 接收端
// ---------------------------------------------------------------------------

FileTransferReceiver::FileTransferReceiver(transport::MessageSink& sink, Clock& clock,
                                           FileReceivePolicy policy,
                                           std::unique_ptr<PartFileSink> part_sink)
    : sink_(sink),
      clock_(clock),
      policy_(std::move(policy)),
      part_sink_(part_sink != nullptr ? std::move(part_sink) : MakeDiskPartFileSink()) {
  if (policy_.window_bytes == 0) {
    policy_.window_bytes = kFileWindowBytes;
  }
}

FileTransferReceiver::~FileTransferReceiver() {
  if (part_sink_ != nullptr) {
    part_sink_->Close();
  }
}

void FileTransferReceiver::OnOffer(const protocol::FileOffer& offer) {
  ++stats_.offers;
  if (!policy_.enabled) {
    Reject(offer, protocol::FileRejectReason::Denied,
           "file transfer is not enabled on this host");
    return;
  }
  if (state_ == State::Receiving) {
    Reject(offer, protocol::FileRejectReason::Busy, "another transfer is already active");
    return;
  }
  if (!ParseFileDirection(offer.direction, nullptr)) {
    Reject(offer, protocol::FileRejectReason::Unsupported, "unknown direction");
    return;
  }
  if (!IsSafeFileName(offer.name)) {
    // 含路径成分/非法字符/设备名：拒绝，不改写。改写会把"对方想写别人家目录"
    // 变成"我们替他挑了个名字"，日志里再也看不出这是攻击尝试。
    Reject(offer, protocol::FileRejectReason::Denied, "unsafe file name");
    return;
  }
  if (offer.sha256.size() != 32) {
    Reject(offer, protocol::FileRejectReason::Unsupported, "sha256 must be 32 bytes");
    return;
  }
  if (offer.size > policy_.max_bytes) {
    Reject(offer, protocol::FileRejectReason::TooLarge, "file exceeds the receive limit");
    return;
  }
  // 上传落点（schema_rev 30，NYCD-234）：target_dir 非空时落到用户在这个目录列表里选中的
  // 那个远端目录。判定走与 file_list 完全相同的根校验（越界/符号链接跳出在这里同样被拒）。
  // 为什么不默许空 target_dir 落进默认目录：那会让"上传到 A"的文件出现在 B —— 目标目录
  // 是用户在界面上看到并选择的，落错地方比失败更贵。
  std::string target_directory;
  if (!offer.target_dir.empty()) {
    if (!target_resolver_) {
      Reject(offer, protocol::FileRejectReason::Unsupported,
             "this host does not accept target_dir");
      return;
    }
    protocol::FileRejectReason reason = protocol::FileRejectReason::Denied;
    std::string detail;
    if (!target_resolver_(offer.target_dir, &target_directory, &reason, &detail)) {
      Reject(offer, reason, detail.empty() ? "target_dir rejected" : detail);
      return;
    }
  }
  if (target_directory.empty()) {
    target_directory = policy_.directory;
  }
  if (target_directory.empty()) {
    Reject(offer, protocol::FileRejectReason::Unsupported,
           "this host has no download directory");
    return;
  }
  const fs::path directory = PathFromUtf8(target_directory);
  std::error_code error;
  // 显式 target_dir 已经由解析器证明存在；默认目录可能还没建（首次接收），建一次无害。
  // 建不出来必须说清「哪个目录、因为什么」：权限 / 空间 / 路径不可分档时，用户会去换目录
  // 而不是去开权限（与 .part 的 AccessDenied 不许报成 NoSpace 是同一条纪律）。
  fs::create_directories(directory, error);
  if (error) {
    const protocol::FileRejectReason reason = error == std::errc::permission_denied
                                                  ? protocol::FileRejectReason::Denied
                                              : error == std::errc::no_space_on_device
                                                  ? protocol::FileRejectReason::NoSpace
                                                  : protocol::FileRejectReason::Unsupported;
    Reject(offer, reason,
           std::string("cannot create the directory ") + target_directory + ": " +
               error.message());
    return;
  }

  const std::string part_path = PathToUtf8(directory / PathFromUtf8(offer.name + ".part"));
  // 续传起点只有一个来源：打开那个句柄。这里以前先 fs::exists+file_size 探一次、
  // 再 fstream 打开一次；探测失败被当成 0 字节，接着 trunc 把上一轮的进度截掉
  // （而且那段 `&& !error` 在两条 STL 上都不会成立，是死代码）。
  std::uint64_t part_size = 0;
  Status opened = part_sink_->Open(part_path, &part_size);
  if (!IsOk(opened)) {
    RejectOpenFailure(offer, opened);
    return;
  }
  if (part_size > offer.size) {
    // 比目标还大：上一轮的 .part 已经不可信（同一文件变小了），删掉从头来。
    part_sink_->Remove(part_path);
    opened = part_sink_->Open(part_path, &part_size);
    if (!IsOk(opened) || part_size != 0) {
      RejectOpenFailure(offer, IsOk(opened) ? Status::IoError : opened);
      return;
    }
  }
  const std::uint64_t needed = offer.size - part_size;
  // 空间不足报 NoSpace（用户动作 = 清磁盘/换目录）。fs::space 自己失败时**继续**：
  // 拿不到剩余空间不等于没有空间，真不够会在每块 flush 上如实失败。
  const fs::space_info space = fs::space(directory, error);
  if (!error && space.available < needed) {
    part_sink_->Close();
    if (part_size == 0) {
      part_sink_->Remove(part_path);  // 空 .part 不携带任何信息，不留残留
    }
    Reject(offer, protocol::FileRejectReason::NoSpace,
           "not enough free space in the download directory");
    return;
  }

  transfer_id_ = offer.transfer_id;
  name_ = offer.name;
  directory_ = target_directory;
  part_path_ = part_path;
  size_ = offer.size;
  expected_ = part_size;
  resume_from_ = part_size;
  credit_from_ = part_size;
  offer_sha256_hex_ = HexLower(MakeSpan(offer.sha256.data(), offer.sha256.size()));
  paused_ = false;
  state_ = State::Receiving;
  ++stats_.accepted;
  if (part_size > 0) {
    ++stats_.resumed;
  }
  SendAccept();
}

void FileTransferReceiver::OnChunk(const protocol::FileChunk& chunk) {
  if (state_ != State::Receiving || chunk.transfer_id != transfer_id_) {
    return;  // 不认识/已结束的传输：忽略，绝不影响会话
  }
  if (chunk.offset != expected_) {
    ++stats_.offset_errors;
    Abort("offset mismatch");
    return;
  }
  if (chunk.data.size() > kFileChunkBytes) {
    Abort("chunk exceeds 64 KB");
    return;
  }
  if (expected_ + chunk.data.size() > size_) {
    Abort("chunk beyond declared file size");
    return;
  }
  const std::uint32_t crc = Crc32c(MakeSpan(chunk.data.data(), chunk.data.size()));
  if (crc != chunk.crc32c) {
    ++stats_.crc_errors;
    Abort("crc32c mismatch");
    return;
  }
  const std::uint64_t write_start_us = clock_.NowUs();
  const Status written =
      part_sink_->Write(MakeSpan(chunk.data.data(), chunk.data.size()));
  stats_.write_us += clock_.NowUs() - write_start_us;
  if (!IsOk(written)) {
    ++stats_.written_errors;
    Abort("write failed");
    return;
  }
  expected_ += static_cast<std::uint64_t>(chunk.data.size());
  ++stats_.chunks;
  stats_.bytes += static_cast<std::uint64_t>(chunk.data.size());
  if (progress_handler_) {
    try {
      progress_handler_(expected_, size_);
    } catch (...) {
    }
  }
  // 半个窗口发一次信用：太少会让发送端等往返，太多等于没有窗口。暂停期间不发新信用：
  // 对端窗口耗尽后自然停下，继续时由 Resume() 补一条 accept 重新打开窗口。
  if (!paused_ && expected_ < size_ && expected_ - credit_from_ >= policy_.window_bytes / 2u) {
    SendAccept();
  }
}

void FileTransferReceiver::OnDone(const protocol::FileDone& done) {
  if (state_ != State::Receiving || done.transfer_id != transfer_id_) {
    return;
  }
  if (!done.ok) {
    Abort("sender reported failure");
    return;
  }
  if (done.size != size_ || expected_ != size_) {
    Abort("size mismatch");
    return;
  }
  Complete(done);
}

void FileTransferReceiver::OnCancel(const protocol::FileCancel& cancel) {
  if (state_ != State::Receiving || cancel.transfer_id != transfer_id_) {
    return;
  }
  part_sink_->Close();
  part_sink_->Remove(part_path_);
  state_ = State::Idle;
  FileReceiveResult result;
  result.ok = false;
  result.name = name_;
  result.error = "peer_cancel:" + cancel.reason;
  Deliver(std::move(result));
}

void FileTransferReceiver::CancelLocal(std::string_view reason) {
  if (state_ != State::Receiving) {
    return;
  }
  const std::string text = reason.empty() ? std::string("cancelled") : std::string(reason);
  SendCancel(text);
  part_sink_->Close();
  part_sink_->Remove(part_path_);
  state_ = State::Idle;
  FileReceiveResult result;
  result.ok = false;
  result.name = name_;
  result.error = "cancelled:" + text;
  Deliver(std::move(result));
}

void FileTransferReceiver::Pause() {
  if (state_ == State::Receiving) {
    paused_ = true;
  }
}

void FileTransferReceiver::Resume() {
  if (state_ != State::Receiving) {
    return;
  }
  paused_ = false;
  // 暂停期间可能已经把窗口用光：立刻补一条 accept，否则对端恢复后没有信用可发。
  SendAccept();
}

void FileTransferReceiver::SendCancel(std::string_view reason) {
  protocol::FileCancel cancel{};
  cancel.transfer_id = transfer_id_;
  cancel.reason = std::string(reason.empty() ? "cancelled" : reason);
  const std::string body = protocol::EncodeFileCancel(cancel);
  (void)sink_.Send(transport::SendClass::Reliable,
                   MakeSpan(reinterpret_cast<const std::uint8_t*>(body.data()), body.size()));
}

void FileTransferReceiver::Abandon(std::string_view reason) {
  if (state_ != State::Receiving) {
    return;
  }
  // 只关句柄，**不删** .part：下一次 offer 会从它的长度续传。
  part_sink_->Close();
  state_ = State::Idle;
  FileReceiveResult result;
  result.ok = false;
  result.name = name_;
  result.error = "abandoned:" + std::string(reason);
  Deliver(std::move(result));
}

void FileTransferReceiver::Reject(const protocol::FileOffer& offer,
                                  protocol::FileRejectReason reason, std::string_view detail) {
  protocol::FileReject reject{};
  reject.transfer_id = offer.transfer_id;
  reject.reason = reason;
  const std::string body = protocol::EncodeFileReject(reject);
  (void)sink_.Send(transport::SendClass::Reliable,
                   MakeSpan(reinterpret_cast<const std::uint8_t*>(body.data()), body.size()));
  ++stats_.rejected;
  FileReceiveResult result;
  result.ok = false;
  result.transfer_id = offer.transfer_id;
  result.name = offer.name;
  result.error = std::string("rejected:") +
                 std::string(protocol::FileRejectReasonName(reason)) + " (" + std::string(detail) +
                 ")";
  Deliver(std::move(result));
}

void FileTransferReceiver::RejectOpenFailure(const protocol::FileOffer& offer, Status status) {
  // wire 上只有五档原因（schema 生成，不许手加）。其中只有 Busy 表示「稍后重试可能成功」，
  // 所以这里只保留这一个区分；具体状态写进本地 result 的 detail，别把
  // 「没权限」继续报成「空间不足」——那会让用户去清磁盘（NYCD-86）。
  const protocol::FileRejectReason reason = status == Status::Busy
                                                 ? protocol::FileRejectReason::Busy
                                                 : protocol::FileRejectReason::Denied;
  Reject(offer, reason,
         std::string("cannot open the temporary file: ") + StatusName(status));
}

void FileTransferReceiver::Abort(std::string_view reason) {
  if (state_ != State::Receiving) {
    return;
  }
  SendCancel(reason);
  part_sink_->Close();
  part_sink_->Remove(part_path_);
  state_ = State::Idle;
  FileReceiveResult result;
  result.ok = false;
  result.name = name_;
  result.error = std::string(reason);
  Deliver(std::move(result));
}

void FileTransferReceiver::SendAccept() {
  protocol::FileAccept accept{};
  accept.transfer_id = transfer_id_;
  accept.resume_from = expected_;
  accept.window_bytes = policy_.window_bytes;
  const std::string body = protocol::EncodeFileAccept(accept);
  const Status accept_sent = sink_.Send(
      transport::SendClass::Reliable,
      MakeSpan(reinterpret_cast<const std::uint8_t*>(body.data()), body.size()));
  if (IsOk(accept_sent)) {
    ++stats_.accepts_sent;
  }
  credit_from_ = expected_;
}

void FileTransferReceiver::Complete(const protocol::FileDone& done) {
  const std::uint64_t verify_start_us = clock_.NowUs();
  struct VerifyScope {
    Clock& clock;
    std::uint64_t start_us;
    FileRecvStats& stats;
    ~VerifyScope() { stats.verify_us += clock.NowUs() - start_us; }
  } verify_scope{clock_, verify_start_us, stats_};
  part_sink_->Close();
  std::string sha_hex;
  std::uint64_t file_size = 0;
  const Status hashed = HashFileSha256(part_path_, &sha_hex, &file_size);
  if (!IsOk(hashed) || file_size != size_) {
    ++stats_.sha_errors;
    SendCancel("verify failed");
    part_sink_->Remove(part_path_);
    state_ = State::Idle;
    FileReceiveResult result;
    result.ok = false;
    result.name = name_;
    result.error = std::string("cannot re-read the temporary file for verification: ") +
                   StatusName(hashed);
    Deliver(std::move(result));
    return;
  }
  const std::string done_hex =
      done.sha256.size() == 32 ? HexLower(MakeSpan(done.sha256.data(), done.sha256.size()))
                               : std::string();
  if (sha_hex != offer_sha256_hex_ || (!done_hex.empty() && done_hex != offer_sha256_hex_)) {
    ++stats_.sha_errors;
    SendCancel("sha256 mismatch");
    part_sink_->Remove(part_path_);
    state_ = State::Idle;
    FileReceiveResult result;
    result.ok = false;
    result.name = name_;
    result.size = size_;
    result.sha256_hex = sha_hex;
    result.error = "sha256 mismatch";
    Deliver(std::move(result));
    return;
  }

  std::string final_path;
  const Status placed =
      PlacePartFile(directory_, name_, transfer_id_, part_path_, &final_path);
  if (!IsOk(placed)) {
    SendCancel("place failed");
    part_sink_->Remove(part_path_);
    state_ = State::Idle;
    FileReceiveResult result;
    result.ok = false;
    result.name = name_;
    result.size = size_;
    result.error = std::string("cannot place the temporary file: ") + StatusName(placed);
    Deliver(std::move(result));
    return;
  }

  // 校验通过 + 已改名：回一条 window_bytes = 0 的 file_accept 当作"已收妥"的确认。
  // 发送端收到它才算成功；少了这一条，主控端只能看到"我发完了"，对端是否落盘无从得知。
  protocol::FileAccept ack{};
  ack.transfer_id = transfer_id_;
  ack.resume_from = size_;
  ack.window_bytes = 0;
  const std::string ack_body = protocol::EncodeFileAccept(ack);
  (void)sink_.Send(transport::SendClass::Reliable,
                   MakeSpan(reinterpret_cast<const std::uint8_t*>(ack_body.data()),
                            ack_body.size()));
  state_ = State::Idle;
  FileReceiveResult result;
  result.ok = true;
  result.name = name_;
  result.path = final_path;
  result.size = file_size;
  result.resume_from = resume_from_;
  result.sha256_hex = sha_hex;
  Deliver(std::move(result));
}

void FileTransferReceiver::Deliver(FileReceiveResult result) {
  if (result.transfer_id.empty()) {
    result.transfer_id = transfer_id_;
  }
  transfer_id_.clear();
  directory_.clear();
  part_path_.clear();
  name_.clear();
  paused_ = false;
  size_ = 0;
  expected_ = 0;
  credit_from_ = 0;
  resume_from_ = 0;
  offer_sha256_hex_.clear();
  if (result_handler_) {
    try {
      result_handler_(result);
    } catch (...) {
    }
  }
}

}  // namespace session
}  // namespace nycdesk
