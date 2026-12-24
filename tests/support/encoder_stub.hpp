// 测试用的"编码器建得起来"开关。
//
// 为什么需要：`native/common` 的 MinGW 测试可执行文件用 `tests/support/decoder_stub.cpp`
// 顶掉平台媒体入口，而那里恒返回 NotSupported —— 于是 `RunHostServe` 的预热只走得通
// "建不起来"这条分支，"预热成功"那一半没有任何断言守着（Captain 2026-12-12 点出的
// low：换成分支都没人看出来）。
//
// 开关只影响**测试二进制**：产品代码不包含这个头文件，`CreateVideoEncoder` 的行为在
// 发布构建里仍然只由平台层决定。

#pragma once

namespace nycdesk {
namespace test {

// 打开后 `media::CreateVideoEncoder` 返回一个只记账、不出包的编码器（kind=mf_software）。
void SetStubEncoderAvailable(bool available);
bool StubEncoderAvailable();

// 打开后 `media::CreateVideoDecoder` 返回一个只记账、不出帧的解码器：给"会话要能进
// 视频接收主循环"的用例用（如 client_cancel）。默认关，保持"如实说不支持"。
void SetStubDecoderAvailable(bool available);
bool StubDecoderAvailable();

}  // namespace test
}  // namespace nycdesk
