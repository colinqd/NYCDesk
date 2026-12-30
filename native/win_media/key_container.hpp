// 当前用户 KSP 里按名字删除一个 CNG 密钥容器（win_media 内部私有头）。
// 设备身份、部署 PFX 的按次容器与显式重置（--reset-tls-identity）都要删容器；
// 共用一份实现，避免各处各写一遍 NCryptOpenStorageProvider/OpenKey/DeleteKey
// 的句柄收尾（NYCD-351 N-09）。持久身份（stored）的容器属于身份文件，不随进程退出删。

#ifndef NYCDESK_WIN_MEDIA_KEY_CONTAINER_HPP_
#define NYCDESK_WIN_MEDIA_KEY_CONTAINER_HPP_

#include <string>

namespace nycdesk {
namespace platform {

// 只按名字删，不枚举、不碰其它容器。容器不存在或删除失败返回 false。
bool DeleteKeyContainer(const std::wstring& container);

}  // namespace platform
}  // namespace nycdesk

#endif  // NYCDESK_WIN_MEDIA_KEY_CONTAINER_HPP_
