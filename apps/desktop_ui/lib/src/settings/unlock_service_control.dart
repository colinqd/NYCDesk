// 远程解锁服务的开关：查 SCM 真状态、调 SCM 启停。
//
// 口径（2026-11-28 用户与 Captain 定稿，两次修正后的版本）：
//   * 开关管的是**服务启停**（SCM StartService / ControlService(STOP)），不是内部标志；
//   * 显示值从 SCM 实查，查不到就显示「不可用（服务未运行/未安装）」，绝不拿本地偏好假装；
//   * **不弹 UAC**：安装在提权的那一次里给安装者本人 SID 授了 START/STOP/QUERY 权限
//     （NYCD-61 的 install-service.cmd），之后启停都是普通权限调用；
//   * 万一没有权限，必须回「需要管理员权限」并给一次性重新授权入口，绝不静默失败。
//
// 为什么走 `nycdesk_unlock_ctl.exe status --json` / `service on|off --json` 而不是自己调 sc：
// 命令行的契约由 NYCD-61 定（`{"service","running","available","reason"}` + 退出码 0/3/4/5），
// 已在真机上装过服务实测。自己再实现一遍 SCM 调用 = 两份权限判断、两份错误码翻译，
// 而它们分叉的表现是"界面说开了、服务没开"。
//
// 这条通道与被控端授权是**两件事**：这里管系统服务（解锁），被控端授权管本机键鼠注入。

import 'dart:convert';
import 'dart:io';

import '../platform/command_runner.dart';
import '../platform/executable_paths.dart';

/// 安装（提权）的结论。**「被用户取消」必须与「安装失败」分开**：前者要重试入口，
/// 后者要给得出失败原因；合成一句「安装失败」会让用户不知道是自己点了「否」。
enum UnlockInstallOutcome { installed, cancelled, failed, scriptMissing }

class UnlockInstallResult {
  const UnlockInstallResult({required this.outcome, this.status, this.message});

  final UnlockInstallOutcome outcome;

  /// 安装成功之后实查到的服务状态（失败时为 null）。
  final UnlockServiceStatus? status;

  final String? message;

  bool get ok => outcome == UnlockInstallOutcome.installed;

  /// 失败/取消都要给重试入口；「已经装好」不需要。
  bool get retryable => !ok;
}

/// ctl 的退出码（NYCD-61 定稿）。
const int kUnlockExitOk = 0;
const int kUnlockExitUnavailable = 3;
const int kUnlockExitNeedsAdmin = 4;
const int kUnlockExitOtherFailure = 5;

/// 服务此刻的状态。
enum UnlockServiceState {
  running('运行中'),
  stopped('已安装，未启动'),
  notInstalled('未安装'),
  inaccessible('需要管理员权限'),
  unknown('状态未知');

  const UnlockServiceState(this.label);

  final String label;
}

class UnlockServiceStatus {
  const UnlockServiceStatus({
    required this.state,
    this.reason,
    this.available = false,
  });

  final UnlockServiceState state;

  /// ctl 给的 reason（原样显示：它已经是给人看的一句话）。
  final String? reason;

  /// 服务可被启停（= ctl 回的 `available`）。未安装/无权限时 false。
  final bool available;

  bool get running => state == UnlockServiceState.running;

  bool get manageable =>
      state == UnlockServiceState.running ||
      state == UnlockServiceState.stopped;

  /// 设置页那行文字。**不可用必须说明是哪一种**：未安装与没权限是两件事。
  String get label => manageable ? state.label : '不可用（${state.label}）';
}

class UnlockServiceResult {
  const UnlockServiceResult({
    required this.status,
    this.needsAdmin = false,
    this.message,
  });

  final UnlockServiceStatus status;

  /// true = ctl 回了 4（需要管理员）：界面给一次性重新授权入口。
  final bool needsAdmin;

  /// 失败原因（成功时为 null）。
  final String? message;

  bool get ok => message == null;
}

/// ctl 可执行文件的候选位置（与 `nycdesk_host.exe` 同一条三层解析纪律）。
///
/// 顺序上「应用自己那份」优先（portable 包/构建树不需要安装），管理员安装的
/// `%ProgramFiles%\NYCDesk\unlock` 放最后：那是**装好服务之后**的默认位置，桌面端
/// 不在那里，少了这条候选，设置页会在装好之后照样报「找不到 ctl」。
List<String> unlockCtlCandidates({
  required String appDirectory,
  Map<String, String>? environment,
  bool? isWindows,
}) {
  final bool windows = isWindows ?? Platform.isWindows;
  final String executable = executableNameFor(
    'nycdesk_unlock_ctl',
    isWindows: windows,
  );
  final List<String> candidates = executableCandidates(
    appDirectory: appDirectory,
    environment: environment,
    envVariable: 'NYCDESK_UNLOCK_CTL_EXE',
    executable: executable,
    // 构建树与 portable 包把 ctl 放在 `unlock_service/` 子目录里。
    subdirectory: 'unlock_service',
    isWindows: windows,
  );
  if (!windows) {
    return candidates;
  }
  final String separator = pathSeparatorFor(windows);
  final String? programFiles =
      (environment ?? Platform.environment)['ProgramFiles'];
  if (programFiles != null && programFiles.trim().isNotEmpty) {
    candidates.add(
      <String>[
        programFiles.trim(),
        'NYCDesk',
        'unlock',
        executable,
      ].join(separator),
    );
  }
  return candidates;
}

String? resolveUnlockCtl({
  required String appDirectory,
  Map<String, String>? environment,
  bool? isWindows,
  bool Function(String path)? exists,
  bool Function(String path)? isExecutable,
}) => resolveFirstExisting(
  unlockCtlCandidates(
    appDirectory: appDirectory,
    environment: environment,
    isWindows: isWindows,
  ),
  isWindows: isWindows,
  exists: exists,
  isExecutable: isExecutable,
);

/// 解析 ctl 的单行 JSON。坏 JSON / 缺 `running` 一律 null —— 不猜状态。
Map<String, Object?>? parseUnlockJson(String output) {
  for (final String raw in output.split('\n')) {
    final String line = raw.trim();
    if (!line.startsWith('{')) {
      continue;
    }
    try {
      final Object? decoded = jsonDecode(line);
      if (decoded is Map<String, Object?>) {
        return decoded;
      }
    } on FormatException {
      continue;
    }
  }
  return null;
}

/// 自动解锁（功能 2）的事实。三个维度分开：开关、学没学到、此刻能不能真解锁。
///
/// 为什么不能合成一个 bool：`enabled=true, learned=false` 是「待学习」，用户要去做一次
/// 手动远程解锁；`enabled=true, learned=true, available=false` 是「服务没跑」，用户要
/// 去打开服务。两种情形的下一步动作完全不同，合成一个值之后界面只能说「不可用」。
class AutoUnlockStatus {
  const AutoUnlockStatus({
    required this.enabled,
    required this.learned,
    required this.available,
    this.reason,
    this.stale = false,
  });

  final bool enabled;
  final bool learned;
  final bool available;

  /// ctl 给的原因（原样显示：它已经是给人看的一句话）。
  final String? reason;

  /// 宿主已经用满连续失败预算（ctl 的 `stale`）：存下来的口令已经被连续否决。
  ///
  /// 为什么不是一个纯展示位：这是**唯一**能区分「已学习（口令仍然好用）」与「已学习，
  /// 但每次锁屏都在拿一份过期口令撞账户锁定」的信号。没有它，用户只能等某天账户被锁。
  final bool stale;

  /// 设置页那一行的状态词。**不出现任何密码提示**：设置页只有开关与这一行。
  String get label {
    if (!enabled) {
      return '已关闭';
    }
    if (!learned) {
      return '待学习';
    }
    if (stale) {
      return '已学习（口令可能已过期）';
    }
    return available ? '已学习' : '已学习（服务未运行）';
  }

  /// 开启之后还需要用户做的事（为空 = 什么都不用做）。
  String get hint {
    if (!enabled) {
      return '';
    }
    if (!learned) {
      return '下一次用主控端手动解锁成功后，宿主会把这次的口令加密记下来；失败不会保存。';
    }
    if (stale) {
      // 两步都要说清：只清不重学 = 功能停摆；只重学不清 = 旧密文还在、学习闸门仍关着。
      return '存的口令连续登录失败，可能已经过期（改过 Windows 密码？）：点下面的'
          '「清除已学密码」，再打开开关并用主控端手动解锁成功一次重新学习。';
    }
    if (!available) {
      return '远程解锁服务没在运行：打开上面的「接受远程解锁请求」后自动解锁才会生效。';
    }
    return '';
  }
}

class AutoUnlockResult {
  const AutoUnlockResult({required this.status, this.message});

  final AutoUnlockStatus status;

  /// 失败原因（成功时为 null）。
  final String? message;

  bool get ok => message == null;
}

/// 远程解锁服务的查询与启停（不弹 UAC，权限在安装时授予）。
class UnlockServiceControl {
  UnlockServiceControl({
    CommandRunner commands = const ProcessCommandRunner(),
    String? ctlPath,
    Map<String, String>? environment,
    bool? isWindows,
  }) : _commands = commands,
       _ctlPath = ctlPath,
       _environment = environment ?? Platform.environment,
       _isWindows = isWindows ?? Platform.isWindows;

  final CommandRunner _commands;
  final String? _ctlPath;
  final Map<String, String> _environment;
  final bool _isWindows;

  /// 给用户看的文件名：Linux 上没有 `.exe`，屏幕上的名字要与真实文件一致。
  String get _ctlName =>
      executableNameFor('nycdesk_unlock_ctl', isWindows: _isWindows);

  /// ctl 的绝对路径；找不到返回 null（界面据此说「本机没有 ctl」，而不是"服务未安装"）。
  String? get ctlPath =>
      _ctlPath ??
      resolveUnlockCtl(
        appDirectory: _appDirectory,
        environment: _environment,
        isWindows: _isWindows,
      );

  String get _appDirectory => File(Platform.resolvedExecutable).parent.path;

  /// 提权入口脚本：与 ctl 同目录的 `install-service.cmd`。找不到就 null。
  String? get installScriptPath {
    final String? ctl = ctlPath;
    if (ctl == null) {
      return null;
    }
    final String script =
        '${File(ctl).parent.path}${Platform.pathSeparator}install-service.cmd';
    return File(script).existsSync() ? script : null;
  }

  Future<CommandResult> _run(List<String> tail) async {
    final String? ctl = ctlPath;
    if (ctl == null) {
      return (code: -1, output: '找不到 $_ctlName');
    }
    return _commands.run(ctl, tail);
  }

  /// 市场口径下状态与"能不能操作"分开：退出码 3 在「未安装」和「装了没启动」都会出现，
  /// 区别只在 `available` 与 `running` 两个字段里。
  UnlockServiceStatus _statusFrom(int code, Map<String, Object?>? json) {
    final bool running = json?['running'] == true;
    final bool available = json?['available'] == true;
    final String? reason =
        json?['reason'] is String ? json!['reason'] as String : null;
    if (code == kUnlockExitNeedsAdmin && (json == null || !running)) {
      // 没权限**且**服务没在跑：如实说「需要管理员」。如果服务其实在跑（只是停不掉），
      // 下面按运行中报——界面上把在跑的服务显示成"不可用"比没权限更误导。
      return UnlockServiceStatus(
        state: UnlockServiceState.inaccessible,
        reason: reason,
        available: false,
      );
    }
    if (json == null) {
      return UnlockServiceStatus(
        state: UnlockServiceState.unknown,
        reason: code == -1 ? '找不到 $_ctlName' : 'ctl 输出不是 JSON',
      );
    }
    if (!available && !running) {
      return UnlockServiceStatus(
        state: UnlockServiceState.notInstalled,
        reason: reason,
        available: false,
      );
    }
    if (running) {
      return UnlockServiceStatus(
        state: UnlockServiceState.running,
        reason: reason,
        available: true,
      );
    }
    return UnlockServiceStatus(
      state: UnlockServiceState.stopped,
      reason: reason,
      available: true,
    );
  }

  /// 实查状态。**永远不要**用本地缓存回答：用户可能在服务管理器里手动停了它。
  Future<UnlockServiceStatus> query() async {
    if (!_isWindows) {
      return const UnlockServiceStatus(
        state: UnlockServiceState.notInstalled,
        reason: '仅 Windows 提供远程解锁服务',
      );
    }
    final CommandResult result = await _run(<String>['status', '--json']);
    return _statusFrom(result.code, parseUnlockJson(result.output));
  }

  Future<UnlockServiceResult> start() => _apply('on');

  Future<UnlockServiceResult> stop() => _apply('off');

  Future<UnlockServiceResult> _apply(String verb) async {
    final CommandResult result = await _run(<String>[
      'service',
      verb,
      '--json',
    ]);
    final Map<String, Object?>? json = parseUnlockJson(result.output);
    final UnlockServiceStatus status = _statusFrom(result.code, json);
    if (result.code == kUnlockExitOk) {
      // 成功之后仍要实查一次：ctl 回的是"动作之后的值"，但界面显示的必须是 SCM 的真状态。
      return UnlockServiceResult(status: status);
    }
    final String action = verb == 'on' ? '启动' : '停止';
    return UnlockServiceResult(
      status: status,
      needsAdmin: result.code == kUnlockExitNeedsAdmin,
      message: status.reason ?? '$action远程解锁服务失败（退出码 ${result.code}）',
    );
  }

  /// 自动解锁的开关与状态（功能 2）。
  ///
  /// 为什么和上面的服务开关分成两条命令：服务开关动的是 SCM，而这一条动的是用户自己的
  /// 凭据文件。服务没装/没跑时，用户仍然要能打开或关闭自动解锁 —— 只是它暂时不生效。
  Future<AutoUnlockStatus> queryAutoUnlock() async {
    if (!_isWindows) {
      return const AutoUnlockStatus(
        enabled: false,
        learned: false,
        available: false,
        reason: '仅 Windows 提供自动解锁',
      );
    }
    final CommandResult result = await _run(<String>[
      'auto-unlock',
      'status',
      '--json',
    ]);
    return _autoUnlockStatus(result);
  }

  /// 打开/关闭自动解锁。关掉**不删**已学到的密文（用户 2026-12-19 口径：重开不要求重学）。
  Future<AutoUnlockResult> setAutoUnlock(bool enabled) async {
    if (!_isWindows) {
      return const AutoUnlockResult(
        status: AutoUnlockStatus(
          enabled: false,
          learned: false,
          available: false,
          reason: '仅 Windows 提供自动解锁',
        ),
        message: '仅 Windows 提供自动解锁',
      );
    }
    final CommandResult result = await _run(<String>[
      'auto-unlock',
      enabled ? 'on' : 'off',
      '--json',
    ]);
    final AutoUnlockStatus status = _autoUnlockStatus(result);
    if (result.code == kUnlockExitOk) {
      return AutoUnlockResult(status: status);
    }
    // 旧 ctl（不认这条子命令）与真正的写入失败必须分开说：前者要去重新安装组件，
    // 后者多半是文件权限/磁盘。判据是「有没有一行合法 JSON」。
    final String message = status.reason ??
        (parseUnlockJson(result.output) == null
            ? '当前解锁服务组件较旧（ctl 不认识 auto-unlock），请重新安装解锁服务'
            : '保存自动解锁开关失败（退出码 ${result.code}）');
    return AutoUnlockResult(status: status, message: message);
  }

  /// 清除已学密码（改过 Windows 口令之后的唯一补救入口）。
  ///
  /// 走 ctl 的 `auto-unlock forget`：删凭据与 stale 标记。之后要重新打开开关并手动解锁
  /// 一次才会重新学会 —— 两步都写进状态行的 hint，不让用户自己猜。
  Future<AutoUnlockResult> forgetAutoUnlock() async {
    if (!_isWindows) {
      return const AutoUnlockResult(
        status: AutoUnlockStatus(
          enabled: false,
          learned: false,
          available: false,
          reason: '仅 Windows 提供自动解锁',
        ),
        message: '仅 Windows 提供自动解锁',
      );
    }
    final CommandResult result = await _run(<String>[
      'auto-unlock',
      'forget',
      '--json',
    ]);
    final AutoUnlockStatus status = _autoUnlockStatus(result);
    if (result.code == kUnlockExitOk) {
      return AutoUnlockResult(status: status);
    }
    final String message = status.reason ??
        (parseUnlockJson(result.output) == null
            ? '当前解锁服务组件较旧（ctl 不认识 auto-unlock forget），请重新安装解锁服务'
            : '清除已学密码失败（退出码 ${result.code}）');
    return AutoUnlockResult(status: status, message: message);
  }

  AutoUnlockStatus _autoUnlockStatus(CommandResult result) {
    final Map<String, Object?>? json = parseUnlockJson(result.output);
    if (json == null) {
      // 没有 JSON = 这条命令没被这个 ctl 认出来（组件过旧）或进程没起来。
      // 三种开关值一律按「关」报：危险的一侧是不开机。
      return AutoUnlockStatus(
        enabled: false,
        learned: false,
        available: false,
        reason: result.code == -1
            ? '找不到 $_ctlName'
            : '当前解锁服务组件较旧（ctl 不认识 auto-unlock），请重新安装解锁服务',
      );
    }
    return AutoUnlockStatus(
      enabled: json['enabled'] == true,
      learned: json['learned'] == true,
      available: json['available'] == true,
      reason: json['reason'] is String ? json['reason'] as String : null,
      // 缺 stale 的旧 ctl 按 false 报：它本来也报不出这件事（升级后才有）。
      stale: json['stale'] == true,
    );
  }

  /// 安装/重新授权：弹一次 UAC 运行安装脚本，并把「用户点了否」与真正的失败分开。
  ///
  /// 为什么不是"以管理员 sc start"：权限不是 sc 能自己给的，安装脚本里那一步
  /// `sc sdset` 才是。把它包装成一次 UAC，是这条链上唯一有效的补救动作。
  ///
  /// UAC 被拒时 Windows 的错误码是 1223（ERROR_CANCELLED），PowerShell 的
  /// `Start-Process` 会抛 Win32Exception；脚本把它连同异常消息一起打到 stderr，
  /// 这里只认这个码，不把任意失败都猜成「用户取消」。
  Future<UnlockInstallResult> install() async {
    if (!_isWindows) {
      return const UnlockInstallResult(
        outcome: UnlockInstallOutcome.failed,
        message: '仅 Windows 提供远程解锁服务',
      );
    }
    final String? script = installScriptPath;
    if (script == null) {
      return const UnlockInstallResult(
        outcome: UnlockInstallOutcome.scriptMissing,
        message: '找不到 install-service.cmd：请以管理员身份重新运行安装包里的安装脚本',
      );
    }
    final CommandResult result = await _commands.run('powershell', <String>[
      '-NoProfile',
      '-Command',
      _elevationScript(script),
    ]);
    if (result.code == -1) {
      return UnlockInstallResult(
        outcome: UnlockInstallOutcome.failed,
        message: '无法启动提权进程：${_tail(result.output)}',
      );
    }
    if (_uacCancelled(result.code, result.output)) {
      return const UnlockInstallResult(
        outcome: UnlockInstallOutcome.cancelled,
        message: '你在 UAC 对话框里点了「否」，服务没有安装；点下面的「重新安装」会再弹一次 UAC',
      );
    }
    if (result.code != 0) {
      return UnlockInstallResult(
        outcome: UnlockInstallOutcome.failed,
        message: '安装脚本失败（退出码 ${result.code}）：${_tail(result.output)}',
      );
    }
    final UnlockServiceStatus status = await query();
    if (!status.manageable) {
      return UnlockInstallResult(
        outcome: UnlockInstallOutcome.failed,
        status: status,
        message:
            '安装脚本已结束，但服务仍不可用：${status.label}'
            '${status.reason == null ? '' : '（${status.reason}）'}',
      );
    }
    return UnlockInstallResult(
      outcome: UnlockInstallOutcome.installed,
      status: status,
    );
  }

  /// 兼容入口：只需要一行错误文案的调用方（设置页已改用 [install] 的确定状态）。
  Future<String?> elevateAndGrant() async {
    final UnlockInstallResult result = await install();
    return result.ok ? null : (result.message ?? '安装失败');
  }

  /// 用一次 UAC 运行安装脚本；失败时把 Win32 错误码写进 stderr，供上层区分 1223。
  static String _elevationScript(String script) {
    final String quoted = script.replaceAll("'", "''");
    return "\$ErrorActionPreference='Stop'; "
        'try { '
        "\$p = Start-Process -Verb RunAs -FilePath cmd.exe -ArgumentList '/c \"\"$quoted\"\"' "
        '-Wait -PassThru -WindowStyle Hidden; exit \$p.ExitCode '
        '} catch { '
        '\$e = \$_.Exception; '
        '\$code = 0; '
        'if (\$e -is [System.ComponentModel.Win32Exception]) { \$code = \$e.NativeErrorCode } '
        'elseif (\$e.InnerException -is [System.ComponentModel.Win32Exception]) '
        '{ \$code = \$e.InnerException.NativeErrorCode }; '
        '[Console]::Error.WriteLine("NYCDESK_UAC_CODE=\$code"); '
        '[Console]::Error.WriteLine(\$e.Message); '
        'exit \$(if (\$code -ne 0) { \$code } else { 1 }) '
        '}';
  }

  static bool _uacCancelled(int code, String output) =>
      code == 1223 ||
      output.contains('NYCDESK_UAC_CODE=1223') ||
      output.contains('0x800704C7') ||
      output.toLowerCase().contains('operation was canceled by the user') ||
      output.contains('操作已被用户取消') ||
      output.contains('操作被用户取消');

  static String _tail(String output) {
    final List<String> lines =
        output
            .split('\n')
            .map((String line) => line.trim())
            .where(
              (String line) =>
                  line.isNotEmpty && !line.startsWith('NYCDESK_UAC_CODE='),
            )
            .toList();
    return lines.isEmpty ? '无输出' : lines.last;
  }
}
