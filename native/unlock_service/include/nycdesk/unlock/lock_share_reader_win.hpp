// 解锁助手读共享帧：安全桌面上「这一屏长什么样」只能问共享助手。
//
// 为什么不能自己采（2026-12-22 实测）：
//   * DDA 的 `DuplicateOutput` 对同一个输出是**独占**的，共享助手占着那一路，
//     解锁助手再开必然 `DXGI_ERROR_UNSUPPORTED`（日志里 `win32=2289696772`）；
//   * `PrintWindow` 与 `BitBlt` 在安全桌面上拿不到合成内容（DWM 不合成安全桌面），全黑。
//
// 于是 `landed` 与「凭据面状态」两个判据同时失明 —— 而共享助手（会话 1）采得到，
// 它把每一帧写进 `Global\NYCDeskLock-<token>-mem`。这里只做一件事：把最后一帧拷出来。
//
// 读不到时**必须如实说读不到**（`probe=unavailable`），不许把「测不到」报成「没落地」：
// 这两件事的修法完全不同。

#ifndef NYCDESK_UNLOCK_LOCK_SHARE_READER_WIN_HPP_
#define NYCDESK_UNLOCK_LOCK_SHARE_READER_WIN_HPP_

#include <cstdint>
#include <string>
#include <vector>

namespace nycdesk {
namespace unlock {

class LockShareFrameReader {
 public:
  LockShareFrameReader() = default;
  ~LockShareFrameReader();
  LockShareFrameReader(const LockShareFrameReader&) = delete;
  LockShareFrameReader& operator=(const LockShareFrameReader&) = delete;

  // 打开 `Global\NYCDeskLock-<token>-mem`。失败时 `detail` 说明是哪一步
  // （令牌非法 / 对象不存在 / 魔数或版本不对 / 头里的尺寸越界）。
  bool Open(const std::string& token, std::string* detail);
  void Close();
  bool ready() const { return base_ != nullptr; }

  // 拷一份最新完整帧（BGRA，top-down）。`frame_seq` 回填这一帧的序号，调用方据此
  // 判断「是不是新的一帧」。返回 false = 这一拍没有可用帧。
  bool ReadLatest(std::vector<std::uint32_t>* pixels, std::uint32_t* width,
                  std::uint32_t* height, std::uint64_t* frame_seq, std::string* detail);

 private:
  void* base_{nullptr};
  void* mapping_{nullptr};
};

}  // namespace unlock
}  // namespace nycdesk

#endif  // NYCDESK_UNLOCK_LOCK_SHARE_READER_WIN_HPP_
