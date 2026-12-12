// UTF-16 与「4 位十六进制 / 码元」之间的往返（崩溃取证的命令行传参用）。
//
// 为什么需要它：崩溃线程不能碰堆（std::string/std::wstring 的分配可能正好死在出事的
// 那一个对象上），而 CreateProcessW 的命令行只接收窄字符串；dump 路径在非当前代码页的
// 用户名下用 %hs 直接塞进去会变成问号，写出来的转储就落到别的目录。把路径按码元编成
// pure-ASCII 再解回来，两边都只用到调用方给的缓冲区。
//
// 放 common 而不是平台层：这是纯字节/码元运算，没有一条 OS 调用；Linux 侧的取证要
// 通过窄命令行传 UTF-16 路径时也是同一份实现。

#pragma once

#include <cstddef>
#include <cstdint>

namespace nycdesk {
namespace platform {

// 每个 UTF-16 码元写 4 位小写十六进制。out 至少 4 * 码元数 + 1 字节；返回写入长度。
std::size_t EncodeUtf16AsHex(const char16_t* text, std::size_t text_chars, char* out,
                             std::size_t out_bytes) noexcept;

// 反向：hex 必须是 4 的倍数且只含 [0-9a-f]。out 至少 hex/4 + 1 个码元。
bool DecodeUtf16FromHex(const char* hex, char16_t* out, std::size_t out_chars) noexcept;

}  // namespace platform
}  // namespace nycdesk
