// 假剪贴板后端：把"本端剪贴板"变成一组可编程的字段。**不碰任何 OS API** —— 这正是把
// ClipboardBackend 抽成接口的唯一理由（与 file_transfer 的 PartFileSink 同一条）。
//
// 抽到 tests/support：clipboard_channel_test.cpp 与 host_clipboard_test.cpp 都要用它，
// 各贴一份正是 dup 门禁要挡的事（CREW 2026-12-01）。

#ifndef NYCDESK_TESTS_FAKE_CLIPBOARD_HPP_
#define NYCDESK_TESTS_FAKE_CLIPBOARD_HPP_

#include <cstdint>
#include <string>
#include <vector>

#include "nycdesk/common/status.hpp"
#include "nycdesk/session/clipboard_channel.hpp"

namespace nycdesk {
namespace test {

class FakeClipboard final : public session::ClipboardBackend {
 public:
  std::uint32_t SequenceNumber() override { return seq; }

  Status Describe(session::ClipboardDescription* out) override {
    if (out == nullptr) {
      return Status::InvalidArgument;
    }
    if (describe_status != Status::Ok) {
      return describe_status;
    }
    out->seq = seq;
    out->kinds = kinds;
    out->text_bytes = static_cast<std::uint32_t>(text.size());
    out->image_width = image_width;
    out->image_height = image_height;
    out->file_count = static_cast<std::uint8_t>(files.size());
    out->sensitive = sensitive;
    return Status::Ok;
  }

  Status Read(session::ClipboardKind kind, session::ClipboardPayload* out) override {
    if (out == nullptr) {
      return Status::InvalidArgument;
    }
    if (read_status != Status::Ok) {
      return read_status;
    }
    out->kind = kind;
    switch (kind) {
      case session::ClipboardKind::Text:
        if (text.empty()) {
          return Status::NotFound;
        }
        out->text = text;
        return Status::Ok;
      case session::ClipboardKind::Png:
      case session::ClipboardKind::Dib:
        if (bytes.empty()) {
          return Status::NotFound;
        }
        out->bytes = bytes;
        return Status::Ok;
      case session::ClipboardKind::Files:
        if (files.empty()) {
          return Status::NotFound;
        }
        out->files = files;
        return Status::Ok;
    }
    return Status::NotSupported;
  }

  Status Write(const session::ClipboardPayload& payload) override {
    if (write_status != Status::Ok) {
      return write_status;
    }
    writes.push_back(payload);
    // 真实剪贴板写完序号会前进 —— 假后端也必须前进，否则"写完不回声"那条断言
    // 会在一个永远不会发生的场景上变绿。
    ++seq;
    return Status::Ok;
  }

  std::uint32_t seq{1};
  std::vector<session::ClipboardKind> kinds;
  std::string text;
  std::vector<std::uint8_t> bytes;
  std::vector<std::string> files;
  std::uint32_t image_width{0};
  std::uint32_t image_height{0};
  bool sensitive{false};
  Status describe_status{Status::Ok};
  Status read_status{Status::Ok};
  Status write_status{Status::Ok};
  std::vector<session::ClipboardPayload> writes;
};

}  // namespace test
}  // namespace nycdesk

#endif  // NYCDESK_TESTS_FAKE_CLIPBOARD_HPP_
