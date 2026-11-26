#ifndef RUNNER_CURSOR_CLIP_BRIDGE_H_
#define RUNNER_CURSOR_CLIP_BRIDGE_H_

#include <flutter/encodable_value.h>
#include <flutter/method_channel.h>
#include <windows.h>

#include <memory>

#include "method_channel_binding.h"

// The native half of "mouse lock": ClipCursor / clear.
//
// Why this lives in the runner instead of the FFI DLL: clipping needs a rectangle in
// *screen* pixels, while Dart only knows where the video area sits inside the window
// (Flutter does not expose the window's screen origin, and there is no window_manager
// style dependency here). The runner owns the HWND, so it can do one ClientToScreen
// call. The other direction -- letting the FFI DLL guess the window (enumerate windows
// of this process, or take the foreground window) -- is a security hole in a remote
// takeover scenario: guessing wrong clips the cursor into another app.
//
// OWNERSHIP (decision by the Captain, 2026-11-26): this bridge is the ONE AND ONLY
// owner of cursor clipping. Do not add a second ClipCursor path to the FFI DLL "for
// convenience" -- two implementations of the same OS-level state means a missed
// release cannot be traced to the code path that caused it, and the runner already
// owns every lifecycle event (move/resize/DPI/focus/destroy) that must re-apply or
// clear the clip.
//
// Three rules, each one a real "my mouse is broken now" incident:
//   1. The rectangle comes from the caller (physical client pixels). This class never
//      parses the window and never guesses a region.
//   2. Re-clip on window move/resize/DPI change: the clip rectangle is absolute screen
//      coordinates, so a moved window leaves the cursor pinned to a stale rect.
//   3. Always release on focus loss and on destroy: Win32 does NOT release the clip on
//      WM_ACTIVATE(WA_INACTIVE); one missed release traps the user's cursor.
class CursorClipBridge {
 public:
  CursorClipBridge(flutter::BinaryMessenger* messenger, HWND window);
  ~CursorClipBridge();

  CursorClipBridge(const CursorClipBridge&) = delete;
  CursorClipBridge& operator=(const CursorClipBridge&) = delete;

  // Recompute and re-apply after window geometry changed. No-op when not clipped.
  void Reapply();

  // Unconditional clear (focus loss, destroy). Idempotent.
  void Release();

 private:
  void OnMethodCall(const flutter::MethodCall<flutter::EncodableValue>& call,
                    std::unique_ptr<flutter::MethodResult<flutter::EncodableValue>> result);
  // Map the client rect to screen pixels and clip; false means the clip is not active.
  bool Apply(const RECT& client_rect);

  // Declared first so it is destroyed last: members die in reverse order, so the
  // channel detaches after the clip has already been released.
  MethodChannelBinding channel_;
  HWND window_{nullptr};
  // Only the client rect is remembered: when the window moves the client rect stays
  // the same and the screen rect can be recomputed from it.
  RECT client_rect_{0, 0, 0, 0};
  bool active_{false};
};

#endif  // RUNNER_CURSOR_CLIP_BRIDGE_H_
