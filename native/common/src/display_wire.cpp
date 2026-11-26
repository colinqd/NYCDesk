// 屏表 → 协议结构的拼装实现（见 display_wire.hpp 的分层理由）。

#include "nycdesk/common/display_wire.hpp"

namespace nycdesk {

std::vector<protocol::Display> ToProtocolDisplays(const std::vector<DisplayInfo>& displays) {
  std::vector<protocol::Display> out;
  out.reserve(displays.size());
  for (const DisplayInfo& display : displays) {
    protocol::Display wire{};
    wire.id = display.id;
    wire.x = display.x;
    wire.y = display.y;
    wire.width = display.width;
    wire.height = display.height;
    wire.scale = display.scale;
    out.push_back(wire);
  }
  return out;
}

}  // namespace nycdesk
