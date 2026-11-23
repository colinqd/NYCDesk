// NYCDesk CI 违规夹具：模块边界规则 ⑤ —— 平台层消费 profile 参数表 / 写死 profile 派生值。
// 用途：python tools/ci/runall.py --selftest 必须打印 DETECTED boundary_profile_derived.cpp。
// 来源：QA 的 P2-② 复现（原样保留下面那行 `if (chroma == Chroma::Yuv444) { return 12000; }`）：
//   规则 ③ 抓不到它（既没有 cad/office 字样，也不是 JSON），但它等价于把 CAD profile 的
//   色度与码率写死在平台层。正确做法：平台层只接收注入的 MediaConfig 数值，不做任何 profile 判断。
// 本文件不参与构建。

#include <cstdint>

#include "nycdesk/profiles_gen.hpp"  // 规则 ⑤(a)：平台层禁止 include profile 参数表生成物

namespace nycdesk_win {

// 规则 ⑤(b) + ⑤(c)：Chroma 限定名 + Yuv444/12000 派生字面量
inline int TargetBitrateKbps(Chroma chroma) {
  if (chroma == Chroma::Yuv444) {
    return 12000;
  }
  return 8000;
}

// 规则 ⑤(b)：直接读 profile 参数表（参数只能由 Session 读一次后注入）
inline std::uint16_t ProfileWidth() {
  return kProfileCad.max_width;
}

}  // namespace nycdesk_win
