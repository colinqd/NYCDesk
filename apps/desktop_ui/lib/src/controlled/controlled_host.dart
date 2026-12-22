// 被控端宿主进程：GUI 只负责「起 / 停 / 读信号」，注入能力留在宿主进程里。
//
// 为什么不在 FFI 里被控：`nycdesk_ffi.cpp` 的 `echo_only = true` 是刻意的 —— 桌面壳
// 作为**主控端**运行，绝不能往本机注入。被控走的是另一条显式路径：与 CLI
// `nycdesk_host.exe` 同一份 host_runner 的独立进程，输入后端只活在那个进程内，
// 进程结束＝注入能力随之消失。所以「断开」不是把 UI 改个状态，而是真的把它杀掉。

import 'dart:async';
import 'dart:convert';
import 'dart:io';

import 'package:crypto/crypto.dart' as crypto;
import 'package:flutter/foundation.dart' show debugPrint;

import '../connect/connect_string.dart' show ConnectInputError, normalizePairCode;
import '../connect/link_mode.dart' show LinkMode;
import '../connect/signaling_servers.dart';
import '../platform/executable_paths.dart';
import '../settings/desktop_settings.dart';
import '../settings/log_buffer.dart' show redactLogSecrets;
import 'adopted_host_log.dart' show hostLogDirectory;
import 'host_log_retention.dart' show pruneHostLogs;
import 'listen_port.dart' show effectiveListenPort;

/// 宿主报上来的信令链路状态（`signaling_state state=...`）。
///
/// 为什么要落到界面上：P0（2026-12-02）现场是「宿主在跑、在抓屏、在听端口，但信令上
/// 已经没有它」，而界面什么都不说 —— 用户只能靠重启撞运气。三个状态各自对应一句能
/// 照做的话：在线（主控端能找到我）/ 重连中（还没找到，正在自愈）/ 未启用（本来就没挂信令）。
enum ControlledSignalingLinkState {
  /// 已注册且心跳正常。
  online,

  /// 心跳失败，宿主正在退避重连并重新注册。
  reconnecting,

  /// 本次启动没有挂信令（直连模式）。
  disabled,

  /// 宿主已停止监护（断开被控时）。
  stopped,
}

/// 宿主 stdout 的一行里本层关心的信号；null 表示这一行与状态机无关。
class ControlledHostSignal {
  const ControlledHostSignal({
    this.port,
    this.spkiPin,
    this.srpOk = false,
    this.appliedInputs,
    this.sessionDone = false,
    this.framesPerSecond,
    this.kilobitsPerSecond,
    this.peerName,
    this.pairCode,
    this.signalingRegistered = false,
    this.signalingAddress,
    this.linkState,
    this.linkAttempt,
    this.linkNextInMs,
    this.linkReason,
    this.identityFirstCreated = false,
  });

  final int? port;
  final String? spkiPin;
  final bool srpOk;
  final int? appliedInputs;
  final bool sessionDone;

  /// `video_live` 心跳：这一秒的编码帧率 / 码率（被控端 GUI 显示，不参与任何判定）。
  final double? framesPerSecond;
  final double? kilobitsPerSecond;

  /// `srp_ok ... peer=`：对端自报的设备名（谁连着我）。空串/`null` 不报。
  final String? peerName;

  /// `pair_code=<码> ... signaling=<addr>:<port>`：走信令注册成功后宿主报回的码。
  /// 配对码由被控端本机设置并经服务器确认；界面必须显示**这一个**，
  /// 而不是界面上临时生成的值——两者不一致时主控端永远查不到被控端。
  final String? pairCode;

  /// 这一行是信令注册成功后的回报：只有它为真才算「在线」（能被远端通过信令找到）。
  final bool signalingRegistered;

  /// 宿主自报的**实际注册地址**（pair_code 行里的 signaling=host:port）。
  ///
  /// 为什么必须由宿主报：界面知道的是"这次我想让它挂哪台"，宿主知道的是"它真的挂上了哪台"。
  /// 自愈重启、接管来的宿主、旧壳起的宿主都可能与界面上选的那台不一致 —— 拿界面自己的
  /// 意图当事实，就会出现用户 2026-12-18 报的那一幕：宿主日志写着在线，界面却写「未启用」。
  final String? signalingAddress;

  /// `signaling_state state=...`：宿主自报的信令链路状态；null = 这一行不涉及它。
  final ControlledSignalingLinkState? linkState;

  /// 连续失败次数（界面上的「第 N 次」）。
  final int? linkAttempt;

  /// 宿主排定的下次重试等待（毫秒）。
  final int? linkNextInMs;

  /// 失败原因（宿主侧的 `Status` 名或服务端错误码），给排查用。
  final String? linkReason;

  /// `session_identity=stored created=1`：本次启动**首次**生成会话身份。
  /// 现有安装升级到持久身份后必然出现一次；界面必须明说"主控端要重新确认一次"，
  /// 否则用户会把手机上的「证书变了，已拒绝连接」读成被攻击。
  final bool identityFirstCreated;
}

/// 解析被控宿主的 stdout 行。
///
/// 宿主的人类可读行（`port=` / `session_tls=` / `srp_ok` / `input_stats`）与结构化行
/// （`log::Event` 的单行 JSON）是两种格式，这里都读：前者是协议化的启动横幅，
/// 后者是 `session.done` 的机器接口。解析失败返回 null，绝不猜。
ControlledHostSignal? parseControlledHostLine(String line) {
  final String text = line.trim();
  if (text.isEmpty) {
    return null;
  }
  if (text.startsWith('port=')) {
    return ControlledHostSignal(port: int.tryParse(text.substring(5).trim()));
  }
  if (text.startsWith('session_tls=on ')) {
    final String? pin = hostLineValue(text, 'spki_pin');
    return pin == null ? null : ControlledHostSignal(spkiPin: pin);
  }
  if (text.startsWith('session_identity=stored')) {
    // 只认宿主明确写出的 created=0/1；缺字段或别的值一律不当"首次"（误解比不显示更糟）。
    final String? created = hostLineValue(text, 'created');
    if (created != '0' && created != '1') {
      return null;
    }
    return ControlledHostSignal(identityFirstCreated: created == '1');
  }
  if (text.startsWith('pair_code=')) {
    final String? code = hostLineValue(text, 'pair_code');
    // 宿主输出的是规范化后的码：用连接页同一规则验证 6–64 位，不假定只能是数字。
    if (code == null) return null;
    // 遮罩值不是真值（人审 finding 2，NYCD-285）：日志里写的是 pair_code=******，它只说明
    // "这里原本是码"。放过去就会在页面上显示、甚至让人 copy 走一个假凭证。
    if (code.length >= 6 && code.split('').every((String ch) => ch == '*')) {
      return null;
    }
    try {
      if (normalizePairCode(code) != code) return null;
    } on ConnectInputError {
      return null;
    }
    // signaling=host:port 是宿主真的挂上去的那台；:0 / 空串 = 这次没挂信令。
    final String? reported = hostLineValue(text, 'signaling');
    final String? signalingAddress = (reported == null ||
            reported.isEmpty ||
            reported.startsWith(':') ||
            reported.endsWith(':0'))
        ? null
        : reported;
    return ControlledHostSignal(
      pairCode: code,
      signalingRegistered: signalingAddress != null,
      signalingAddress: signalingAddress,
    );
  }
  if (text.startsWith('signaling_state ')) {
    // 宿主自报的信令链路状态。**只认它自己说过的状态**：拼错的 state 返回 null，
    // 绝不按"看起来像掉线"推断 —— 界面显示错的在线状态比不显示更糟。
    final String? state = hostLineValue(text, 'state');
    ControlledSignalingLinkState? parsed;
    if (state == 'online') {
      parsed = ControlledSignalingLinkState.online;
    } else if (state == 'reconnecting') {
      parsed = ControlledSignalingLinkState.reconnecting;
    } else if (state == 'disabled') {
      parsed = ControlledSignalingLinkState.disabled;
    } else if (state == 'stopped') {
      parsed = ControlledSignalingLinkState.stopped;
    }
    if (parsed == null) {
      return null;
    }
    final String reason = hostLineValue(text, 'reason') ?? '';
    final String code = hostLineValue(text, 'code') ?? '';
    return ControlledHostSignal(
      linkState: parsed,
      linkAttempt: int.tryParse(hostLineValue(text, 'attempt') ?? ''),
      linkNextInMs: int.tryParse(hostLineValue(text, 'next_in_ms') ?? ''),
      linkReason: reason.isEmpty
          ? (code.isEmpty ? null : code)
          : (code.isEmpty ? reason : '$reason code=$code'),
    );
  }
  if (text.startsWith('srp_ok ')) {
    final String? peer = hostLineValue(text, 'peer');
    // `peer=null` 是宿主的缺省占位（对端没报设备名），当成"没报"而不是一个叫 null 的设备。
    return ControlledHostSignal(
      srpOk: true,
      peerName: (peer == null || peer == 'null' || peer.isEmpty) ? null : peer,
    );
  }
  if (text.startsWith('input_stats ')) {
    final String? applied = hostLineValue(text, 'applied');
    return applied == null
        ? null
        : ControlledHostSignal(appliedInputs: int.tryParse(applied));
  }
  if (text.startsWith('video_live ')) {
    // 每秒一行的心跳：「帧率 / 码率」只有宿主自己知道（编码器产出），
    // 界面拿不到就不该编一个出来。解析失败返回 null，不猜。
    final double? fps = double.tryParse(hostLineValue(text, 'fps') ?? '');
    final double? kbps = double.tryParse(hostLineValue(text, 'kbps') ?? '');
    if (fps == null && kbps == null) {
      return null;
    }
    return ControlledHostSignal(framesPerSecond: fps, kilobitsPerSecond: kbps);
  }
  if (text.startsWith('{')) {
    try {
      final Object? decoded = jsonDecode(text);
      if (decoded is Map<String, Object?> && decoded['event'] == 'session.done') {
        return const ControlledHostSignal(sessionDone: true);
      }
    } on FormatException {
      return null;
    }
  }
  return null;
}

/// 取 `key=value` 里的值（value 到下一个空格或行尾为止）。
///
/// 宿主的两类输出（启动横幅 `port=` / `spki_pin=`、身份诊断 `fingerprint=` / `device_id=`）
/// 都是这个形状；身份探针复用它，免得同一段解析写两遍、改一处漏一处。
String? hostLineValue(String line, String key) {
  final int at = line.indexOf('$key=');
  if (at < 0) {
    return null;
  }
  final int start = at + key.length + 1;
  final int end = line.indexOf(' ', start);
  final String value = end < 0 ? line.substring(start) : line.substring(start, end);
  return value.isEmpty ? null : value;
}

/// 被控宿主进程的最小面：起、读输出、退出码、杀。
abstract class ControlledHostProcess {
  Stream<String> get stdoutLines;
  Stream<String> get stderrLines;
  Future<int> get exitCode;

  /// 宿主这一轮的日志文件（stdout/stderr 逐行落盘）；null = 没有落盘（测试替身）。
  /// 界面的「打开日志」用它：被控端出问题时用户能自己把文件发过来，不必远程读内存。
  String? get logPath;

  /// 立刻终止（Windows 上是 TerminateProcess，不等对端断开）。
  void kill();
}

abstract class ControlledHostLauncher {
  /// 启动一个**只在本次授权内有效**的宿主；pairCode 是本地用户看到、口头转给主控端的 6–64 位码。
  ///
  /// [mode] 是用户在这一页选的连接方式：直连 = 只监听端口；信令 = 端口 + 注册到选中那台服务器。
  /// 它必须显式传给启动器（而不是让启动器自己去读某个全局状态）：`describe` 与 `start`
  /// 拿到的是同一个值，接管判定比较的参数摘要才不会与真正启动的那串分叉。
  Future<ControlledHostProcess> start({required String pairCode, required LinkMode mode});

  /// 这次授权**会**用哪份二进制、哪串参数。null = 说不上来（测试替身），此时一律不接管：
  /// 接管的前提是"在跑的那个与我要起的那个逐字节同源"，猜不得。
  HostLaunchDescriptor? describe({required String pairCode, required LinkMode mode}) => null;
}

/// 生命周期绑定的参数名：桌面壳把自己写进宿主的命令行。
///
/// 为什么需要它：Windows 上父子进程之间没有自动的生存期关系，`Process.start` 起来的
/// 宿主在壳退出（崩溃、被强杀、正常关闭）之后照样活着，占着生产档位的单实例锁。
/// 用户再打开桌面端只能看到"本机已有另一个被控端在运行"，而那个"另一个"没有窗口、
/// 也没有任何入口能停（2026-12-02 现场：PID 7856 在跑，桌面端没在跑）。
const String kHostParentPidFlag = '--parent-pid';

/// 从参数里剔掉**生命周期**参数（[kHostParentPidFlag] 及其值）。
///
/// 摘要只覆盖配置：壳每次启动自己那一头的 PID 都不同，留在摘要里会让"本版本、同配置"
/// 永远不成立，接管永远不可用。宿主侧同一段剔除见 native/host/main.cpp。
List<String> configurationArguments(List<String> arguments) {
  final List<String> filtered = <String>[];
  for (int index = 0; index < arguments.length; ++index) {
    if (arguments[index] == kHostParentPidFlag) {
      index++;  // 连带跳过它的值
      continue;
    }
    filtered.add(arguments[index]);
  }
  return filtered;
}

/// 一次授权会发起的宿主启动：可执行文件 + 参数。
///
/// 影子锁记录里存的是宿主**自己**读到的 argv 摘要；桌面壳必须用同一段规则
/// （0x1F 连接 + SHA-256）算出它会传的参数，才能判断"在跑的那个是不是本版本、同配置"。
class HostLaunchDescriptor {
  const HostLaunchDescriptor({
    required this.executable,
    required this.arguments,
  });

  final String executable;
  final List<String> arguments;

  /// 监听端口（从 `--listen` 参数里读；0/未知 = 无法接管）。
  int get listenPort {
    for (int index = 0; index + 1 < arguments.length; ++index) {
      if (arguments[index] != '--listen') {
        continue;
      }
      final String value = arguments[index + 1];
      final int colon = value.lastIndexOf(':');
      if (colon < 0) {
        return 0;
      }
      return int.tryParse(value.substring(colon + 1)) ?? 0;
    }
    return 0;
  }

  /// 与 native/common 的 `HostInstanceArgumentsDigest` 同一段规则（0x1F 连接 + SHA-256），
  /// 输入是剔掉生命周期参数（[kHostParentPidFlag]）之后的**配置**参数。
  String get argumentsDigest => crypto.sha256
      .convert(utf8.encode(configurationArguments(arguments).join('\u001f')))
      .toString();
}

/// 找不到宿主可执行文件：把找过的路径原样交给调用方，不做「假装能起」。
class ControlledHostExecutableMissing implements Exception {
  const ControlledHostExecutableMissing(this.candidates);

  final List<String> candidates;

  @override
  String toString() => '找不到被控宿主程序（找过：${candidates.join('、')}）';
}

/// 宿主可执行文件的候选路径，按优先级排列。
///
/// 三层来源：显式环境变量（开发/验收用）→ 与本 App 同目录（安装包平铺）→ 平台目录。
/// Windows 的最后一层是上一级目录（portable 包里 GUI 在 `desktop/`、CLI 在包根）；
/// Linux 没有扩展名，最后一层是系统目录（见 [kPosixExecutableDirectories]）。
List<String> controlledHostCandidates({
  required String appDirectory,
  Map<String, String>? environment,
  bool? isWindows,
}) {
  final bool windows = isWindows ?? Platform.isWindows;
  final String executable = executableNameFor('nycdesk_host', isWindows: windows);
  // 顺序：显式环境变量 → exe 同目录 → 上一级（仅 Windows）→ exe 同目录 \bin → 上一级 \bin。
  // \bin 那两层是给"把依赖收进子目录"的发布布局用的；构建输出目录与三件平铺的打包布局
  // 都命中前两条，用户不需要知道自己在哪个布局里跑。
  final List<String> flat = executableCandidates(
    appDirectory: appDirectory,
    environment: environment,
    envVariable: 'NYCDESK_HOST_EXE',
    executable: executable,
    isWindows: windows,
  );
  if (!windows) {
    return flat;
  }
  final String separator = pathSeparatorFor(windows);
  final String parent = parentDirectoryOf(appDirectory, separator);
  return <String>[
    ...flat,
    '$appDirectory${separator}bin$separator$executable',
    '$parent${separator}bin$separator$executable',
  ];
}

String? resolveControlledHostExecutable({
  required String appDirectory,
  Map<String, String>? environment,
  bool? isWindows,
  bool Function(String path)? exists,
  bool Function(String path)? isExecutable,
}) =>
    resolveFirstExisting(
      controlledHostCandidates(
        appDirectory: appDirectory,
        environment: environment,
        isWindows: isWindows,
      ),
      isWindows: isWindows,
      exists: exists,
      isExecutable: isExecutable,
    );

/// 文件通道的两个目录：浏览根（对方能看的地方）与接收目录（对方能写的地方）。
///
/// 为什么由桌面壳写死、而不是留给宿主 CLI 的缺省值：宿主收到 `--allow-file-transfer`
/// 后，缺省浏览整个用户主目录、接收目录落在 `Downloads\NYCDesk`。产品里这两个值必须
/// 与文档、测试说的是同一份；写在一处，改口径只改这里。
class ControlledFileDirectories {
  const ControlledFileDirectories({
    required this.browseRoot,
    required this.receiveDirectory,
  });

  /// null = 这台机器上拿不到主目录。此时不编一个路径，交给宿主按它自己的能力决定
  /// （拿不到就如实拒绝），与 `native/host/main.cpp` 的缺省路径同一口径。
  final String? browseRoot;
  final String? receiveDirectory;
}

/// 解析文件通道目录。平台由参数决定，测试才能在任一平台上断言两个平台的拼法。
ControlledFileDirectories controlledFileDirectories({
  Map<String, String>? environment,
  bool? isWindows,
}) {
  final Map<String, String> env = environment ?? Platform.environment;
  final bool windows = isWindows ?? Platform.isWindows;
  final String home = (windows ? env['USERPROFILE'] : env['HOME'])?.trim() ?? '';
  if (home.isEmpty) {
    return const ControlledFileDirectories(browseRoot: null, receiveDirectory: null);
  }
  final String separator = pathSeparatorFor(windows);
  final String root = home.length > 1 && home.endsWith(separator)
      ? home.substring(0, home.length - 1)
      : home;
  return ControlledFileDirectories(
    browseRoot: root,
    receiveDirectory: '$root${separator}Downloads${separator}NYCDesk-recv',
  );
}

/// 提前建出接收目录，返回它的路径（null = 拿不到主目录）。
///
/// 宿主第一次接收文件时自己也会建；这里提前建是为了让用户能在资源管理器里看到
/// 文件会落在哪。建不出来不阻断启动——宿主落盘失败时会如实回 `file_reject`，
/// 而壳不该因为一个目录把「开启监听」整体挡掉。
String? ensureControlledFileReceiveDirectory({
  Map<String, String>? environment,
  bool? isWindows,
}) {
  final String? path = controlledFileDirectories(
    environment: environment,
    isWindows: isWindows,
  ).receiveDirectory;
  if (path == null) {
    return null;
  }
  try {
    Directory(path).createSync(recursive: true);
  } on Object {
    // 见上：目录建不出来是宿主落盘那一步的事，不是启动这一句的事。
  }
  return path;
}

/// 被控宿主的启动参数。
///
/// 单独抽成纯函数：这些参数是设置页与被控能力之间**唯一的**接线，
/// 一旦某个开关没有落到参数上，它就是一个"改了但没作用"的假开关。
/// 单测逐项断言"设置 → 参数"，比在真机上点一遍可靠得多。
/// `--serve` 的 `--listen`：宿主**拒绝端口 0**（"端口每次换"等于对方记不住地址）。
/// 真机 2026-11-30 实测：`--listen 0.0.0.0:0` 让宿主 `exit code=2`（"需要固定端口"），
/// 界面永远停在"注册中"。`0` 与越界值都经 [effectiveListenPort] 落到默认 7812。
List<String> controlledHostArguments({
  required String pairCode,
  required ControlledSettings settings,
  SignalingServerEntry? signalingServer,
  Map<String, String>? environment,
  bool? isWindows,
}) {
  // 0 是旧设置文件里的遗留值（一次性会话时代"随便给个端口"），--serve 下没有这个自由度。
  final int listenPort = effectiveListenPort(settings.listenPort);
  final List<String> arguments = <String>[
    // --serve：长驻。应用把被控端当"角色的开关"，不是"一次会话"——
    // 一次会话结束后进程就退，界面会在用户什么都没做的时候掉回"未启动"。
    '--serve',
    // 只在被控期间监听，而且只在这一段时间里绑定全部网卡：局域网里的主控端才连得进来。
    '--listen', '0.0.0.0:$listenPort',
    '--print-port',
    // 视频是被控的默认体验；捕获失败只降级，不影响注入（host_state 会报 degraded）。
    '--video',
    '--fps', '${settings.fps}',
    // 配对码由本机用户看到、转给对方：没有码就握不上手，注入路径不会启动。
    '--require-code', pairCode,
    // 码在两条启动路径上**都带上**：用户的心智模型是「码是唯一凭证」，不该让他记住
    // "直连不用带、信令才要带"。直连模式下宿主收下并打 pair_code_ignored mode=direct，
    // 不参与鉴权（鉴权仍由 --require-code 的 SRP 承担）。
    '--pair-code', pairCode,
  ];
  // 降规格：弱网（家里 24 KB/s 那种）下 1080p 关键帧 121.8 KB，光这一帧就够堵死了。
  // 0 一律不传：宿主 --max-width 只收 1..7680、--bitrate 是目标值，
  // 传 0 要么被拒要么语义未定义，而不传本来就是宿主的默认行为。
  if (settings.maxWidth > 0) {
    arguments.addAll(<String>['--max-width', '${settings.maxWidth}']);
  }
  if (settings.bitrateKbps > 0) {
    arguments.addAll(<String>['--bitrate', '${settings.bitrateKbps}']);
  }
  final String? capture = settings.capture.hostFlag;
  if (capture != null) {
    // 不传 = 宿主按平台档位表自己选（Windows: WGC→DXGI→GDI）。
    arguments.addAll(<String>['--capture', capture]);
  }
  // 摄像头 / 麦克风 / 键鼠注入：**一律显式放行**（用户 2026-12-10 定）。
  //
  // 界面上没有这三个开关，所以这里不是"把用户的选择传过去"，而是产品决定本身 ——
  // 参数与决定写在同一处，读代码的人不用去界面里找"默认值在哪"。
  // 宿主侧三个参数仍是显式授权入口（不给就拒绝），CLI 的 `--no-input` / `--deny-media`
  // 是测试与取证用的反方向开关，桌面壳永远不传它们。
  arguments.addAll(<String>['--allow-camera', '--allow-audio', '--allow-input']);
  // 剪贴板（schema_rev 34）：与上面三位同一哲学 —— 界面上没有开关，所以这里是产品决定。
  // 不传的后果与漏传 --allow-file-transfer 完全一样：主控端拿到 CLIPBOARD_DENIED，
  // 而界面看不出是"壳没接这一位"，整批剪贴板功能在产品路径上等于不存在。
  // 隐私边界靠协议本身而不是靠这个开关：延迟渲染意味着对端**粘贴时**才拉内容，
  // 不是每次复制都往对端推一份。
  arguments.add('--allow-clipboard');
  // 文件通道：与上面三个 --allow-* 同一哲学（用户 2026-12-14 定）。宿主侧
  // `--allow-file-transfer` 是默认拒绝的唯一入口；漏传它，主控端的目录浏览与双向传输
  // 都会拿到 FILE_DENIED，而界面看不出是"壳没接这一位"。
  //
  // 两个目录写死而不是跟随宿主 CLI 的缺省值：浏览根 = 用户主目录，接收目录 =
  // `Downloads\NYCDesk-recv`（与用户自己的下载分开）。宿主首次接收时会建接收目录，
  // 壳在启动前也提前建一次（见 ensureControlledFileReceiveDirectory）。
  final ControlledFileDirectories fileDirectories = controlledFileDirectories(
    environment: environment,
    isWindows: isWindows,
  );
  arguments.add('--allow-file-transfer');
  final String? browseRoot = fileDirectories.browseRoot;
  if (browseRoot != null) {
    arguments.addAll(<String>['--browse-root', browseRoot]);
  }
  final String? receiveDirectory = fileDirectories.receiveDirectory;
  if (receiveDirectory != null) {
    arguments.addAll(<String>['--file-recv-dir', receiveDirectory]);
  }
  // 不传 = TLS（宿主默认）。桌面壳不提供关闭入口：加密不是可选项，明文只剩宿主的
  // CLI 开发开关（测试/bench 显式传），生产路径上不存在第二条入口。
  // 列表里选中一台 = 注册到它（没有"是否挂信令"的开关）。
  //
  // pin 与地址必须一起给：只给地址就是"连一台我不校验身份的服务器"，而规格 §4 明确
  // 没有 pin 就不连。列表层已经保证选中项一定有 pin，这里再挡一次——半个配置等于
  // "以为注册了其实没有"，而用户看到的会是"远端找不到我"。
  final SignalingServerEntry? server = signalingServer;
  if (server != null && server.hasPin) {
    arguments.addAll(<String>[
      '--via-signaling',
      server.addr,
      '--tls-pin',
      server.pin,
    ]);
  }
  return arguments;
}

/// 真实启动器：起 `nycdesk_host.exe`，读它的 stdout/stderr。
class ProcessControlledHostLauncher implements ControlledHostLauncher {
  ProcessControlledHostLauncher({
    this.appDirectory,
    Map<String, String>? environment,
    ControlledSettings Function()? settings,
    SignalingServerEntry? Function()? signalingServer,
    int Function()? currentPid,
  })  : environment = environment ?? Platform.environment,
        _settings = settings ?? (() => const ControlledSettings()),
        _signalingServer = signalingServer,
        _currentPid = currentPid ?? (() => pid);

  /// null = 用 `Platform.resolvedExecutable` 所在目录。
  final String? appDirectory;
  final Map<String, String> environment;

  /// 每次启动时读一次设置：用户改完参数后**下一次**开启监听就生效，不需要重启 App。
  final ControlledSettings Function() _settings;

  /// 每次启动时读一次列表里选中的那台信令服务器。用回调而不是构造时快照：
  /// 用户在被控页换了服务器之后，下一次开启监听就该注册到新的那台。
  final SignalingServerEntry? Function()? _signalingServer;

  /// 本进程 PID（被注入生命周期参数）。抽成可注入的函数只为让单测能断言"传的是谁"。
  final int Function() _currentPid;

  /// 本次启动的完整参数：配置参数 + 生命周期绑定。
  ///
  /// describe 与 start 必须走**同一个**函数：两份参数一旦分叉，"我会传的那串"就和
  /// "实际传的那串"对不上，而接管判定正是拿前者的摘要去比后者写的记录。
  List<String> _launchArguments(String pairCode, ControlledSettings settings, LinkMode mode) => <String>[
        ...controlledHostArguments(
          pairCode: pairCode,
          settings: settings,
          // 直连 = 不注册信令：`--via-signaling` 一给，宿主就会连服务器注册，
          // 于是"直连模式"事实上也挂上了信令，界面与用户选的卡片对不上。
          signalingServer: mode == LinkMode.direct ? null : _signalingServer?.call(),
          // 目录口径按**完整**环境算：构造函数的 environment 是覆盖项（测试常用它指
          // NYCDESK_HOST_EXE），只拿它拼路径会在覆盖表不含 USERPROFILE/HOME 时把
          // 文件通道的目录悄悄丢掉。父进程环境 + 覆盖，两边都与 Process.start 一致。
          environment: <String, String>{...Platform.environment, ...environment},
        ),
        // 壳退出（含崩溃、被强杀）后宿主靠这一位自己收工。少这一位留下的就是一个
        // 没有界面的孤儿：进程在、界面没了、锁被占，用户无路可走。
        kHostParentPidFlag, '${_currentPid()}',
      ];

  /// 解析本次会用的二进制与参数。找不到宿主时返回 null（`start` 会抛出更具体的错误）。
  @override
  HostLaunchDescriptor? describe({required String pairCode, required LinkMode mode}) {
    final String appDir = appDirectory ?? File(Platform.resolvedExecutable).parent.path;
    final String? exe = resolveControlledHostExecutable(
      appDirectory: appDir,
      environment: environment,
    );
    if (exe == null) {
      return null;
    }
    return HostLaunchDescriptor(
      executable: exe,
      arguments: _launchArguments(pairCode, _settings(), mode),
    );
  }

  @override
  Future<ControlledHostProcess> start({required String pairCode, required LinkMode mode}) async {
    final String appDir = appDirectory ??
        File(Platform.resolvedExecutable).parent.path;
    final String? exe = resolveControlledHostExecutable(
      appDirectory: appDir,
      environment: environment,
    );
    if (exe == null) {
      throw ControlledHostExecutableMissing(controlledHostCandidates(
        appDirectory: appDir,
        environment: environment,
      ));
    }
    // 目录口径按**完整**环境算，与 `_launchArguments` 里的文件通道同一规则：构造函数的
    // environment 是覆盖项（测试用它指 NYCDESK_HOST_EXE），只拿它拼路径会在覆盖表不含
    // LOCALAPPDATA 时把日志写到临时目录、而清理去翻另一个目录。
    final Map<String, String> logEnvironment = <String, String>{
      ...Platform.environment,
      ...environment,
    };
    // 起宿主之前先收一遍旧日志：每起一次就新建一份，从没人删过（2026-12-14 现场：
    // 109 份 / 17 MB）。清理自己永不抛异常；这里再包一层是因为"日志清不掉"绝不能
    // 变成"开启监听点不动"。
    try {
      await pruneHostLogs(
        directory: hostLogDirectory(environment: logEnvironment),
        onLog: debugPrint,
      );
    } on Object {
      debugPrint('[nycdesk] host.logs cleanup skipped');
    }
    final File logFile = _newLogFile(logEnvironment);
    final ControlledSettings current = _settings();
    // 接收目录在宿主启动前建好：让用户能在资源管理器里看到文件会落在哪。建不出来
    // 不阻断——宿主第一次接收时会再试，失败会如实回 file_reject。
    ensureControlledFileReceiveDirectory(
      environment: <String, String>{...Platform.environment, ...environment},
    );
    // NYCDESK_ALLOW_INJECT：Windows 平台层那条注入闸门（见 main.cpp 的
    // PlatformInjectGateOpen）。与 --allow-input 一样**一律给**——两段闸门同时打开才注入，
    // 少一段的症状是「日志说 granted、目标窗口一动不动」。
    final Map<String, String> childEnvironment = <String, String>{
      ...environment,
      'NYCDESK_ALLOW_INJECT': '1',
    };
    final Process process = await Process.start(
      exe,
      _launchArguments(pairCode, current, mode),
      environment: childEnvironment,
    );
    return _DartHostProcess(process, logFile: logFile);
  }
}

/// 本轮宿主的日志文件：`%LOCALAPPDATA%/NYCDesk/host-<时间戳>.log`。
///
/// 每次启动一个新文件而不是续写同一个：被控端"上一次为什么挂"与"这一次"是两件事，
/// 续写会把两次的 stderr 糊在一起，用户贴过来的最后几行常常已经不是这次的。
File _newLogFile([Map<String, String>? environment]) {
  // 目录解析复用 [hostLogDirectory]：写在这里、清理在那里必须是同一个目录，否则
  // 保留策略会安静地清一个空目录，而真正的日志一份都不会少。
  final Directory dir = hostLogDirectory(environment: environment);
  try {
    dir.createSync(recursive: true);
  } on Object {
    // 目录都建不出来时退回临时目录：宁可日志落到临时目录，也不要因此起不了被控。
  }
  final DateTime now = DateTime.now();
  String two(int value) => value.toString().padLeft(2, '0');
  String three(int value) => value.toString().padLeft(3, '0');
  // **毫秒 + 本进程 pid 都要带上**。只到秒的话，同一秒里起两个宿主会撞同一个文件名
  // （2026-12-22 18:35:31 现场：`host_parent_watch parent_pid=6352` 与命令行里的
  // `--parent-pid 5188` 对不上 —— 两个宿主各写了一份，日志互相覆盖，
  // 于是「最后一行是 NAT-PMP」这种结论根本不可信）。pid 区分不同壳，毫秒区分同壳连起。
  final String stamp =
      '${now.year}${two(now.month)}${two(now.day)}-${two(now.hour)}${two(now.minute)}${two(now.second)}'
      '-${three(now.millisecond)}-$pid';
  final Directory target = dir.existsSync() ? dir : Directory.systemTemp;
  return File('${target.path}${Platform.pathSeparator}host-$stamp.log');
}

/// 宿主日志文件（`host-*.log`）里的一行：`<ISO 时间> out|err|meta <正文>`。
///
/// 抽成函数只为一件事：配对码必须**在写盘之前**遮掉。这份文件是用户报问题时最常发出来的
/// 那一个，明文码留在里面等于把本次授权贴给所有看过日志的人；遮罩按键名锚定，端口、帧号
/// 这类数字不受影响（见 [redactLogSecrets]）。`_DartHostProcess` 要真实进程才造得出来，
/// 这个函数是遮罩可以被断言的那一层。
String hostLogFileLine(String stamp, String channel, String line) =>
    '$stamp $channel ${redactLogSecrets(line)}';

/// 把日志文件里的一行拆回**宿主原话**（去掉时间戳与 out/err/meta 通道）。
///
/// 接管来的宿主没有 stdout，它的每一行都来自那份日志文件；文件行的形状是
/// 「ISO 时间 out|err|meta 正文」，直接送进 [parseControlledHostLine] 一个字都对不上，
/// 于是接管之后端口、配对码、信令状态全部读不到 —— 界面就只剩「未启用」这种兜底文案。
/// 认不出前缀就原样返回：宁可解析失败，也不要截掉正文的一部分。
String stripHostLogPrefix(String line) {
  final RegExpMatch? match = RegExp(r'^\S+\s+(out|err|meta)\s(.*)$').firstMatch(line);
  return match == null ? line : match.group(2)!;
}

/// 把一条子进程管道**无条件**抽干：逐行交给 [onLine]（落盘），再扇给 [lines]。
///
/// 为什么单独抽出来：2026-12-22 18:47 的 P0 就出在「抽干是有条件的」上 ——
/// 原来 `stdoutLines` 是 lazy 的 `late final` **单订阅**流，没人听就不抽、听的人一取消
/// 或抛异常也停。壳在一条 `MissingPluginException` 之后不再读宿主 stdout，管道缓冲区满，
/// 宿主 `printf` 阻塞在写系统调用上，主线程卡住 —— 表现和「宿主卡死」一模一样。
///
/// 抽成这个类之后，「没人听也照样抽干」是一条可以直接断言的判据，不用起真进程。
class HostPipeDrain {
  HostPipeDrain(this._raw, {required void Function(String line) onLine})
      : _onLine = onLine {
    // `cancelOnError: false` 是刻意的：解码出错（宿主吐了半行 UTF-8）不该让整条管道
    // 停读 —— 那正是「壳不再读宿主 stdout」的入口。
    _subscription = _raw
        .transform(utf8.decoder)
        .transform(const LineSplitter())
        .listen((String line) {
      _onLine(line);
      if (!_controller.isClosed) {
        _controller.add(line);
      }
    }, onError: (Object _) {}, cancelOnError: false);
  }

  final Stream<List<int>> _raw;
  final void Function(String line) _onLine;
  final StreamController<String> _controller = StreamController<String>.broadcast();
  late final StreamSubscription<String> _subscription;

  /// 下游（状态机）看的这一份。**它有没有订阅、订阅者抛不抛异常，都不影响抽干。**
  Stream<String> get lines => _controller.stream;

  Future<void> close() async {
    await _subscription.cancel().catchError((Object _) {});
    await _controller.close().catchError((Object _) {});
  }
}

class _DartHostProcess implements ControlledHostProcess {
  _DartHostProcess(this._process, {File? logFile})
      : logPath = logFile?.path,
        _sink = logFile?.openWrite() {
    // **宿主 stdout/stderr 必须无条件被抽干**，与有没有人听、听的人抛不抛异常都无关。
    //
    // 2026-12-22 18:47 现场：壳在一条 `MissingPluginException`（tray_manager 的 setIcon）
    // 之后不再读宿主 stdout → 管道缓冲区满 → 宿主 `printf` 阻塞在写系统调用上 → 主线程
    // 卡住、端口还在 LISTEN、手机连得上但 SRP 完不成。表现和「宿主卡死」一模一样，
    // 而宿主那边一切正常（信令已注册、收帧 40、线程全 Wait）。
    //
    // 原来 `_stdout` 是 lazy 的 `late final` **单订阅**流：没人听就不抽，听的人一取消
    // 或抛异常也停。改成构造时立刻订阅 + broadcast 扇出：抽干是无条件的，下游只是旁观者。
    _stdoutDrain = HostPipeDrain(_process.stdout, onLine: (String line) => _write('out', line));
    _stderrDrain = HostPipeDrain(_process.stderr, onLine: (String line) => _write('err', line));
    _process.exitCode.then((int code) {
      _write('meta', 'host exited code=$code');
      unawaited(_stdoutDrain.close());
      unawaited(_stderrDrain.close());
      final IOSink? sink = _sink;
      if (sink != null) {
        unawaited(sink.flush().then((_) => sink.close()).catchError((Object _) {}));
      }
    });
  }

  final Process _process;
  final IOSink? _sink;

  late final HostPipeDrain _stdoutDrain;
  late final HostPipeDrain _stderrDrain;

  @override
  final String? logPath;

  void _write(String channel, String line) {
    final IOSink? sink = _sink;
    if (sink == null) {
      return;
    }
    try {
      sink.writeln(hostLogFileLine(DateTime.now().toIso8601String(), channel, line));
    } on Object {
      // 磁盘满/句柄失效：日志旁路断了，被控继续跑。
    }
  }

  @override
  Stream<String> get stdoutLines => _stdoutDrain.lines;

  @override
  Stream<String> get stderrLines => _stderrDrain.lines;

  @override
  Future<int> get exitCode => _process.exitCode;

  @override
  void kill() {
    // 先留一行再杀：被 TerminateProcess 收掉的进程没有机会写遗言，而现场
    // `meta host exited code=-1` 缺的正是"谁杀的"这一半（2026-12-10，COL-242；
    // 本地实测 Dart 的 `Process.kill()` 在 Windows 上让 exitCode 读作 -1）。
    _write('meta', 'shell kill requested pid=${_process.pid}');
    // SIGTERM 在 Windows 上等同于 TerminateProcess：阻断中的 Accept 不会挡路。
    _process.kill();
  }
}

/// 把 64 位 hex 的 SPKI pin 折成主控端弹窗里的 8 组形态（前 16 字节，每组 4 hex）。
///
/// 主控端（Android）的 TOFU 确认框显示的是这个形态；被控端页面必须显示**同一串**，
/// 用户才能当面核对。给不齐 32 个 hex 时原样返回（不猜、不补零）。
String fingerprintGroups(String hex) {
  final String lower = hex.toLowerCase();
  if (lower.length < 32) {
    return lower;
  }
  final List<String> groups = <String>[];
  for (int at = 0; at < 32; at += 4) {
    groups.add(lower.substring(at, at + 4));
  }
  return groups.join(':');
}
