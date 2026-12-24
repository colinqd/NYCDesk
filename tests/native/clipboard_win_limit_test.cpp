// Windows 剪贴板后端的「先量后拷」上限（NYCD-351 N-05，MSVC ctest）。
//
// 为什么单独一条：clipboard_win_test 验的是读写往返；这里验的是**超大内容**——
// 文本超过 kClipboardMaxTextBytes 必须直接拒（旧实现会先整块转成 UTF-8 再返回 Ok），
// 超大 PNG 的 Describe 仍要只读头给出宽高、Read 必须拒。用例结束恢复原文本。

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include "check.hpp"
#include "clipboard_win_support.hpp"
#include "nycdesk/session/clipboard_channel.hpp"
#include "png_test_support.hpp"

namespace {

using nycdesk::IsOk;
using nycdesk::Status;
using nycdesk::session::ClipboardBackend;
using nycdesk::session::ClipboardDescription;
using nycdesk::session::ClipboardKind;
using nycdesk::session::ClipboardPayload;
using nycdesk::session::CreateClipboardBackend;
using nycdesk::session::kClipboardMaxImageBytes;
using nycdesk::session::kClipboardMaxTextBytes;
using nycdesk::test_support::Check;
using nycdesk::test_support::ClipboardUsable;
using nycdesk::test_support::Finish;
using nycdesk::test_support::MakePngHeader;
using nycdesk::test_support::ReadClipboardTextWithRetry;
using nycdesk::test_support::RestoreClipboardText;
using nycdesk::test_support::RetryBusy;

}  // namespace

int main() {
  if (!ClipboardUsable()) {
    std::printf("clipboard_win_limit: skipped reason=no_interactive_clipboard\n");
    return 0;
  }
  ClipboardBackend* raw = nullptr;
  Check(IsOk(CreateClipboardBackend(&raw)) && raw != nullptr, "创建剪贴板后端");
  if (raw == nullptr) {
    return Finish("clipboard_win_limit");
  }
  std::unique_ptr<ClipboardBackend> backend(raw);

  std::wstring original;
  const bool had_text = ReadClipboardTextWithRetry(&original);

  // 正对照：小文本读写正常。
  ClipboardPayload small{};
  small.kind = ClipboardKind::Text;
  small.text = "NYCD-379 clipboard limit probe";
  Check(IsOk(RetryBusy([&] { return backend->Write(small); })), "写小文本");
  ClipboardPayload read{};
  Check(IsOk(RetryBusy([&] { return backend->Read(ClipboardKind::Text, &read); })) &&
            read.text == small.text,
        "读回小文本逐字节相同");

  // 反例：超过上限的文本必须拒（旧实现先整块转 UTF-8 再返回 Ok）。
  ClipboardPayload huge{};
  huge.kind = ClipboardKind::Text;
  huge.text.assign(static_cast<std::size_t>(kClipboardMaxTextBytes) + 1, 'a');
  Check(IsOk(RetryBusy([&] { return backend->Write(huge); })), "写超限文本（Write 不设限）");
  ClipboardPayload rejected{};
  Check(RetryBusy([&] { return backend->Read(ClipboardKind::Text, &rejected); }) ==
            Status::InvalidArgument,
        "超限文本 Read 必须返回 InvalidArgument");

  // 超大 PNG：Describe 只读头仍给出宽高，Read 必须拒。
  std::vector<std::uint8_t> png = MakePngHeader(320, 200);
  png.resize(static_cast<std::size_t>(kClipboardMaxImageBytes) + 1, 0);
  ClipboardPayload image{};
  image.kind = ClipboardKind::Png;
  image.bytes = png;
  Check(IsOk(RetryBusy([&] { return backend->Write(image); })), "写超限 PNG");
  ClipboardDescription description{};
  Check(IsOk(RetryBusy([&] { return backend->Describe(&description); })), "Describe 超限 PNG");
  Check(description.image_width == 320 && description.image_height == 200,
        "Describe 只读 PNG 头给出宽高");
  ClipboardPayload image_read{};
  Check(RetryBusy([&] { return backend->Read(ClipboardKind::Png, &image_read); }) ==
            Status::InvalidArgument,
        "超限 PNG Read 必须返回 InvalidArgument");

  RestoreClipboardText(original, had_text, "clipboard_win_limit");
  return Finish("clipboard_win_limit");
}
