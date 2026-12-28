import 'dart:async';
import 'dart:ui' as ui;

import 'package:flutter/foundation.dart';

import '../../native/desktop_native.dart';
import '../../native/ffi.dart';
import '../../native/ffi_error_map.dart';
import '../../native/frame_pull.dart';
import '../../native/relative_pointer.dart';
import '../../native/texture_registrar.dart';
import '../session/remote_cursor.dart';
import '../transfer/file_manager_ffi.dart' show FileManagerChannel;
import '../transfer/file_transfer_ffi.dart' show RemoteTransferChannel;
import 'pairing_gateway.dart';

/// 生产网关：把配对请求交给 `nycdesk_ffi.dll`，轮询既有会话线程的结束状态。
///
/// 为什么是轮询不是事件回调：`nycdesk_ffi.h` 的回调在原生会话线程触发，payload 只在
/// 回调期间有效；Dart 的 `NativeCallable.listener` 是异步派发，不能在回调后再读指针。
/// v1 的会话结果只有「结束/成功/错误码」三个标量，轮询 `session_running` + 错误码
/// 比跨线程回传更小、更不容易错。
class FfiPairingGateway implements PairingGateway, CursorSource {
  FfiPairingGateway({
    required this.native,
    this.textureRegistrar = const MethodChannelNativeTextureRegistrar(),
    this.textureWidth = 1280,
    this.textureHeight = 720,
    this.pollInterval = const Duration(milliseconds: 50),
    this.timeout = const Duration(seconds: 15),
    this.persistentSession = false,
    this.allowInsecurePlaintext = false,
    this.handshakeGrace = const Duration(milliseconds: 400),
    this.handshakeTimeout = const Duration(seconds: 12),
    this.statsPollInterval = const Duration(seconds: 1),
  });

  final DesktopNative native;

  /// 文件管理通道：老 DLL 没有那套导出时是 null（`FfiFileManager.supported` 为 false）。
  @override
  FileManagerChannel? get fileManagerChannel => native.fileManagerChannel;

  /// 跨机复制通道：只有 FFI 实现同时实现 [RemoteTransferChannel] 时才有；
  /// 测试替身与老 DLL 都拿不到（界面据此把跨机复制保持灰）。
  @override
  RemoteTransferChannel? get transferChannel =>
      native is RemoteTransferChannel ? native as RemoteTransferChannel : null;
  final NativeTextureRegistrar textureRegistrar;
  final int textureWidth;
  final int textureHeight;
  final Duration pollInterval;
  final Duration timeout;

  /// true：用可取消的常驻会话连接（nycdesk_connect_persistent）；false：既有
  /// 一轮握手 runner（nycdesk_connect_ex）。默认 false 保持既有行为与测试。
  final bool persistentSession;

  /// 是否允许在没有会话身份时**降级为明文**。默认 false = 拒绝（2026-12-01，NYCD-82）。
  ///
  /// 这个开关只能由显式的开发请求打开（`NYCDESK_ALLOW_PLAINTEXT=1`，见
  /// `trust/dev_trust.dart` 的 `allowInsecurePlaintext`）。以前这里没有开关：
  /// pin 为空就静默走明文，于是"端点配置里没填 session_pins"变成了"这场会话不加密"，
  /// 而用户看到的只是状态条上一行灰字。与 Android 的 `SessionTransport.Refused` 对齐之后，
  /// 没有 pin 就是失败，明文要另外要。
  final bool allowInsecurePlaintext;

  /// 老 DLL（没有 `nycdesk_session_established`）下等待早期错误的宽限期。
  ///
  /// 新 DLL 不再用它：见 [handshakeTimeout]。留着是为了兼容"只换 App 不换 DLL"。
  final Duration handshakeGrace;

  /// 握手判定的总时限（v1.13）：等"真的连上"或"真的失败"，两者都不来就判超时。
  ///
  /// 12s 是**界面等待**的上限，不是会话建立的预算：那四个窗口（打洞 / SRP / 会话 TLS /
  /// 对端首字节）由原生层从**一个**总预算派生（nycdesk/session/session_budget.hpp，
  /// 默认 15s → 打洞 5s / SRP 5s / 握手 5s / 等对端 10s）。
  /// **不能短于"一次 SRP + 一次握手"**（默认 10s）：短了就会把"配对失败"错判成"超时"，
  /// 那正是 COL-77 之前的形态（固定 400ms 宽限期，SRP 还没出结果就宣布成功）。
  /// 注意它没有和原生预算自动同步：调大 SessionBudget 时这里要跟着看（FFI 还没有导出
  /// 预算值，NYCD-250 报告里记为待办）。
  final Duration handshakeTimeout;

  /// 注入统计轮询间隔（Q1）。被控端本身按 1s/20 条节流推送，产品用 1s 足够；
  /// 测试注入更短的间隔以便确定性断言。
  final Duration statsPollInterval;

  /// 每次 pair/disconnect 递增；旧轮询用捕获值判断，避免超时重试后迟到的
  /// 旧 future 创建纹理或误报成功。
  int _attempt = 0;

  /// 已注册到引擎的纹理 id；disconnect 时先注销再释放 native 纹理。
  int? _engineTextureId;

  /// DLL 返回的纹理 token（重建引擎纹理时 register 需要它，token 本身不变）。
  int _lastTextureToken = 0;

  /// 帧率采样的分子/窗口起点（见 [_pollReceivedFps]）。
  int _framesSinceSample = 0;
  DateTime _fpsSampleStart = DateTime.now();

  /// 本次配对实际走上的传输方式与所用 pin（由拨号路径写入，供会话摘要如实显示）。
  SessionTransport _transport = SessionTransport.plaintext;
  String? _plaintextReasonText;
  String? _pinUsed;

  /// 本次握手观测到的对端 SPKI（v1.19 `nycdesk_peer_pin`）。空 pin 那条路靠它记身份。
  String? _observedPin;

  /// 注入统计轮询（Q1）。被控端本身按 1s/20 条节流推送，1s 拉一次刚好，
  /// 也不会因为「没有帧」而停更（画面卡住时用户更需要知道输入有没有被拦住）。
  Timer? _statsTimer;

  /// 帧就绪订阅：DLL 每写完一帧就通知引擎重绘该纹理。
  StreamSubscription<DesktopFrame>? _frameSubscription;
  StreamSubscription<DesktopFrameFailure>? _frameFailureSubscription;
  StreamSubscription<DesktopSessionEvent>? _sessionSubscription;

  /// 会话实时状态（远端帧尺寸 / 引擎纹理 id / 帧级失败）。
  final ValueNotifier<SessionLiveState> _live =
      ValueNotifier<SessionLiveState>(const SessionLiveState());

  /// Linux 的 CPU 帧拉取；null = 本次会话不走 CPU 路径（Windows / 老库 / 假后端）。
  FramePull? _cpuFrames;

  @override
  ValueListenable<SessionLiveState> get liveState => _live;

  @override
  ValueListenable<ui.Image?>? get cpuFrames => _cpuFrames?.frames;

  // ---- 光标通道（schema_rev 26）：两条转发 ----
  //
  // 会话页每 16 ms 轮询一次，所以这两条必须是**最便宜的**调用：快照是一次结构体读，
  // 位图只在 shape_id 变化时被调用（页面自己按 shape_id 缓存）。
  @override
  CursorSnapshot? get cursorSnapshot => native.cursorSnapshot;

  @override
  Uint8List? cursorPixels(int length) => native.cursorPixels(length);

  @override
  RelativePointerTransport? get relativePointer => NativeRelativePointer(native);

  /// 已知的真实帧尺寸；null = 还没收到帧。与纹理尺寸分开记：两者的差值就必须触发重建。
  int? _frameWidth;
  int? _frameHeight;

  /// 纹理尺寸变化是串行的：重建期间再来的帧只记最新一次，避免并发 unregister/register。
  bool _resizing = false;
  ({int width, int height})? _pendingResize;

  @override
  Future<PairingResult> pair(PairingRequest request) async {
    final int attempt = ++_attempt;
    // 传输方式必须**先判定再拨号**：连上了再补一句"其实是明文"就是本条任务明令禁止的状态。
    final ({String wire, String text})? blocked = _blockedReason(request);
    final _StartOutcome start;
    if (blocked == null) {
      start = await _startTls(request, attempt);
    } else if (allowInsecurePlaintext) {
      // 唯一的明文入口，且必须刺眼：日志里没有这行就不该有明文会话。
      debugPrint('!!!! [nycdesk] 会话通道降级为明文（NYCDESK_ALLOW_PLAINTEXT=1 显式请求）：'
          '${blocked.text}');
      start = await _startPlaintext(request, attempt, blocked.text);
    } else {
      // 默认拒绝。"没有身份"绝不能自己变成"那就明文吧"——那是 Android 侧早已改掉的病。
      debugPrint('[nycdesk] 拒绝建立会话：${blocked.text}');
      return PairingFailure(blocked.wire);
    }
    switch (start) {
      case _StartCancelled():
        return const PairingCancelled();
      case _StartFailed(wire: final String wire, detail: final String? detail):
        // 失败也带上"对面实际是谁"：错 pin / 换了证书时，那是用户唯一能照着改的值。
        return PairingFailure(wire, peerPin: native.peerPin, detail: detail);
      case _StartOk():
        break;
    }
    return _finish(request, attempt, null);
  }

  /// 经信令服务器连接（v1.21，NYCD-178）：先 lookup 配对码，再连被控端。
  ///
  /// 与 [pair] 的关系是「地址从哪来」不同，从握手上报之后两条路完全一样，
  /// 所以统一的收尾在 [_finish] 里 —— 两份各写一遍的下场是信令那条忘了建纹理。
  @override
  bool get signalingCapable => native.supportsSignalingConnect;

  @override
  Future<PairingResult> pairViaSignaling(SignalingPairingRequest request) async {
    if (!native.supportsSignalingConnect) {
      return const PairingFailure(kSignalingUnsupportedWire);
    }
    if (request.serverPin.isEmpty) {
      // 没有服务端身份就不连：不校验服务端的"信令"等于让任何人都能告诉你被控端在哪，
      // 而用户看到的是一个绿色的"已连接"。
      return const PairingFailure(kSessionPinMissingWire,
          detail: '本端没有信令服务器的身份（pin）：没有可用的签名 manifest，'
              '无法校验服务器证书，已拒绝连接（不会退回不校验）');
    }
    final int attempt = ++_attempt;
    _observedPin = null;
    _pinUsed = null;
    final int rc = native.connectViaSignaling(
      serverHost: request.serverHost,
      serverPort: request.serverPort,
      code: request.code,
      serverSpkiPin: request.serverPin,
      timeoutMs: timeout.inMilliseconds,
    );
    if (rc == nycdeskErrUnsupported) {
      return const PairingFailure(kSignalingUnsupportedWire);
    }
    if (rc != nycdeskOk) {
      return PairingFailure(wireForFfiError(rc), detail: _nativeErrorDetail);
    }
    final _EarlyOutcome early = await _awaitHandshake(attempt);
    switch (early) {
      case _EarlyCancelled():
        return const PairingCancelled();
      case _EarlyError(code: final int code):
        // 先把会话线程收掉再报：否则它会带着"正在跑"的句柄留到下一次 pair。
        // 原生层的句子比 wire 码具体得多（"服务器证书与 pin 不匹配" vs "连接失败"）；
        // 必须在 disconnect 之前读，断开可能清掉 last_error。
        final String? detail = _nativeErrorDetail;
        native.disconnect();
        return PairingFailure(
          wireForFfiError(code),
          peerPin: native.peerPin,
          detail: detail,
        );
      case _EarlyNone():
        break;
    }
    final SignalingSnapshot? snapshot = native.signalingInfo;
    final String endpoint = native.signalingEndpoint;
    // 会话身份凭据来自 lookup：被控端登记时上报的会话证书 SPKI。有它 = 这次真的钉住了
    // 对面；没有 = 旧被控端没上报，身份由配对码承担（与直连的空 pin 同义）。
    final bool pinned = snapshot?.sessionPinFromLookup ?? false;
    _transport = pinned ? SessionTransport.tls : SessionTransport.tlsUnpinned;
    _observedPin = native.peerPin;
    _pinUsed = null;
    _plaintextReasonText = null;
    final PairingRequest target = endpoint.isEmpty
        ? PairingRequest(host: request.serverHost, port: request.serverPort, code: request.code)
        : _requestForEndpoint(endpoint, request.code);
    return _finish(
      target,
      attempt,
      SignalingInfo(
        server: native.signalingServer,
        endpoint: endpoint,
        serverPinVerified: snapshot?.serverPinVerified ?? false,
        lookupMs: snapshot?.lookupMs ?? 0,
        channel: snapshot?.channel ?? SignalChannelCode.unknown,
      ),
      pinSourceLabel: pinned ? '服务器下发（lookup）' : request.sessionPinSourceLabel,
    );
  }

  /// "host:port" → 会话摘要用的 [PairingRequest]。解析失败时退回服务器地址：
  /// 摘要只用于显示"这次连的是谁"，不值得因为它让一次已建立的会话失败。
  PairingRequest _requestForEndpoint(String endpoint, String code) {
    final int colon = endpoint.lastIndexOf(':');
    if (colon <= 0) {
      return PairingRequest(host: endpoint, port: 0, code: code);
    }
    final int? port = int.tryParse(endpoint.substring(colon + 1));
    if (port == null) {
      return PairingRequest(host: endpoint, port: 0, code: code);
    }
    return PairingRequest(host: endpoint.substring(0, colon), port: port, code: code);
  }

  /// 握手出结果之后的公共收尾：订阅生命周期、建纹理、注册引擎纹理、出摘要。
  Future<PairingResult> _finish(
    PairingRequest request,
    int attempt,
    SignalingInfo? signaling, {
    String? pinSourceLabel,
  }) async {
    if (attempt != _attempt) {
      return const PairingCancelled();
    }
    // 生命周期事件从会话线程起来的那一刻开始听：CONNECTED 可能比纹理更早到，而
    // broadcast 流在没有监听者时**直接丢弃**事件，所以订阅后先用快照补一次当前状态。
    _sessionSubscription?.cancel();
    _sessionSubscription = native.sessionEvents.listen(_onSessionEvent);
    _onSessionEvent(DesktopSessionEvent(running: native.sessionRunning));

    // Linux 没有共享纹理，视频走 CPU 拷帧；必须放在建纹理之前 —— Linux 的
    // texture_create 会失败，但 CPU 通道的成败与纹理无关。Windows 上这里恒为无操作，
    // 既有纹理路径一个字节都不变。
    _startCpuFrames();
    final int token = native.createTexture(
      width: textureWidth,
      height: textureHeight,
    );
    final bool hasTexture = token > 0;
    _lastTextureToken = hasTexture ? token : 0;

    // 引擎注册：把 DLL 的共享 NT 句柄交给 windows/runner 打开为 D3D11 纹理，
    // 成功后 Texture(textureId:) 必须用引擎 id，而不是 DLL 的 token。
    int? engineId;
    if (hasTexture) {
      final int sharedHandle = native.textureSharedHandle;
      if (sharedHandle != 0) {
        engineId = await textureRegistrar.register(
          token: token,
          sharedHandle: sharedHandle,
          width: textureWidth,
          height: textureHeight,
        );
        if (engineId != null && engineId > 0) {
          native.setTextureEngineId(engineId);
          _engineTextureId = engineId;
          // 帧就绪 → 让 runner 调 MarkTextureFrameAvailable，并在帧尺寸变化时重建纹理。
          // 同一实例只有一个纹理，所以直接带上刚拿到的引擎 id（重建后会更新它）。
          _frameSubscription?.cancel();
          _frameSubscription = native.frameReadyEvents.listen(_onFrameReady);
          _startStatsPolling();
          _frameFailureSubscription?.cancel();
          _frameFailureSubscription = native.frameFailures.listen(_onFrameFailure);
        } else {
          engineId = null;
        }
      }
    }
    if (attempt != _attempt) {
      return const PairingCancelled();
    }
    final bool registered = engineId != null;
    return PairingSuccess(
      SessionSummary(
        host: request.host,
        port: request.port,
        deviceName: '原生会话（FFI v1）',
        // 传输方式由真正拨号的那一层写进来，不是在这里猜。
        transport: _transport,
        plaintextReason: _plaintextReasonText,
        pinSourceLabel:
            _transport == SessionTransport.plaintext ? null : (pinSourceLabel ?? request.sessionPinSourceLabel),
        pinUsed: _pinUsed,
        peerPin: _observedPin,
        nativeBacked: true,
        textureId: registered ? engineId : (hasTexture ? token : null),
        textureSharedHandle: hasTexture ? native.textureSharedHandle : 0,
        textureRegistered: registered,
        sessionRunning: native.sessionRunning,
        persistent: persistentSession,
        // 已知真实帧尺寸就用它；还没收到帧时退回纹理尺寸（比例可能是猜的，
        // 收到首帧后 _onFrameReady 会立刻用真实尺寸覆盖并重建纹理）。
        remoteWidth: _frameWidth ?? (hasTexture ? textureWidth : null),
        remoteHeight: _frameHeight ?? (hasTexture ? textureHeight : null),
        signaling: signaling,
      ),
    );
  }

  /// 起 CPU 帧拉取（仅 Linux，且库确有 `nycdesk_frame_copy`）。
  ///
  /// 建不起来就保持 null：会话页回落到原占位，不伪造画面。同时复用帧就绪事件流
  /// 只为拿到真实分辨率（letterbox 与点击落点都按它算）；Linux 上没有引擎纹理，
  /// `_resizeToFrame` 会自己空转，不会去动不存在的共享句柄。
  void _startCpuFrames() {
    _cpuFrames?.dispose();
    _cpuFrames = null;
    final DesktopNative backend = native;
    if (backend is! FfiDesktopNative) {
      return; // 假后端（测试/预览）没有原生实例指针
    }
    final FramePull? pull = backend.createCpuFramePull();
    if (pull == null) {
      return;
    }
    _cpuFrames = pull;
    _frameSubscription?.cancel();
    _frameSubscription = native.frameReadyEvents.listen(_onFrameReady);
    _frameFailureSubscription?.cancel();
    _frameFailureSubscription = native.frameFailures.listen(_onFrameFailure);
    pull.start();
  }

  /// 不能走 TLS 的原因；null = 可以（也应该）走 TLS。
  ///
  /// 返回 wire 与文案两件东西：wire 决定界面显示哪句固定文案（`pairingErrorMessage`），
  /// 文案进日志。两者分开是因为用户看到的那句话要与 Android 的 `Refused` 同口径，
  /// 而日志要能回答"到底是 DLL 太老还是配置里没 pin"。
  ({String wire, String text})? _blockedReason(PairingRequest request) {
    if (!native.supportsSessionTls) {
      return (
        wire: kSessionTlsUnsupportedWire,
        text: '本机 nycdesk_ffi.dll 没有会话通道 TLS 导出（早于 v1.9），无法校验对端身份',
      );
    }
    if (request.sessionPins.isEmpty && request.code.isEmpty) {
      // 空 pin 本身不再是拒绝理由（v1.19）：那种会话的身份由配对码（SRP-6a）承担。
      // 但**认证不能两头都空** —— 既没有 pin 也没有码的 TLS 只挡窃听、挡不住冒充。
      // 仍然不拿信令的 pins 顶替：那是另一张证书，用它会连"校验了身份"都是假的。
      return (
        wire: kSessionPinMissingWire,
        text: '本端既没有该设备的会话 pin/证书（端点配置 session_pins 为空），也没有配对码：'
            '认证不能两头都空',
      );
    }
    return null;
  }

  /// 原生层给的具体原因；空串按「没有」处理（界面会退回 wire 的固定文案）。
  String? get _nativeErrorDetail {
    final String detail = native.lastError;
    return detail.isEmpty ? null : detail;
  }

  /// 拨号 + 等早期失败。多 pin（轮换期 1..4 条）逐条试：pin 不符换下一条，
  /// 其余错误直接失败——把"换了证书但配置里还有旧 pin"这种正常轮换当成硬故障会误伤。
  Future<_StartOutcome> _startTls(PairingRequest request, int attempt) async {
    _observedPin = null;
    _pinUsed = null;
    // 空 pin 也是一条要试的"pin"：v1.19 起它表示"不钉身份，身份交给配对码"。
    // 写成 [''] 而不是给两套分支，是为了让"连一次、看结果"的逻辑只有一份。
    final List<String> pins = request.sessionPins.isEmpty ? const <String>[''] : request.sessionPins;
    String? lastWire;
    String? lastDetail;
    for (final String pin in pins) {
      final int rc = persistentSession
          ? native.connectPersistentTls(
              host: request.host,
              port: request.port,
              code: request.code,
              peerSpkiPin: pin,
              timeoutMs: timeout.inMilliseconds,
            )
          : native.connectTls(
              host: request.host,
              port: request.port,
              code: request.code,
              peerSpkiPin: pin,
              timeoutMs: timeout.inMilliseconds,
            );
      if (rc == nycdeskErrUnsupported) {
        // 上面已按 supportsSessionTls 判过；半新不旧的 DLL 也绝不静默退回明文。
        return _StartFailed(wireForFfiError(rc), detail: _nativeErrorDetail);
      }
      if (rc != nycdeskOk) {
        return _StartFailed(wireForFfiError(rc), detail: _nativeErrorDetail);
      }
      final _EarlyOutcome early = await _awaitHandshake(attempt);
      switch (early) {
        case _EarlyCancelled():
          return const _StartCancelled();
        case _EarlyError(code: final int code):
          // 原生层的句子比 wire 码具体得多；必须在 disconnect 之前读（断开可能清掉它）。
          final String? detail = _nativeErrorDetail;
          native.disconnect();
          if (code == nycdeskErrTlsPinMismatch) {
            lastWire = wireForFfiError(code);
            lastDetail = detail;
            continue; // 试下一条 pin
          }
          return _StartFailed(wireForFfiError(code), detail: detail);
        case _EarlyNone():
          final String? observed = native.peerPin;
          if (pin.isEmpty) {
            // 没有 pin：身份证据只剩钩子给出的对端指纹。拿不到就不许把它当"连上了"——
            // 加密但没有任何身份判据的会话，比明文更危险，因为它看起来是安全的。
            if (observed == null || observed.isEmpty) {
              native.disconnect();
              return const _StartFailed(kSessionPeerPinMissingWire);
            }
            _transport = SessionTransport.tlsUnpinned;
          } else {
            // 有 pin：那条 pin 就是身份，钩子给出的只是"对面确实出示了它"的同一份证据。
            _transport = SessionTransport.tls;
            _pinUsed = pin;
          }
          _observedPin = observed;
          _plaintextReasonText = null;
          return const _StartOk();
      }
    }
    return _StartFailed(
      lastWire ?? wireForFfiError(nycdeskErrTlsPinMismatch),
      detail: lastDetail,
    );
  }

  /// 显式明文路径。只有 [allowInsecurePlaintext] 打开时才会走到这里，
  /// 而且必须把原因带进会话摘要与日志（界面上那一行"明文（未加密）"就是它）。
  Future<_StartOutcome> _startPlaintext(
      PairingRequest request, int attempt, String reason) async {
    int rc;
    if (persistentSession) {
      rc = native.connectPersistent(
        host: request.host,
        port: request.port,
        code: request.code,
        timeoutMs: timeout.inMilliseconds,
      );
      if (rc == nycdeskErrUnsupported) {
        // 老 DLL：退回一轮会话，不伪造常驻能力。
        rc = native.connect(
          host: request.host,
          port: request.port,
          code: request.code,
        );
      }
    } else {
      rc = native.connect(
        host: request.host,
        port: request.port,
        code: request.code,
      );
    }
    if (rc != nycdeskOk) {
      return _StartFailed(wireForFfiError(rc), detail: _nativeErrorDetail);
    }
    final _EarlyOutcome early = await _awaitHandshake(attempt);
    switch (early) {
      case _EarlyCancelled():
        return const _StartCancelled();
      case _EarlyError(code: final int code):
        // 握手没成：先把会话线程收掉，否则它会带着一个"正在跑"的句柄留到下一次 pair。
        final String? detail = _nativeErrorDetail;
        native.disconnect();
        return _StartFailed(wireForFfiError(code), detail: detail);
      case _EarlyNone():
        _transport = SessionTransport.plaintext;
        _pinUsed = null;
        _plaintextReasonText = reason;
        return const _StartOk();
    }
  }

  /// 等握手的**结果**：连上（established）或失败（错误码），两者都不来就等到
  /// [handshakeTimeout] 再判超时。
  ///
  /// 为什么要等到结果（COL-77）：`pair()` 一旦返回成功，状态条就写「已连接」。
  /// 旧实现只在 400ms 宽限期里看一眼错误码——而 SRP 要 10s 才出结论，于是配对码
  /// 错了也先显示「已连接」，失败只落在日志里。这里改成：**没有结果就不算连上**。
  Future<_EarlyOutcome> _awaitHandshake(int attempt) async {
    final DateTime started = DateTime.now();
    final DateTime deadline = started.add(handshakeTimeout);
    while (DateTime.now().isBefore(deadline)) {
      if (attempt != _attempt) {
        return const _EarlyCancelled();
      }
      final int early = native.lastErrorCode;
      if (early != 0) {
        return _EarlyError(early);
      }
      final bool? established = native.sessionEstablished;
      if (established == true) {
        return const _EarlyNone();
      }
      if (established == null) {
        // 老 DLL 没有这条导出：退回旧判据。一次性会话等整轮跑完；常驻会话只能按
        // 宽限期假设成功，并把这件事写进日志（否则"已连接但实际没连上"无从追）。
        if (!persistentSession && !native.sessionRunning) {
          final int stopped = native.lastErrorCode;
          return stopped == 0 ? const _EarlyNone() : _EarlyError(stopped);
        }
        if (persistentSession && DateTime.now().difference(started) >= handshakeGrace) {
          debugPrint('[nycdesk] 本机 DLL 没有 nycdesk_session_established，'
              '按 ${handshakeGrace.inMilliseconds}ms 宽限期假定会话已建立');
          return const _EarlyNone();
        }
      }
      await Future<void>.delayed(pollInterval);
    }
    if (attempt != _attempt) {
      return const _EarlyCancelled();
    }
    final int error = native.lastErrorCode;
    if (error != 0) {
      return _EarlyError(error);
    }
    // 到点还没结果 = 这次握手不会有了。把会话线程收掉再报超时，否则它会带着一个
    // "正在跑"的句柄留到下一次 pair（那时用户会看到上一条会话的残留状态）。
    //
    // 一行里必须能分开三段（2026-12-05 现场只有一句「12000ms 没结果」，查不出卡在哪）：
    //   * 对端证书都没拿到 → TCP/TLS 没完成，或者**拨的不是 NYCDesk 主机**（例如把信令
    //     服务器当成了对端地址：TLS 照样通，会话协议永远没有回应）；
    //   * 拿到了证书 → TLS 已通，卡在会话握手（SRP/首条会话消息）。
    debugPrint('[nycdesk] 握手在 ${handshakeTimeout.inMilliseconds}ms 内没有结果，按超时处理'
        '（${_stallPhase()}）');
    native.disconnect();
    return const _EarlyError(nycdeskErrTimeout);
  }

  /// 超时那一刻卡在哪一段（只看 DLL 已经告诉我们的事实，不猜）。
  String _stallPhase() {
    final String? pin = native.peerPin;
    if (pin != null && pin.isNotEmpty) {
      return 'TLS 已通（对端出示 ${pin.substring(0, pin.length < 12 ? pin.length : 12)}…）、'
          '会话握手没有回应';
    }
    return 'TLS 未完成或对端不是 NYCDesk 主机（没有拿到对端证书）';
  }

  /// 起注入统计轮询；已有轮询先停掉（重连后不要留两个）。
  void _startStatsPolling() {
    _statsTimer?.cancel();
    _pollInputStats();
    _statsTimer = Timer.periodic(
      statsPollInterval,
      (Timer _) => _pollInputStats(),
    );
  }

  /// 拉一次快照，只有数字变了才通知（否则每秒都会重建整块状态条）。
  void _pollInputStats() {
    _pollReceivedFps();
    _pollDisplays();
    final InputStatsSnapshot? stats = native.inputStats;
    if (stats == null) {
      return; // 老 DLL 没有这条导出：状态条按「暂无数据」显示
    }
    if (stats.rejected == _live.value.inputRejected &&
        stats.deliveryErrors == _live.value.inputDeliveryErrors &&
        stats.rttMs == _live.value.inputRttMs) {
      return;
    }
    _live.value = _live.value.copyWith(
      inputRejected: stats.rejected,
      inputDeliveryErrors: stats.deliveryErrors,
      inputRttMs: stats.rttMs,
    );
  }

  /// 把"自上次采样以来收到的帧数"折算成本端接收帧率。
  ///
  /// 为什么在被控端不报帧率时也要算：**用户看到的是本端收到的帧**，链路丢帧、
  /// 解码失败都会让它低于被控端编码的帧率；报编码帧率等于告诉用户一个他没看到的数。
  /// 窗口不到 500ms 就先不算（采样太短会把抖动放大成 60→0 的跳变）。
  void _pollReceivedFps() {
    final DateTime now = DateTime.now();
    final int elapsedMs = now.difference(_fpsSampleStart).inMilliseconds;
    if (elapsedMs < 500) {
      return;
    }
    final int fps = ((_framesSinceSample * 1000) / elapsedMs).round();
    _framesSinceSample = 0;
    _fpsSampleStart = now;
    if (fps != _live.value.receivedFps) {
      _live.value = _live.value.copyWith(receivedFps: fps);
    }
  }

  /// 拉一次屏表（schema_rev 10）。屏表只在会话建立后由被控端的 START 送一次，
  /// 所以「有变化才通知」实际只在第一拍真的生效 —— 其余时间是一次比较 + 一次 FFI 调用。
  ///
  /// 为什么不额外起一个定时器：它与注入统计同频就够（屏表几乎不变），
  /// 多一个定时器只是多一处要在断开时记得关的东西。
  void _pollDisplays() {
    final List<RemoteDisplay>? current = native.displays;
    if (current == null) {
      return; // 老 DLL 没有这条导出：界面按「拿不到屏表」处理，不给选择入口
    }
    if (_sameDisplays(current, _live.value.displays)) {
      return;
    }
    // 之前选中的副屏不在了（拔了/换了被控端）：如实回到主屏，而不是继续发一个
    // 已不存在的 id —— 那会让被控端每条输入都回退主屏并刷日志。
    final bool keepSelection =
        _live.value.selectedDisplayId == 0 ||
            current.any((RemoteDisplay d) => d.value == _live.value.selectedDisplayId);
    _live.value = _live.value.copyWith(
      displays: current,
      selectedDisplayId: keepSelection ? _live.value.selectedDisplayId : 0,
    );
  }

  static bool _sameDisplays(List<RemoteDisplay> left, List<RemoteDisplay> right) {
    if (left.length != right.length) {
      return false;
    }
    for (int index = 0; index < left.length; index++) {
      if (left[index] != right[index]) {
        return false;
      }
    }
    return true;
  }

  void _stopStatsPolling() {
    _statsTimer?.cancel();
    _statsTimer = null;
  }

  void _onFrameReady(DesktopFrame frame) {
    _framesSinceSample++;
    final int? engineId = _engineTextureId;
    if (engineId != null) {
      unawaited(textureRegistrar.markFrame(engineId));
    }
    if (frame.width <= 0 || frame.height <= 0) {
      return;
    }
    // 画面恢复了：先把失败提示清掉，再决定要不要重建纹理。
    if (_live.value.frameError != null) {
      _live.value = _live.value.copyWith(clearFrameError: true);
    }
    // schema_rev 7：被控端采集是否把光标画进了帧。每帧读一次快照（一次 FFI 调用，
    // 与下面的尺寸判断无关），变化才通知 —— 锁定态靠它决定藏不藏本地光标。
    final bool baked = native.frameStatus?.remoteCursorBaked ?? false;
    if (baked != _live.value.remoteCursorBaked) {
      _live.value = _live.value.copyWith(remoteCursorBaked: baked);
    }
    if (frame.width == _frameWidth && frame.height == _frameHeight) {
      return;
    }
    _frameWidth = frame.width;
    _frameHeight = frame.height;
    if (_cpuFrames != null && _engineTextureId == null) {
      // CPU 上屏（Linux）没有引擎纹理要重建，但比例必须跟着真实帧走：
      // 否则 letterbox 与点击落点会一直按配对时的猜测尺寸算。
      _live.value = _live.value.copyWith(
        remoteWidth: frame.width,
        remoteHeight: frame.height,
      );
      return;
    }
    unawaited(_resizeToFrame(frame.width, frame.height));
  }

  /// 远端断开 / 握手失败：把「会话还在不在、为什么不在」写进 live 状态。
  ///
  /// 这两件事以前都没有出口 —— 界面读的是配对时拍的 SessionSummary 快照，
  /// 于是远端掉了以后状态条还写着「会话进行中」，输入也照样往一个已经关掉的通道里发。
  void _onSessionEvent(DesktopSessionEvent event) {
    // 原生失败序列是 FAILED（带原因）→ DISCONNECTED（message=null）：后者只是会话
    // 线程结束，不能把前一条失败原因洗掉——否则控制器看到 sessionError==null 会把
    // TLS_PIN_MISMATCH/AUTH_FAILED 当成普通断线无限自动重连（NYCD-451 high）。
    // 只有成功连接（CONNECTED）或用户主动 disconnect（重置 live）才清失败原因。
    _live.value = _live.value.copyWith(
      sessionRunning: event.running,
      sessionError: event.message,
      clearSessionError: event.running,
    );
  }

  void _onFrameFailure(DesktopFrameFailure failure) {
    _live.value = _live.value.copyWith(frameError: failure.message);
  }

  /// 按真实帧尺寸重建纹理并重新注册引擎纹理。
  ///
  /// 顺序不能换：引擎纹理绑的是**共享句柄**，`resizeTexture` 会 CloseHandle 旧句柄，
  /// 所以必须先 unregister 再 resize 再 register（docs/desktop-ffi-v1.md §7）。
  /// 重建期间 DLL 侧仍在落帧；渲染器按「等比内缩」把帧放进旧尺寸纹理，画面不会断，
  /// 只是短暂有一点黑边 —— 这比丢掉这段时间的帧好。
  Future<void> _resizeToFrame(int width, int height) async {
    if (_engineTextureId == null) {
      return; // 没注册过引擎纹理：没有可失效的句柄，留着让外层按 token 降级显示
    }
    if (_resizing) {
      _pendingResize = (width: width, height: height);
      return;
    }
    _resizing = true;
    final int generation = _attempt;
    try {
      final int? oldEngineId = _engineTextureId;
      _engineTextureId = null;
      if (oldEngineId != null) {
        await textureRegistrar.unregister(oldEngineId);
      }
      if (generation != _attempt) {
        return;
      }
      final int rc = native.resizeTexture(width: width, height: height);
      if (rc != nycdeskOk) {
        _live.value = _live.value.copyWith(
          frameError: '远端画面无法显示：纹理重建失败（错误码 $rc）',
        );
        return;
      }
      final int sharedHandle = native.textureSharedHandle;
      final int? engineId = sharedHandle == 0
          ? null
          : await textureRegistrar.register(
              token: _lastTextureToken,
              sharedHandle: sharedHandle,
              width: width,
              height: height,
            );
      if (generation != _attempt) {
        return;
      }
      if (engineId != null && engineId > 0) {
        native.setTextureEngineId(engineId);
        _engineTextureId = engineId;
      }
      // 必须 copyWith：整体替换会把屏表、选中屏、会话存活状态一起清回默认值，
      // 而这条路径**每换一次分辨率就会走一遍** —— 于是多屏用户「看 A 屏点 B 屏」
      // 的选中态会在远端切一次分辨率后悄悄回到主屏。
      _live.value = _live.value.copyWith(
        textureId: engineId ?? _live.value.textureId,
        remoteWidth: width,
        remoteHeight: height,
      );
    } finally {
      _resizing = false;
      final ({int width, int height})? pending = _pendingResize;
      _pendingResize = null;
      if (pending != null && (pending.width != width || pending.height != height)) {
        unawaited(_resizeToFrame(pending.width, pending.height));
      }
    }
  }

  @override
  Future<void> disconnect() async {
    _attempt++;
    native.releaseAllInput();
    native.enableInput(false);
    native.disconnect();
    // 先停帧通知，避免对已释放纹理调用 markFrame。
    await _frameSubscription?.cancel();
    _frameSubscription = null;
    await _frameFailureSubscription?.cancel();
    _frameFailureSubscription = null;
    await _sessionSubscription?.cancel();
    _sessionSubscription = null;
    _stopStatsPolling();
    // CPU 帧拉取的 Timer 与图必须随会话一起结束：不解码到已断开的实例上，
    // 也不把一个 ui.Image 留在页面手里（RawImage 会继续画一张冻结的旧画面）。
    _cpuFrames?.dispose();
    _cpuFrames = null;
    _frameWidth = null;
    _frameHeight = null;
    _framesSinceSample = 0;
    _fpsSampleStart = DateTime.now();
    _live.value = const SessionLiveState();
    // 先注销引擎纹理，再让 DLL 关闭共享句柄，避免引擎仍持有失效 handle。
    final int? engineId = _engineTextureId;
    _engineTextureId = null;
    if (engineId != null) {
      await textureRegistrar.unregister(engineId);
    }
    native.releaseTexture();
  }

  @override
  void releaseInput() {
    native.releaseAllInput();
  }

  @override
  int sendInput(DesktopInputEvent event) => native.sendInput(event);

  @override
  int selectDisplay(int displayId) {
    final int code = native.selectDisplay(displayId);
    if (code != nycdeskOk) {
      return code; // 调用方（会话页）据此不改变界面上的选中态
    }
    // 乐观更新：DLL 已记录选择并排入切屏 START。真正的采集切换是被控端的事，
    // 失败时它会回 CAPTURE_FAILED（会话页不给假成功，也不需要等它落定才画选中态）。
    _live.value = _live.value.copyWith(selectedDisplayId: displayId);
    return code;
  }

  @override
  int sendText(String text, {int replaceLen = 0, int coveredKey = 0}) =>
      native.sendText(text, replaceLen: replaceLen, coveredKey: coveredKey);

  @override
  bool get supportsTextKeyDedup => native.supportsTextKeyDedup;
}

/// 拨号结果：成功 / 失败（带 wire 错误码）/ 被取消。
sealed class _StartOutcome {
  const _StartOutcome();
}

class _StartOk extends _StartOutcome {
  const _StartOk();
}

class _StartFailed extends _StartOutcome {
  const _StartFailed(this.wire, {this.detail});

  final String wire;

  /// 原生层给的具体原因（`nycdesk_last_error`）；null = 没有。
  final String? detail;
}

class _StartCancelled extends _StartOutcome {
  const _StartCancelled();
}

/// 会话启动后的早期状态。
sealed class _EarlyOutcome {
  const _EarlyOutcome();
}

class _EarlyNone extends _EarlyOutcome {
  const _EarlyNone();
}

class _EarlyError extends _EarlyOutcome {
  const _EarlyError(this.code);

  final int code;
}

class _EarlyCancelled extends _EarlyOutcome {
  const _EarlyCancelled();
}
