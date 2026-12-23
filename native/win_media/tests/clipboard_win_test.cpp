// Windows 剪贴板后端的真机用例（schema_rev 34，NYCD-328 阶段二）。
//
// 为什么这条用例必须存在：`clipboard_channel_test.cpp` 用的是假后端，它证明的是
// "状态机对"，**不证明** OpenClipboard / GetClipboardData / SetClipboardData 这条路
// 真的能读写用户的剪贴板。而这一层恰恰是最容易错的地方（HGLOBAL 归属、CF_UNICODETEXT
// 的结尾 NUL、EmptyClipboard 的时机），错了的表现是"界面说贴好了、用户粘贴出来是空的"。
//
// 为什么它必须**可跳过**：CI 的 Windows runner 与 Session 0 服务里没有交互式剪贴板，
// OpenClipboard 会直接失败。那种环境下这条用例打印一行 skip 并通过 —— 不是假绿，
// 是"这台机器上没有可测的对象"，而 skip 行本身就是证据。
//
// 为什么它要保存并恢复原内容：这是用户自己的工作机，剪贴板里可能有他正在用的东西。
// 用例结束时（含失败路径）必须把原文本放回去；原内容不是文本时无法恢复，如实打一行。

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>

#include <cstdio>
#include <cstring>
#include <memory>
#include <string>

#include "nycdesk/session/clipboard_channel.hpp"

#include "win_test_support.hpp"

namespace {

using nycdesk::IsOk;
using nycdesk::session::ClipboardBackend;
using nycdesk::session::ClipboardDescription;
using nycdesk::session::ClipboardKind;
using nycdesk::session::ClipboardPayload;
using nycdesk::session::CreateClipboardBackend;

// 读当前剪贴板的文本（没有文本时返回 false）。
bool ReadClipboardText(std::wstring* out) {
  if (::OpenClipboard(nullptr) == 0) {
    return false;
  }
  bool ok = false;
  if (HANDLE handle = ::GetClipboardData(CF_UNICODETEXT)) {
    if (const auto* text = static_cast<const wchar_t*>(::GlobalLock(handle))) {
      *out = text;
      ::GlobalUnlock(handle);
      ok = true;
    }
  }
  ::CloseClipboard();
  return ok;
}

// 把文本写回剪贴板（恢复用）。
bool WriteClipboardText(const std::wstring& text) {
  if (::OpenClipboard(nullptr) == 0) {
    return false;
  }
  bool ok = false;
  if (::EmptyClipboard() != 0) {
    const std::size_t bytes = (text.size() + 1) * sizeof(wchar_t);
    if (HGLOBAL handle = ::GlobalAlloc(GMEM_MOVEABLE, bytes)) {
      if (void* pointer = ::GlobalLock(handle)) {
        std::memcpy(pointer, text.c_str(), bytes);
        ::GlobalUnlock(handle);
        if (::SetClipboardData(CF_UNICODETEXT, handle) != nullptr) {
          ok = true;
        } else {
          ::GlobalFree(handle);
        }
      } else {
        ::GlobalFree(handle);
      }
    }
  }
  ::CloseClipboard();
  return ok;
}

// 剪贴板能不能用（CI 的 Session 0 里不能）。不能时整条用例跳过。
bool ClipboardUsable() {
  if (::OpenClipboard(nullptr) == 0) {
    return false;
  }
  ::CloseClipboard();
  return true;
}

std::unique_ptr<ClipboardBackend> MakeBackend() {
  ClipboardBackend* raw = nullptr;
  if (!IsOk(CreateClipboardBackend(&raw)) || raw == nullptr) {
    return nullptr;
  }
  return std::unique_ptr<ClipboardBackend>(raw);
}

}  // namespace

int main() {
  if (!ClipboardUsable()) {
    std::printf("clipboard_win: skipped reason=no_interactive_clipboard\n");
    return 0;
  }

  std::unique_ptr<ClipboardBackend> backend = MakeBackend();
  EXPECT(backend != nullptr);
  if (backend == nullptr) {
    return win_test::Finish("clipboard_win");
  }

  // 保存原内容：这是用户的工作机，用例结束必须放回去。
  std::wstring original;
  const bool had_text = ReadClipboardText(&original);

  // 1) 写 → 读回逐字节相同。
  //    唯一标记：万一恢复失败，用户看到的是一个明显是测试留下的串，而不是一段陌生文字。
  const std::string marker = "NYCD-328 clipboard roundtrip \xe5\x89\xaa\xe8\xb4\xb4\xe6\x9d\xbf";
  ClipboardPayload payload{};
  payload.kind = ClipboardKind::Text;
  payload.text = marker;
  EXPECT(IsOk(backend->Write(payload)));

  ClipboardPayload read{};
  EXPECT(IsOk(backend->Read(ClipboardKind::Text, &read)));
  EXPECT(read.text == marker);

  // 2) Describe 必须报出 Text，且序号非 0。
  //    序号是延迟渲染的一致性凭据：它恒为 0 的话 Poll 永远看不到"用户复制了新东西"。
  ClipboardDescription description{};
  EXPECT(IsOk(backend->Describe(&description)));
  bool has_text = false;
  for (const ClipboardKind kind : description.kinds) {
    if (kind == ClipboardKind::Text) {
      has_text = true;
    }
  }
  EXPECT(has_text);
  EXPECT(description.seq != 0);

  // 2b) text_bytes 必须是**真实** UTF-8 字节数，不是上界估计。
  //     2026-12-23 真机：22 字节的 ASCII 文本在主控端面板上显示成「文本 66 字节」——
  //     改前这里是 `UTF-16 长度 × 3`，对中文恰好对、对 ASCII 报三倍。这个数字是给用户
  //     看的（「远端剪贴板：文本 N 字节」），估上界等于说谎。
  //     marker 里既有 ASCII 也有中文，所以"× 3"和"真实字节数"在这里必然不同。
  EXPECT(description.text_bytes == static_cast<std::uint32_t>(marker.size()));

  // 3) 写一次序号必须前进。
  const std::uint32_t before = backend->SequenceNumber();
  ClipboardPayload second{};
  second.kind = ClipboardKind::Text;
  second.text = "NYCD-328 seq probe";
  EXPECT(IsOk(backend->Write(second)));
  EXPECT(backend->SequenceNumber() != before);

  // 4) 恢复。恢复失败也要说出来 —— 静默留下测试串比失败更糟。
  if (had_text) {
    if (!WriteClipboardText(original)) {
      std::printf("clipboard_win: restore=failed\n");
    }
  } else {
    std::printf("clipboard_win: restore=skipped reason=original_not_text\n");
  }

  return win_test::Finish("clipboard_win");
}
