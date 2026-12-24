// 当前用户 KSP 里按名字删除一个 CNG 密钥容器（win_media 内部私有头）。
// 设备身份与 TLS 会话身份都要删自己创建的容器；共用一份实现，避免两处各写一遍
// NCryptOpenStorageProvider/OpenKey/DeleteKey 的句柄收尾（NYCD-351 N-09）。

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
