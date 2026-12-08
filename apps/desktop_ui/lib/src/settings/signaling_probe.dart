// 信令连通性自检：**只连不注册**。
//
// 为什么不用"起一次完整注册"来证明配置对：同一台机器的设备身份如果已经在线注册，
// 再注册一次会把那条在线注册顶掉——正在远控的用户会当场掉线。
// 用一个必然无效的配对码做一次 lookup，服务端回 `PAIR_CODE_INVALID` 就说明
// TLS 1.3 握手、服务端证书 pin 校验、协议往返三段全通，而且服务端什么都没改。
//
// 走 `nycdesk_client.exe` 而不是自己写 TLS：pin 校验的口径只该有一份，
// 客户端命令行已经把它验成了既有能力（`--via-signaling` + `--tls-pin`）。

import 'dart:async';
import 'dart:io';

import '../platform/executable_paths.dart';

/// 探针结果：`ok` 之外的三种失败各自说清是哪一段断的。
class SignalingProbeResult {
  const SignalingProbeResult({
    required this.ok,
    required this.summary,
    this.detail,
    this.duration,
  });

  final bool ok;

  /// 一句话结论（界面上就显示这一行）。
  final String summary;

  /// 原始输出尾巴，排查用；成功时保留服务端的业务错误码。
  final String? detail;

  final Duration? duration;
}

/// `nycdesk_client` 的候选路径（与宿主同一套三层规则）。
///
/// Linux 上的文件名没有 `.exe`，候选目录是系统目录而不是上一级——与宿主同一个口径，
/// 否则两件二进制会一个找得到、一个找不到。
List<String> signalingClientCandidates({
  required String appDirectory,
  Map<String, String>? environment,
  bool? isWindows,
}) {
  final bool windows = isWindows ?? Platform.isWindows;
  return executableCandidates(
    appDirectory: appDirectory,
    environment: environment,
    envVariable: 'NYCDESK_CLIENT_EXE',
    executable: executableNameFor('nycdesk_client', isWindows: windows),
    isWindows: windows,
  );
}

/// 用一个必然无效的码做 lookup：收到业务错误 = 链路通。
Future<SignalingProbeResult> probeSignaling({
  required String appDirectory,
  required String address,
  required String caPin,
  Duration timeout = const Duration(seconds: 12),
  Future<ProcessResult> Function(List<String> args, Duration timeout)? run,
  String? Function(List<String> candidates)? resolveExecutable,
}) async {
  final bool windows = Platform.isWindows;
  final String separator = pathSeparatorFor(windows);
  final String clientName = executableNameFor('nycdesk_client', isWindows: windows);
  final String? executable = resolveExecutable != null
      ? resolveExecutable(signalingClientCandidates(appDirectory: appDirectory))
      : resolveFirstExisting(
          <String>[
            ...signalingClientCandidates(appDirectory: appDirectory),
            if (windows) '$appDirectory${separator}bin$separator$clientName',
          ],
        );
  if (executable == null) {
    return SignalingProbeResult(
      ok: false,
      summary: '找不到 $clientName，无法自检（它和宿主一起随包分发）',
    );
  }
  final List<String> args = <String>[
    '--via-signaling',
    address,
    '--tls-pin',
    caPin,
    // 全 0 的码不可能存在：服务端只会回 PAIR_CODE_INVALID，不会建注册、不会发候选。
    '--code',
    '000000',
    '--timeout-ms',
    '${timeout.inMilliseconds}',
  ];
  final DateTime started = DateTime.now();
  ProcessResult result;
  try {
    result = run != null
        ? await run(args, timeout)
        : await Process.run(executable, args).timeout(timeout + const Duration(seconds: 3));
  } on Object catch (error) {
    return SignalingProbeResult(
      ok: false,
      summary: '信令不可达：$error',
      duration: DateTime.now().difference(started),
    );
  }
  final Duration elapsed = DateTime.now().difference(started);
  final String output = '${result.stdout}\n${result.stderr}'.trim();
  final String tail = output.length > 400 ? output.substring(output.length - 400) : output;

  if (output.contains('PAIR_CODE_INVALID')) {
    // 目标不是"连上了"，而是"服务端按协议回了我一句"——这才证明 pin 校验与协议都成立。
    return SignalingProbeResult(
      ok: true,
      summary: '信令可达：TLS 1.3 握手与证书 pin 校验通过，服务端按协议回了 PAIR_CODE_INVALID',
      detail: tail,
      duration: elapsed,
    );
  }
  if (output.contains('TLS_PIN_MISMATCH') || output.contains('TLS_CHAIN_INCOMPLETE')) {
    return SignalingProbeResult(
      ok: false,
      summary: '证书 pin 不匹配：signaling.json 的 ca_pin 不是这台服务器的证书 pin',
      detail: tail,
      duration: elapsed,
    );
  }
  final String errorLine = output
      .split('\n')
      .map((String line) => line.trim())
      .lastWhere((String line) => line.isNotEmpty, orElse: () => '');
  return SignalingProbeResult(
    ok: false,
    summary: '信令不可达：${errorLine.isEmpty ? '没有输出' : errorLine}',
    detail: tail,
    duration: elapsed,
  );
}
