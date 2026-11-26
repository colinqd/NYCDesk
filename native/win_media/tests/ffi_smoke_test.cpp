// FFI v1.4 边界冒烟：帧尺寸贯通 + 帧级失败上报 + 实例销毁竞态。
//
// 为什么必须在 C ABI 这一层测，而不是只测渲染器：
//   * FRAME_READY 的 **payload 是不是真的带了真实帧宽高** 只有在这里才看得见
//     （渲染器只保证回调参数正确，打包成 8 字节并写进事件的是 FFI 层）；
//   * nycdesk_destroy 与「会话线程还在跑」的竞态是这个边界独有的（渲染器没有实例概念）；
//   * 顺带证明 Dart 绑定的每个符号都真的导出（链接这个导入库就等于逐个引用）。
//
// 回调在测试线程同步触发，因此可以直接读 payload —— 这恰好验证了「payload 指向实例内
// 固定缓冲」的约定：如果它指向栈上临时数组，这里读到的就是垃圾。

#include "nycdesk_ffi.h"

#include <cstdio>
#include <cstring>
#include <vector>

namespace {

int g_failures = 0;

void Check(bool ok, const char* what, int line) {
  if (!ok) {
    std::fprintf(stderr, "FAIL line %d: %s\n", line, what);
    ++g_failures;
  }
}

#define CHECK(cond) Check((cond), #cond, __LINE__)

struct Recorder {
  int frame_ready{0};
  int frame_failed{0};
  int texture_ready{0};
  std::uint32_t width{0};
  std::uint32_t height{0};
  std::uint32_t failed_width{0};
  std::uint32_t failed_height{0};
  std::int32_t reason{0};
};

void OnEvent(void* ctx, int32_t kind, const uint8_t* payload, uint32_t len) {
  auto* recorder = static_cast<Recorder*>(ctx);
  if (recorder == nullptr) {
    return;
  }
  if (kind == NYCDESK_EVENT_FRAME_READY) {
    ++recorder->frame_ready;
    if (payload != nullptr && len == 8) {
      // 小端：先宽后高，各 4 字节。
      const std::uint32_t w = static_cast<std::uint32_t>(payload[0]) |
                              (static_cast<std::uint32_t>(payload[1]) << 8) |
                              (static_cast<std::uint32_t>(payload[2]) << 16) |
                              (static_cast<std::uint32_t>(payload[3]) << 24);
      const std::uint32_t h = static_cast<std::uint32_t>(payload[4]) |
                              (static_cast<std::uint32_t>(payload[5]) << 8) |
                              (static_cast<std::uint32_t>(payload[6]) << 16) |
                              (static_cast<std::uint32_t>(payload[7]) << 24);
      recorder->width = w;
      recorder->height = h;
    }
  } else if (kind == NYCDESK_EVENT_FRAME_FAILED) {
    ++recorder->frame_failed;
    if (payload != nullptr && len == 12) {
      std::int32_t reason = 0;
      std::memcpy(&reason, payload, sizeof(reason));
      recorder->reason = reason;
      std::memcpy(&recorder->failed_width, payload + 4, sizeof(std::uint32_t));
      std::memcpy(&recorder->failed_height, payload + 8, sizeof(std::uint32_t));
    }
  } else if (kind == NYCDESK_EVENT_TEXTURE_READY) {
    ++recorder->texture_ready;
  }
}

}  // namespace

int main() {
  // 1) ABI 与版本：Dart 侧只比较 major，次版本用来做能力探测。
  CHECK(nycdesk_abi_version() == NYCDESK_FFI_ABI);
  // v1.9 追加了会话通道 TLS 的三个导出（nycdesk_connect_tls / _persistent_tls /
  // nycdesk_listen_tls）；v1.10 追加了 NYCDESK_ERR_TLS_PIN_MISMATCH（把"证书不匹配"
  // 与"连接失败"分开）；v1.11 追加了 nycdesk_verify_ecdsa_p256（manifest 验签原语：
  // Dart 没有标准库 ECDSA，只能到原生验）。major 仍是 1，老调用方按 major 判兼容，
  // 次版本用来做能力探测。
  CHECK(NYCDESK_FFI_ABI == 0x0001000B);
  const char* version = nycdesk_version();
  CHECK(version != nullptr && std::strncmp(version, "1.11.", 5) == 0);
  std::printf("abi=0x%08x version=%s\n", static_cast<unsigned>(nycdesk_abi_version()), version);

  // 1b) v1.11 manifest 验签导出：符号必须真的从 DLL 导出，三态映射必须与文档一致。
  //     正例（Go 侧签名通过）在 ecdsa_verify_test 里用跨语言向量验；这里只证明
  //     "导出存在 + 参数错是 INVALID_ARGUMENT + 坏签名是 AUTH"，不重复造一份夹具。
  {
    std::uint8_t digest[32] = {};
    std::uint8_t spki[91] = {};
    std::uint8_t signature[71] = {};
    spki[0] = 0x30;
    spki[1] = 0x59;
    CHECK(nycdesk_verify_ecdsa_p256(nullptr, 0, nullptr, nullptr, 0) ==
          NYCDESK_ERR_INVALID_ARGUMENT);
    // 公钥形态不对（这里是 91 字节但前缀全 0）→ 参数错，不是"签名不对"。
    CHECK(nycdesk_verify_ecdsa_p256(signature, sizeof(signature), digest, spki, sizeof(spki)) ==
          NYCDESK_ERR_INVALID_ARGUMENT);
    // 公钥前缀正确、签名是垃圾 DER → AUTH（安全拒绝，与"参数错"分开）。
    const std::uint8_t prefix[] = {0x30, 0x59, 0x30, 0x13, 0x06, 0x07, 0x2A, 0x86,
                                   0x48, 0xCE, 0x3D, 0x02, 0x01, 0x06, 0x08, 0x2A,
                                   0x86, 0x48, 0xCE, 0x3D, 0x03, 0x01, 0x07, 0x03,
                                   0x42, 0x00, 0x04};
    std::memcpy(spki, prefix, sizeof(prefix));
    CHECK(nycdesk_verify_ecdsa_p256(signature, sizeof(signature), digest, spki, sizeof(spki)) ==
          NYCDESK_ERR_AUTH);
  }

  // 2) 实例 + 回调 + 纹理。
  NycdeskInstance* instance = nycdesk_create();
  CHECK(instance != nullptr);
  if (instance == nullptr) {
    std::fprintf(stderr, "nycdesk_create 返回 NULL，后续用例跳过\n");
    return 1;
  }
  Recorder recorder;
  CHECK(nycdesk_set_event_callback(instance, OnEvent, &recorder) == NYCDESK_OK);

  const int64_t token = nycdesk_texture_create(instance, 1280, 720);
  CHECK(token > 0);
  CHECK(nycdesk_texture_shared_handle(instance) != 0u);
  CHECK(recorder.texture_ready == 1);

  NycdeskFrameStatus status{};
  status.struct_size = sizeof(NycdeskFrameStatus);
  CHECK(nycdesk_frame_status(instance, &status) == NYCDESK_OK);
  CHECK(status.texture_width == 1280 && status.texture_height == 720);
  CHECK(status.frame_width == 0 && status.frame_height == 0);  // 还没落帧
  CHECK(status.failure_reason == NYCDESK_FRAME_REASON_NONE);

  // 3) 0.2 的核心场景：1080p 帧落进 720p 纹理。
  //    旧实现在这里返回 INVALID_ARGUMENT，返回值又被丢弃 → 用户看到纯黑且没有任何提示。
  CHECK(nycdesk_simulate_frame(instance, 1920, 1080) == NYCDESK_OK);
  CHECK(recorder.frame_ready == 1);
  CHECK(recorder.width == 1920 && recorder.height == 1080);  // payload 里是真实帧尺寸
  CHECK(recorder.frame_failed == 0);
  status = NycdeskFrameStatus{};
  status.struct_size = sizeof(NycdeskFrameStatus);
  CHECK(nycdesk_frame_status(instance, &status) == NYCDESK_OK);
  CHECK(status.frame_width == 1920 && status.frame_height == 1080);
  CHECK(status.texture_width == 1280 && status.texture_height == 720);
  CHECK(status.failure_reason == NYCDESK_FRAME_REASON_NONE);

  // 4) 0.3 的纹理重建：按真实帧尺寸 resize，句柄重建、维度跟着变。
  const uint64_t old_handle = nycdesk_texture_shared_handle(instance);
  CHECK(nycdesk_texture_resize(instance, 1920, 1080) == NYCDESK_OK);
  const uint64_t new_handle = nycdesk_texture_shared_handle(instance);
  CHECK(new_handle != 0u);
  CHECK(new_handle != old_handle);  // resize 必须真的换了共享资源，否则引擎看到的是旧内容
  status = NycdeskFrameStatus{};
  status.struct_size = sizeof(NycdeskFrameStatus);
  CHECK(nycdesk_frame_status(instance, &status) == NYCDESK_OK);
  CHECK(status.texture_width == 1920 && status.texture_height == 1080);
  // 重建后纹理与帧同尺寸：落帧仍是 1:1，FRAME_READY 继续带真实尺寸。
  CHECK(nycdesk_simulate_frame(instance, 1920, 1080) == NYCDESK_OK);
  CHECK(recorder.frame_ready == 2);
  CHECK(recorder.width == 1920 && recorder.height == 1080);

  // 5) 参数校验与错误文案：last_error 必须可读、且重复调用稳定
  //    （v1.4 前它返回实例内 c_str()，锁一放就可能被会话线程重分配掉）。
  CHECK(nycdesk_simulate_frame(instance, 0, 1080) == NYCDESK_ERR_INVALID_ARGUMENT);
  CHECK(nycdesk_texture_resize(instance, -1, 10) == NYCDESK_ERR_INVALID_ARGUMENT);
  NycdeskFrameStatus bad_status{};
  bad_status.struct_size = 4;
  CHECK(nycdesk_frame_status(instance, &bad_status) == NYCDESK_ERR_INVALID_ARGUMENT);
  const char* first = nycdesk_last_error(instance);
  const char* second = nycdesk_last_error(instance);
  CHECK(first != nullptr && second != nullptr);
  CHECK(std::strcmp(first, second) == 0);

  // 6) v1.5 锁定态直送：无实例/无会话都不能崩，开关幂等。
  //    没有会话时位移直接丢弃（返回 OK），所以这里只验状态机与采集生命周期。
  CHECK(nycdesk_input_forward_relative(nullptr, 1) == NYCDESK_ERR_NO_INSTANCE);
  CHECK(nycdesk_input_forward_relative(instance, 1) == NYCDESK_OK);
  CHECK(nycdesk_input_capturing(instance) == 1);  // 直送模式自己起采集
  CHECK(nycdesk_input_forward_relative(instance, 1) == NYCDESK_OK);  // 重复开：幂等
  CHECK(nycdesk_input_forward_relative(instance, 0) == NYCDESK_OK);
  CHECK(nycdesk_input_forward_relative(instance, 0) == NYCDESK_OK);  // 重复关：幂等
  CHECK(nycdesk_input_capturing(instance) == 0);  // 关掉后必须真的停了采集

  // 7) v1.7 注入统计快照（Q1）：没有会话时必须是全零 + OK（「还没数据」不是错误），
  //    并且 struct_size 守卫不能把老调用方挡在门外。
  {
    NycdeskInputStats stats{};
    stats.applied = 999;  // 先把内存弄脏，确认函数真的在写
    stats.struct_size = sizeof(NycdeskInputStats);
    CHECK(nycdesk_input_stats(instance, &stats) == NYCDESK_OK);
    CHECK(stats.applied == 0 && stats.rejected == 0 && stats.delivery_errors == 0);
    CHECK(stats.rtt_ms == 0);  // 还没测到样本：0 表示未知，不是「无限快」
    NycdeskInputStats too_small{};
    too_small.struct_size = 4;
    CHECK(nycdesk_input_stats(instance, &too_small) == NYCDESK_ERR_INVALID_ARGUMENT);
    CHECK(nycdesk_input_stats(nullptr, &stats) == NYCDESK_ERR_INVALID_ARGUMENT);
  }

  // 8) 纹理释放后不再有帧事件，模拟帧源也必须报 NOT_FOUND 而不是野指针。
  nycdesk_texture_release(instance);
  CHECK(nycdesk_simulate_frame(instance, 640, 480) == NYCDESK_ERR_NOT_FOUND);
  CHECK(recorder.frame_ready == 2);
  nycdesk_destroy(instance);

  // 9) 0.7 生命周期竞态：会话线程还没收敛就销毁实例。
  //    destroy 等不到 session_done 会 detach 会话线程再 delete 实例；旧实现里这段
  //    会话线程落帧后回调会把 ctx 转回已释放的实例。这里用「连一个不存在的主机 +
  //    短超时」把会话线程压在拨号/失败路径上，反复 create/destroy。
  for (int i = 0; i < 50; ++i) {
    NycdeskInstance* churn = nycdesk_create();
    CHECK(churn != nullptr);
    if (churn == nullptr) {
      break;
    }
    Recorder churn_recorder;
    CHECK(nycdesk_set_event_callback(churn, OnEvent, &churn_recorder) == NYCDESK_OK);
    CHECK(nycdesk_texture_create(churn, 640, 480) > 0);
    // 回环无监听者的端口：连接很快失败并结束会话。
    (void)nycdesk_connect_ex(churn, "127.0.0.1", 1, nullptr, 1, 100);
    nycdesk_disconnect(churn);
    nycdesk_destroy(churn);
  }

  if (g_failures == 0) {
    std::printf("PASS: ffi_smoke\n");
    return 0;
  }
  std::fprintf(stderr, "FAILED: %d check(s)\n", g_failures);
  return 1;
}
