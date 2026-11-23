// NYCDesk CI 违规夹具：把敏感标识符写进日志（本文件不参与构建）。
// 用途：python tools/ci/runall.py --selftest / secret_leak_check.py --selftest 必须打印 DETECTED secret_in_log.cpp。
// 命中形态：std::cout 单行、LOG 宏跨行 << 链、printf 参数；LogClean 是干净对照（不得误报）。
#include <cstdio>
#include <iostream>
#include <string>

namespace nycdesk::fixture {

void LogPairingCode(const std::string& pairing_code) {
  std::cout << "pairing code: " << pairing_code << std::endl;
}

void LogProof(const std::string& proof) {
  LOG(INFO) << "auth ok"
            << " proof=" << proof;
}

void LogPsk(const char* psk) {
  printf("psk=%s\n", psk);
}

void LogClean(int frame_id) {
  LOG(DEBUG) << "frame " << frame_id;
}

}  // namespace nycdesk::fixture
