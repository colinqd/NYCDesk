// 测试进程的 Winsock 生命周期（MSVC 专用测试共用）。
//
// 为什么抽：每个 Windows 测试的 main 都抄一遍 WSAStartup/WSACleanup，失败分支还
// 各写一份错误文案；抽成一个 RAII 之后，只有「起没起来」这一个判据留在用例里。

#ifndef NYCDESK_TESTS_WSA_GUARD_HPP_
#define NYCDESK_TESTS_WSA_GUARD_HPP_

#include <winsock2.h>

namespace nycdesk {
namespace test {

class WsaGuard {
 public:
  WsaGuard() : ok_(::WSAStartup(MAKEWORD(2, 2), &data_) == 0) {}
  ~WsaGuard() {
    if (ok_) {
      ::WSACleanup();
    }
  }
  WsaGuard(const WsaGuard&) = delete;
  WsaGuard& operator=(const WsaGuard&) = delete;

  bool ok() const { return ok_; }

 private:
  WSADATA data_{};
  bool ok_{false};
};

}  // namespace test
}  // namespace nycdesk

#endif  // NYCDESK_TESTS_WSA_GUARD_HPP_
