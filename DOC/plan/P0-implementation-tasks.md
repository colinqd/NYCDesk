# NYCDesk P0 文件级实施任务清单（Stage A/B/C）

> 依据：`DOC/NYCDesk-评审结论与最终方案-v1.1.md`（权威裁决）+ `DOC/v3-cad-ai/{spec,tasks,checklist}.md` + `NYCDesk-开发文档-v1.0.docx` 第 9–12 章。
> 范围：只拆「本机可离线完成」的 Stage A（骨架/协议/门禁）与 Stage B（common + signaling 核心逻辑），以及 Stage C（硬件在环，**BLOCKED**，只出清单与脚本骨架）。
> 仓库根 = `D:/MyProg/NYCDesk`（当前仅 `DOC/`，无 git；`git init` 属于 A1 的可选项，不阻塞）。

## 0. 环境裁决与技术决策（先读，影响所有任务）

| # | 决策 | 理由/影响 |
|---|---|---|
| D1 | **schema 用 TOML**（非 errors.yaml） | Python 3.13 stdlib 有 `tomllib`，零第三方依赖；YAML 需 PyYAML（禁联网）。生成物仍覆盖 Go/C++/Dart 三语言 |
| D2 | **codegen 用 Python 3.13 手写**（不用 FlatBuffers） | 免 protobuf/flatc 工具链；P0 控制消息走 JSON，媒体包头手写 16 字节二进制 |
| D3 | **C++ 只生成 struct/enum/常量/字段元数据 + 媒体包头 pack/unpack**，不生成 JSON 编解码 | C++17 无标准 JSON 库，手写 JSON 反序列化是第二套协议实现（违规）。C++ 侧 JSON 编解码延到 P1 传输层，仅在 common 内做一次 |
| D4 | **WebSocket 自实现（RFC6455 最小服务端，stdlib crypto/sha1+base64）** | gorilla/websocket 需联网 go get（禁）。Stage B 双进程联调走 NDJSON over TCP，WS 帧编解码单测覆盖 |
| D5 | **win_media / linux_media 只放接口桩与 README，本地不进构建** | WGC/DXGI 需 MSVC + Windows SDK，本机只有 MinGW-w64 g++；X11 头文件在 Windows 上不存在。平台目录编译是 Stage C 阻塞项 |
| D6 | **Dart 只生成源码，不 pub get/不编译**；`go test -race` 需 cgo+gcc（本机 MinGW gcc 16.1 可用） | 无 Flutter/Dart；race 检测是本阶段唯一的并发验证手段 |
| D8 | Stage B 不落地真实网络/TLS/编码器 | 只做纯逻辑 + 可本地双进程跑的 signaling；TLS 自签证书、UDP 媒体、硬件编码全部 P1/P2 |

## 1. Stage A — 工程骨架与协议单一事实源

### A1 目录骨架与工程元数据
- **目标**：建立 5 个交付目录树与 4 个平台目录占位；写下不可协商的工程纪律（`docs/contracts.md` 五份契约索引、层级归属规则）。
- **涉及文件**：`README.md`、`.gitignore`、`.editorconfig`、`docs/contracts.md`、`protocol/.gitkeep`、`native/common/.gitkeep`、`native/win_media/README.md`、`native/linux_media/README.md`、`server/signaling/.gitkeep`、`apps/desktop_ui/README.md`、`apps/android/README.md`、`tools/ci/.gitkeep`、`tests/.gitkeep`、`reports/README.md`
- **关键内容**：README 写明「一条主链路/一份协议/一个媒体核心」与四层归属表（platform / common / Dart-shared / Go-core）；`native/win_media/README.md` 必须写明「需 MSVC+Windows SDK，本机不可构建」。
- **依赖**：无
- **验收**：`ls -d protocol native/common native/win_media native/linux_media server/signaling apps/desktop_ui apps/android tools/ci tests reports` 全部存在；`grep -c "BLOCKED" native/win_media/README.md native/linux_media/README.md` ≥1。

### A2 协议单一事实源（3 份 TOML）
- **目标**：把消息表（P0 时为 17 条，现 22 条）+ 媒体包头 + 错误码 + 两套 profile 参数表写成唯一可机读事实源；改协议只改这里。
- **涉及文件**：`protocol/schema/protocol.toml`、`protocol/schema/errors.toml`、`protocol/profiles.toml`、`protocol/README.md`
- **顶层结构（必须逐字对齐，生成器依赖）**：
  ```toml
  [meta]      protocol_version = 1  schema_rev = "1"  generator_version = "1"
  [constants] control_port_tcp = 24800  media_port_udp = 24801  signaling_port = 3000
              heartbeat_ms = 3000  heartbeat_miss = 3  reconnect_backoff_ms = [500, 5000]
              media_header_size = 16  max_fragment_payload = 1200
  [session.hello]           id = 1    direction = "both"    encoding = "json"
  [session.hello.fields]    version = { type = "u16", required = true }
                            platform = { type = "enum:Platform", required = true }
                            capabilities = { type = "list<string>" }
  # …auth_challenge(2) auth_response(3) start(4) config(5) input(6)
  #   keyframe_request(7) stats(8) bye(9) error(10)
  [signaling.register]      id = 101  direction = "client_to_server"  encoding = "json"
  [signaling.register.fields] device_id = { type = "string", required = true }
                              candidates = { type = "list<Candidate>" }
  # …lookup(102) connect(103) candidate(104) relay(105) ping(106) error(107)
  [media.header]            size = 16
  [media.header.fields]     version={offset=0,type="u8"}  kind={offset=1,type="u8"}
                            flags={offset=2,type="u16"}   frame_id={offset=4,type="u32"}
                            frag_index={offset=8,type="u16"} frag_total={offset=10,type="u16"}
                            timestamp_ms={offset=12,type="u32"}
  [enums]  Platform = ["Windows","Linux","Android"]  ...  MediaFlags = ["Keyframe","EndOfFrame","Fec","Encrypted"]
  ```
- **errors.toml**：`AUTH_FAILED / DEVICE_OFFLINE / BUSY / TIMEOUT / CAPTURE_FAILED / CODEC_UNSUPPORTED / NETWORK_UNREACHABLE / RELAY_REQUIRED / INTERNAL`（文档表 23）+ 新增 `VERSION_UNSUPPORTED / PAIR_CODE_INVALID / PAIR_CODE_EXPIRED / RATE_LIMITED`（信令必用，需在文档标注为新增）。
- **profiles.toml**：`[profile.office]` 与 `[profile.cad]` 各含 `max_width/max_height/fps/bitrate_kbps/codec_pref[]/chroma/input_mode/capture_default/use_udp/keyframe_interval/req_keyframe_on_gap`；CAD 值按 1080p30 / 4:4:4 可选 / 相对鼠标。
- **依赖**：A1
- **验收**：`python -c "import tomllib;[print(f,len(tomllib.load(open(f,'rb')))) for f in ['protocol/schema/protocol.toml','protocol/schema/errors.toml','protocol/profiles.toml']]"`；消息总数断言 `17`（10 session + 7 signaling），字段 offset 连续无洞无重叠。

### A3 codegen（幂等、可 --check、不手改生成物）
- **目标**：一条命令从 3 份 TOML 生成三语言代码 + 清单；二次执行零 diff。
- **涉及文件**：`protocol/codegen/gen.py`、`protocol/codegen/model.py`（加载+校验+排序）、`protocol/codegen/emit_go.py`、`protocol/codegen/emit_cpp.py`、`protocol/codegen/emit_dart.py`、`protocol/codegen/emit_profiles.py`、`protocol/codegen/README.md`
- **接口签名**：
  ```python
  # model.py
  @dataclass(frozen=True) class Field: name:str; type:str; offset:int|None; required:bool; doc:str=""
  @dataclass(frozen=True) class Message: ns:str; name:str; id:int; direction:str; encoding:str; fields:tuple[Field,...]
  @dataclass(frozen=True) class Schema: meta:dict; constants:dict; messages:tuple[Message,...]; enums:dict; media:Message; errors:tuple[ErrorDef,...]; profiles:dict
  def load(repo_root:Path) -> Schema        # 抛 SchemaError（含文件+键路径）
  def validate(s:Schema) -> list[str]       # 返回全部问题，不 fail-fast
  # emit_*.py
  def emit(s:Schema) -> dict[Path,str]      # 纯函数：路径 → 文件内容（不含时间戳/随机量）
  # gen.py
  #   python protocol/codegen/gen.py           写入，仅在内容变化时落盘
  #   python protocol/codegen/gen.py --check   有漂移 → exit 1 并打印 diff 文件名
  #   python protocol/codegen/gen.py --out DIR （默认仓库根）
  ```
- **幂等要求**：生成物头部固定 `// Code generated by protocol/codegen; DO NOT EDIT.`；禁用 `datetime.now()`；字典键排序固定。
- **依赖**：A2
- **验收**：`python protocol/codegen/gen.py && python protocol/codegen/gen.py --check` exit 0；连续两次运行后 `sha256sum` 不变；故意手改一个生成物 → `--check` exit 1。

### A4 生成物落位（Go / C++ / Dart + manifest）
- **目标**：三份生成物进仓库并可被各自工具链消费；`go vet` 与 C++ 语法检查通过。
- **涉及文件**（全部生成物）：
  `server/signaling/go.mod`（`module nycdesk/signaling` / `go 1.22`，无 require）、
  `server/signaling/internal/protocol/{messages_gen.go,errors_gen.go,consts_gen.go,enums_gen.go}`、
  `native/common/include/nycdesk/protocol_gen.hpp`、`native/common/include/nycdesk/errors_gen.hpp`、`native/common/include/nycdesk/profiles_gen.hpp`、
  `apps/desktop_ui/lib/protocol/gen/{messages_gen.dart,errors_gen.dart,profiles_gen.dart}`、
  `protocol/gen/manifest.json`（每文件 sha256 + schema_rev）
- **生成物必须暴露的符号**：
  ```go
  // package protocol
  type MsgID uint16; const (MsgHello MsgID = 1; /* … */ MsgSignalingError MsgID = 107)
  type Hello struct { Version uint16 `json:"version"`; Platform Platform `json:"platform"`; ... }
  func (m *Hello) MessageID() MsgID
  type ErrorCode string; const ErrorAuthFailed ErrorCode = "AUTH_FAILED"
  const ControlPortTCP = 24800 // 等全部 constants
  ```
  ```cpp
  namespace nycdesk::protocol {
  enum class MsgID : uint16_t { Hello = 1, /* … */ SignalingError = 107 };
  struct Hello { uint16_t version{}; Platform platform{}; std::vector<std::string> capabilities{}; };
  enum class ErrorCode : uint8_t { AuthFailed, DeviceOffline, /* … */ };
  struct MediaHeader { uint8_t version; uint8_t kind; uint16_t flags; uint32_t frame_id;
                        uint16_t frag_index; uint16_t frag_total; uint32_t timestamp_ms; };
  static_assert(sizeof(MediaHeader) == kMediaHeaderSize);
  std::array<uint8_t, 16> PackMediaHeader(const MediaHeader&);      // 显式小端
  bool UnpackMediaHeader(const uint8_t*, size_t, MediaHeader*);     // 越界返回 false
  }
  ```
  ```dart
  // lib/protocol/gen/messages_gen.dart
  class Hello { final int version; final Platform platform; ...; static const int messageId = 1; }
  ```
- **依赖**：A3
- **验收**：`cd server/signaling && go vet ./...`；`printf '#include "nycdesk/protocol_gen.hpp"\nint main(){nycdesk::protocol::MediaHeader h{};return (int)h.version;}' | g++ -std=c++17 -Inative/common/include -x c++ - -o /dev/null`；`python protocol/codegen/gen.py --check` 仍 exit 0。

### A5 CI 四道门禁 + 自测夹具 + 复用率报告
- **目标**：复制检测（3% 阈值）、模块边界、契约一致、规模/复用率四道门禁可本地一键跑，且**对违规夹具必须报错**（门禁自身有测试）。
- **涉及文件**：
  `tools/ci/runall.py`（编排，`--selftest` 反向断言；退出码 0/1）、
  `tools/ci/dupcheck.py`（token 级：正则词法化 C++/Dart/Go/Kotlin，去注释/字符串，滑动窗口 N=40 token 哈希，重复 token 体积/总体积 > 3% 失败；输出前 10 个重复块 `path:line`）、
  `tools/ci/boundary_check.py`（三条规则：①平台目录互引/include 彼此失败；②平台目录禁止 include `black_frame.hpp/capture_ladder.hpp/session_state.hpp/frame_assembler.hpp/display_map.hpp`（业务逻辑下沉检查）；③平台目录禁止 `if(cad|office)` 类 profile 分支与 JSON 字样；④各平台目录 LOC ≤ 15000）、
  `tools/ci/contract_check.py`（跑 `gen.py --check` + 校验 manifest.json 哈希 + 断言生成物符号数与 schema 消息数一致 + Go/C++ 生成文件含 `Code generated` 头）、
  `tools/ci/metrics.py`（统计 common+Dart共享+Go core 占比、平台目录 LOC、重复率 → 写报告）、
  `tools/ci/rules.toml`（阈值集中：dup_ratio=0.03, platform_max_loc=15000, reuse_min=0.60）、
  `tests/fixtures/violations/{dup_block_a.cpp,dup_block_b.cpp,boundary_cross.cpp,boundary_logic.cpp,contract_tampered.hpp}`、
  `tools/test/ci_selftest.sh`、`reports/.gitkeep`
- **接口签名**：`def main(argv)->int`；`runall.py --only {dup,boundary,contract,metrics} [--json]`；所有脚本 Python stdlib only。
- **依赖**：A4（契约检查需要生成物）、A1
- **验收**：`python tools/ci/runall.py` 输出 4 行 `PASS`；`python tools/ci/runall.py --selftest` 对每个夹具必须打印 `DETECTED`（若有夹具漏检则 exit 1）。

## 2. Stage B — 可离线验证的核心逻辑

### B1 native/common 基础设施 + C++ 测试自研框架 + CMake
- **目标**：无第三方依赖的 C++17 common 底座；一个 test 二进制跑全部单测（不引入 gtest）。
- **涉及文件**：`native/CMakeLists.txt`（`project(nycdesk_native CXX)`、C++17、`-Wall -Wextra -Wpedantic`、`enable_testing()`、Ninja 友好、可选 `NYCDESK_WERROR`）、`native/common/CMakeLists.txt`（`nycdesk_common` 静态库）、
  `native/common/include/nycdesk/common/{types.hpp,status.hpp,bytes.hpp,clock.hpp}`、`native/common/src/clock.cpp`、
  `tests/native/mini_test.hpp`（`TEST(name)` 宏注册表 + `CHECK/CHECK_EQ/CHECK_NEAR/CHECK_THROWS` + 失败打印 file:line）、
  `tests/native/run_tests.cpp`（`main` 汇总 + `--filter=`，退出码=失败数）、`tests/native/types_test.cpp`
- **关键签名**：
  ```cpp
  namespace nycdesk {
  enum class Status : uint8_t { Ok, InvalidArgument, NotSupported, NotFound, Timeout, IoError, Internal };
  const char* StatusName(Status);
  struct ByteSpan { const uint8_t* data; size_t size; };
  struct Bytes   { std::vector<uint8_t> buf; };
  uint64_t MonotonicUs();            // 测试可注入 FakeClock
  struct Clock { virtual uint64_t NowUs() const = 0; };  struct SteadyClock : Clock { uint64_t NowUs() const override; };
  }
  ```
- **依赖**：A4（`protocol_gen.hpp` 编进库）
- **验收**：`cmake -S native -B build/native -G Ninja -DCMAKE_BUILD_TYPE=Debug && cmake --build build/native && ctest --test-dir build/native --output-on-failure` 全绿。

### B2 黑帧检测器 + 捕获回退阶梯状态机
- **目标**：G0 的「黑屏可恢复」判定核心，纯算法、不碰 OS API。
- **涉及文件**：`native/common/include/nycdesk/common/black_frame.hpp`、`native/common/src/black_frame.cpp`、`native/common/include/nycdesk/common/capture_ladder.hpp`、`native/common/src/capture_ladder.cpp`、`tests/native/black_frame_test.cpp`、`tests/native/capture_ladder_test.cpp`
- **签名**：
  ```cpp
  struct BlackFrameConfig { uint32_t sample_stride_px = 7; uint32_t max_samples = 4096;
    uint8_t luma_black = 16; float min_non_black_ratio = 0.02f; float min_luma_stddev = 1.5f; };
  // 修订（2026-11-22，Stage C 现场裁决）：上面是**初版草案**。实现已改为
  //   `uint32_t sample_budget = 32768;`（改名 + 改默认值），并加纵向分辨率不变量
  //   `row_step <= max(1, floor(height * min_non_black_ratio / 2))`，预算按不变量动态反推。
  //   原因：默认 4096 在 1080p 只能采 14 行（纵向 7.2%），底部 4% 白带实测 ratio=0.0000，
  //   判据在自己的分辨率以下失效。证据与算式见 `native/.../black_frame.hpp` 采样一节、
  //   `reports/stage-c-gcad0-local.md` §6.5.1。
  enum class PixelFmt : uint8_t { BGRA8, RGBA8, NV12 };
  enum class FrameVerdict : uint8_t { Content, UniformBlack, NoData, BlankSurface };
  struct BlackFrameStats { uint64_t inspected{}; uint64_t black{}; float last_non_black_ratio{}; float last_luma_mean{}; };
  class BlackFrameDetector { public: explicit BlackFrameDetector(BlackFrameConfig = {});
    FrameVerdict Inspect(ByteSpan, uint16_t w, uint16_t h, uint32_t stride, PixelFmt);
    const BlackFrameStats& stats() const; void Reset(); };

  enum class CaptureLevel : uint8_t { WgcDisplay = 0, DxgiDuplication = 1, WgcWindow = 2, GdiDesktop = 3 };
  enum class CaptureVerdict : uint8_t { Content, Black, NoFrame, InitFailed };
  enum class LadderAction : uint8_t { Keep, SwitchLevel, RetrySameLevel, GiveUp };
  struct LadderPolicy { uint8_t black_frames_to_fallback = 8; uint16_t min_ms_between_switches = 1500;
                        uint8_t max_init_failures_per_level = 2; bool allow_gdi_final = true; };
  struct LadderEvent { CaptureLevel from, to; uint32_t streak; };
  class CaptureLadder { public:
    using SwitchFn = std::function<Status(CaptureLevel)>;
    using EventFn  = std::function<void(const LadderEvent&)>;
    CaptureLadder(LadderPolicy, SwitchFn, EventFn, Clock&);
    LadderAction Report(CaptureVerdict);     // 纯决策：不自己调平台
    CaptureLevel current() const; bool exhausted() const; uint32_t switches() const; void Reset();
  };
  ```
- **必测用例**：全黑 → `UniformBlack`；全零缓冲 → `NoData`；纯白画面 → `Content`（反转测试，避免阈值只杀黑）；单像素噪点不误判；NV12 只读 Y 平面；连续 8 帧黑触发 `SwitchLevel` 且 1.5s 内不重复切换；GDI 再失败 → `GiveUp`；切回成功 `Content` 后 streak 归零。
- **依赖**：B1
- **验收**：`ctest -R "black_frame|capture_ladder"` 全绿；覆盖率人工核对每个枚举分支至少 1 用例。

### B3 多屏/DPI 坐标映射 + 帧分片重组
- **目标**：输入坐标零错位（G0 输入项）与媒体帧重组（丢包/乱序策略）。
- **涉及文件**：`native/common/include/nycdesk/common/display_map.hpp`、`native/common/src/display_map.cpp`、`native/common/include/nycdesk/common/frame_assembler.hpp`、`native/common/src/frame_assembler.cpp`、`tests/native/display_map_test.cpp`、`tests/native/frame_assembler_test.cpp`
- **签名**：
  ```cpp
  struct DisplayInfo { uint32_t id; std::string name; int32_t x, y; uint32_t width, height;
                       uint32_t dpi_x = 96, dpi_y = 96; float scale = 1.0f; bool primary = false; };
  struct Rect { int32_t x, y; uint32_t w, h; };
  class DisplayMap { public:
    Status SetDisplays(std::vector<DisplayInfo>);   // 校验不重叠/主屏存在
    Status SelectDisplay(uint32_t id);
    AbsPoint ToPhysical(float u, float v) const;          // 归一化 → 物理像素，支持负坐标（左/上副屏）
    NormPoint ToSendInputNorm(float u, float v) const;    // 0..1 → 0..65535（MS SendInput 绝对坐标）
    RelDelta ScaleRelative(int32_t dx, int32_t dy, float speed) const; // 按 selected().scale 归一化到 96dpi
    Rect VirtualBounds() const; const DisplayInfo* selected() const; };

  struct AssemblerConfig { uint16_t max_fragments = 64; uint32_t frame_gap_drop = 2; uint64_t reassembly_timeout_us = 120000; };
  enum class AssemblyStatus : uint8_t { Incomplete, Complete, Dropped };
  enum class DropReason : uint8_t { None, TooOld, Overflow, Timeout, TotalMismatch, NoData };
  struct AssemblyResult { AssemblyStatus status; uint32_t frame_id; bool keyframe; DropReason reason; };
  struct AssembledFrame { uint32_t frame_id; bool keyframe; std::vector<uint8_t> payload; };
  class FrameAssembler { public: explicit FrameAssembler(AssemblerConfig, Clock&);
    AssemblyResult OnPacket(const protocol::MediaHeader&, ByteSpan payload);
    std::optional<std::vector<uint16_t>> PollNack(uint64_t now_us);   // 缺片列表
    std::optional<uint32_t> PollKeyframeRequest();                    // 关键帧缺失
    std::optional<AssembledFrame> TakeFrame(); void Reset(DropReason); };
  ```
- **必测用例**：负坐标副屏映射；125%/150% 混合 DPI；切换显示器不重建（只 `SelectDisplay`）；乱序到达；重复分片幂等；`frag_total` 不一致 → `Dropped{TotalMismatch}`；跨帧跳跃 > `frame_gap_drop` → 丢弃旧帧并 `PollKeyframeRequest`；超时清理。
- **依赖**：B1（并用 A4 的 `MediaHeader`）
- **验收**：`ctest -R "display_map|frame_assembler"` 全绿；随机 5000 次乱序注入（同进程 property test）无 UB，`-fsanitize` 可选（MinGW 支持有限，不强制）。

### B4 会话状态机（5 态 + 正交标志位）+ 五份契约中的 C++ 接口面
- **目标**：直连/信令共用的唯一状态机；`MediaEngine/CaptureBackend/InputBackend` 冻结签名（平台层 P1 实现）。
- **涉及文件**：`native/common/include/nycdesk/common/session_state.hpp`、`native/common/src/session_state.cpp`、`native/common/include/nycdesk/media/interfaces.hpp`（头文件只接口，无 .cpp）、
  `native/common/include/nycdesk/common/profile_config.hpp` + `native/common/src/profile_config.cpp`（从 `profiles_gen.hpp` 取参数表）、`tests/native/session_state_test.cpp`、`tests/native/profile_config_test.cpp`
- **签名**：
  ```cpp
  enum class SessionState : uint8_t { Idle = 0, Connecting = 1, Authenticating = 2, Active = 3, Closed = 4 };
  enum class SessionEvent : uint8_t { Connect, HelloOk, AuthOk, AuthFailed, StartOk, PeerLocked, PeerUnlocked,
                                      PeerHeadless, CaptureDegraded, CaptureRecovered, Bye, Timeout, Reset };
  struct SessionFlags { bool peer_locked{}; bool peer_headless{}; bool capture_degraded{}; bool reconnecting{};
                        ProfileId profile = ProfileId::Office; uint8_t misses{}; };
  struct Transition { Status status; SessionState from, to; };
  class SessionMachine { public:
    using Hook = std::function<void(SessionState from, SessionState to, SessionEvent)>;
    explicit SessionMachine(Hook = {});
    Transition Dispatch(SessionEvent, uint64_t now_ms);   // 非法事件 → Status::InvalidArgument，状态不变
    SessionState state() const; const SessionFlags& flags() const;
    bool TickHeartbeat(uint64_t now_ms);                  // 3s*3 判定 Timeout，返回是否触发
    void Reset(); };
  ```
  `interfaces.hpp`（**冻结**，平台层每平台仅一个实现）：
  ```cpp
  class CaptureBackend { public: virtual ~CaptureBackend() = default;
    virtual CaptureLevel level() const = 0; virtual Status Init(const CaptureRequest&) = 0;
    virtual Status Acquire(FrameBuffer* out) = 0; virtual void Release(FrameBuffer*) = 0;
    virtual std::vector<DisplayInfo> EnumerateDisplays() const = 0; virtual void Shutdown() = 0; };
  class InputBackend { public: virtual ~InputBackend() = default;
    virtual Status MouseAbsolute(NormPoint) = 0; virtual Status MouseRelative(RelDelta) = 0;
    virtual Status MouseButton(MouseButton, bool down) = 0; virtual Status MouseWheel(int16_t) = 0;
    virtual Status Key(ScanCode, bool down, Modifiers) = 0; virtual Status ReleaseAll() = 0; };
  class MediaEngine { public: virtual ~MediaEngine() = default;
    virtual Status Init(const MediaConfig&) = 0; virtual Status Start() = 0; virtual Status Stop() = 0;
    virtual CaptureBackend& capture() = 0; virtual InputBackend& input() = 0;
    virtual EncoderCaps QueryCaps() const = 0; virtual Status RequestKeyframe(KeyframeReason) = 0;
    virtual MediaStats Stats() const = 0; };
  Status CreateMediaEngine(MediaEngine** out);   // 平台层唯一导出符号
  ```- **必测用例**：5 态全覆盖转移（含 AuthFailed→Closed、Timeout→Closed、Reset→Idle）；`Closed` 后除 `Reset` 全拒绝；锁屏/无头/降级标志与状态正交（Active+peer_locked 合法）；心跳 3 次超时只触发一次。
- **依赖**：B1、B2（capture_degraded 联动）、B3
- **验收**：`ctest -R "session_state|profile_config"` 全绿；`native/common` 目录 `grep -r "Windows.h|X11|d3d11"` 为空（平台无关性自检）。

### B5 Go 信令核心：wire + registry
- **目标**：内核可单测（无真实网络），覆盖注册/配对码/候选/心跳清理/限流。
- **涉及文件**：`server/signaling/internal/wire/{conn.go,ndjson.go,ndjson_test.go,ws.go,ws_test.go}`、`server/signaling/internal/registry/{registry.go,paircode.go,heartbeat.go,ratelimit.go,registry_test.go,paircode_test.go,heartbeat_test.go}`
- **签名**（`registry` 包为唯一对外核心）：
  ```go
  type DeviceID string; type SessionID string; type PairCode string
  type Candidate struct { Addr string; Port uint16; Proto string; Kind string; Priority uint32 }
  type Device struct { ID DeviceID; PubKey []byte; Candidates []Candidate; Capabilities []string
                       Profile string; Addr string; LastSeen time.Time }
  type RegisterRequest struct { DeviceID DeviceID; PubKey []byte; Candidates []Candidate; Capabilities []string; Profile string }
  type RegisterReply struct { DeviceID DeviceID; PairCode PairCode; ExpiresAt time.Time }
  type LookupRequest struct { Code PairCode; RequesterAddr string }
  type LookupReply  struct { Device Device; Candidates []Candidate; ExpiresAt time.Time }
  type RelayGrant   struct { Addr string; Port uint16; Token string; ExpiresAt time.Time }
  type Options struct { Now func() time.Time; PairCodeTTL, HeartbeatTimeout time.Duration
                        MaxDevices, MaxFailPerIP int; FailWindow time.Duration; Rand io.Reader }
  func New(opts Options) (Registry, error)
  type Registry interface {
    Register(ctx context.Context, req RegisterRequest) (RegisterReply, error)
    Lookup(ctx context.Context, req LookupRequest) (LookupReply, error)
    Connect(ctx context.Context, sid SessionID, device DeviceID, remoteAddr string) error
    ExchangeCandidate(ctx context.Context, sid SessionID, c Candidate) error
    Relay(ctx context.Context, sid SessionID) (RelayGrant, error)
    Heartbeat(ctx context.Context, id DeviceID) error
    Sweep(ctx context.Context) int            // 返回被清理设备数
    Close() error }
  type Error struct { Code protocol.ErrorCode; Msg string; RetryAfter time.Duration }  // 实现 error
  func (e *Error) Is(target error) bool        // 供 errors.Is 匹配错误码
  // wire
  type Conn interface { ReadMessage() ([]byte, error); WriteMessage([]byte) error; Close() error }
  func NewNDJSON(rwc io.ReadWriteCloser) Conn
  func NewWebSocketServer(rwc io.ReadWriteCloser, cfg WSOptions) (Conn, error)  // RFC6455 握手 + 帧编解码
  ```
- **必测用例**：配对码 6 位数字、10 分钟过期、**一次性**（第二次 Lookup 返回 `PAIR_CODE_INVALID`）、限流后 `RATE_LIMITED`；设备重复注册覆盖不解绑会话；心跳超时被 Sweep 清理并产生 `DEVICE_OFFLINE`；候选交换双向；并发 100 goroutine 注册 race-free；WS 帧：单帧/分片/掩码客户端帧/超长帧拒绝/ping-pong。
- **依赖**：A4（`internal/protocol` 生成物）
- **验收**：`cd server/signaling && go test ./... -count=1 -race -cover`；`internal/registry` 覆盖率 ≥75%，`wire` ≥80%。

### B6 两个薄壳 main + signtool + 双进程本地联调
- **目标**：Windows/Linux 各一个 main（逻辑全在 internal/app），并能在本机双进程跑通 register→lookup→connect→candidate→heartbeat→bye。
- **涉及文件**：
  `server/signaling/internal/app/{server.go,server_test.go}`（`func Run(ctx context.Context, cfg Config) error`；`Config{Listen,HookAddr,LogLevel,Options registry.Options}`）、
  `server/signaling/cmd/signaling-windows/main.go`、`server/signaling/cmd/signaling-linux/main.go`（各 ≤40 行：flag 解析 + `app.Run` + 信号退出）、
  `server/signaling/cmd/signtool/main.go`（子命令 `register|lookup|connect|candidate|ping|bye`，NDJSON 输出供脚本断言）、
  `server/signaling/test/e2e/e2e_test.go`（`net.Listen("tcp","127.0.0.1:0")` 起 server + 两个 client goroutine）、`tools/test/smoke-signaling.sh`、`reports/stage-b-signaling.md`
- **依赖**：B5
- **验收**：`go build ./... && GOOS=linux GOARCH=amd64 go build ./cmd/signaling-linux`（交叉编译证明薄壳无平台依赖）；`go test ./test/e2e -count=1 -race`；`bash tools/test/smoke-signaling.sh` 退出 0 且日志含 `lookup_ok` `heartbeat_timeout_cleaned`。

## 3. Stage C — 设备侧验证（**BLOCKED：本机不可执行**）

> 本机无 GPU / 无 WGC / 无 SolidWorks / 无 dummy plug / 无 MSVC+Windows SDK / 无 Linux。只交付「可执行清单 + 脚本骨架 + 报告模板」，**脚本不得被 CI 执行**，全部产物目录名带 `_BLOCKED` 标记的 README 首行声明。

### C1 G-CAD-0 三条捕获路径可见性验证（BLOCKED）
- **涉及文件**：`tests/hil/gcad0/README.md`（前置条件/环境矩阵/Session 0 与 RDP 排除步骤）、`tests/hil/gcad0/capture_matrix.md`（3 路径 × {SolidWorks 视口/装配/工程图/RealView/全屏/4K/双显卡、微信、Chrome、Office、视频} 勾选表）、`tests/hil/gcad0/ssim_compare.py`（**可在本机跑**：纯 stdlib+无 PIL 的 PGMyuv 比较不可行 → 改为只解析 32 位 BMP/原始 YUV 二进制做非黑像素比与 SSIM，需人工提供截图）、`tests/hil/gcad0/probe_skeleton.cpp`（WGC/DXGI 探针骨架，**需 MSVC 才能编译**，文件头写 `BLOCKED`）、`tools/hil/collect_env.ps1`（Windows 环境采集）、`reports/TEMPLATE-stage-c-gcad0.md`
- **依赖**：B2、B3（回退策略参数需先有实现）；**门槛**：G0
- **验收（本机）**：`python tests/hil/gcad0/ssim_compare.py --selftest` 通过（用合成 BMP 自测算法）；清单项完整覆盖 checklist B 节。**真实验收需工作站**：`BLOCKED`。

### C2 G-Screen-0 黑屏/无头/锁屏清单（BLOCKED）
- **涉及文件**：`tests/hil/gscreen0/README.md`、`tests/hil/gscreen0/lock_matrix.md`（显示器关闭/息屏/dummy plug/无头/Win+L/RDP 会话/Session 0 七场景 × 期望行为）、`tools/hil/power_request_check.ps1`（检查 `ES_DISPLAY_REQUIRED/ES_SYSTEM_REQUIRED` 或 `PowerCreateRequest` 是否生效）、`reports/TEMPLATE-stage-c-gscreen0.md`
- **依赖**：B4（`peer_locked/peer_headless` 标志语义）
- **验收（本机）**：清单与 B4 标志位一一对应，无悬空场景。真实执行 `BLOCKED`。

### C3 直连 + 输入 30 分钟长稳方案（BLOCKED）
- **涉及文件**：`tests/hil/longrun/README.md`（30min/8h 步骤、指标采集口径）、`tests/hil/longrun/log_schema.md`（`ts,event,fps,rtt_ms,frame_gap_p95,ladder_level,misses` NDJSON 字段）、`tools/hil/longrun_summary.py`（**可在本机跑**：解析长稳日志 → 出 p95/掉帧/回退次数报告）、`reports/TEMPLATE-stage-c-longrun.md`
- **依赖**：B6；真实链路需 P1 传输层 + 平台媒体实现
- **验收（本机）**：`python tools/hil/longrun_summary.py tests/hil/longrun/sample.log.sample` 输出 markdown 表。真实 30 分钟执行 `BLOCKED`。

## 4. 文件级清单表（路径 | 层 | 生成物 | 阶段）

| 路径 | 层 | 生成 | 阶段 |
|---|---|---|---|
| `README.md` `.gitignore` `.editorconfig` `docs/contracts.md` | meta | 否 | A1 |
| `protocol/schema/protocol.toml` `errors.toml` `protocol/profiles.toml` `protocol/README.md` | 协议事实源 | 否 | A2 |
| `protocol/codegen/{gen,model,emit_go,emit_cpp,emit_dart,emit_profiles}.py` `README.md` | 工具 | 否 | A3 |
| `protocol/gen/manifest.json` `server/signaling/go.mod` | 协议/Go | manifest 是 | A4 |
| `server/signaling/internal/protocol/{messages,errors,consts,enums}_gen.go` | 协议(Go) | **是** | A4 |
| `native/common/include/nycdesk/{protocol_gen,errors_gen,profiles_gen}.hpp` | 协议(C++) | **是** | A4 |
| `apps/desktop_ui/lib/protocol/gen/{messages,errors,profiles}_gen.dart` | 协议(Dart) | **是** | A4 |
| `tools/ci/{runall,dupcheck,boundary_check,contract_check,metrics}.py` `rules.toml` `tools/test/ci_selftest.sh` | CI | 否 | A5 |
| `tests/fixtures/violations/*` | 测试 | 否 | A5 |
| `native/CMakeLists.txt` `native/common/CMakeLists.txt` | 构建 | 否 | B1 |
| `native/common/include/nycdesk/common/{types,status,bytes,clock}.hpp` `native/common/src/clock.cpp` | common | 否 | B1 |
| `tests/native/{mini_test.hpp,run_tests.cpp,types_test.cpp}` | 测试 | 否 | B1 |
| `native/common/{include/nycdesk/common/black_frame.hpp,src/black_frame.cpp,capture_ladder.*}` | common | 否 | B2 |
| `native/common/{display_map.*,frame_assembler.*,session_state.*,profile_config.*}` `include/nycdesk/media/interfaces.hpp` | common/契约 | 否 | B3–B4 |
| `tests/native/{black_frame,capture_ladder,display_map,frame_assembler,session_state,profile_config}_test.cpp` | 测试 | 否 | B2–B4 |
| `server/signaling/internal/{wire,registry,app}/*.go` | 信令 | 否 | B5–B6 |
| `server/signaling/cmd/{signaling-windows,signaling-linux,signtool}/main.go` `test/e2e/e2e_test.go` `tools/test/smoke-signaling.sh` | 信令壳/测试 | 否 | B6 |
| `native/win_media/*` `native/linux_media/*` | 平台 | 否 | **BLOCKED（C）** |
| `tests/hil/gcad0/*` `tests/hil/gscreen0/*` `tests/hil/longrun/*` `tools/hil/*` | HIL | 否 | C |

## 5. 关键接口契约（冻结面）

- **C++**：`MediaEngine` / `CaptureBackend` / `InputBackend` / `CreateMediaEngine()`（B4，`native/common/include/nycdesk/media/interfaces.hpp`）；平台层禁止绕过，Dart↔原生 IPC（P1）不得读 `MediaEngine` 内部状态。
- **Go**：`registry.Registry` + `wire.Conn`（B5）；薄壳 main 只调 `app.Run`，不得出现业务判断。
- **协议**：顶层 `[meta]/[constants]/[enums]/[session.*]/[signaling.*]/[media.header]`（`protocol/schema/protocol.toml`）+ `errors.toml` + `profiles.toml`；三语言生成物符号名由契约测试断言。
- 完整签名见 §1 A2–A4 与 §2 B2–B5 代码块，即 P0 契约 v1 冻结版本。

## 6. 依赖顺序图

```mermaid
graph LR
  A1-->A2-->A3-->A4-->A5
  A4-->B1
  A1-->A5
  B1-->B2-->B3-->B4
  B2-->B4
  A4-->B5-->B6
  B2-->C1
  B3-->C1
  B4-->C2
  B6-->C3
  B1-->B4
```
缩进等价：`A1 → A2 → A3 → A4 → {A5, B1, B5}`；`B1 → B2 → B3 → B4`；`B5 → B6`；`B2,B3 → C1`；`B4 → C2`；`B6 → C3`。

## 7. 测试策略与报告

| 阶段 | 命令 | 通过标准 | 产出报告 |
|---|---|---|---|
| A | `python protocol/codegen/gen.py --check`；`cd server/signaling && go vet ./...` | exit 0 零漂移；vet 无输出 | — |
| A | `python tools/ci/runall.py` | dup/boundary/contract/metrics 全 PASS；dup ≤3%；平台 LOC ≤15000 | `reports/stage-a-gates.md`、`reports/stage-a-metrics.md` |
| A | `python tools/ci/runall.py --selftest` | 5/5 夹具 `DETECTED` | 同上（附夹具命中日志） |
| B | `cmake -S native -B build/native -G Ninja && cmake --build build/native && ctest --test-dir build/native --output-on-failure` | 全部用例集绿、0 skipped | `reports/stage-b-native.md`（附 ctest 输出 + 用例数） |
| B | `cd server/signaling && go test ./... -count=1 -race -cover` | 全绿；registry ≥75%、wire ≥80% | `reports/stage-b-signaling.md` |
| B | `GOOS=linux GOARCH=amd64 go build ./cmd/signaling-linux`；`bash tools/test/smoke-signaling.sh` | 生成 ELF；smoke exit 0 且含 `lookup_ok/heartbeat_timeout_cleaned` | `reports/stage-b-signaling.md` |
| C | `python tests/hil/gcad0/ssim_compare.py --selftest`、`python tools/hil/longrun_summary.py *.sample` | 算法自测通过、报告表生成 | `reports/stage-c-BLOCKED.md`（必须写「未执行硬件验证」） |

**门禁铁律**：A5 的 4 道门禁 + B 阶段全部测试，任何一条红则不得进入下一阶段；C 阶段脚本永不进 CI 自动执行。

## 8. 本机不可验证项与阻塞说明

| 项 | 原因 | 阻塞等级 | 解锁条件 |
|---|---|---|---|
| `native/win_media`（WGC/DXGI/NVENC/SendInput）编译 | 只有 MinGW-w64，无 MSVC + Windows SDK 10；WGC 需 C++/WinRT | **BLOCKED** | 装 VS Build Tools + Windows SDK |
| `native/linux_media`（X11/VAAPI/XTest） | Windows 主机，无 X11 头/库 | **BLOCKED** | Linux 机器或 WSL2+虚拟机 |
| `apps/desktop_ui`、`apps/android` 编译与设备运行 | 无 Flutter/Dart；无 Android SDK | **BLOCKED** | 装 Flutter 3.x + Android SDK |
| G-CAD-0 三路径 × 应用矩阵可见性 | 无 GPU/WGC/SolidWorks/双显卡/4K | **BLOCKED（G0 生死门）** | 真实 SolidWorks 工作站 |
| G-Screen-0 显示器关闭/无头/dummy plug/锁屏 | 无 dummy plug、无 Win+L 交互会话环境 | **BLOCKED** | 物理工作站 + dummy plug |
| 30 分钟/8 小时长稳、输入无错位 | 依赖真实捕获+输入注入 | **BLOCKED** | P1 传输层 + 平台媒体实现就绪 |
| 硬件编码画质基线（Sunshine/Parsec 对照） | 需 GPU 与外部软件 | **BLOCKED** | 工作站安装对照软件 |
| TLS 1.3 / WSS 证书链、PAKE 实测 | 本阶段只做逻辑与帧编解码 | 延后（P1） | P1 传输层任务 |
| Dart 侧协议生成物正确性 | 不能编译，只能人工/文本断言 | 风险中 | `dart analyze` 在 P1 补 |

**关键风险**：①Stage A/B 全部通过 ≠ G0 通过，硬件阶段仍可能推翻捕获/回退参数（B2 的 `LadderPolicy` 必须参数化，已在接口中预留）；②Dart 生成物无编译校验，P1 首次 `pub get` 可能出现类型名冲突（A3 生成器需保证 Dart 类名不与 `dart:core` 冲突，如 `Error`→`ProtocolError`）；③自研 WS 与自研 codegen 是两处自研基础设施，需在 A5 就纳入门禁自测，否则后期返工成本高；④`go 1.22` 声明 + 本机 1.26.3 工具链，需在 CI 记录实际版本避免 `go.mod` 频繁漂移。
