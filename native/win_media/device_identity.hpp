// 设备身份的**声明**已移到 native/common/include/nycdesk/platform/device_identity.hpp：
// 接口在 common、实现按平台各一份（与 net.hpp / tls_provider.hpp 同一条纪律）。
//
// 本文件保留成转发头，是为了不动 win_media 内部与 host/main.cpp 里既有的
// `#include "device_identity.hpp"`；Windows 的实现（CNG 容器 + 不可导出策略）仍在
// device_identity.cpp，那里的文件头写着「为什么私钥不在文件里」。

#ifndef NYCDESK_WIN_MEDIA_DEVICE_IDENTITY_HPP_
#define NYCDESK_WIN_MEDIA_DEVICE_IDENTITY_HPP_

#include "nycdesk/platform/device_identity.hpp"

#endif  // NYCDESK_WIN_MEDIA_DEVICE_IDENTITY_HPP_
