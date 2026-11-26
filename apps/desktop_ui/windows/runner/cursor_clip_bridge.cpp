#include "cursor_clip_bridge.h"

#include <flutter/standard_method_codec.h>

#include <string>
#include <utility>

namespace {

const flutter::EncodableValue* FindArg(const flutter::EncodableMap& args,
                                       const char* key) {
  const auto it = args.find(flutter::EncodableValue(std::string(key)));
  return (it == args.end()) ? nullptr : &it->second;
}

bool TryGetInt64(const flutter::EncodableValue& value, int64_t* out) {
  if (const auto* p = std::get_if<int64_t>(&value)) {
    *out = *p;
    return true;
  }
  if (const auto* p = std::get_if<int32_t>(&value)) {
    *out = *p;
    return true;
  }
  if (const auto* p = std::get_if<double>(&value)) {
    *out = static_cast<int64_t>(*p);
    return true;
  }
  return false;
}

bool ReadRect(const flutter::EncodableMap& args, RECT* out) {
  const flutter::EncodableValue* left = FindArg(args, "left");
  const flutter::EncodableValue* top = FindArg(args, "top");
  const flutter::EncodableValue* right = FindArg(args, "right");
  const flutter::EncodableValue* bottom = FindArg(args, "bottom");
  if (left == nullptr || top == nullptr || right == nullptr ||
      bottom == nullptr) {
    return false;
  }
  int64_t l = 0;
  int64_t t = 0;
  int64_t r = 0;
  int64_t b = 0;
  if (!TryGetInt64(*left, &l) || !TryGetInt64(*top, &t) ||
      !TryGetInt64(*right, &r) || !TryGetInt64(*bottom, &b)) {
    return false;
  }
  // Reject degenerate rects (a minimized window can report a 0x0 video area):
  // ClipCursor on that pins the cursor to a single point, which looks like a
  // totally frozen mouse -- worse than not locking at all.
  if (r <= l || b <= t) {
    return false;
  }
  out->left = static_cast<LONG>(l);
  out->top = static_cast<LONG>(t);
  out->right = static_cast<LONG>(r);
  out->bottom = static_cast<LONG>(b);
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
    const auto* args = std::get_if<flutter::EncodableMap>(call.arguments());
    RECT rect{};
    if (args == nullptr || !ReadRect(*args, &rect)) {
      result->Error("bad_args",
                    "setCursorClip expects left/top/right/bottom (physical client px)");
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
