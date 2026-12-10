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

import '../connect/signaling_servers.dart';
import '../platform/executable_paths.dart';
import '../settings/desktop_settings.dart';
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
  /// 走信令时码由服务端发（或本机预设后由服务端确认），界面必须显示**这一个**，
  /// 而不是界面上自己生成的随机码——两者不一致时用户拿着界面的码永远连不上。
  final String? pairCode;

  /// 这一行是信令注册成功后的回报：只有它为真才算「在线」（能被远端通过信令找到）。
  final bool signalingRegistered;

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
    // 只认 6 位数字：服务端的随机码与预设码都是这个形态，其它一律当成"没报"。
    if (code == null || !RegExp(r'^[0-9]{6}$').hasMatch(code)) {
      return null;
    }
    return ControlledHostSignal(pairCode: code, signalingRegistered: text.contains('signaling='));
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
  /// 启动一个**只在本次授权内有效**的宿主；pairCode 是本地用户看到、口头转给主控端的 6 位码。
  Future<ControlledHostProcess> start({required String pairCode});

  /// 这次授权**会**用哪份二进制、哪串参数。null = 说不上来（测试替身），此时一律不接管：
  /// 接管的前提是"在跑的那个与我要起的那个逐字节同源"，猜不得。
  HostLaunchDescriptor? describe({required String pairCode}) => null;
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
  if (settings.allowRemoteCamera) {
    // 摄像头默认拒绝（宿主侧 --allow-camera 是唯一放行入口）。这里是把用户的
    // 显式同意传过去；不加这一条时宿主回 session.camera_state(denied)，
    // 主控端会看到「被控端尚未允许打开摄像头」。
    arguments.add('--allow-camera');
  }
  // 麦克风与摄像头各管各的：宿主侧是两个独立参数，只开一个都是合法配置。
  // 这里漏掉时宿主会打 audio_authorization=denied，界面却无从打开 —— 所以开关与参数
  // 必须在同一条单测里逐一对应。
  if (settings.allowRemoteAudio) {
    arguments.add('--allow-audio');
  }
  if (!settings.allowRemoteInput) {
    arguments.add('--no-input');
  } else {
    // 显式授权（2026-11-30 事故后）：宿主两个平台都要求 --allow-input，且进程环境里
    // 必须有 NYCDESK_ALLOW_INJECT=1 —— 平台层还有一道同样的闸门。用户关掉「允许远程
    // 输入」时这条不加，注入后端根本不会被创建。
    arguments.add('--allow-input');
  }
  if (settings.tls == SessionTlsMode.plaintext) {
    // 不传 = TLS（宿主默认）。明文必须显式要求，绝不因为"忘了传"而降级。
    arguments.add('--insecure-plaintext');
  }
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

  /// 每次启动时读一次设置：用户改完参数后**下一次**允许被控就生效，不需要重启 App。
  final ControlledSettings Function() _settings;

  /// 每次启动时读一次列表里选中的那台信令服务器。用回调而不是构造时快照：
  /// 用户在被控页换了服务器之后，下一次允许被控就该注册到新的那台。
  final SignalingServerEntry? Function()? _signalingServer;

  /// 本进程 PID（被注入生命周期参数）。抽成可注入的函数只为让单测能断言"传的是谁"。
  final int Function() _currentPid;

  /// 本次启动的完整参数：配置参数 + 生命周期绑定。
  ///
  /// describe 与 start 必须走**同一个**函数：两份参数一旦分叉，"我会传的那串"就和
  /// "实际传的那串"对不上，而接管判定正是拿前者的摘要去比后者写的记录。
  List<String> _launchArguments(String pairCode, ControlledSettings settings) => <String>[
        ...controlledHostArguments(
          pairCode: pairCode,
          settings: settings,
          signalingServer: _signalingServer?.call(),
        ),
        // 壳退出（含崩溃、被强杀）后宿主靠这一位自己收工。少这一位留下的就是一个
        // 没有界面的孤儿：进程在、界面没了、锁被占，用户无路可走。
        kHostParentPidFlag, '${_currentPid()}',
      ];

  /// 解析本次会用的二进制与参数。找不到宿主时返回 null（`start` 会抛出更具体的错误）。
  @override
  HostLaunchDescriptor? describe({required String pairCode}) {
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
      arguments: _launchArguments(pairCode, _settings()),
    );
  }

  @override
  Future<ControlledHostProcess> start({required String pairCode}) async {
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
    final File logFile = _newLogFile();
    final ControlledSettings current = _settings();
    // 只有用户明确允许远程输入时，才把注入闸门打开给这个子进程；其余情况环境里
    // 没有这个变量，平台层的 Send() 会直接拒绝（双保险，任何一侧漏了都不会注入）。
    final Map<String, String> childEnvironment = <String, String>{
      ...environment,
      if (current.allowRemoteInput) 'NYCDESK_ALLOW_INJECT': '1',
    };
    final Process process = await Process.start(
      exe,
      _launchArguments(pairCode, current),
      environment: childEnvironment,
    );
    return _DartHostProcess(process, logFile: logFile);
  }
}

/// 本轮宿主的日志文件：`%LOCALAPPDATA%/NYCDesk/host-<时间戳>.log`。
///
/// 每次启动一个新文件而不是续写同一个：被控端"上一次为什么挂"与"这一次"是两件事，
/// 续写会把两次的 stderr 糊在一起，用户贴过来的最后几行常常已经不是这次的。
File _newLogFile() {
  final String base = Platform.environment['LOCALAPPDATA'] ??
      Platform.environment['XDG_STATE_HOME'] ??
      Directory.systemTemp.path;
  final Directory dir = Directory('$base${Platform.pathSeparator}NYCDesk');
  try {
    dir.createSync(recursive: true);
  } on Object {
    // 目录都建不出来时退回临时目录：宁可日志落到临时目录，也不要因此起不了被控。
  }
  final DateTime now = DateTime.now();
  String two(int value) => value.toString().padLeft(2, '0');
  final String stamp =
      '${now.year}${two(now.month)}${two(now.day)}-${two(now.hour)}${two(now.minute)}${two(now.second)}';
  final Directory target = dir.existsSync() ? dir : Directory.systemTemp;
  return File('${target.path}${Platform.pathSeparator}host-$stamp.log');
}

class _DartHostProcess implements ControlledHostProcess {
  _DartHostProcess(this._process, {File? logFile})
      : logPath = logFile?.path,
        _sink = logFile?.openWrite() {
    // 逐行 tee：界面照旧拿实时行（状态机靠它们），同时落盘给"打开日志"。
    // 落盘是旁路：写失败只吞掉，绝不影响被控本身。
    _stdout = _process.stdout
        .transform(utf8.decoder)
        .transform(const LineSplitter())
        .map((String line) {
      _write('out', line);
      return line;
    });
    _stderr = _process.stderr
        .transform(utf8.decoder)
        .transform(const LineSplitter())
        .map((String line) {
      _write('err', line);
      return line;
    });
    _process.exitCode.then((int code) {
      _write('meta', 'host exited code=$code');
      final IOSink? sink = _sink;
      if (sink != null) {
        unawaited(sink.flush().then((_) => sink.close()).catchError((Object _) {}));
      }
    });
  }

  final Process _process;
  final IOSink? _sink;

  @override
  final String? logPath;

  late final Stream<String> _stdout;
  late final Stream<String> _stderr;

  void _write(String channel, String line) {
    final IOSink? sink = _sink;
    if (sink == null) {
      return;
    }
    try {
      sink.writeln('${DateTime.now().toIso8601String()} $channel $line');
    } on Object {
      // 磁盘满/句柄失效：日志旁路断了，被控继续跑。
    }
  }

  @override
  Stream<String> get stdoutLines => _stdout;

  @override
  Stream<String> get stderrLines => _stderr;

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
