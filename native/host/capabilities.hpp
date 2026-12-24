// 宿主注册到信令的 capabilities：必须与本次实际授权一致（NYCD-351 N-11）。
//
// 为什么单独成函数：注册块里原来硬编码 {"input","video"}（+camera），与
// --allow-input / --no-input / --allow-audio / --allow-file-transfer / --allow-clipboard
// 完全无关；主控端/服务端读到的能力声明与宿主实际授权相反。纯函数可离线单测。

#ifndef NYCDESK_HOST_CAPABILITIES_HPP_
#define NYCDESK_HOST_CAPABILITIES_HPP_

#include <string>
#include <vector>

namespace nycdesk {
namespace host {

inline std::vector<std::string> HostCapabilities(bool input_authorized, bool allow_camera,
                                                 bool allow_audio, bool allow_file_transfer,
                                                 bool allow_clipboard) {
  std::vector<std::string> capabilities;
  capabilities.push_back("video");
  if (input_authorized) {
    capabilities.push_back("input");
  }
  if (allow_camera) {
    capabilities.push_back("camera");
  }
  if (allow_audio) {
    capabilities.push_back("audio");
  }
  if (allow_file_transfer) {
    capabilities.push_back("file");
  }
  if (allow_clipboard) {
    capabilities.push_back("clipboard");
  }
  return capabilities;
}

}  // namespace host
}  // namespace nycdesk

#endif  // NYCDESK_HOST_CAPABILITIES_HPP_
