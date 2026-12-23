// 被控授权状态机（UI 侧唯一的真相）。
//
// 安全口径：
//   * 默认 idle —— 不起进程、不监听任何端口，App 启动不被控；
//   * 只有 [allow] 会开被控，而它只由本机用户的显式动作调用（页面按钮 / 托盘菜单）；
//   * 授权**不落盘**：进程内状态，App 重启回到 idle；
//   * 一条授权服务宿主进程的一生，不是一场会话：`--serve` 的宿主长驻（NYCD-145 之后更是
//     刻意如此），一场会话结束它接着等下一场 —— 于是「这一场结束」只把界面收回「在线」，
//     授权仍然有效；只有进程退出（或用户点断开）才回到 idle。
//   * 「对面断开了」的唯一机器信号是宿主的 `session.done`（JSON 事件行）：它必须让界面
//     在同一个事件里回到 waiting，否则界面停在「有会话」+「断开被控」——一场已经不存在的
//     会话（2026-12-05 现场）。

import 'dart:async';

import 'package:flutter/foundation.dart';

import '../connect/connect_string.dart';
import '../connect/link_mode.dart';
import '../connect/signaling_servers.dart';
import '../settings/log_buffer.dart';
import '../settings/signaling_file.dart';
import 'adopted_host_log.dart';
import 'controlled_host.dart';
import 'listen_port.dart';
import 'duplicate_host_probe.dart';

enum ControlledPhase {
  /// 未被控、不可连接（App 启动后的默认态）。
  idle,

  /// 已点「开启监听」，宿主还在启动。
  starting,

  /// 宿主已监听，还没有主控端接进来。
  waiting,

  /// 主控端已通过配对，键鼠正被注入本机。
  controlling,

  /// 正在终止宿主（断开尚未完成，UI 不许提前显示成「未授权」）。
  stopping,

  /// 本机已有同身份的宿主在跑，且不能自动接管：给一个「停止并重新启动」的动作，
  /// 而不是把"去任务管理器杀掉它"留给用户。原因在 [ControlledSessionController.conflicts]。
  conflict,

  /// 启动/运行失败；原因在 [ControlledSessionController.failureMessage]。
  failed,
}

/// 被控阶段的中文文案。**全应用唯一一张表**：底部状态栏、托盘菜单、
/// 被控页都从这里取词。
///
/// 三处各写一套的代价已经付过一次：状态栏说「等待配对」、托盘说「在线」、页头徽标说
/// 「在线」而卡片里又写「已授权」——同一时刻同一个阶段有四个说法，用户没法判断界面
/// 说的是不是同一件事（2026-12-13 用户报的「同一个状态标识在三处重复」）。
///
/// 词取**用户读得懂的那一个**：`等待配对` 比 `在线` 多说一层「对面还没来」，
/// `正在被控` 比 `有会话` 多说一层「有人正在操作你」。
///
/// [serving] 只有在"本机有另一个宿主在服务、而本 App 没被授权"时改变结果：
/// 那时阶段是 idle，但界面说「未启动」就是在说假话（2026-12-11 现场）。
String controlledPhaseLabel(ControlledPhase phase, {HostServingStatus? serving}) {
  final HostServingStatus current = serving ?? HostServingStatus.none;
  if (phase == ControlledPhase.idle && current.source == HostServingSource.external) {
    return '在服务（外部）';
  }
  switch (phase) {
    case ControlledPhase.idle:
      return '未启动';
    case ControlledPhase.starting:
      return '启动中';
    case ControlledPhase.waiting:
      return '等待配对';
    case ControlledPhase.controlling:
      return '正在被控';
    case ControlledPhase.stopping:
      return '正在断开';
    case ControlledPhase.conflict:
      return '被控端被占用';
    case ControlledPhase.failed:
      return '被控未启动';
  }
}

/// 「当前状态：…」这一行。托盘菜单的状态项用它：菜单项需要一个完整的句子。
String controlledStateLine(ControlledPhase phase, {HostServingStatus? serving}) {
  final HostServingStatus current = serving ?? HostServingStatus.none;
  return '当前状态：${controlledPhaseLabel(phase, serving: current)}';
}

/// 本机此刻是谁在**服务**（端口真的有人应答）。阶段机只说「我这一条授权」，
/// 而本机完全可能有另一个宿主在服务——那时 phase 仍是 idle。
enum HostServingSource {
  /// 没有任何人在服务。
  none,

  /// 本 App 自己起的宿主进程（有它的 stdout 与退出事件）。
  selfApp,

  /// 本 App 接管来的外部宿主（没有 stdout，只靠 PID 轮询确认它还在）。
  adopted,

  /// 不是本 App 起的：命令行手工起的、上一次留下的、或别的测试留下的。
  external,
}

/// 「已在服务」的单一事实来源：谁在服务、哪个端口、哪个配对码、什么时候起的。
///
/// 为什么必须单独有一份：2026-12-11 现场，用户在命令行起了 `--serve` 的宿主，
/// 手机连上了、能出画面，而 App 停在首页写着「未启动 / 本机不监听任何端口」。
/// 用户第一反应是「我没开被控，它怎么连上的？」——那不是安全问题（配对码仍在），
/// 是界面在说假话。阶段（phase）与"本机有没有人在服务"是两件事，不能互相顶替。
class HostServingStatus {
  const HostServingStatus({
    required this.source,
    this.pid,
    this.port,
    this.pairCode,
    this.startedAt,
    this.pairCodeMismatch = false,
  });

  /// 没有人在服务。
  static const HostServingStatus none = HostServingStatus(source: HostServingSource.none);

  final HostServingSource source;

  /// 在服务的那个进程；本 App 起的宿主拿不到 PID（没有对外暴露），所以为 null。
  final int? pid;

  final int? port;

  /// 它服务时生效的配对码；null = 不知道。外部实例的配置与当前设置不一致时不许猜一个码
  /// （猜错就是显示一个假的凭证），这时 [pairCodeMismatch] 为真。
  final String? pairCode;

  final DateTime? startedAt;

  final bool pairCodeMismatch;

  bool get isServing => source != HostServingSource.none;

  /// 界面上的"来源"一格。
  String get sourceLabel {
    switch (source) {
      case HostServingSource.none:
        return '';
      case HostServingSource.selfApp:
        return '本 App 启动';
      case HostServingSource.adopted:
        return '外部实例（已接管）';
      case HostServingSource.external:
        return '外部实例';
    }
  }

  /// 「端口 7812 · 配对码 246810 · 来源：外部实例 · 启动于 2026-12-11 05:57:45（已运行 12 分钟）」
  ///
  /// 只写拿得到的事实：端口未知就不写端口，码不知道就写明"与当前设置不一致"，
  /// 启动时刻拿不到（Linux 的 tick 换算不出来）就整格不写。
  String factsLine({DateTime? now}) {
    final List<String> parts = <String>[];
    if (port != null && port! > 0) {
      parts.add('端口 $port');
    }
    if (pairCode != null) {
      parts.add('配对码 $pairCode');
    } else if (pairCodeMismatch) {
      parts.add('配对码与当前设置不一致');
    }
    parts.add('来源：$sourceLabel');
    final DateTime? since = startedAt;
    if (since != null) {
      parts.add('启动于 ${formatHostTimestamp(since)}');
      final Duration running = (now ?? DateTime.now()).difference(since);
      if (!running.isNegative) {
        parts.add('已运行 ${formatHostUptime(running)}');
      }
    }
    return parts.join(' · ');
  }
}

/// `2026-12-11 05:57:45`（本地时区，两位补零）。
String formatHostTimestamp(DateTime moment) {
  String two(int value) => value.toString().padLeft(2, '0');
  return '${moment.year}-${two(moment.month)}-${two(moment.day)} '
      '${two(moment.hour)}:${two(moment.minute)}:${two(moment.second)}';
}

/// 人读的"已运行"时长：`不到 1 分钟` / `12 分钟` / `3 小时 5 分钟` / `2 天 3 小时`。
String formatHostUptime(Duration running) {
  if (running.inMinutes < 1) {
    return '不到 1 分钟';
  }
  if (running.inHours < 1) {
    return '${running.inMinutes} 分钟';
  }
  if (running.inDays < 1) {
    final int minutes = running.inMinutes.remainder(60);
    return minutes == 0 ? '${running.inHours} 小时' : '${running.inHours} 小时 $minutes 分钟';
  }
  final int hours = running.inHours.remainder(24);
  return hours == 0 ? '${running.inDays} 天' : '${running.inDays} 天 $hours 小时';
}

/// 「停掉被控」与「退出程序」这两个动作在界面上的名字。
///
/// 托盘菜单、被控页、关窗提示共用一份。原因不是省字，而是这两个动作**代价不同**：
/// 断开只结束这一次授权、进程留着；退出连程序一起走。名字一旦分叉（托盘说
/// 「断开被控」、页面说「一键断开」），用户就分不清点哪个才真的把服务停了 ——
/// 而"以为已经停了"正是这类界面最坏的失败方式（2026-12-02 批次 E）。
const String kControlledStopLabel = '断开被控';
const String kControlledQuitLabel = '退出 NYCDesk（停止被控）';

/// 被控进行中（在线 / 有会话）时页面上那一格：**关上窗口不等于停止被控**。
///
/// 托盘菜单把这件事写在「退出」项上，但用户关窗时眼里只有窗口：窗口消失，
/// 很容易读成"被控停了"，而宿主还在跑、设备身份还占着。所以它必须出现在
/// 用户正看着的页面上，而不是只挂在托盘菜单里。
const String kControlledCloseKeepsRunningNotice =
    '关上窗口不会停止被控：窗口只是收进托盘，程序继续运行，控制端仍能操作本机。'
    '要真的停下来，点下面的「$kControlledStopLabel」；'
    '托盘菜单的「$kControlledQuitLabel」则会先断开被控、再退出程序。'
    '（本机托盘不可用时关闭会直接退出程序，App 会在关窗时当面先告诉你。）';

/// 宿主异常退出后的自愈策略：同一条授权内**重启宿主**，配对码不变（远端可以照旧重连）。
///
/// 为什么默认关、由进程入口显式打开：重启会让"这次失败"从界面上消失（状态回到
/// 「正在启动」），那是个产品选择，不该由构造默认值偷偷决定。测试与临时验证拿到的
/// 是"一次失败就是一次失败"，行为最可预测。
///
/// 为什么配对码不变：变了等于让用户口头转给对面的那串配对码当场作废，而重启恰恰发生在
/// 用户不在旁边的时候（那才是需要自愈的场景）。
class ControlledRestartPolicy {
  const ControlledRestartPolicy({
    this.maxAttempts = 3,
    this.delay = const Duration(seconds: 2),
  });

  /// 一条授权内最多重启几次。0 = 不自愈。
  final int maxAttempts;

  /// 两次尝试之间的等待（给"端口还没释放/驱动还在初始化"一点时间）。
  final Duration delay;

  /// 关掉自愈（测试与诊断用）。
  static const ControlledRestartPolicy off = ControlledRestartPolicy(maxAttempts: 0);
}

class ControlledSessionController extends ChangeNotifier {
  ControlledSessionController({
    ControlledHostLauncher? launcher,
    DateTime Function()? now,
    ControlledRestartPolicy restart = ControlledRestartPolicy.off,
    String Function()? fixedPairCode,
    SignalingFileResult? signaling,
    SignalingServerEntry? Function()? signalingServer,
    HostInstanceService? hostInstances,
    Duration? adoptedProbeInterval = const Duration(seconds: 3),
    // 启动时默认选中哪种连接方式。只有截图入口（编译期 define）会传非默认值，
    // 发布包里行为与没有这个参数时一致。
    LinkMode initialListenMode = LinkMode.direct,
    Duration? adoptedLogPollInterval = const Duration(seconds: 1),
    Future<String?> Function(int pid)? adoptedLogPath,
    Duration? externalWatchInterval = const Duration(seconds: 2),
    Duration? signalingTickerInterval = const Duration(seconds: 1),
    String Function()? qualitySummary,
    int Function()? configuredListenPort,
    LogBuffer? uiLog,
  })  : _initialListenMode = initialListenMode,
        _launcher = launcher ?? ProcessControlledHostLauncher(),
        _uiLog = uiLog,
        _signalingTickerInterval = signalingTickerInterval,
        _fixedPairCode = fixedPairCode,
        _signaling = signaling,
        _signalingServer = signalingServer,
        _hostInstances = hostInstances ?? SystemHostInstanceService(),
        _adoptedProbeInterval = adoptedProbeInterval,
        _adoptedLogPollInterval = adoptedLogPollInterval,
        _adoptedLogPath = adoptedLogPath ?? findAdoptedHostLogPath,
        _externalWatchInterval = externalWatchInterval,
        _qualitySummary = qualitySummary,
        _configuredListenPort = configuredListenPort,
        _now = now ?? DateTime.now,
        _restart = restart;

  final ControlledHostLauncher _launcher;

  /// 用户在本机固定下来的配对码（设置里填了才非空）。空 = 还没设码（开启监听会被拒绝；空码不再现生成）。
  ///
  /// 为什么允许固定：用户可能把码写进了自己的备注/贴给了对方；每次自动换会让人
  /// "照上次的码输"必然失败，而失败现象与"码错"完全一样，很难自查。
  final String Function()? _fixedPairCode;

  /// 产物目录里 `signaling.json` 的读取结果：界面上要显示"当前信令地址"，
  /// 缺失时还要说清"缺 signaling.json"并给一个打开目录的入口。
  final SignalingFileResult? _signaling;

  /// 构造时给的默认连接方式（见 [ControlledSessionController.initialListenMode]）。
  final LinkMode _initialListenMode;

  /// 列表里选中的那台信令服务器（读当前值，不是构造时快照）。
  final SignalingServerEntry? Function()? _signalingServer;

  /// 本次授权**启动时**用的那一台：宿主注册之后用户再换服务器不影响这一轮界面显示，
  /// 否则会出现「界面写着 B、宿主正注册在 A」——正是"界面说在线、实际谁都找不到我"的成因。
  SignalingServerEntry? _activeSignalingServer;

  /// 下一轮监听的连接方式（默认直连：不经服务器，本机只开端口）。
  late LinkMode _listenMode = _initialListenMode;

  /// 本次授权真正用的连接方式（与传给宿主的参数同源）；idle 时为 null。
  LinkMode? _activeListenMode;

  /// 被控页那行「画质：≤640 宽 · ≤300 kbps · 15 fps」的数据源（读当前设置）。
  final String Function()? _qualitySummary;

  /// 设置里当前的监听端口（读当前设置）。用来对比"设置里写的"与"宿主实际在听的"：
  /// 端口只在下一次授权时绑定，两者不一致就是用户改了设置却以为已经生效。
  final int Function()? _configuredListenPort;

  /// 设置里有没有一个合法的配对码（规则见 [normalizePairCode]，6–64 位）。没有就**不让点**
  /// 「开启监听」：码是唯一凭证，点下去只会得到一个服务端错误。null = 没有设置源（测试里恒真）。
  bool get hasPairCode {
    final String? code = _fixedPairCode?.call();
    if (code == null) {
      return true;
    }
    return isValidPairCode(code);
  }

  /// 当前画质档位的一句话；null = 没有设置源（widget 测试）。
  String? get qualitySummary => _qualitySummary?.call();

  /// 设置里当前的监听端口；null = 没有设置源（widget 测试）。
  int? get configuredListenPort => _configuredListenPort?.call();

  /// 本机实例盘点（锁记录 + 进程）。默认实现要 shell 出去查一次进程，
  /// widget 测试一律注入替身：点一次「开启监听」不该等一个 PowerShell。
  final HostInstanceService _hostInstances;

  /// 接管别人的宿主之后，隔多久确认它还在（null = 不轮询，测试用）。
  final Duration? _adoptedProbeInterval;

  /// 接管来的宿主日志的追读：没有它，接管之后日志框永远是空的（用户 2026-12-11 现场）。
  AdoptedHostLogTail? _adoptedTail;

  /// 追读的轮询间隔；null = 不追（单测里关掉定时器，手动 [AdoptedHostLogTail.drainOnce]）。
  final Duration? _adoptedLogPollInterval;

  /// 按 PID 找日志文件：默认实现翻 `%LOCALAPPDATA%/NYCDesk/host-*.log`，单测里注入临时目录。
  final Future<String?> Function(int pid) _adoptedLogPath;

  /// 「本机有外部宿主在服务」的探活间隔（null = 不探，测试用）。
  ///
  /// 外部宿主不是本进程起的，拿不到它的退出事件；它被 kill 之后唯一的信号是
  /// "这个 PID 没了"。2 秒查一次（一次 tasklist / 一次 /proc 查询），换来的是
  /// 「它在 3 秒内从『在服务』变回『未开启』」这条可以断言的事实。
  final Duration? _externalWatchInterval;

  /// 重连倒计时刷新间隔（null = 不排周期计时器）。
  ///
  /// widget 测试必须传 null：FakeAsync 下周期计时器只有 pump 才推进，留着它用例结束时
  /// 会变成「A Timer is still pending」（与 [_adoptedProbeInterval] 同一条理由）。
  final Duration? _signalingTickerInterval;

  SignalingFileResult? get signaling => _signaling;

  /// 信令地址：**宿主自报的优先**，其次才是"这一轮打算挂哪台"。
  ///
  /// 为什么这个顺序不能反（用户 2026-12-18 现场）：界面知道的是意图，宿主知道的是事实。
  /// 自愈重启、接管旧宿主、切过模式之后两者会分叉，而拿意图当事实的表现正是
  /// 「宿主日志写着 signaling=… 在线，界面写未启用」。宿主说过就按它说，它没说才用意图。
  String? get signalingAddress =>
      _hostSignalingAddress ??
      (_activeListenMode == LinkMode.direct
          ? null
          : (_activeSignalingServer ?? _signalingServer?.call())?.addr);

  /// 选中项有没有 pin。没有 pin 的服务器不可能被选中（列表层已拦住），这里只做显示用。
  bool get signalingServerPinned => (_activeSignalingServer ?? _signalingServer?.call())?.hasPin ?? false;
  final DateTime Function() _now;
  final ControlledRestartPolicy _restart;

  ControlledPhase _phase = ControlledPhase.idle;
  String? _pairCode;
  int? _port;
  String? _sessionPin;
  /// 宿主是否在本次启动**首次**生成了会话身份（`session_identity=stored created=1`）。
  /// 升级到持久身份的现有安装必然出现一次：主控端会拒绝旧指纹并要用户重新确认，
  /// 界面必须把这句话说出来，否则现场读成"被攻击"。
  bool _identityFirstCreated = false;
  int _appliedInputs = 0;
  DateTime? _controllingSince;
  String? _failureMessage;
  String? _lastHostError;

  /// 宿主最近一次报的"监听失败"（端口被占 / 绑不上）。null = 还没报过。
  ///
  /// 单独记一份：`--serve` 的宿主绑不上端口时**不会退出**，而是一直退避重试，
  /// 所以只等 `port=` 的界面会停在「注册中」——用户看到的"一直转圈"实际是端口冲突。
  ListenPortFailure? _listenPortFailure;
  String? _hostLogPath;
  double? _framesPerSecond;
  double? _kilobitsPerSecond;
  String? _peerName;

  /// 宿主是否已向信令注册成功（"在线"的口径）。直连模式下恒为 false：
  /// 端口开了只说明本机在听，远端找不到它——两件事不能混成一个"在线"。
  bool _signalingOnline = false;

  /// 宿主自己报的注册地址（pair_code 行）。null = 宿主还没说过 / 说这次没挂。
  String? _hostSignalingAddress;

  /// 宿主自报的信令链路状态；null = 还没收到任何 `signaling_state` 行（启动中）。
  ControlledSignalingLinkState? _signalingLinkState;

  /// 连续重连次数与「下次重试的墙钟时刻」：界面显示「第 N 次，约 X 秒后」。
  int _signalingAttempt = 0;
  DateTime? _signalingRetryAt;
  String? _signalingLinkReason;

  /// 重连期间每秒唤醒界面一次，让"还有几秒"是活的。
  ///
  /// 不加它的话，那句「约 X 秒后」要等下一条宿主输出才会变 —— 而重连期间宿主可能
  /// 20 秒才说一句话，界面就会一直停在"约 1 秒后"，看起来像卡住。
  Timer? _signalingTicker;

  /// 本次授权内已自愈重启的次数（deny/会话正常结束即清零）。
  int _restartCount = 0;

  /// 不能自动接管时的那几条冲突（界面据此给出「停止并重新启动」的按钮）。
  List<HostInstanceConflict> _conflicts = const <HostInstanceConflict>[];

  /// 与本机身份无关、但值得提示的测试进程（不阻止启动）。
  List<HostInstanceConflict> _notices = const <HostInstanceConflict>[];

  /// 最近一次「本机还跑着哪些被控端」的盘点。界面进入被控页时就刷一次。
  ///
  /// 为什么要有它：此前只有点了「开启监听」才会盘点，于是"进程在跑、桌面端没在跑"
  /// 这件事对界面完全不可见 —— 用户既看不到那个 PID，也没有任何按钮能停它
  /// （2026-12-02：用户从界面里看不到、也停不掉那个占着锁的孤儿）。
  HostInstanceSurvey? _inventory;
  bool _inventoryBusy = false;

  /// 外部宿主"在服务"的探活定时器（见 [_externalWatchInterval]）。
  Timer? _externalTimer;

  /// 自愈重启的延迟定时器：存下来才能在 deny/dispose 时取消，不留下到点还跑的
  /// `Future.delayed`（widget 测试会报 pending timer，长期运行会多起一个宿主）。
  Timer? _restartTimer;

  /// 本 App 起的宿主进程是什么时候起的（界面的"启动于 / 已运行"）。
  DateTime? _selfStartedAt;

  /// 接管来的外部宿主是什么时候起的（来自进程创建时间；Linux 上可能为 null）。
  DateTime? _adoptedStartedAt;

  /// 用户点了「开启监听」而本机已有外部宿主在服务：等他在提示里选「接管 / 取消」。
  ///
  /// 为什么不能直接接管或直接起进程：接管是**停掉别人的进程**，起进程会撞端口；
  /// 两条路都在用户背后改变了他机器上的状态。这个字段就是那道闸门。
  HostInstanceConflict? _takeoverPrompt;

  /// 接管的是别人的宿主：我们没有它的 stdout，只能靠 PID 轮询确认它还在。
  int? _adoptedPid;
  int? _adoptedStartFileTime;
  Timer? _adoptedTimer;

  /// 宿主 stdout/stderr 的尾部环形缓冲（最多 [kHostLogLines] 行）。
  ///
  /// 为什么由控制器持有而不是读全局日志：这份日志是**这一个被控进程**说的话，
  /// 用户排查"为什么没连上"时要的是它，而不是整个 App 的 debugPrint 流水。
  final List<String> _hostLog = <String>[];

  /// 保留的宿主日志行数：够看清一次启动 + 一次失败，又不至于把内存当日志盘用。
  static const int kHostLogLines = 200;

  /// 日志页那块缓冲（`main()` 里装好的那个）；null = 只留在被控页的 [_hostLog] 里。
  ///
  /// 宿主是**独立进程**：它的 stdout/stderr 只落 `host-<时间戳>.log`，而日志页读的是本进程
  /// 的 [LogBuffer]——两者之间原先没有任何连线，于是日志页上只剩 Dart 那几条，宿主说的
  /// 整段话一个字都没有（2026-12-14 现场：「日志页面实际没有作用，也没有日志」）。
  ///
  /// 为什么 tee 在这里而不是宿主进程那一层：自启（有 stdout）与接管（按 PID 追读文件）
  /// 两条路径最后都汇到 [_appendLog]，一处接线两条路径同时生效；而且宿主重启、换日志
  /// 文件时 tee 天然跟着新进程走，不会钉在第一个文件上。
  final LogBuffer? _uiLog;

  ControlledHostProcess? _process;
  StreamSubscription<String>? _stdout;
  StreamSubscription<String>? _stderr;

  /// 每次 allow/deny 自增：启动途中被断开时，随后到达的进程事件一律作废，
  /// 否则「点了断开又立刻点允许」会看到上一轮的行把新状态改写掉。
  int _generation = 0;
  bool _disposed = false;

  ControlledPhase get phase => _phase;

  /// 仅本次授权有效；idle 时为 null。
  bool get signalingOnline => _signalingOnline;

  /// 宿主自报的信令链路状态；null = 还没收到（启动中，或宿主根本没来得及说）。
  ControlledSignalingLinkState? get signalingLinkState => _signalingLinkState;

  /// 连续重连次数（0 = 没在重连）。
  int get signalingAttempt => _signalingAttempt;

  /// 距下次重连重试还有多久；不在重连中时为 null。
  Duration? get signalingRetryRemaining {
    final DateTime? at = _signalingRetryAt;
    if (at == null || _signalingLinkState != ControlledSignalingLinkState.reconnecting) {
      return null;
    }
    final Duration left = at.difference(_now());
    return left.isNegative ? Duration.zero : left;
  }

  /// 最近一次链路失败的原因（宿主 Status / 服务端错误码），没有则为 null。
  String? get signalingLinkReason => _signalingLinkReason;

  /// 界面上那句"信令"的来源：产物目录的 signaling.json（缺失时 error 说明缺什么）。
  SignalingFileResult? get signalingFile => _signaling;

  String? get pairCode => _pairCode;
  int? get port => _port;
  String? get sessionPin => _sessionPin;

  /// 本次启动是首次生成会话身份（迁移提示，见 [_identityFirstCreated]）。
  bool get sessionIdentityFirstCreated => _identityFirstCreated;
  int get appliedInputs => _appliedInputs;
  DateTime? get controllingSince => _controllingSince;
  String? get failureMessage => _failureMessage;

  /// 宿主报的监听失败（端口 + 原因）；null = 没报过。
  ListenPortFailure? get listenPortFailure => _listenPortFailure;

  /// 最近一行宿主 stderr：失败排查用，不当作成功证据。
  String? get lastHostError => _lastHostError;

  /// 本秒的编码帧率 / 码率（宿主 `video_live` 心跳）；null = 还没收到样本。
  double? get framesPerSecond => _framesPerSecond;
  double? get kilobitsPerSecond => _kilobitsPerSecond;

  /// 对端自报的设备名（谁连着我）；null = 没报。
  String? get peerName => _peerName;

  /// 本次授权内已重启几次（0 = 没重启过）。
  int get restartCount => _restartCount;

  /// 不能自动接管的冲突（`phase == conflict` 时非空）。界面用它决定"停止并重新启动"。
  List<HostInstanceConflict> get conflicts => _conflicts;

  /// 与本机身份无关的测试进程提示（不阻止启动，但给一个一键停止的入口）。
  List<HostInstanceConflict> get hostNotices => _notices;

  /// 设置里那份配对码，规范化后不合法时当"没设"。
  ///
  /// 判据只有一份：[normalizePairCode]（与宿主 `NormalizePairCode`、服务端、Android 同一套）——
  /// 这里原先自己写了一遍 `^[0-9]{6}$`，于是用户按界面允许的规则设一个带字母的码（`abcdef`），
  /// 点「开启监听」会被反过来说"还没有设定配对码"。2026-12-10（COL-244）删掉那份重复实现。
  String? get usablePairCode {
    final String? raw = _fixedPairCode?.call();
    if (raw == null) {
      return null;
    }
    try {
      return normalizePairCode(raw);
    } on ConnectInputError {
      return null;
    }
  }

  /// 设置里那份配对码的原文（界面初始化输入框用；是否可用看 [usablePairCode]）。
  String? get configuredPairCode => _fixedPairCode?.call();

  /// 本机此刻还活着的那个被控端（不是本界面这一条授权起的）。null = 没有。
  ///
  /// 界面据此画「被控端正在运行」那张卡：先给信息（PID / 端口 / 启动时刻），再给动作。
  /// 只报错不给动作，等于把进程管理丢给用户 —— 那正是这次要修的东西。
  HostInstanceConflict? get runningHost {
    final HostInstanceSurvey? survey = _inventory;
    if (survey == null) {
      return null;
    }
    if (survey.adoptable != null) {
      return survey.adoptable;
    }
    return survey.blocking.isEmpty ? null : survey.blocking.first;
  }

  /// 盘点进行中（界面用它把按钮置灰，避免连点出两条 PowerShell）。
  bool get inventoryBusy => _inventoryBusy;

  /// 本机此刻谁在服务（单一事实来源）。阶段机之外的那一半真相。
  HostServingStatus get serving {
    if (_phase == ControlledPhase.waiting || _phase == ControlledPhase.controlling) {
      if (_adoptedPid != null) {
        return HostServingStatus(
          source: HostServingSource.adopted,
          pid: _adoptedPid,
          port: _port,
          pairCode: _pairCode,
          startedAt: _adoptedStartedAt,
        );
      }
      if (_process != null) {
        return HostServingStatus(
          source: HostServingSource.selfApp,
          port: _port,
          pairCode: _pairCode,
          startedAt: _selfStartedAt,
        );
      }
    }
    final HostInstanceConflict? host = _servingExternal(_inventory);
    if (host == null) {
      return HostServingStatus.none;
    }
    return HostServingStatus(
      source: HostServingSource.external,
      pid: host.pid,
      port: host.record?.port,
      // 外部实例只有"与本 App 要起的那个逐字节同源"时，设置里的码才确定是它的码；
      // 其余情况写"不一致"，不拿一个可能是错的码去冒充凭证。
      pairCode: host.kind == HostConflictKind.adoptable ? usablePairCode : null,
      pairCodeMismatch: host.kind != HostConflictKind.adoptable,
      startedAt: host.startedAt,
    );
  }

  /// 本机此刻是否有一个**不是本 App 起的**宿主在服务。
  bool get hasExternalServingHost => _servingExternal(_inventory) != null;

  /// 用户点了「开启监听」、正等着在提示里选「接管 / 取消」的那个外部宿主。
  HostInstanceConflict? get takeoverHost => _takeoverPrompt;

  bool get takeoverPending => _takeoverPrompt != null;

  /// 提示原文：端口 + PID + 来源 + 已运行，缺一样用户就没法判断自己在停谁。
  String get takeoverPromptText {
    final HostInstanceConflict? host = _takeoverPrompt;
    if (host == null) {
      return '';
    }
    final String port = (host.record?.port ?? 0) > 0 ? '${host.record!.port}' : '未知';
    final List<String> inside = <String>['PID ${host.pid}', '外部实例'];
    final DateTime? since = host.startedAt;
    if (since != null) {
      final Duration running = _now().difference(since);
      if (!running.isNegative) {
        inside.add('已运行 ${formatHostUptime(running)}');
      }
    }
    return '端口 $port 已被另一个宿主占用（${inside.join('，')}），是否接管？';
  }

  /// 提示里"接管"会做的事，逐项写清（用哪个码、哪个端口、要不要停别人的进程）。
  String get takeoverPlanText {
    final int port = effectiveListenPort(configuredListenPort ?? kListenPortDefault);
    final String code = usablePairCode ?? '（未设）';
    return '接管会停掉它，并按当前设置重新启动宿主（配对码 $code，端口 $port）；'
        '取消则什么都不做，它会继续在服务。';
  }

  /// 盘点里那个"在服务"的外部宿主：优先能接管的那个，其次任一端口有响应的。
  HostInstanceConflict? _servingExternal(HostInstanceSurvey? survey) {
    if (survey == null) {
      return null;
    }
    final HostInstanceConflict? adoptable = survey.adoptable;
    if (adoptable != null && adoptable.isServing) {
      return adoptable;
    }
    for (final HostInstanceConflict conflict in survey.blocking) {
      if (conflict.isServing) {
        return conflict;
      }
    }
    return null;
  }

  /// 刷一次「本机有哪些被控端」。进入被控页时调，停止它之后也调。
  ///
  /// 自己这条被控在跑时不刷：那个宿主是本界面的，状态卡已经显示它了，
  /// 再画一张「正在运行」的卡只会让用户以为有两个。
  Future<void> refreshInventory() async {
    if (_inventoryBusy) {
      return;
    }
    if (_phase != ControlledPhase.idle &&
        _phase != ControlledPhase.failed &&
        _phase != ControlledPhase.conflict) {
      return;
    }
    _inventoryBusy = true;
    try {
      final HostInstanceSurvey survey = await _hostInstances.survey(expected: _surveyPlan());
      if (_disposed) {
        return;
      }
      _inventory = survey;
      _appendLog('controlled inventory adoptable=${survey.adoptable?.pid ?? '-'} '
          'blocking=${survey.blocking.length} stale=${survey.stale.length} '
          'serving=${_servingExternal(survey)?.pid ?? '-'}');
      _syncExternalWatch();
    } finally {
      _inventoryBusy = false;
      _notify();
    }
  }

  /// 外部宿主在服务时挂一个探活；没有了就立刻撤掉（空闲时不空转）。
  void _syncExternalWatch() {
    if (_disposed) {
      return;
    }
    final Duration? interval = _externalWatchInterval;
    final bool needed = interval != null &&
        _takeoverPrompt == null &&
        (_phase == ControlledPhase.idle ||
            _phase == ControlledPhase.failed ||
            _phase == ControlledPhase.conflict) &&
        _servingExternal(_inventory) != null;
    if (!needed) {
      _externalTimer?.cancel();
      _externalTimer = null;
      return;
    }
    _externalTimer ??= Timer.periodic(
      interval,
      (Timer _) => unawaited(_probeServingExternal()),
    );
  }

  /// 外部宿主还在吗？查 PID 存活——它被 kill 之后最直接的信号就是"这个 PID 没了"。
  ///
  /// 为什么不每秒去连一次它的端口：那次连接会被宿主当成一次对端接入记进它自己的日志，
  /// 而那条日志正是用户在界面上要读的东西。查 PID 不碰宿主的任何状态。
  /// 端口这一半事实由盘点负责（进页面、启动、以及这里一旦发现它没了的重盘）。
  Future<void> _probeServingExternal() async {
    final HostInstanceConflict? host = _servingExternal(_inventory);
    if (host == null) {
      _syncExternalWatch();
      return;
    }
    final bool alive = await _hostInstances.isAlive(host.pid);
    if (_disposed || alive) {
      return;
    }
    _appendLog('controlled serving_lost pid=${host.pid} port=${host.record?.port ?? '-'}');
    _externalTimer?.cancel();
    _externalTimer = null;
    // 先把界面收回到"没有人在服务"，再重盘确认：不让一次进程清单查询的耗时拖慢这句真话。
    _inventory = null;
    _notify();
    await refreshInventory();
    _syncExternalWatch();
  }

  /// 提示里选「接管」：停掉那个外部宿主，再用**自己的参数**起一个。
  ///
  /// 为什么不是"直接用它"：它的参数、配对码、端口都是它自己启动时的，界面既不能保证
  /// 与用户当前设置一致，也无法显示一个可靠的码。接管＝停掉它、按当前设置重起，
  /// 端口与配对码沿用设置（用户刚才在页面上看到的那两个值）。
  Future<void> confirmTakeover() async {
    final HostInstanceConflict? host = _takeoverPrompt;
    if (host == null) {
      return;
    }
    final String? code = usablePairCode;
    _takeoverPrompt = null;
    if (code == null) {
      _fail('还没有设定配对码（6–64 位）：先到设置里设一个，再接管已在运行的被控端');
      return;
    }
    final int generation = ++_generation;
    _setPhase(ControlledPhase.starting);
    final bool stopped = await _hostInstances.stop(host.pid, host.record?.startFileTime);
    if (generation != _generation || _disposed) {
      return;
    }
    _appendLog('controlled takeover_stop pid=${host.pid} ok=$stopped');
    if (!stopped) {
      _fail('没能停掉正在服务的宿主（PID ${host.pid}）：它可能已经退出，或需要管理员权限。');
      return;
    }
    _conflicts = const <HostInstanceConflict>[];
    _notices = const <HostInstanceConflict>[];
    await _startAuthorized(code, _listenMode);
  }

  /// 提示里选「取消」：什么都不做，只是重新盘一次，让界面继续如实显示「外部实例在服务」。
  Future<void> cancelTakeover() async {
    if (_takeoverPrompt == null) {
      return;
    }
    _takeoverPrompt = null;
    _appendLog('controlled takeover_cancelled');
    _notify();
    await refreshInventory();
  }

  /// 「接管它」：把已经在跑的那个宿主交给本界面。
  ///
  /// 走的是与"宿主 exit 3（锁被占）"完全相同的那条路（[_adoptAfterHeld]）：重新盘点一次，
  /// 判为可接管就接管，判不了就给冲突清单。路径只有一条，就不会出现"点按钮和自动接管
  /// 各有一套判据"这种分叉。
  Future<void> adoptRunningHost() async {
    final String? code = usablePairCode;
    if (code == null) {
      _fail('还没有设定配对码（6–64 位）：先到设置里设一个，再接管已在运行的被控端');
      return;
    }
    _failureMessage = null;
    _pairCode = code;
    await _adoptAfterHeld(++_generation);
  }

  /// 「停止它」：核对 PID + 创建时间之后停掉在运行的那个宿主。
  ///
  /// 停不掉要说清原因（权限、已经退出、身份对不上），不能静默回到"还在这儿"的状态。
  Future<void> stopRunningHost() async {
    final HostInstanceConflict? host = runningHost;
    if (host == null) {
      return;
    }
    if (_takeoverPrompt?.pid == host.pid) {
      _takeoverPrompt = null;
    }
    final bool stopped = await _hostInstances.stop(host.pid, host.record?.startFileTime);
    if (_disposed) {
      return;
    }
    _appendLog('controlled stop_running pid=${host.pid} ok=$stopped');
    if (!stopped) {
      _fail('没能停掉在运行的被控端（PID ${host.pid}）：它可能已经退出，或需要管理员权限。');
      return;
    }
    _conflicts = const <HostInstanceConflict>[];
    _notices = const <HostInstanceConflict>[];
    _failureMessage = null;
    if (_phase == ControlledPhase.conflict || _phase == ControlledPhase.failed) {
      _setPhase(ControlledPhase.idle);
    } else {
      _notify();
    }
    await refreshInventory();
  }

  /// 盘点用的"我会起什么"：没有可用配对码时给 null。
  ///
  /// 没有码就编不出参数摘要，也就无法判断"同版本、同配置"。给 null 的结果是如实的
  /// "在运行但接管不了"，而不是拿一份编出来的摘要去比、比中了再显示一个错的配对码。
  HostLaunchDescriptor? _surveyPlan() {
    final String? code = usablePairCode;
    return code == null ? null : _launcher.describe(pairCode: code, mode: _listenMode);
  }

  /// 接管中：宿主不是本进程起的，状态只能靠 PID 轮询（拿不到它的 stdout）。
  bool get isAdopted => _adoptedPid != null;

  /// 被接管的宿主 PID；null = 没有接管。
  int? get adoptedHostPid => _adoptedPid;

  /// 宿主日志尾部（只读快照，最新在后）。
  List<String> get hostLog => List<String>.unmodifiable(_hostLog);

  /// 单测用：接管时那条追读的句柄（生产代码不需要它）。
  @visibleForTesting
  AdoptedHostLogTail? get adoptedLogTail => _adoptedTail;

  /// 清空界面上的宿主日志。**不删磁盘日志文件**：宿主还在往那个文件里写，
  /// 清界面只是让"这一屏"回到空态（下次拉起宿主会重新开始记）。
  void clearHostLog() {
    if (_hostLog.isEmpty) {
      return;
    }
    // 接管中：日志还在宿主的文件里长着，只清缓冲会在下一拍原样长回来（1 秒后"清空无效"）。
    // 清界面 = 把读取水位推到文件末尾；不删文件（宿主还握着句柄）。
    _adoptedTail?.skipToEnd();
    _hostLog.clear();
    notifyListeners();
  }

  /// 本轮宿主日志的落盘路径；null = 还没起过 / 替身没有落盘。
  String? get hostLogPath => _hostLogPath;

  /// 用户在这一页选的连接方式：下一次「开启监听」按它决定宿主挂不挂信令。
  ///
  /// 为什么存在控制器里而不是页面里：托盘菜单也能发起监听，页面重建（切页签）也不该
  /// 把用户选的模式忘掉；而"这次到底挂了没有"必须与真正启动宿主的那个值同源。
  LinkMode get listenMode => _listenMode;

  /// 本次授权真正用的连接方式；idle 时为 null（这次没在听，谈不上模式）。
  LinkMode? get activeListenMode => _activeListenMode;

  /// 切换下一轮监听的连接方式。正在监听时只影响**下一次**（重启监听才换参数），
  /// 界面靠 [activeListenMode] 说"这次实际是哪条路"。
  void setListenMode(LinkMode mode) {
    if (mode == _listenMode) {
      return;
    }
    _listenMode = mode;
    _notify();
  }

  /// 宿主是否在监听（= 远端此刻有可能连进来）。
  bool get isListening =>
      _phase == ControlledPhase.waiting || _phase == ControlledPhase.controlling;

  /// 此刻本机是否真的在被人操作。
  bool get isBeingControlled => _phase == ControlledPhase.controlling;

  /// 启动即监听被前置条件挡下时，如实落到界面上（红灯 + 原因）。
  ///
  /// 为什么要有这个方法（人审 finding 3，NYCD-285）：自启入口不在页面里，它没有页面那道
  /// 「信令方式必须先选一台可用服务器」的闸门；如果它自己静默降级成直连，用户看到的是
  /// 「等待连接」而实际走的不是他选的方式。这里把同一句话交给界面，不静默也不假装成功。
  void reportAutoListenBlocked(String message) => _fail(message);

  /// 显式授权：接管已在运行的同一配置宿主，或者起一个新的。
  ///
  /// 三级处置（对应 B/C 两层）：
  ///   1. 本机没有同身份宿主 → 正常起进程；
  ///   2. 有，且是本版本、同配置 → **接管**（不新起、不报错，界面显示 PID 与端口）；
  ///   3. 有，但身份不明 / 版本或配置不符 → 进入 conflict，界面给一个
  ///      「停止并重新启动被控端」的按钮（不是把"去杀进程"丢给用户）。
  ///
  /// 红字只在"接管失败且自动处理也失败"时出现：判定本身能处理的事，不吓用户。
  Future<void> allow() async {
    if (_phase != ControlledPhase.idle &&
        _phase != ControlledPhase.failed &&
        _phase != ControlledPhase.conflict) {
      return;
    }
    // 配对码是**唯一凭证**且只能由用户设定：服务端不再下发随机码，
    // 不带码的注册会被 PAIR_CODE_REQUIRED 拒掉。所以这里不生成随机码——
    // 自动编一个别处看不到的码，等于把「谁在用这台机器」变成没人知道的事。
    final String? code = usablePairCode;
    if (code == null) {
      _fail('还没有设定配对码（6–64 位）：先到设置里设一个（长期有效，直到你修改），再点「开启监听」');
      return;
    }
    _failureMessage = null;
    _lastHostError = null;
    _listenPortFailure = null;
    _conflicts = const <HostInstanceConflict>[];
    _notices = const <HostInstanceConflict>[];
    // 盘点要 shell 出去查一次进程（几百毫秒到 1 秒）。用代次号挡掉"探测期间用户又点了
    // 断开 / 又点了一次允许"：两次允许同时跑到这里，后一次赢，前一次作废。
    final int generation = ++_generation;
    // 这次授权按用户此刻选的卡片走：直连 = 只开端口，信令 = 端口 + 注册到选中那台。
    // 读一次就固定下来：探测要几百毫秒，期间用户再点分段不该让 describe 与 start 分叉。
    final LinkMode mode = _listenMode;

    final HostLaunchDescriptor? plan = _launcher.describe(pairCode: code, mode: mode);
    final HostInstanceSurvey survey = await _hostInstances.survey(expected: plan);
    if (generation != _generation) {
      return;
    }
    _inventory = survey;
    _notices = survey.notices;
    _appendLog('controlled survey adoptable=${survey.adoptable?.pid ?? '-'} '
        'blocking=${survey.blocking.length} notices=${survey.notices.length} '
        'stale=${survey.stale.length}');
    // 本机已有宿主在服务：先问用户"要不要接管"，绝不静默停掉别人的进程、也绝不
    // 硬起一个去撞端口（2026-12-11 用户裁决）。取消就退回 idle，界面继续显示它在服务。
    final HostInstanceConflict? serving = _servingExternal(survey);
    if (serving != null) {
      _takeoverPrompt = serving;
      _appendLog('controlled takeover_prompt pid=${serving.pid} '
          'port=${serving.record?.port ?? '-'} kind=${serving.kind.name}');
      _syncExternalWatch();
      _notify();
      return;
    }
    if (survey.adoptable != null) {
      _adopt(survey.adoptable!, code, mode);
      return;
    }
    if (survey.blocking.isNotEmpty) {
      // 用户 2026-12-15：「经常出现已有被控端在运行…必须从根上解决，只需要一个」。
      // 桌面端是宿主生命周期的**唯一所有者**：发现非本次拉起的实例，直接停掉它再起自己那份，
      // 不再让用户在「停止并重新启动 / 取消」之间做选择（那条提示还会因为缓存了已退出进程
      // 而长期挂在那里——现场看到的就是这种僵尸状态）。
      if (await _replaceBlocking(survey.blocking)) {
        if (generation != _generation) return;
        await _startAuthorized(code, mode);
        return;
      }
      _setConflicts(survey.blocking);
      return;
    }
    await _startAuthorized(code, mode);
  }

  /// 用户点「停止并重新启动被控端」：先停掉冲突进程，再起自己的。
  ///
  /// 停进程要核对 PID + 创建时间（[HostInstanceService.stop]）：PID 会被复用，
  /// 只按 PID 杀会杀掉一个和本产品无关的进程。
  Future<void> resolveConflict() async {
    if (_phase != ControlledPhase.conflict) {
      return;
    }
    final String? code = usablePairCode;
    if (code == null) {
      _fail('还没有设定配对码（6–64 位）：先到设置里设一个，再点「开启监听」');
      return;
    }
    final List<HostInstanceConflict> conflicts = _conflicts;
    _failureMessage = null;
    final int generation = ++_generation;
    _setPhase(ControlledPhase.starting);
    for (final HostInstanceConflict conflict in conflicts) {
      final bool stopped =
          await _hostInstances.stop(conflict.pid, conflict.record?.startFileTime);
      if (generation != _generation) {
        return;
      }
      _appendLog('controlled stop pid=${conflict.pid} ok=$stopped');
      if (!stopped) {
        _fail('没能停掉已在运行的被控端（PID ${conflict.pid}）：'
            '它可能已经退出，或需要管理员权限。');
        return;
      }
    }
    _conflicts = const <HostInstanceConflict>[];
    await _startAuthorized(code, _listenMode);
  }

  /// 停止测试进程（与自己身份无关的那几个）：只提示，不阻止启动。
  Future<void> stopTestHosts() async {
    final List<HostInstanceConflict> notices = _notices;
    if (notices.isEmpty) {
      return;
    }
    for (final HostInstanceConflict notice in notices) {
      final bool stopped = await _hostInstances.stop(notice.pid, notice.record?.startFileTime);
      _appendLog('controlled stop_test pid=${notice.pid} ok=$stopped');
    }
    _notices = const <HostInstanceConflict>[];
    _notify();
  }

  /// 接管：直接使用已在运行的宿主。
  ///
  /// 它没有我们的 stdout，所以端口/配对码只能来自锁记录与本次设置；在线与否交给界面
  /// 与 PID 轮询，**不假装**知道它的会话状态。
  void _adopt(HostInstanceConflict conflict, String pairCode, LinkMode mode) {
    final HostInstanceRecord record = conflict.record!;
    final int generation = ++_generation;
    _process = null;
    _cancelStreams();
    _adoptedPid = record.pid;
    _adoptedStartFileTime = record.startFileTime;
    _adoptedStartedAt = conflict.startedAt;
    _restartCount = 0;
    _pairCode = pairCode;
    // 接管来的宿主用的是它自己启动时的配置；能显示的事实只有"当前选中哪一台"。
    // 模式取自接管判定用的那份参数（摘要相同 ⇒ 它当时就是这么起的）。
    _activeListenMode = mode;
    _activeSignalingServer = mode == LinkMode.direct ? null : _signalingServer?.call();
    _port = record.port;
    _sessionPin = null;
    _appliedInputs = 0;
    _controllingSince = null;
    _framesPerSecond = null;
    _kilobitsPerSecond = null;
    _peerName = null;
    _conflicts = const <HostInstanceConflict>[];
    _appendLog('controlled adopt pid=${record.pid} port=${record.port} '
        'reason=same_version_same_config');
    debugPrint('controlled adopt pid=${record.pid} reason=same_version_same_config');
    _setPhase(ControlledPhase.waiting);
    _startAdoptedWatch(generation);
  }

  /// 宿主以 exit 3（锁被占）退出后的补救：按接管路径重新判定一次。
  Future<void> _adoptAfterHeld(int generation) async {
    final String? code = _pairCode;
    if (code == null) {
      _fail('被控宿主报告本机已有另一个在运行，但本次授权没有配对码');
      return;
    }
    final LinkMode mode = _listenMode;
    final HostLaunchDescriptor? plan = _launcher.describe(pairCode: code, mode: mode);
    final HostInstanceSurvey survey = await _hostInstances.survey(expected: plan);
    if (generation != _generation) {
      return;
    }
    _inventory = survey;
    _notices = survey.notices;
    if (survey.adoptable != null) {
      _adopt(survey.adoptable!, code, mode);
      return;
    }
    if (survey.blocking.isNotEmpty) {
      _setConflicts(survey.blocking);
      return;
    }
    _fail('本机已有另一个被控端在运行，但没能接管它（记录缺失或进程已退出）。请稍后重试。');
  }

  /// 停掉挡路的那些实例（PID + 创建时间双重核对），成功返回 true。
  ///
  /// 为什么不是"停一个再问一次"：现场最容易出现的是「一个真在跑的旧宿主 + 一堆已退出的记录」，
  /// 逐个交互会让用户点很多次。这里只对**确实还在**的进程动手，已经退出的直接算通过。
  Future<bool> _replaceBlocking(List<HostInstanceConflict> blocking) async {
    bool ok = true;
    for (final HostInstanceConflict c in blocking) {
      final bool stopped = await _hostInstances.stop(c.pid, c.record?.startFileTime);
      _appendLog('controlled replace_blocking pid=${c.pid} ok=$stopped');
      // 进程本来就已经退出（stop 返回 false 且 PID 已不在）也算通过：它不占端口。
      if (!stopped && !await _pidGone(c.pid)) {
        ok = false;
      }
    }
    if (ok) {
      _conflicts = const <HostInstanceConflict>[];
      _notices = const <HostInstanceConflict>[];
    }
    return ok;
  }

  /// PID 是否已经不存在（用于区分「停不掉」与「本来就没有」）。
  /// PID 是否已经不存在：用同一套盘点问一次，而不是新增一个「查进程」接口。
  Future<bool> _pidGone(int pid) async {
    try {
      final HostInstanceSurvey survey = await _hostInstances.survey();
      final bool listed = survey.blocking.any((HostInstanceConflict c) => c.pid == pid) ||
          survey.notices.any((HostInstanceConflict c) => c.pid == pid) ||
          (survey.adoptable?.pid == pid);
      return !listed;
    } catch (_) {
      return false;
    }
  }

  void _setConflicts(List<HostInstanceConflict> conflicts) {
    _conflicts = conflicts;
    _resetSessionFields();
    _setPhase(ControlledPhase.conflict);
  }

  /// 起宿主的公共入口：清一次会话状态，然后交给 [_startHost]。
  Future<void> _startAuthorized(String pairCode, LinkMode mode) async {
    final int generation = ++_generation;
    // 起自己的宿主之前那份盘点就过期了：留着它会让"被控端正在运行"那张卡在本界面
    // 起的那个人身上复活（它显示的是上一次盘中看到的别人）。
    _inventory = null;
    _takeoverPrompt = null;
    _selfStartedAt = null;
    _adoptedPid = null;
    _adoptedStartFileTime = null;
    _adoptedStartedAt = null;
    _cancelAdoptedWatch();
    _hostLogPath = null;
    _pairCode = pairCode;
    _activeListenMode = mode;
    _activeSignalingServer = mode == LinkMode.direct ? null : _signalingServer?.call();
    _port = null;
    _sessionPin = null;
    _identityFirstCreated = false;
    _appliedInputs = 0;
    _controllingSince = null;
    _framesPerSecond = null;
    _kilobitsPerSecond = null;
    _peerName = null;
    _restartCount = 0;
    _hostLog.clear();
    _setPhase(ControlledPhase.starting);
    await _startHost(generation, pairCode, mode);
  }

  /// 接管后确认它真的还在：我们没有它的退出事件，只能轮询 PID。
  void _startAdoptedWatch(int generation) {
    _cancelAdoptedWatch();
    unawaited(_startAdoptedLogTail(generation));
    final Duration? interval = _adoptedProbeInterval;
    if (interval == null) {
      return;
    }
    _adoptedTimer = Timer.periodic(interval, (Timer timer) async {
      final int? pid = _adoptedPid;
      if (pid == null || generation != _generation) {
        timer.cancel();
        return;
      }
      final bool alive = await _hostInstances.isAlive(pid);
      if (alive || generation != _generation || _adoptedPid != pid) {
        return;
      }
      timer.cancel();
      _adoptedPid = null;
      _adoptedStartFileTime = null;
      _appendLog('controlled adopt_lost pid=$pid');
      _resetSessionFields();
      _setPhase(ControlledPhase.idle);
    });
  }

  void _cancelAdoptedWatch() {
    _adoptedTimer?.cancel();
    _adoptedTimer = null;
    _cancelAdoptedLogTail();
  }

  /// 接管来的宿主没有 stdout：它的日志只能从磁盘上那一份按 PID 追读。
  ///
  /// 读到的行一律走 [_onStdout]（同一条解析、同一份日志缓冲）：接管与自启在界面上必须
  /// 等价，否则「接管之后状态不动、日志空白」就是必然结果——而不是偶发的显示问题。
  Future<void> _startAdoptedLogTail(int generation) async {
    final int? pid = _adoptedPid;
    if (pid == null) {
      return;
    }
    String? path;
    try {
      path = await _adoptedLogPath(pid);
    } on Object {
      path = null;
    }
    if (generation != _generation || _adoptedPid != pid) {
      return;
    }
    if (path == null) {
      // 找不到就如实说一句：界面宁可显示"拿不到这台宿主的日志"，也不要装成空日志。
      _appendLog('controlled adopt_log_missing pid=$pid');
      _notify();
      return;
    }
    _hostLogPath = path;
    final AdoptedHostLogTail tail = AdoptedHostLogTail(
      logPath: path,
      // 日志文件的行带「时间戳 通道」前缀，宿主原话在它后面：不拆回原话，解析器一条都认不出。
      onLine: (String line) => _onStdout(generation, stripHostLogPrefix(line)),
      // 构造参数默认 1 秒；显式传 null = 关掉定时器（单测手动 drainOnce，避免时钟与测试抢节奏）。
      pollInterval: _adoptedLogPollInterval ?? const Duration(days: 1),
    );
    _adoptedTail = tail;
    _notify();
    await tail.start();
  }

  void _cancelAdoptedLogTail() {
    _adoptedTail?.stop();
    _adoptedTail = null;
  }

  /// 「立即重启被控」：断开（杀掉正听老端口的宿主）再按**当前设置**重新允许。
  ///
  /// 为什么是一次点击而不是让用户点两下：中间那一下"停"会让页面回到未被控，
  /// 用户很容易以为流程结束了——然后拿着一张写着新端口的界面去连一个没人监听的端口。
  Future<void> restartHost() async {
    final ControlledPhase phase = _phase;
    // failed 也要能重启：宿主异常退出后停在 failed 的意思是"授权还在、进程没了"，
    // 不是"用户没允许"。不给这条路，唯一出路就是重新点允许——重做他刚做过的事。
    if (phase != ControlledPhase.waiting &&
        phase != ControlledPhase.controlling &&
        phase != ControlledPhase.starting &&
        phase != ControlledPhase.failed) {
      return;
    }
    await deny();
    await allow();
  }

  /// 起宿主进程并把它的三条流接上状态机。
  ///
  /// 单独一层是为了自愈：重启与首次启动必须走**同一段**接线，否则"重启用尽"与
  /// "首次启动失败"迟早长出两套不同的收尾（一套记得清日志，一套忘了）。
  Future<void> _startHost(int generation, String pairCode, LinkMode mode) async {
    final ControlledHostProcess process;
    try {
      process = await _launcher.start(pairCode: pairCode, mode: mode);
    } on ControlledHostExecutableMissing catch (error) {
      if (generation == _generation) {
        _fail(error.toString());
      }
      return;
    } catch (error) {
      if (generation == _generation) {
        _fail('被控宿主启动失败：$error');
      }
      return;
    }
    if (generation != _generation) {
      // 启动途中已被断开：这一轮进程不属于任何授权，立刻收掉。
      process.kill();
      return;
    }
    _process = process;
    _selfStartedAt = _now();
    _hostLogPath = process.logPath;
    _stdout = process.stdoutLines.listen((String line) => _onStdout(generation, line));
    _stderr = process.stderrLines.listen((String line) => _onStderr(generation, line));
    unawaited(process.exitCode.then((int code) => _onExit(generation, process, code)));
  }

  /// 一键断开：杀进程、等它真的退出，再回到「未被控」。
  ///
  /// 接管来的宿主没有进程句柄，走另一条路：核对 PID + 创建时间后停掉它。
  /// "停止被控"只有一个含义——注入能力消失；接管不等于没有进程要停。
  Future<void> deny() async {
    _takeoverPrompt = null;
    _restartTimer?.cancel();
    _restartTimer = null;
    final int? adopted = _adoptedPid;
    if (adopted != null) {
      _cancelAdoptedWatch();
      _adoptedPid = null;
      final int? start = _adoptedStartFileTime;
      _adoptedStartFileTime = null;
      final int generation = ++_generation;
      _setPhase(ControlledPhase.stopping);
      final bool stopped = await _hostInstances.stop(adopted, start);
      // await 期间用户可能又点了「开启监听」或页面已销毁：旧 deny 不许把新一轮的
      // 字段与阶段清回 idle（否则新宿主在跑、界面却显示未监听）。
      if (generation != _generation || _disposed) {
        return;
      }
      _resetSessionFields();
      _restartCount = 0;
      _setPhase(ControlledPhase.idle);
      if (!stopped) {
        _fail('没能停掉已接管的被控端（PID $adopted）：它可能已经退出，或需要管理员权限。');
      }
      return;
    }
    final ControlledHostProcess? process = _process;
    if (process == null) {
      if (_phase == ControlledPhase.idle) {
        return;
      }
      // conflict / failed / starting（进程还没回来）：没有进程可杀，撤回这次授权即可。
      // 代次号必须自增：启动途中的进程回来时会看到代次不符，从而被立刻收掉。
      ++_generation;
      _conflicts = const <HostInstanceConflict>[];
      _notices = const <HostInstanceConflict>[];
      _resetSessionFields();
      _restartCount = 0;
      _setPhase(ControlledPhase.idle);
      return;
    }
    final int generation = ++_generation;
    _process = null;
    _cancelStreams();
    if (_phase != ControlledPhase.failed) {
      _setPhase(ControlledPhase.stopping);
    }
    process.kill();
    try {
      await process.exitCode;
    } catch (_) {
      // 进程已经没了（或退出码读不到）：断开的目的（注入能力消失）已经达到。
    }
    if (generation != _generation || _disposed) {
      return;
    }
    _resetSessionFields();
    _restartCount = 0;
    _setPhase(ControlledPhase.idle);
  }

  void _onStdout(int generation, String line) {
    if (generation != _generation) {
      return;
    }
    _appendLog(line);
    final ControlledHostSignal? signal = parseControlledHostLine(line);
    if (signal == null) {
      return;
    }
    if (signal.port != null) {
      _port = signal.port;
      // 端口真的绑上了：之前那次失败已经过时，留在界面上就是一句假话。
      _listenPortFailure = null;
    }
    if (signal.signalingAddress != null) {
      // 宿主说它挂在哪台：这是"现在到底能不能被信令找到"的唯一事实来源。
      _hostSignalingAddress = signal.signalingAddress;
    }
    if (signal.signalingRegistered) {
      // 信令注册成功：宿主确认了这个码已被服务端受理（码值本身由本机持有，日志里只有占位）。
      _signalingOnline = true;
    }
    if (signal.linkState != null) {
      _applyLinkState(signal);
    }
    if (signal.spkiPin != null) {
      _sessionPin = signal.spkiPin;
    }
    if (signal.identityFirstCreated) {
      _identityFirstCreated = true;
    }
    if (signal.appliedInputs != null) {
      _appliedInputs = signal.appliedInputs!;
    }
    if (signal.framesPerSecond != null) {
      _framesPerSecond = signal.framesPerSecond;
    }
    if (signal.kilobitsPerSecond != null) {
      _kilobitsPerSecond = signal.kilobitsPerSecond;
    }
    if (signal.peerName != null) {
      _peerName = signal.peerName;
    }
    if (signal.sessionDone) {
      // 一条会话结束**不等于**授权结束：`--serve` 起的宿主是长驻的（NYCD-145 双路武装之后
      // 更是刻意如此，一场跑完它接着等下一个主控端）。界面必须跟着回到「在线」，
      // 否则主控端已经断开，本机还写着「有会话」并给一颗「断开被控」——那个按钮对着一场
      // 不存在的会话（2026-12-05 现场）。进程真的退出时由 [_onExit] 收尾（现在它不会）。
      //
      // 只清**这一场**的量：配对码与端口是授权的，留着才能立刻接下一场。
      _appliedInputs = 0;
      _controllingSince = null;
      // **不清** _sessionPin：持久身份（NYCD-171）下它跨重启稳定，界面该继续显示同一个指纹；
      // 清掉会让用户以为每场会话都换了证书。
      _framesPerSecond = null;
      _kilobitsPerSecond = null;
      _peerName = null;
      if (_process != null && _phase == ControlledPhase.controlling) {
        _setPhase(ControlledPhase.waiting);
        return;
      }
      _notify();
      return;
    }
    if (signal.srpOk) {
      // 配对通过 = 注入路径已开：从这一刻起本机真的能被操作。
      _controllingSince = _now();
      _appliedInputs = 0;
      _setPhase(ControlledPhase.controlling);
      return;
    }
    if (signal.port != null && _phase == ControlledPhase.starting) {
      _setPhase(ControlledPhase.waiting);
      return;
    }
    _notify();
  }

  /// 把一行 `signaling_state` 落到界面状态上。
  ///
  /// 「在线」以宿主的话为准，不以"端口开着"为准：被控端能听端口而信令上已经没它，
  /// 正是这次 P0 的现场。重连中要留下次数与下次重试时刻，界面才有话可说。
  void _applyLinkState(ControlledHostSignal signal) {
    final ControlledSignalingLinkState state = signal.linkState!;
    _signalingLinkState = state;
    if (state == ControlledSignalingLinkState.online) {
      _signalingOnline = true;
      _signalingAttempt = 0;
      _signalingRetryAt = null;
      _signalingLinkReason = null;
      _stopSignalingTicker();
      return;
    }
    _signalingOnline = false;
    _signalingLinkReason = null;
    if (state == ControlledSignalingLinkState.reconnecting) {
      _signalingAttempt = signal.linkAttempt ?? (_signalingAttempt + 1);
      _signalingRetryAt =
          _now().add(Duration(milliseconds: signal.linkNextInMs ?? 0));
      _signalingLinkReason = signal.linkReason;
      _startSignalingTicker();
      return;
    }
    // disabled（本次启动没挂信令）/ stopped（监护已停）：没有"正在重试"这回事，
    // 计数与倒计时都清零，界面回到静态文案。
    _signalingAttempt = 0;
    _signalingRetryAt = null;
    _stopSignalingTicker();
  }

  void _startSignalingTicker() {
    final Duration? interval = _signalingTickerInterval;
    if (interval == null || _signalingTicker != null) {
      return;
    }
    _signalingTicker = Timer.periodic(interval, (Timer _) => _notify());
  }

  void _stopSignalingTicker() {
    _signalingTicker?.cancel();
    _signalingTicker = null;
  }

  void _onStderr(int generation, String line) {
    if (generation != _generation || line.trim().isEmpty) {
      return;
    }
    _lastHostError = line.trim();
    // stderr 也进日志区并加前缀：用户把这段贴给运维时，得能分清哪一行是报错。
    _appendLog('[stderr] ${line.trim()}');
    final ListenPortFailure? failure = parseHostListenFailure(_lastHostError!);
    if (failure != null && failure != _listenPortFailure) {
      // 只有这一行能让界面知道"端口没绑上"：宿主在此之后的动作是重试，不会报第二句。
      _listenPortFailure = failure;
      _notify();
    }
  }

  /// 追加一行宿主日志：被控页的尾部缓冲（[kHostLogLines] 行）+ 日志页的缓冲。
  void _appendLog(String line) {
    final String text = line.trimRight();
    if (text.isEmpty) {
      return;
    }
    _hostLog.add(text);
    if (_hostLog.length > kHostLogLines) {
      _hostLog.removeRange(0, _hostLog.length - kHostLogLines);
    }
    _uiLog?.add('$kHostLogPrefix$text');
  }

  void _onExit(int generation, ControlledHostProcess process, int code) {
    if (generation != _generation || !identical(process, _process)) {
      return;
    }
    _process = null;
    _cancelStreams();
    // 退出这件事本身要留一行（2026-12-10，COL-242）：现场只有 `meta host exited code=-1`，
    // 没有阶段、没有自愈余量，事后分不清「用户断开」「自愈用尽」还是「我们杀错了人」。
    _appendLog('── 宿主退出 code=$code phase=${_phase.name} '
        'restart=$_restartCount/${_restart.maxAttempts} ──');
    // 端口绑不上是**确定性**失败：退避重启三次只会让用户晚三倍看到同一句真话。
    // 身份/配置类错误不进重试是同一条纪律（见 CREW.md「安全错误不许被重试逻辑洗掉」）。
    final ListenPortFailure? portFailure = _listenPortFailure;
    if (portFailure != null &&
        code != 0 &&
        _phase == ControlledPhase.starting &&
        portFailure.port == effectiveListenPort(configuredListenPort ?? kListenPortDefault)) {
      _fail(listenPortFailureText(portFailure.port, portFailure.reason));
      return;
    }
    if (code == 3 && _phase == ControlledPhase.starting) {
      // 竞态：另一个宿主在我们探测之后、启动之前拿到了锁（它自己打了一行 held 退出）。
      // 这不是失败——按接管路径再走一遍，绝不要当成"异常退出"去自愈重启三次。
      _appendLog('宿主报告本机已有另一个被控端（held），改走接管判定');
      unawaited(_adoptAfterHeld(generation));
      return;
    }
    final bool abnormal = code != 0 && _phase != ControlledPhase.stopping;
    if (abnormal && _restartCount < _restart.maxAttempts && _pairCode != null) {
      // 自愈：同一条授权内重启宿主，配对码不变（远端可以照旧重连）。
      // 只清"这条会话"的量，不动授权本身——授权仍然是用户点的那一次。
      _restartCount++;
      _appendLog('── 宿主异常退出（退出码 $code），重启第 $_restartCount/'
          '${_restart.maxAttempts} 次（配对码不变）──');
      _failureMessage = null;
      _port = null;
      _sessionPin = null;
      _appliedInputs = 0;
      _controllingSince = null;
      _framesPerSecond = null;
      _kilobitsPerSecond = null;
      _peerName = null;
      _setPhase(ControlledPhase.starting);
      final String restartCode = _pairCode!;
      // 自愈重启沿用这一轮授权的连接方式：换了模式就等于换了一套参数，
      // 那时该由用户重新点一次「开启监听」，不该由重启悄悄改掉。
      final LinkMode restartMode = _activeListenMode ?? _listenMode;
      _restartTimer?.cancel();
      _restartTimer = Timer(_restart.delay, () {
        _restartTimer = null;
        if (generation == _generation) {
          unawaited(_startHost(generation, restartCode, restartMode));
        }
      });
      return;
    }
    if (abnormal) {
      // 自愈预算用尽：端口已经没有主人，但**授权仍然是用户点的那一次**——配对码要留着，
      // 否则「重启被控」拿不到码，用户只能从头再点一遍允许（现场就卡在这里：
      // 明明只是宿主崩了，界面却说「被控未启动」，唯一的出路是重新授权）。
      _failAfterCrash('被控宿主异常退出（${_lastHostError ?? '退出码 $code'}），'
          '已重启 $_restartCount 次仍失败；点「重启被控」再试一次');
      return;
    }
    _resetSessionFields();
    // 正常退出 = 会话结束或宿主被停：两种都回到未授权，不留在「等待」。
    _restartCount = 0;
    _setPhase(ControlledPhase.idle);
  }

  void _fail(String message) {
    _failureMessage = message;
    _resetSessionFields();
    _setPhase(ControlledPhase.failed);
  }

  /// 崩过之后的失败：**保留授权**（配对码），只清这一场会话的量。
  ///
  /// 与 [_fail] 的唯一差别是 `_pairCode` 不清。把它清掉的代价不是"少一个字段"，
  /// 而是界面上再也说不清"这个人是被控状态还是没被控状态"，用户被迫重新授权。
  void _failAfterCrash(String message) {
    final String? code = _pairCode;
    _failureMessage = message;
    // 信令在线、端口、对端这些"这一场"的量照旧清掉（宿主已经没了，界面不许还写着在线），
    // 只把授权放回去。
    _resetSessionFields();
    _pairCode = code;
    _setPhase(ControlledPhase.failed);
  }

  void _resetSessionFields() {
    _listenPortFailure = null;
    _signalingOnline = false;
    _hostSignalingAddress = null;
    _signalingLinkState = null;
    _signalingAttempt = 0;
    _signalingRetryAt = null;
    _signalingLinkReason = null;
    _activeSignalingServer = null;
    _activeListenMode = null;
    _stopSignalingTicker();
    _adoptedPid = null;
    _adoptedStartFileTime = null;
    _cancelAdoptedWatch();
    _pairCode = null;
    _port = null;
    _sessionPin = null;
    _identityFirstCreated = false;
    _appliedInputs = 0;
    _controllingSince = null;
    _framesPerSecond = null;
    _kilobitsPerSecond = null;
    _peerName = null;
  }

  /// 取消对宿主输出的订阅。
  ///
  /// 不 await：取消本身只为「不再派发」，而迟到的事件已经由代次号挡掉；
  /// 在 widget 测试的假时钟里 await 一个流的 cancel 会挂住整条 deny 链。
  void _cancelStreams() {
    final StreamSubscription<String>? out = _stdout;
    final StreamSubscription<String>? err = _stderr;
    _stdout = null;
    _stderr = null;
    unawaited(out?.cancel());
    unawaited(err?.cancel());
  }

  void _setPhase(ControlledPhase phase) {
    if (_disposed) {
      return;
    }
    _phase = phase;
    // 阶段一变，「外部宿主在服务」这条探活要不要挂也跟着变：只有不在授权里
    // （idle/failed/conflict）时才需要别人替我们盯着它。
    _syncExternalWatch();
    _notify();
  }

  void _notify() {
    if (!_disposed) {
      notifyListeners();
    }
  }

  @override
  void dispose() {
    _disposed = true;
    _stopSignalingTicker();
    ++_generation;
    _cancelAdoptedWatch();
    _externalTimer?.cancel();
    _externalTimer = null;
    _restartTimer?.cancel();
    _restartTimer = null;
    _process?.kill();
    _process = null;
    super.dispose();
  }
}

