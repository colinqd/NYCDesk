// 编译门禁 TU：只为「让生成物在 MSVC /W4 /WX 下真正编一遍」而存在。
//
// 为什么需要它：发布构建是 MSVC，而 P1-2 的生成物（protocol_codec_gen.hpp）与 json 实现在
// MinGW（-Wall -Wextra -Wpedantic -Werror）下验过——两套告警口径并不相同（/W4 对
// 未使用形参、常量条件、有符号/无符号比较的判定都不一样）。只在一边验 = 没验。
//
// 这里不写断言逻辑（那是 tests/native/protocol_codec_test.cpp 的事），只做两件事：
//   1. static_assert：生成物的关键常量确实是 schema 推出来的；
//   2. 取函数地址：强制实例化 inline 编解码函数（只 include 不调用的话，MSVC 根本不会编函数体）。

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

#include "nycdesk/json/json.hpp"
#include "nycdesk/protocol_codec_gen.hpp"

namespace {

using nycdesk::Status;
using nycdesk::protocol::DecodeInput;
using nycdesk::protocol::DecodeMessage;
using nycdesk::protocol::EncodeInput;
using nycdesk::protocol::EncodeMessage;
using nycdesk::protocol::Input;
using nycdesk::protocol::kMessageCount;
using nycdesk::protocol::Message;
using nycdesk::protocol::MsgID;

static_assert(kMessageCount == 83,
              "消息数应为 68 会话 + 15 信令 = 83（13 = input_stats，14 = input_ack，"
              "15..18 = lock_screen / lock_screen_ack / privacy_screen / privacy_screen_ack，"
              "19 = lock_state，20/21 = unlock / unlock_ack，"
              "22..24 = unlock_service_get / unlock_service_set / unlock_service_state，"
              "25 = video_feedback，26..31 = file_offer / file_accept / file_reject / "
              "file_chunk / file_done / file_cancel，"
              "32..35 = camera_list / camera_start / camera_stop / camera_state，"
              "36/37 = viewport / viewport_ack，"
              "38..41 = audio_list / audio_start / audio_stop / audio_state（schema_rev 24），"
              "45 = cursor_fallback（schema_rev 27，COL-228），"
              "42..44 = cursor / cursor_shape / cursor_shape_request（schema_rev 26），"
              "46/47 = host_audio / host_audio_state（schema_rev 29），"
              "48/49 = file_list / file_get（schema_rev 30，文件管理器），"
              "50..57 = file_mkdir / file_delete / file_move / file_rename / file_stat / "
              "file_copy_start / file_copy_progress / file_copy_done（schema_rev 31），"
              "58 = lock_share_state（schema_rev 32，锁屏画面共享的状态与失败原因），"
              "59..64 = file_channel / file_channel_hello / file_channel_ready / file_resume / "
              "file_task_status / file_task_control（schema_rev 33，独立文件通道），"
              "65..67 = clipboard / clipboard_get / clipboard_data（schema_rev 34，剪贴板延迟渲染），"
              "68 = video_enable（schema_rev 36，NYCD-433 任务 B 画面开关），"
              "113/114 = punch_offer / punch_reply，115 = peer_state（schema_rev 28））");

static_assert(nycdesk::protocol::kScancodeExtendedBit == 256, "E0 扩展位必须是 bit8");
static_assert(sizeof(nycdesk::protocol::MediaHeader) == 20, "媒体包头固定 20 字节");

// 取地址 = 实例化。[[maybe_unused]] 是给 -Wunused-variable / C4189 用的。
[[maybe_unused]] bool (*const kDecodeInputFn)(std::string_view, Input*) = &DecodeInput;
[[maybe_unused]] std::string (*const kEncodeInputFn)(const Input&) = &EncodeInput;
[[maybe_unused]] Status (*const kDecodeMessageFn)(MsgID, std::string_view, Message*) = &DecodeMessage;
[[maybe_unused]] std::string (*const kEncodeMessageFn)(const Message&) = &EncodeMessage;
[[maybe_unused]] Status (*const kParseFn)(std::string_view, nycdesk::json::Value*, nycdesk::json::ParseError*) =
    &nycdesk::json::Parse;
[[maybe_unused]] std::string (*const kWriteFn)(const nycdesk::json::Value&) = &nycdesk::json::Write;

}  // namespace
