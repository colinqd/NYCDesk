// Windows 剪贴板后端（schema_rev 34，NYCD-328 阶段二）。
//
// 为什么用 GetClipboardSequenceNumber 轮询而不是 AddClipboardFormatListener：
//   监听器要求一个**有消息泵的窗口**（WM_CLIPBOARDUPDATE 只投给注册了监听的窗口）。
//   宿主的主循环是自己的 poll 循环，没有窗口也没有 GetMessage —— 为剪贴板造一个隐藏
//   窗口 + 第二条消息泵线程，换来的是"少一次 250ms 的纯读系统调用"。而
//   GetClipboardSequenceNumber 是无锁的全局计数器，读它不碰剪贴板内容、不会被别的
//   进程的 OpenClipboard 挡住，也不会因为本进程持有剪贴板而死锁。
//
// 为什么每次读都重新 OpenClipboard 并**立刻** Close：
//   剪贴板是**全系统唯一**的资源，OpenClipboard 期间别的进程（包括用户正在用的
//   资源管理器）都拿不到它。持有它去解析一张 33 MB 的 DIB 会让整个系统的复制粘贴卡住。
//   所以本文件的规矩是：Open → 一次 GlobalLock + memcpy → Close，中间不做任何别的事。
//   OpenClipboard 失败（另一个进程正持有）返回 Busy，调用方据此回 CLIPBOARD_UNAVAILABLE
//   并让用户稍后重试 —— 这**不是**错误，是剪贴板的正常竞争。
//
// 为什么 PNG 优先于 DIB：
//   PNG 是压缩的（4K 截图 1~3 MB），DIB 是未压缩的（33 MB）。同一张图，走 PNG 少传
//   一个数量级。现代应用（Chrome / 截图工具 / Firefox / Paint 新版）都同时提供两者，
//   只有老应用才只给 CF_DIB —— 那种情况如实发 Dib，接收端是 Windows 时直接
//   SetClipboardData(CF_DIB) 可用，不需要解码。
//
// 平台层边界：本文件只调 OS API，不出现协议枚举 / 错误码字符串 / JSON。

#include <windows.h>

#include <algorithm>
#include <cstring>
#include <new>
#include <string>
#include <vector>

#include "nycdesk/session/clipboard_channel.hpp"

namespace nycdesk {
namespace session {
namespace {

// 注册格式名（Windows 的约定名，跨进程按字符串匹配，不是任意取的）。
// "PNG" 是事实标准：Chrome / Firefox / 截图工具 / Paint 都用这个名字。
constexpr wchar_t kPngFormatName[] = L"PNG";
constexpr wchar_t kCanIncludeInHistory[] = L"CanIncludeInClipboardHistory";
constexpr wchar_t kCanUploadToCloud[] = L"CanUploadToCloudClipboard";
constexpr wchar_t kExcludeFromMonitor[] = L"ExcludeClipboardContentFromMonitorProcessing";

// OpenClipboard 的 RAII。**必须**在作用域结束前关掉：持有期间全系统的复制粘贴都卡住。
class ClipboardLock {
 public:
  ClipboardLock() : opened_(::OpenClipboard(nullptr) != 0) {}
  ~ClipboardLock() {
    if (opened_) {
      ::CloseClipboard();
    }
  }
  ClipboardLock(const ClipboardLock&) = delete;
  ClipboardLock& operator=(const ClipboardLock&) = delete;

  bool opened() const { return opened_; }

 private:
  bool opened_{false};
};

// HGLOBAL 的 RAII（GetClipboardData 返回的句柄**不归我们所有**，不能 GlobalFree；
// 只有我们自己 GlobalAlloc 出来准备 SetClipboardData 的那些才要）。
class GlobalBuffer {
 public:
  explicit GlobalBuffer(HGLOBAL handle) : handle_(handle) {}
  ~GlobalBuffer() {
    if (handle_ != nullptr) {
      ::GlobalUnlock(handle_);
    }
  }
  GlobalBuffer(const GlobalBuffer&) = delete;
  GlobalBuffer& operator=(const GlobalBuffer&) = delete;

  const void* data() const { return data_; }
  std::size_t size() const { return size_; }
  bool valid() const { return data_ != nullptr; }

  bool Lock() {
    if (handle_ == nullptr) {
      return false;
    }
    const SIZE_T bytes = ::GlobalSize(handle_);
    void* pointer = ::GlobalLock(handle_);
    if (pointer == nullptr) {
      return false;
    }
    data_ = pointer;
    size_ = static_cast<std::size_t>(bytes);
    return true;
  }

 private:
  HGLOBAL handle_{nullptr};
  const void* data_{nullptr};
  std::size_t size_{0};
};

// 读一个 DWORD 型的剪贴板标记（CanIncludeInClipboardHistory 等）。
// 缺省返回 true：**没有标记 = 允许**。反过来（没有标记就当敏感）会让所有普通复制
// 都被标成敏感，用户会学会无视那个警告。
bool ReadDwordFlag(UINT format, bool default_value) {
  if (format == 0) {
    return default_value;
  }
  HGLOBAL handle = static_cast<HGLOBAL>(::GetClipboardData(format));
  if (handle == nullptr) {
    return default_value;
  }
  GlobalBuffer buffer(handle);
  if (!buffer.Lock() || buffer.size() < sizeof(DWORD)) {
    return default_value;
  }
  DWORD value = 0;
  std::memcpy(&value, buffer.data(), sizeof(value));
  return value != 0;
}

// 源应用是否要求"不要同步到别处"。三个标记任一命中即算敏感。
bool ReadSensitive() {
  const UINT can_history = ::RegisterClipboardFormatW(kCanIncludeInHistory);
  const UINT can_cloud = ::RegisterClipboardFormatW(kCanUploadToCloud);
  const UINT exclude = ::RegisterClipboardFormatW(kExcludeFromMonitor);
  if (!ReadDwordFlag(can_history, true)) {
    return true;
  }
  if (!ReadDwordFlag(can_cloud, true)) {
    return true;
  }
  // ExcludeClipboardContentFromMonitorProcessing 是"存在即敏感"的标记（值不重要）。
  return exclude != 0 && ::IsClipboardFormatAvailable(exclude) != 0;
}

// CF_DIB 的像素尺寸。BITMAPINFOHEADER 的 biHeight 为负表示自上而下（top-down）。
bool DibSize(const void* data, std::size_t size, std::uint32_t* width, std::uint32_t* height) {
  if (data == nullptr || size < sizeof(BITMAPINFOHEADER)) {
    return false;
  }
  BITMAPINFOHEADER header{};
  std::memcpy(&header, data, sizeof(header));
  if (header.biWidth <= 0 || header.biHeight == 0) {
    return false;
  }
  *width = static_cast<std::uint32_t>(header.biWidth);
  *height = static_cast<std::uint32_t>(header.biHeight < 0 ? -header.biHeight : header.biHeight);
  return true;
}

// 把 HGLOBAL 的内容整块抄出来。**在 ClipboardLock 作用域内调用**：GlobalLock 之后
// 句柄仍然归剪贴板所有，CloseClipboard 之后内容就没了。
bool CopyHandle(HGLOBAL handle, std::vector<std::uint8_t>* out) {
  if (handle == nullptr || out == nullptr) {
    return false;
  }
  GlobalBuffer buffer(handle);
  if (!buffer.Lock()) {
    return false;
  }
  const auto* bytes = static_cast<const std::uint8_t*>(buffer.data());
  out->assign(bytes, bytes + buffer.size());
  return true;
}

// 把 UTF-16 转成 UTF-8。**不用** WideCharToMultiByte 的 CP_UTF8 之外的口径：
// 它是唯一能把孤立代理项如实报成 U+FFFD 的路径，而手写转换会把它们静默丢掉。
bool WideToUtf8(const wchar_t* text, int length, std::string* out) {
  if (text == nullptr || out == nullptr) {
    return false;
  }
  const int bytes = ::WideCharToMultiByte(CP_UTF8, 0, text, length, nullptr, 0, nullptr, nullptr);
  if (bytes <= 0) {
    return false;
  }
  out->resize(static_cast<std::size_t>(bytes));
  return ::WideCharToMultiByte(CP_UTF8, 0, text, length, out->data(), bytes, nullptr, nullptr) ==
         bytes;
}

// 把 UTF-8 转成 UTF-16（含结尾 NUL，SetClipboardData(CF_UNICODETEXT) 要求）。
bool Utf8ToWide(std::string_view text, std::wstring* out) {
  if (out == nullptr) {
    return false;
  }
  const int chars = ::MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                                          nullptr, 0);
  if (chars <= 0) {
    // 空串是合法的：MultiByteToWideChar 对 0 长度返回 0 而不是错误。
    out->assign(1, L'\0');
    return text.empty();
  }
  out->resize(static_cast<std::size_t>(chars) + 1);
  if (::MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out->data(),
                            chars) != chars) {
    return false;
  }
  (*out)[static_cast<std::size_t>(chars)] = L'\0';
  return true;
}

// 把一段字节放进一个可交给 SetClipboardData 的 HGLOBAL。失败返回 nullptr。
HGLOBAL AllocGlobal(const void* data, std::size_t size) {
  HGLOBAL handle = ::GlobalAlloc(GMEM_MOVEABLE, size);
  if (handle == nullptr) {
    return nullptr;
  }
  void* pointer = ::GlobalLock(handle);
  if (pointer == nullptr) {
    ::GlobalFree(handle);
    return nullptr;
  }
  if (size != 0) {
    std::memcpy(pointer, data, size);
  }
  ::GlobalUnlock(handle);
  return handle;
}

class WindowsClipboardBackend final : public ClipboardBackend {
 public:
  std::uint32_t SequenceNumber() override { return ::GetClipboardSequenceNumber(); }

  Status Describe(ClipboardDescription* out) override {
    if (out == nullptr) {
      return Status::InvalidArgument;
    }
    ClipboardLock lock;
    if (!lock.opened()) {
      return Status::Busy;
    }
    out->seq = ::GetClipboardSequenceNumber();
    out->kinds.clear();

    const UINT png_format = ::RegisterClipboardFormatW(kPngFormatName);
    const bool has_png = png_format != 0 && ::IsClipboardFormatAvailable(png_format) != 0;
    const bool has_dib = ::IsClipboardFormatAvailable(CF_DIB) != 0;
    // PNG 与 DIB 是同一张图的两种编码：两个都报会让界面显示"图片 + 图片"，
    // 而用户只复制了一张。优先报 PNG（传输量小一个数量级）。
    if (has_png) {
      out->kinds.push_back(ClipboardKind::Png);
    } else if (has_dib) {
      out->kinds.push_back(ClipboardKind::Dib);
    }
    if (has_png || has_dib) {
      std::uint32_t width = 0;
      std::uint32_t height = 0;
      if (has_png) {
        std::vector<std::uint8_t> bytes;
        if (CopyHandle(static_cast<HGLOBAL>(::GetClipboardData(png_format)), &bytes)) {
          PngSize(bytes, &width, &height);
        }
      } else {
        std::vector<std::uint8_t> bytes;
        if (CopyHandle(static_cast<HGLOBAL>(::GetClipboardData(CF_DIB)), &bytes)) {
          DibSize(bytes.data(), bytes.size(), &width, &height);
        }
      }
      out->image_width = width;
      out->image_height = height;
    }

    if (::IsClipboardFormatAvailable(CF_HDROP) != 0) {
      out->kinds.push_back(ClipboardKind::Files);
      out->file_count = CountFiles();
    }

    if (::IsClipboardFormatAvailable(CF_UNICODETEXT) != 0) {
      out->kinds.push_back(ClipboardKind::Text);
      out->text_bytes = TextByteCount();
    }

    out->sensitive = ReadSensitive();
    return Status::Ok;
  }

  Status Read(ClipboardKind kind, ClipboardPayload* out) override {
    if (out == nullptr) {
      return Status::InvalidArgument;
    }
    ClipboardLock lock;
    if (!lock.opened()) {
      return Status::Busy;
    }
    out->kind = kind;
    out->text.clear();
    out->bytes.clear();
    out->files.clear();

    switch (kind) {
      case ClipboardKind::Text:
        return ReadText(out);
      case ClipboardKind::Png:
        return ReadPng(out);
      case ClipboardKind::Dib:
        return ReadDib(out);
      case ClipboardKind::Files:
        return ReadFiles(out);
    }
    return Status::NotSupported;
  }

  Status Write(const ClipboardPayload& payload) override {
    ClipboardLock lock;
    if (!lock.opened()) {
      return Status::Busy;
    }
    if (::EmptyClipboard() == 0) {
      return Status::IoError;
    }
    switch (payload.kind) {
      case ClipboardKind::Text:
        return WriteText(payload.text);
      case ClipboardKind::Png:
        return WritePng(payload.bytes);
      case ClipboardKind::Dib:
        return WriteDib(payload.bytes);
      case ClipboardKind::Files:
        // 写"文件"到剪贴板需要 CF_HDROP 的 DROPFILES 头 + 双 NUL 结尾的路径表，
        // 而接收端拿到路径之后还得自己决定贴到哪 —— 本版不做，如实报不支持。
        return Status::NotSupported;
    }
    return Status::NotSupported;
  }

 private:
  // PNG 的 IHDR 在固定偏移上：8 字节签名 + 4 字节长度 + 4 字节类型 + 4 字节宽 + 4 字节高。
  static void PngSize(const std::vector<std::uint8_t>& bytes, std::uint32_t* width,
                      std::uint32_t* height) {
    static constexpr std::size_t kIhdrWidthOffset = 16;
    static constexpr std::size_t kIhdrHeightOffset = 20;
    if (bytes.size() < kIhdrHeightOffset + 4) {
      return;
    }
    const auto read_be32 = [&bytes](std::size_t offset) {
      return (static_cast<std::uint32_t>(bytes[offset]) << 24) |
             (static_cast<std::uint32_t>(bytes[offset + 1]) << 16) |
             (static_cast<std::uint32_t>(bytes[offset + 2]) << 8) |
             static_cast<std::uint32_t>(bytes[offset + 3]);
    };
    *width = read_be32(kIhdrWidthOffset);
    *height = read_be32(kIhdrHeightOffset);
  }

  /**
   * 文本的**真实** UTF-8 字节数。
   *
   * 改前这里是 `length * 3`（"UTF-8 单字符的常见上界"）。对中文恰好对，对 ASCII 报出
   * **3 倍**：2026-12-23 真机，22 字节的 `NYCD328-clip-text-2026` 在主控端面板上显示成
   * 「文本 66 字节」。这个数字是给用户看的（「远端剪贴板：文本 N 字节」），估上界等于说谎。
   *
   * 为什么用 WideCharToMultiByte 而不是自己数：代理对（4 字节）与非法序列的替换字符
   * 都由系统按同一套规则算，自己数迟早与 `ReadText` 真正发出去的字节数对不上。
   */
  std::uint32_t TextByteCount() {
    HGLOBAL handle = static_cast<HGLOBAL>(::GetClipboardData(CF_UNICODETEXT));
    if (handle == nullptr) {
      return 0;
    }
    GlobalBuffer buffer(handle);
    if (!buffer.Lock()) {
      return 0;
    }
    const auto* text = static_cast<const wchar_t*>(buffer.data());
    const std::size_t chars = buffer.size() / sizeof(wchar_t);
    std::size_t length = 0;
    while (length < chars && text[length] != L'\0') {
      ++length;
    }
    if (length == 0) {
      return 0;
    }
    const int bytes = ::WideCharToMultiByte(
        CP_UTF8, 0, text, static_cast<int>(length), nullptr, 0, nullptr, nullptr);
    return bytes > 0 ? static_cast<std::uint32_t>(bytes) : 0;
  }

  std::uint8_t CountFiles() {
    HDROP drop = static_cast<HDROP>(::GetClipboardData(CF_HDROP));
    if (drop == nullptr) {
      return 0;
    }
    const UINT count = ::DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0);
    return static_cast<std::uint8_t>(std::min<UINT>(count, 255u));
  }

  Status ReadText(ClipboardPayload* out) {
    HGLOBAL handle = static_cast<HGLOBAL>(::GetClipboardData(CF_UNICODETEXT));
    if (handle == nullptr) {
      return Status::NotFound;
    }
    GlobalBuffer buffer(handle);
    if (!buffer.Lock()) {
      return Status::IoError;
    }
    const auto* text = static_cast<const wchar_t*>(buffer.data());
    const std::size_t chars = buffer.size() / sizeof(wchar_t);
    std::size_t length = 0;
    while (length < chars && text[length] != L'\0') {
      ++length;
    }
    if (!WideToUtf8(text, static_cast<int>(length), &out->text)) {
      return Status::IoError;
    }
    return Status::Ok;
  }

  Status ReadPng(ClipboardPayload* out) {
    const UINT format = ::RegisterClipboardFormatW(kPngFormatName);
    if (format == 0) {
      return Status::NotSupported;
    }
    HGLOBAL handle = static_cast<HGLOBAL>(::GetClipboardData(format));
    if (handle == nullptr) {
      return Status::NotFound;
    }
    if (!CopyHandle(handle, &out->bytes)) {
      return Status::IoError;
    }
    if (out->bytes.size() > kClipboardMaxImageBytes) {
      return Status::InvalidArgument;
    }
    return Status::Ok;
  }

  Status ReadDib(ClipboardPayload* out) {
    HGLOBAL handle = static_cast<HGLOBAL>(::GetClipboardData(CF_DIB));
    if (handle == nullptr) {
      return Status::NotFound;
    }
    if (!CopyHandle(handle, &out->bytes)) {
      return Status::IoError;
    }
    if (out->bytes.size() > kClipboardMaxDibBytes) {
      return Status::InvalidArgument;
    }
    return Status::Ok;
  }

  Status ReadFiles(ClipboardPayload* out) {
    HDROP drop = static_cast<HDROP>(::GetClipboardData(CF_HDROP));
    if (drop == nullptr) {
      return Status::NotFound;
    }
    const UINT count = ::DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0);
    if (count == 0) {
      return Status::NotFound;
    }
    if (count > kClipboardMaxFiles) {
      return Status::InvalidArgument;
    }
    for (UINT index = 0; index < count; ++index) {
      const UINT length = ::DragQueryFileW(drop, index, nullptr, 0);
      if (length == 0) {
        continue;
      }
      std::wstring path(static_cast<std::size_t>(length) + 1, L'\0');
      if (::DragQueryFileW(drop, index, path.data(), length + 1) == 0) {
        continue;
      }
      path.resize(length);
      std::string utf8;
      if (WideToUtf8(path.data(), static_cast<int>(path.size()), &utf8)) {
        out->files.push_back(std::move(utf8));
      }
    }
    if (out->files.empty()) {
      return Status::NotFound;
    }
    return Status::Ok;
  }

  Status WriteText(const std::string& text) {
    std::wstring wide;
    if (!Utf8ToWide(text, &wide)) {
      return Status::InvalidArgument;
    }
    HGLOBAL handle = AllocGlobal(wide.data(), wide.size() * sizeof(wchar_t));
    if (handle == nullptr) {
      return Status::IoError;
    }
    if (::SetClipboardData(CF_UNICODETEXT, handle) == nullptr) {
      ::GlobalFree(handle);
      return Status::IoError;
    }
    // SetClipboardData 成功后句柄归系统所有，**不许** GlobalFree。
    return Status::Ok;
  }

  Status WritePng(const std::vector<std::uint8_t>& bytes) {
    const UINT format = ::RegisterClipboardFormatW(kPngFormatName);
    if (format == 0) {
      return Status::NotSupported;
    }
    HGLOBAL handle = AllocGlobal(bytes.data(), bytes.size());
    if (handle == nullptr) {
      return Status::IoError;
    }
    if (::SetClipboardData(format, handle) == nullptr) {
      ::GlobalFree(handle);
      return Status::IoError;
    }
    return Status::Ok;
  }

  Status WriteDib(const std::vector<std::uint8_t>& bytes) {
    HGLOBAL handle = AllocGlobal(bytes.data(), bytes.size());
    if (handle == nullptr) {
      return Status::IoError;
    }
    if (::SetClipboardData(CF_DIB, handle) == nullptr) {
      ::GlobalFree(handle);
      return Status::IoError;
    }
    return Status::Ok;
  }
};

}  // namespace

Status CreateClipboardBackend(ClipboardBackend** out) {
  if (out == nullptr) {
    return Status::InvalidArgument;
  }
  *out = new (std::nothrow) WindowsClipboardBackend();
  if (*out == nullptr) {
    return Status::Internal;
  }
  return Status::Ok;
}

}  // namespace session
}  // namespace nycdesk
