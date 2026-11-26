// 屏表在「平台枚举结果」与「协议结构」之间的唯一拼装点。
//
// 为什么放在 common 而不是平台层：四层归属表把「协议结构体」划给 common，
// 平台层只允许调 OS 并把结果交回来。若让 win_media 直接拼 protocol::Display，
// 平台层就同时拥有协议与坐标两件事，MSVC 与 MinGW 两份实现会各写一遍。

#ifndef NYCDESK_COMMON_DISPLAY_WIRE_HPP_
#define NYCDESK_COMMON_DISPLAY_WIRE_HPP_

#include <vector>

#include "nycdesk/common/display_map.hpp"
#include "nycdesk/protocol_gen.hpp"

namespace nycdesk {

// 平台枚举结果 → 注册/查询消息里的屏表。
// 逐字段拷而不是 memcpy/位拷贝：两边字段顺序不同，靠结构体布局对齐是 UB。
// id 原样透传（平台分配 1..N、主屏优先），0 由协议定义为「主屏」别名，不在这里重编号。
std::vector<protocol::Display> ToProtocolDisplays(const std::vector<DisplayInfo>& displays);

}  // namespace nycdesk

#endif  // NYCDESK_COMMON_DISPLAY_WIRE_HPP_
