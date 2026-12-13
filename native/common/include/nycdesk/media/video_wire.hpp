// 视频媒体包的线上格式：判别、分片发送、收包重组。
//
// 为什么单独一层：分片与 MediaHeader 是**协议事实**（protocol.toml / protocol_gen.hpp），
// 发送节奏与丢帧统计是**会话策略**。两者混在 runner 里会让「改一个字段要动两处」，
// 也会诱使第二次实现一套组帧。这里只做「编码包 ↔ 线上字节」的搬运：
//   * 组帧一律交给 common 的 FrameAssembler（本文件不重写乱序/超时/丢帧判定）；
//   * 发送只按 kMaxFragmentPayload 切片并逐片写包头，不做重传与拥塞控制。

#ifndef NYCDESK_MEDIA_VIDEO_WIRE_HPP_
#define NYCDESK_MEDIA_VIDEO_WIRE_HPP_

#include <cstddef>
#include <array>
#include <cstdint>
#include <cstddef>
#include <optional>
#include <vector>

#include "nycdesk/common/bytes.hpp"
#include "nycdesk/common/clock.hpp"
#include "nycdesk/common/frame_assembler.hpp"
#include "nycdesk/common/status.hpp"
#include "nycdesk/media/encoder.hpp"
#include "nycdesk/protocol_gen.hpp"
#include "nycdesk/transport/channel.hpp"

namespace nycdesk {
namespace media {

// 判别媒体包**只看首字节，不看端口、不看长度**：
//   * 控制面 JSON 对象必然以 '{' 开头（本仓库所有编码器都这样输出）；
//   * MediaHeader.version 来自 protocol 常量（当前为 2），所以媒体包首字节恒为该值。
// 两者互斥且无需试解析：把一条 JSON 误判成媒体包会让组帧器吃进垃圾，
// 把媒体包误判成 JSON 会触发一次昂贵的 JSON 解析。首字节判别的成本是 O(1)。
bool LooksLikeMediaPacket(ByteSpan /*bytes*/) noexcept;

// 把一包 Annex-B 编码数据按 kMaxFragmentPayload 切片，逐片写 MediaHeader 后发送。
//   * flags：关键帧位按 protocol.toml 的 MediaFlags::Keyframe，末片置 EndOfFrame；
//   * Busy（发送队列满）做 ≤5 次、间隔 1ms 的有限重试；仍失败则**原样返回 Busy**，
//     由调用方决定丢弃并计入丢帧统计（本函数不吞错误，也不无限阻塞）。
// display_id 自 schema v3 起进入 MediaHeader（offset 18），随每个分片一起发送。
// stream_id 自 schema_rev 21 起必须由调用方**显式**给出：0 = 桌面，1 = 摄像头，
// 3 = 麦克风（schema_rev 24；2 是 client→host 方向，见 peer_session.hpp）。
// 不给默认值是有意的 —— 第二路流忘记填时，默认 0 会让摄像头帧混进桌面流，客户端
// 拿它去解桌面解码器，画面不是花屏就是整个断掉，而线上没有任何字段能指认这个错误。
Status SendEncodedFrame(transport::MessageSink& /*sink*/, const EncodedPacket& /*packet*/,
                        std::uint32_t /*frame_id*/, std::uint32_t /*timestamp_ms*/,
                        std::uint16_t /*display_id*/, std::uint8_t /*stream_id*/);

// 通用的一帧媒体包（schema_rev 24 起音频也走这里）：kind 决定线上媒体类型，
// cls 决定排在哪条道上，duration_ms 写进包头 offset 17（视频帧传 0 = 未知）。
//
// 为什么不让音频自己拼包头：20 字节包的字段口径（version/flags/frag/stream）是协议事实，
// 第二个实现者迟早把 frag_total 与 frag_index 写成别的口径，而那种错误的症状是
// 「对端解出来的音频每隔几帧乱一下」，最难归因。一个打包函数，两条流共用。
//
// 为什么 cls 是参数而不是按 kind 推：排程是**会话策略**，不是线上格式。同一类媒体将来
// 若需要换道（例如音频降级到 BULK），改调用点即可，不必动协议。
Status SendMediaPacket(transport::MessageSink& /*sink*/, transport::SendClass /*cls*/,
                       protocol::MediaKind /*kind*/, const EncodedPacket& /*packet*/,
                       std::uint32_t /*frame_id*/, std::uint32_t /*timestamp_ms*/,
                       std::uint16_t /*display_id*/, std::uint8_t /*stream_id*/,
                       std::uint8_t /*duration_ms*/);

// 每路流各一份接收计数。为什么必须分路：客户端上报的 rate feedback 决定被控端**桌面**
// 码率，把摄像头流量算进 recv_bytes 等于告诉被控端"链路凭空变宽了"——桌面该降档时不降，
// 反过来摄像头把链路吃满时桌面也降不下来。两路流的诊断行同理，混在一起就没法读。
struct VideoRecvStats {
  std::uint64_t frames{0};          // 成功取出并交给解码器的整帧数
  std::uint64_t bytes{0};           // 上述整帧的 Annex-B 字节数
  std::uint64_t dropped{0};         // 组帧器判定丢弃的次数（丢片/超时/串帧）
  std::uint64_t keyframes{0};       // 整帧中标记为关键帧的数量
  std::uint64_t assemble_errors{0}; // 包头非法或分片自相矛盾的次数
  // 组帧器的四类**累计**丢弃计数（见 common/frame_assembler.hpp 的 AssemblyDropCounters）：
  // 溢出 / 超时 / 错片 / 未知流。分开是有用的 —— 「超时」说明链路把片丢了（该降码率/等
  // 关键帧），「溢出」「未知流」说明对端或配置有问题（该查源头），混成一个 dropped 就只能靠猜。
  std::uint64_t dropped_overflow{0};
  std::uint64_t dropped_timeout{0};
  std::uint64_t dropped_mismatch{0};
  std::uint64_t dropped_stream{0};

  // ---- QoS 五类的接收侧口径（2026-12-01 P0：丢包判据重做）----
  //
  // 上面四类是**组帧器自己的**失败分类，回答"这一帧为什么没拼出来"。下面三类回答一个
  // 完全不同的问题："这一帧到底是被链路丢了，还是"本来就没发"/"我们主动扔了"？
  // adaptive 只认 `lost` —— 前两版把"这一秒收到的帧比期望少"当丢包，而期望值是编出来的
  // （见 FeedbackGate 头注释），于是静止桌面被自己的心跳判成拥塞。
  //
  // 判据只来自**事实**：帧头里的 frame_id 是发送端给的单调序号，只有"收到了后继帧、
  // 看到序号跳空"才说明中间那些帧真的没到。
  std::uint64_t lost{0};           // 序号跳空（真丢）：收到了 12 号而上一帧是 9 号 → 丢 2
  std::uint64_t late_dropped{0};   // 开始收但没收完（组帧静默超时 / 分片错配）—— 慢，不是丢
  std::uint64_t superseded{0};     // 被更新的帧取代（在飞预算溢出，本端主动丢旧帧）
};

// 收包 → 组帧的薄封装：内部就是 FrameAssembler + 计数，**不重写组帧**。
class VideoReceiver {
 public:
  VideoReceiver();

  VideoReceiver(const VideoReceiver&) = delete;
  VideoReceiver& operator=(const VideoReceiver&) = delete;

  // 送入一条线上消息。不是媒体包返回 InvalidArgument（调用方应先做 LooksLikeMediaPacket）。
  // 包头非法或分片被组帧器判丢时返回 InvalidArgument / Ok 并计入对应统计：
  // 丢一条媒体包**不能**中断会话，所以只有「不是媒体包」算调用错误。
  Status Push(ByteSpan /*packet*/);

  // 取一帧已拼好的 Annex-B；没有返回 false。
  // header 回填**该帧自己的**包头（stream_id 决定解到哪一路，timestamp_ms 供解码器 pts 使用）。
  bool TakeFrame(std::vector<std::uint8_t>* /*assembled*/, protocol::MediaHeader* /*header*/);

  // 组帧器要求「立刻重同步」时返回触发请求的流号与帧号（frame_id 0 = 无具体帧号，例如会话重置）。
  // 为什么暴露在收包封装上而不是让上层自己拿 FrameAssembler：组帧器的判定必须只有一份，
  // 而把它变成线上消息的那一层（PeerSession）只认识 VideoReceiver。
  // 组帧器不认识协议消息 —— 它只说「要重同步」，说什么话由会话层决定。
  std::optional<KeyframeRequest> PollKeyframeRequest();

  /**
   * 全量统计 = 各路槽位之和 + 未归属槽位，**每次读时现算的视图**，不是第二个账本。
   *
   * 为什么不是存着的：2026-12-13 之前这里有一份 `stats_`，`lost` 只写进那一份，而生产
   * （码率反馈、`video_rx lost=`）读的是 `stream_stats(0)` —— 丢帧恒 0，自适应的 loss
   * 证据永远长不出来，测试也因为读同一份全量而全绿。改成求和视图后，「漏搬一处」这件事
   * 没有地方可漏：写路径只有槽位。
   */
  VideoRecvStats stats() const noexcept;

  // 单路流的统计。流号超出槽位（协议定义 0..3）时返回**未归属槽位**：那种流号本来就会被
  // 组帧器判成未知流丢弃，它的账只属于未归属那一格，不属于任何一路。
  const VideoRecvStats& stream_stats(std::uint8_t /*stream_id*/) const noexcept;

  /**
   * 已知流槽位数（协议定义 0..3）。**必须等于 `AssemblerConfig::max_known_stream_id + 1`**：
   * 组帧器对越界的流号返回「总量」，两边不一致时「总量 − 各路之和」就会算错（无符号下溢，
   * 表现是天文数字而不是崩溃）。video_wire.cpp 里有 static_assert 把这条钉在编译期。
   */
  static constexpr std::size_t kStreamSlots = 4;

 private:
  VideoRecvStats& StreamSlots(std::uint8_t /*stream_id*/) noexcept;

  SteadyClock clock_;
  FrameAssembler assembler_;
  protocol::MediaHeader completed_header_{};
  /**
   * 每路**各自**的上一帧序号与基线（跳空判定的基线）。
   *
   * 为什么必须按流：帧号是每个编码器实例自己的单调序号（桌面与摄像头各一个，都从 0 起）。
   * 共用一份基线时，两路交错会让「摄像头 5 号之后收到桌面 200 号」看起来像跳空 194 ——
   * 那是把两路无关的计数当成一条序列，凭空造出丢包。
   */
  std::array<std::uint32_t, kStreamSlots> last_frame_id_{};
  std::array<bool, kStreamSlots> have_last_frame_id_{};
  /**
   * 序号跳空超过这个数就当"不连续"而不是"丢包"。
   *
   * 3 秒 × 30fps = 90；给到 300（10 秒 30fps）已经足够宽松，同时挡住重连/换源那种
   * "序号重新计数"造成的天文数字误差。1 秒的跳空（30）远在阈值内，真丢包照常被记。
   */
  static constexpr std::uint32_t kMaxPlausibleGap = 300;
  /**
   * **唯一的账本**：按 stream_id 分槽（0..3）。
   *
   * 写路径只碰这里（和下面的未归属槽位）；全量由 stats() 求和得出。
   */
  std::array<VideoRecvStats, kStreamSlots> stream_stats_{};
  /**
   * 无法归属到某一路的流量：未知流号（组帧器直接拒收）、包头解析失败的包。
   * 它同样是一格账本，只是没有 stream_id —— 全量把它算进去，单路查询拿不到它。
   */
  VideoRecvStats unattributed_{};
};

}  // namespace media
}  // namespace nycdesk

#endif  // NYCDESK_MEDIA_VIDEO_WIRE_HPP_
