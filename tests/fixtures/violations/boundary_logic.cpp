// NYCDesk CI 违规夹具：模块边界规则 ②③ —— 业务逻辑下沉 + profile 代码分支 + JSON 字样。
// 用途：python tools/ci/runall.py --selftest 必须打印 DETECTED boundary_logic.cpp。
// 真实违规形态：平台目录（win_media / linux_media / android）本该只调 OS API，
// 却把黑帧判定/回退决策这类 common 逻辑抄了一份，并按 profile 写死分支、自己解析 JSON。
// 本文件不参与构建。

#include <string>

#include "nycdesk/common/black_frame.hpp"    // 规则 ②：业务逻辑头禁止在平台目录出现
#include "nycdesk/common/capture_ladder.hpp"  // 规则 ②：回退决策属于 common

namespace nycdesk_fixture {

struct PlatformCaptureOptions {
  bool cad_mode{false};
  std::string raw_config;
};

// 规则 ③：profile 差异必须是配置数据，不得写成代码分支。
inline int TargetBitrateKbps(const PlatformCaptureOptions& options) {
  if (options.cad_mode) {
    return 12000;
  }
  return 8000;
}

// 规则 ③：平台层禁止出现 JSON 字样 —— 编解码只在传输层/协议层做一次。
inline std::string NormalizeConfig(const std::string& raw) {
  // 真实违规形态：平台层私有一份 json 解析/组装（等于第二套协议实现）。
  const std::string json_payload = raw.empty() ? std::string("{}") : raw;
  return json_payload;
}

// 规则 ②：把黑帧判定抄进平台层，等于第二套可见性判定。
inline bool IsBlackFrame(const std::uint8_t* luma, std::size_t count) {
  if (luma == nullptr || count == 0) {
    return true;
  }
  std::size_t black = 0;
  for (std::size_t index = 0; index < count; ++index) {
    if (luma[index] < 16) {
      ++black;
    }
  }
  return black == count;
}

}  // namespace nycdesk_fixture
