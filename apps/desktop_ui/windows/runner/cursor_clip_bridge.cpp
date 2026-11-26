#include "cursor_clip_bridge.h"

#include <flutter/standard_method_codec.h>

#include <string>
#include <utility>
#include <vector>

namespace {

// Dart sends [left, top, right, bottom] as a positional list instead of a map: the
// standard codec encodes Dart ints as int64, so four positional reads are enough and
// there is no key lookup (and no argument-parsing code duplicated from
// native_texture_bridge).
bool ReadRect(const flutter::EncodableValue* arguments, RECT* out) {
  if (arguments == nullptr) {
    return false;
  }
  const auto* values = std::get_if<flutter::EncodableList>(arguments);
  if (values == nullptr || values->size() != 4u) {
    return false;
  }
  int64_t edges[4] = {0, 0, 0, 0};
  for (std::size_t index = 0; index < 4u; ++index) {
    const auto* value = std::get_if<int64_t>(&(*values)[index]);
    if (value == nullptr) {
      return false;
    }
    edges[index] = *value;
  }
  // Reject degenerate rects (a minimized window can report a 0x0 video area):
  // ClipCursor on that pins the cursor to a single point, which looks like a
  // totally frozen mouse -- worse than not locking at all.
  if (edges[2] <= edges[0] || edges[3] <= edges[1]) {
    return false;
  }
  out->left = static_cast<LONG>(edges[0]);
  out->top = static_cast<LONG>(edges[1]);
  out->right = static_cast<LONG>(edges[2]);
  out->bottom = static_cast<LONG>(edges[3]);
  return true;
}

}  // namespace

CursorClipBridge::CursorClipBridge(flutter::BinaryMessenger* messenger,
                                   HWND window)
    : window_(window) {
  channel_ = std::make_unique<flutter::MethodChannel<flutter::EncodableValue>>(
      messenger, "nycdesk/cursor_clip",
      &flutter::StandardMethodCodec::GetInstance());
  channel_->SetMethodCallHandler(
      [this](const flutter::MethodCall<flutter::EncodableValue>& call,
             std::unique_ptr<flutter::MethodResult<flutter::EncodableValue>>
                 result) { OnMethodCall(call, std::move(result)); });
}

CursorClipBridge::~CursorClipBridge() {
  // Release on the teardown path too: a clip left behind survives this process and
  // greets the next launch with a cursor trapped in an old rectangle.
  Release();
  if (channel_) {
    channel_->SetMethodCallHandler(nullptr);
  }
}

bool CursorClipBridge::Apply(const RECT& client_rect) {
  if (window_ == nullptr) {
    return false;
  }
  // ClientToScreen uses this window's DPI-awareness context, so secondary monitors
  // with a different scale are handled too: the client rect arrives already in
  // physical pixels (Dart multiplies by the device pixel ratio).
  POINT origin{client_rect.left, client_rect.top};
  if (::ClientToScreen(window_, &origin) == FALSE) {
    active_ = false;
    return false;
  }
  RECT screen{};
  screen.left = origin.x;
  screen.top = origin.y;
  screen.right = origin.x + (client_rect.right - client_rect.left);
  screen.bottom = origin.y + (client_rect.bottom - client_rect.top);
  if (::ClipCursor(&screen) == FALSE) {
    // Real failures: switching virtual desktops, the UAC secure desktop, a locked
    // session. Dart must see false here, otherwise the UI claims "locked" while the
    // cursor can still leave the window.
    active_ = false;
    return false;
  }
  client_rect_ = client_rect;
  active_ = true;
  return true;
}

void CursorClipBridge::Reapply() {
  if (!active_) {
    return;
  }
  if (!Apply(client_rect_)) {
    Release();
  }
}

void CursorClipBridge::Release() {
  active_ = false;
  ::ClipCursor(nullptr);
}

void CursorClipBridge::OnMethodCall(
    const flutter::MethodCall<flutter::EncodableValue>& call,
    std::unique_ptr<flutter::MethodResult<flutter::EncodableValue>> result) {
  const std::string& method = call.method_name();
  if (method == "setCursorClip") {
    RECT rect{};
    if (!ReadRect(call.arguments(), &rect)) {
      result->Error(
          "bad_args",
          "setCursorClip expects [left, top, right, bottom] (physical client px)");
      return;
    }
    result->Success(flutter::EncodableValue(Apply(rect)));
    return;
  }
  if (method == "clearCursorClip") {
    Release();
    result->Success();
    return;
  }
  result->NotImplemented();
}
