// NYCDesk CI 违规夹具：模块边界规则 ① —— 平台目录互相引用。
// 用途：python tools/ci/runall.py --selftest 必须打印 DETECTED boundary_cross.cpp。
// 真实违规形态：Windows 平台目录直接 include Linux 平台目录的头（平台目录之间必须零引用，
// 只能共同依赖 native/common）。本文件不参与构建。

#include <cstdint>

#include "../../win_media/wgc_capture.hpp"        // 规则 ①：跨平台目录引用（win_media）
#include "../linux_media/include/x11_capture.hpp"  // 规则 ①：跨平台目录引用（linux_media）

namespace nycdesk_fixture {

// 即便包装成"只是为了复用一个小函数"，平台目录互引仍然违规：
// 正确做法是把可复用逻辑下沉到 native/common，由两侧各自实现 OS 调用。
inline std::uint32_t CapsFlagsFromCaptureLevel(std::uint32_t level) {
  return level == 0u ? 1u : (level == 1u ? 2u : (level == 2u ? 4u : 8u));
}

}  // namespace nycdesk_fixture
