// 文件通道客户端的测试夹具：配置、连接、旧令牌被拒、发一份文件并比对字节。
//
// 为什么抽到 support：file_channel_test.cpp（回环服务器）与 host_file_channel_test.cpp
// （真 RunHostServe）都要走「连上 → 旧令牌被拒 → 发文件 → 宿主侧字节一致」这套动作，
// 各写一份正是 dup 门禁要挡的事（CREW 2026-12-01）。

#ifndef NYCDESK_TESTS_FILE_CHANNEL_CLIENT_SUPPORT_HPP_
#define NYCDESK_TESTS_FILE_CHANNEL_CLIENT_SUPPORT_HPP_

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include "byte_pattern.hpp"
#include "file_io.hpp"
#include "poll_until.hpp"
#include "nycdesk/common/status.hpp"
#include "nycdesk/session/file_channel.hpp"

namespace nycdesk {
namespace test {

inline session::FileChannelClientConfig MakeLoopbackFileClientConfig(
    std::uint16_t port, const std::string& token, const std::string& recv_dir) {
  session::FileChannelClientConfig config;
  config.host = "127.0.0.1";
  config.port = port;
  config.tls.enabled = false;
  config.token = token;
  config.policy.enabled = true;
  config.policy.directory = recv_dir;
  return config;
}

// 拨号并等到 connected（5000ms）。失败返回 false，调用方 CHECK。
inline bool StartConnectedFileClient(session::FileChannelClient& client, std::uint16_t port,
                                     const std::string& token, const std::string& recv_dir) {
  return IsOk(client.Start(MakeLoopbackFileClientConfig(port, token, recv_dir))) &&
         WaitUntil([&client]() { return client.connected(); }, 5000);
}

// 旧令牌必须被拒：Start 成功但随后 failed()，且从未 connected。
inline bool StaleTokenRejected(std::uint16_t port, const std::string& token,
                               const std::string& recv_dir) {
  session::FileChannelClient stale;
  session::FileChannelClientConfig config = MakeLoopbackFileClientConfig(port, token, recv_dir);
  config.connect_timeout_ms = 1000;
  if (!IsOk(stale.Start(config))) {
    return false;
  }
  const bool failed = WaitUntil([&stale]() { return stale.failed(); }, 5000);
  const bool never_connected = !stale.connected();
  stale.Stop();
  return failed && never_connected;
}

// 用已连上的客户端发一份文件，等宿主侧落盘并比对字节。
inline bool OfferFileAndVerify(session::FileChannelClient& client,
                               const std::filesystem::path& source,
                               const std::filesystem::path& received,
                               const std::vector<std::uint8_t>& bytes) {
  nycdesk_test::WriteBytes(source, bytes);
  if (!IsOk(client.Offer(source.u8string()))) {
    return false;
  }
  if (!WaitUntil([&received]() { return std::filesystem::exists(received); }, 10000)) {
    return false;
  }
  return nycdesk_test::ReadBytes(received) == bytes;
}

// 发一份 BytePattern 文件并比对宿主侧字节（两个文件通道用例共用的收尾动作）。
inline bool SendPatternFile(session::FileChannelClient& client,
                            const std::filesystem::path& source,
                            const std::filesystem::path& received, std::size_t size,
                            std::uint8_t seed) {
  return OfferFileAndVerify(client, source, received, nycdesk_test::BytePattern(size, seed));
}

}  // namespace test
}  // namespace nycdesk

#endif  // NYCDESK_TESTS_FILE_CHANNEL_CLIENT_SUPPORT_HPP_
