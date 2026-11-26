// Linux 软件 H.264 编码器（OpenH264 后端）的能力探测与入口。
//
// 为什么是 OpenH264 而不是 x264：Apple/Windows 两侧的软件编码器都是系统自带（MF 的
// H.264 MFT），Linux 没有对应的系统组件，必须引一个第三方库。x264 是 GPL —— 动态链接
// 也改变不了「分发即传染」这一条，而本仓库没有任何许可证声明，把 GPL 依赖塞进产品等于
// 替用户做了一个他没法撤回的决定。OpenH264 是 BSD，而且它就是为实时视频会议写的
// （低延迟、无 B 帧、切片模式），与本项目的用途一致。
//
// 口径与 Windows 侧 `encoder_mf.cpp` 对齐：I420/NV12 4:2:0、Annex-B 输出、关键帧必须自带
// SPS/PPS、caps 只报实测能力。它只做「喂 BGRA、取 Annex-B 包」这一件事，码率/关键帧策略
// 由上层调用（Configure / SetTargetBitrate / RequestKeyframe）。
//
// 本头文件不 include <wels/*.h>：那是 C 接口 + 大量宏，只应该出现在实现文件里，
// 免得把编码器 SDK 的类型泄漏到引擎/测试的翻译单元。

#ifndef NYCDESK_LINUX_MEDIA_ENCODER_OPENH264_HPP_
#define NYCDESK_LINUX_MEDIA_ENCODER_OPENH264_HPP_

#include "nycdesk/media/interfaces.hpp"

namespace nycdesk {
namespace linux_media {

// 本机软件 H.264 编码器能做什么（MediaEngine::QueryCaps 的真值来源）。
//
// 探测方式是**真的建一次编码器**并把分辨率阶梯逐档试一遍，不是读宏版本号：
// 「链接上了」不等于「这台机器上 InitializeExt 能成功」（缺 CPU 指令集、库与头版本错配
// 都会让后者失败）。探不到就返回全零 —— 上层据此拒绝 profile，而不是乐观地接受。
//
// hardware 恒 false：OpenH264 是纯软件实现，这个字段在这里没有第二种可能。
media::EncoderCaps ProbeOpenH264Caps();

}  // namespace linux_media
}  // namespace nycdesk

#endif  // NYCDESK_LINUX_MEDIA_ENCODER_OPENH264_HPP_
