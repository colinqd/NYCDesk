import 'dart:async';
import 'dart:io';

import 'package:flutter/material.dart';
import 'package:window_manager/window_manager.dart';

import 'file_manager_main.dart';
import 'native/desktop_native.dart';
import 'src/camera/camera_window.dart';
import 'src/controlled/adopted_host_log.dart';
import 'src/controlled/auto_listen.dart';
import 'src/controlled/autostart.dart';
import 'src/controlled/controlled_host.dart';
import 'src/controlled/controlled_session_controller.dart';
import 'src/controlled/listen_port.dart';
import 'src/connect/device_history.dart';
import 'src/connect/link_mode.dart';
import 'src/connect/server_book.dart';
import 'src/connect/signaling_servers.dart';
import 'src/connect/signaling_servers_controller.dart';
import 'src/endpoint/endpoint_config.dart';
import 'src/file_manager/file_manager_window_host.dart';
import 'src/pairing/pairing_gateway.dart';
import 'src/pairing/pairing_page.dart';
import 'src/clipboard/clipboard.dart';
import 'src/platform/platform_gateway.dart';
import 'src/platform/system_notification.dart';
import 'src/platform/window_activation.dart';
import 'src/settings/desktop_settings.dart';
import 'src/settings/identity_probe.dart';
import 'src/session/control_panel.dart';
import 'src/session/session_fullscreen.dart';
import 'src/settings/log_buffer.dart';
import 'src/settings/signaling_file.dart';
import 'src/settings/unlock_service_control.dart';
import 'src/transfer/file_transfer.dart';
import 'src/shell/app_shell.dart';
import 'src/shell/restore_repaint.dart';
import 'src/shell/confirm_dialog.dart';
import 'src/shell/theme.dart';
import 'src/tray/app_tray.dart';
import 'src/trust/bundled_manifest.dart';
import 'src/trust/desktop_trust.dart';
import 'src/trust/dev_trust.dart';

/// 窗口最小尺寸：低于这个宽度，左侧导航 + 内容区的两栏会开始互相挤压。
const Size kMinimumWindowSize = Size(900, 640);

/// 启动时停在哪个页签，由**编译期** define 决定（`--dart-define=NYCDESK_INITIAL_TAB=controlled`）。
///
/// 为什么要它：验收要在真实窗口里截「被控端 / 配对页」两张图，而点导航栏意味着
/// 往真实桌面投递输入（2026-11-30 事故之后一律禁止）。编译期常量在发布包里没有值，
/// 行为与没有这段代码时完全一致——它不是运行期开关，改不了已发布二进制的行为。
///
/// 返回 null = 没有指定，跟着设置文件里的 `last_tab` 走（首次启动落在首页）。
const String kInitialTabDefine = String.fromEnvironment('NYCDESK_INITIAL_TAB');

/// 启动即打开文件管理窗口，由**编译期** define 决定
/// （`--dart-define=NYCDESK_OPEN_FILE_MANAGER=1`）。
///
/// 为什么需要它：验收要在真机上证明「点「文件」开出来的是一扇独立的 OS 顶层窗口」，
/// 而在真实桌面上点按钮/拖窗口等于往用户桌面投递输入 —— 2026-11-30 事故之后一律禁止。
/// 编译期常量在发布包里没有值，行为与没有这段代码时完全一致，也改不了已发布二进制
/// （与 [kInitialTabDefine] 同一个约定）。
const String kOpenFileManagerDefine = String.fromEnvironment('NYCDESK_OPEN_FILE_MANAGER');

/// 启动时默认选中的连接方式，由**编译期** define 决定
/// （`--dart-define=NYCDESK_INITIAL_LINK_MODE=signaling`）。
///
/// 与 [kInitialTabDefine] 同一个理由：验收要在真实窗口里截「信令服务器」那一节的图，
/// 而切分段控件意味着往真实桌面投递输入。发布包里没有值，行为与没有这段代码时一致。
const String kInitialLinkModeDefine = String.fromEnvironment('NYCDESK_INITIAL_LINK_MODE');

/// 单实例锁：`%LOCALAPPDATA%/NYCDesk/.instance.lock` 上的排他锁。
///
/// 返回 null = 已有实例持有这把锁。进程退出时句柄随系统关闭，残留的锁文件不会挡住下次启动
/// （文件锁是内核对象，不是"文件存在即锁"那种会留死的做法）。
/// 降级重启时等旧进程放锁的上限与间隔。
///
/// 渲染降级会重启进程（见 runner 的 `RelaunchWithSoftwareRenderer`）：新进程起来时旧进程
/// 可能还没退完，锁还在它手上。立刻判「已有实例」会让降级变成「程序自己消失」，所以这里
/// 有界地等一会儿。**只在被降级拉起来时等**：手动双击第二份仍然立刻判「已有实例」，
/// 不让用户白等 5 秒。
const int kRelaunchLockWaitMs = 5000;
const int kRelaunchLockPollMs = 200;

/// 抢不到锁时还要不要再等：只有「被降级拉起来」且没到上限才等。
bool shouldKeepWaitingForInstanceLock({required bool relaunched, required int waitedMs}) =>
    relaunched && waitedMs < kRelaunchLockWaitMs;

Future<_SingleInstance> _acquireSingleInstanceLock() async {
  try {
    final String base = Platform.environment['LOCALAPPDATA'] ??
        Platform.environment['XDG_STATE_HOME'] ??
        Directory.systemTemp.path;
    final Directory dir = Directory('$base${Platform.pathSeparator}NYCDesk');
    dir.createSync(recursive: true);
    final RandomAccessFile handle =
        File('${dir.path}${Platform.pathSeparator}.instance.lock').openSync(mode: FileMode.write);
    final bool relaunched = Platform.environment['NYCDESK_RELAUNCH'] == '1';
    final Stopwatch waited = Stopwatch()..start();
    while (true) {
      try {
        handle.lockSync(FileLock.exclusive);
        if (relaunched && waited.elapsedMilliseconds > 0) {
          debugPrint('[nycdesk] 降级重启：等了 ${waited.elapsedMilliseconds}ms 拿到单实例锁');
        }
        return _SingleInstance(handle, alreadyRunning: false);
      } on FileSystemException {
        if (!shouldKeepWaitingForInstanceLock(
          relaunched: relaunched,
          waitedMs: waited.elapsedMilliseconds,
        )) {
          handle.closeSync();
          if (relaunched) {
            debugPrint('[nycdesk] 降级重启：等了 ${waited.elapsedMilliseconds}ms 仍抢不到单实例锁，退出');
          }
          return const _SingleInstance(null, alreadyRunning: true);
        }
        await Future<void>.delayed(const Duration(milliseconds: kRelaunchLockPollMs));
      }
    }
  } on Object catch (error) {
    // 锁机制本身不可用时**不拦启动**：宁可少一层保护，也不要让用户完全打不开应用。
    // 这条与"已有实例"必须分开——把"锁坏了"当成"已在运行"会让应用彻底打不开。
    debugPrint('[nycdesk] 单实例锁不可用（$error），继续启动');
    return const _SingleInstance(null, alreadyRunning: false);
  }
}

/// 持有单实例锁的那个句柄：必须是库级引用，不能让 GC 回收（见 main()）。
_SingleInstance? _instanceGuard;

/// 单实例探测结果：`alreadyRunning` 与"锁不可用"是两件事，不能混成一个 null。
class _SingleInstance {
  const _SingleInstance(this.handle, {required this.alreadyRunning});

  /// 持有到进程结束（不主动 close）：句柄活着锁才成立。
  final RandomAccessFile? handle;
  final bool alreadyRunning;
}

Future<void> main(List<String> args) async {
  WidgetsFlutterBinding.ensureInitialized();
  // 文件管理窗口是**另一个 Flutter 引擎**（desktop_multi_window 的子窗口）：它跑的是
  // 同一个 main()，靠入口参数分派（见 file_manager_main.dart 的第一段注释）。
  //
  // 必须在单实例锁、设置文件、DLL 之前分出去：
  //   * 子引擎去抢那把锁会把自己判成「已有实例」，然后一扇空窗；
  //   * 加载 DLL 会让一个窗口多持一份会话（两份事件流、两套超时）；
  //   * 读设置会让子窗口去过一遍画质迁移。
  if (isFileManagerWindowEntry(args)) {
    await runFileManagerWindow(args);
    return;
  }
  // 只有真实进程入口尝试加载 DLL；widget 测试构造 NycDeskApp 时不触发。
  // NYCDESK_AUTOCONNECT=host:port 时启动即自动连接（交互式桌面画面目测用；
  // 不影响默认交互路径，环境变量缺省时行为完全不变）。
  String? autoHost;
  String? autoPort;
  String? autoCode;
  // 格式 host:port[:code]。code 省略时保持 null —— 表示「不启用 SRP」。
  //
  // 原实现省略时填占位值 '000000'，而 client_runner.cpp:601 判的是
  // `!config.srp_code.empty()`：只要非空就发起 SRP，host 没开 --require-code 时
  // 不应答，客户端干等整个 SRP 窗口（当年写死 10s，现在是 SessionBudget::auth_ms）
  // 后报 SRP_TIMEOUT。实测：不带 code 必超时、
  // 带 :310002 且 host 同码时通过。空串在下游已是「未启用 SRP」语义
  // （ffi_pairing_gateway.dart:182 `code.isEmpty ? '未启用'`），故 null → '' 正确。
  final String? auto = Platform.environment['NYCDESK_AUTOCONNECT'];
  // 两种写法，靠 '@' 分开（与界面上的两种连接方式一一对应）：
  //   host:port[:code]    直连被控端（既有口径，脚本都在用）
  //   code@host:port      经信令服务器连接（v1.21 NYCD-178）
  // 合成一种写法会让"这个地址到底是服务器还是被控端"只能靠猜 —— 那正是 NYCD-151 的病根。
  bool autoSignaling = false;
  if (auto != null && auto.contains(':')) {
    final int at = auto.indexOf('@');
    if (at > 0) {
      final String codeText = auto.substring(0, at);
      final String address = auto.substring(at + 1);
      final int colon = address.lastIndexOf(':');
      if (colon > 0) {
        autoHost = address.substring(0, colon);
        autoPort = address.substring(colon + 1);
        autoCode = codeText;
        autoSignaling = true;
      }
    } else {
      final List<String> parts = auto.split(':');
      autoHost = parts[0];
      autoPort = parts.length > 1 ? parts[1] : null;
      autoCode = parts.length > 2 ? parts[2] : null;
    }
  }
  // 单实例：被控端是"一个常驻角色"，第二个实例会让同一个监听端口、同一份设备身份
  // 互相踩（症状是随机失败，最难查）。所以第二个实例直接退出，不建窗口。
  // 挂到库级变量上：RandomAccessFile 没人引用时会被 finalizer close，
  // 内核锁随句柄一起消失——实测第二个实例照样起来了（2026-11-30 真机）。
  _instanceGuard = await _acquireSingleInstanceLock();
  final _SingleInstance instance = _instanceGuard!;
  if (instance.alreadyRunning) {
    // 静默退出＝用户看到"双击没反应"。先把已有窗口（可能正躲在托盘里）叫到前台再退。
    final bool activated = activateExistingWindow();
    debugPrint('[nycdesk] 已有实例在运行（窗口${activated ? '已置前' : '没找到'}），本进程退出（单实例）');
    exit(0);
  }

  final EndpointPaths paths = EndpointPaths.forCurrentPlatform();

  // 日志：先装采集，后面每一步（含失败）都会进面板与文件。
  final String logDirectory = defaultLogDirectory();
  final LogBuffer log = installLogCapture(
    buffer: LogBuffer(filePath: '$logDirectory${Platform.pathSeparator}desktop-ui.log'),
  );
  await log.rotateIfNeeded();

  // 设置：读一次并缓存在 store 里；被控宿主启动时读的是缓存（改完下次开启监听即生效）。
  final SettingsStore settingsStore = SettingsStore(paths: SettingsPaths.forCurrentPlatform());
  final DesktopSettings settings = await settingsStore.load();
  // 文件管理窗口的几何与技术偏好同住这一份设置文件；写盘的是**主窗口**，
  // 子窗口只把矩形报回来（它不去读设置，理由见 file_manager_main.dart 开头）。
  OsFileManagerWindowLauncher.instance = OsFileManagerWindowLauncher(settings: settingsStore);
  if (settings.loadWarning != null) {
    debugPrint('[nycdesk] 设置：${settings.loadWarning}');
  }

  // 信令端点来自产物目录的 signaling.json（打包时生成，不写进源码）：
  // 它现在只是列表里的**建议值**（「建议值 · 还没保存」那一行），用户保存之后就不再依赖它。
  final String appDirectory = File(Platform.resolvedExecutable).parent.path;
  final SignalingFileResult signalingFile = loadSignalingFile(appDirectory);
  if (signalingFile.error != null) {
    debugPrint('[nycdesk] 信令：${signalingFile.error}（${signalingFile.path}）');
  }

  // 信令服务器列表：被控页、配对页与宿主启动参数读的都是这一份。
  // 坏文件按空表读；旧版只记一个「上次用的地址」的 signaling-last.json 在这里一次性导入。
  final SignalingServersController signalingServers = SignalingServersController(
    store: SignalingServerListStore(paths: SignalingServerListPaths.forCurrentPlatform()),
    suggestion: signalingFile.config == null
        ? null
        : SignalingSuggestion(
            addr: signalingFile.config!.address,
            pin: signalingFile.config!.caPin,
          ),
  );
  await signalingServers.load();
  if (signalingServers.warning != null) {
    debugPrint('[nycdesk] 信令服务器列表：${signalingServers.warning}');
  }

  // 窗口最小尺寸：内容区在这个尺寸之下会开始重叠（导航栏 + 两栏卡片）。
  if (Platform.isWindows || Platform.isLinux) {
    try {
      await windowManager.ensureInitialized();
      await windowManager.setMinimumSize(kMinimumWindowSize);
    } catch (error) {
      debugPrint('设置窗口最小尺寸失败：$error');
    }
  }

  // Flutter Windows 引擎缺陷（COL-275，2026-12-11 现场）：窗口从最小化恢复后合成器
  // 不重绘，整片留白——被控端采集并传给主控端的正是这块白色，用户看到的
  // 「桌面图像空白」就是它。补偿只在「最小化→恢复/获得焦点」后做一次 1px 尺寸变化，
  // 判据与动作见 restore_repaint.dart；普通获得焦点不补（不闪）。
  if (Platform.isWindows) {
    windowManager.addListener(
      RestoreRepaintListener(gate: RestoreRepaintGate(), nudge: forceRepaintAfterRestore),
    );
  }

  // 被控状态只活在这一次进程里：App 启动时一定是「未被控」，没有落盘、没有自动恢复。
  final ControlledSessionController controlled = ControlledSessionController(
    launcher: ProcessControlledHostLauncher(
      // 每次启动宿主时读一次当前设置与**当时选中**的那台服务器：换服务器之后，
      // 下一次「开启监听」就该注册到新的那台，不需要重启 App。
      settings: () => settingsStore.current?.controlled ?? const ControlledSettings(),
      signalingServer: () => signalingServers.selectedEntry,
    ),
    signaling: signalingFile,
    // 被控页那行「画质：…」用当前设置拼，改完设置不必重启 App 才看到数字。
    qualitySummary: () =>
        describeControlledQuality(settingsStore.current?.controlled ?? const ControlledSettings()),
    // 被控页拿它对比"设置里写的端口"与"宿主实际在听的端口"：两者不一致时明说改端口
    // 只在下一次授权生效，而不是让用户以为设置已经改到了正在跑的宿主上。
    configuredListenPort: () => settingsStore.current?.controlled.listenPort ?? kListenPortDefault,
    // 被控页那行「信令」与宿主启动参数读的是同一份选中项。
    signalingServer: () => signalingServers.selectedEntry,
    // 用户在设置里固定过配对码就用它；没填（空）= 还没设码，开启监听会被拒绝（空码不再现生成）。
    fixedPairCode: () => settingsStore.current?.controlled.pairCode ?? '',
    // 只有截图入口会传非默认值（见 [kInitialLinkModeDefine]）。
    initialListenMode: linkModeFromName(kInitialLinkModeDefine),
    // 自愈：宿主异常退出时在同一授权内重启（配对码不变），最多 3 次。
    // 这条只在真实进程里打开：widget 测试拿到的是"一次失败就是一次失败"。
    //
    // **它不等于授权**：重启沿用用户点过的那一次授权，永远不会自己发起授权。
    restart: const ControlledRestartPolicy(),
    // 宿主是独立进程，它的 stdout/stderr 只落在 host-*.log；日志页读的是那一份
    // LogBuffer。把宿主每一行 tee 进去，日志页才有内容（2026-12-14 现场）。
    uiLog: log,
  );
  // App 一启动就盘一次"本机有没有别的宿主在服务"：命令行手工起的那个会让手机直接连上，
  // 而用户眼里界面还停在首页——不盘的话，第一句问话就是「我没开被控，它怎么连上的？」
  // （2026-12-11 现场）。被控页每次进入也会再盘一次，两处走同一个盘点。
  //
  // 「监听自启」（设置页，用户 2026-12-18）排在盘点之后：盘点先看清本机有没有别人在服务，
  // 再走 allow() 那条与按钮完全相同的链路（接管/替换/起进程），界面上的灯与按钮因此
  // 一上来就是真实相位，而不是一个乐观的假"等待连接"。
  unawaited(controlled.refreshInventory().then((_) async {
    await startAutoListen(
      controller: controlled,
      settings: settingsStore.current ?? const DesktopSettings(),
      log: (String line) => debugPrint('[nycdesk] $line'),
    );
  }));
  // 开机自启（设置页「启动」）：查询/开关走 AutostartController（reg.exe / schtasks.exe），
  // 真相留在注册表/计划任务里，设置文件不存这个布尔值。非 Windows 为 null ——
  // 设置页会照实说"这台机器没有这一项"，而不是画一个点了没反应的开关。
  final AutostartController? autostart = Platform.isWindows ? AutostartController() : null;
  final GlobalKey<NavigatorState> navigatorKey = GlobalKey<NavigatorState>();
  // 托盘菜单「设置」用它把壳切到设置页（壳自己不去够托盘）。
  final ShellTabRequest tabRequest = ShellTabRequest();
  AppTrayController? tray;
  if (Platform.isWindows || Platform.isLinux) {
    tray = AppTrayController(
      session: controlled,
      onFirstMinimize: () => showSystemNotification(
        title: 'NYCDesk 已最小化到托盘',
        // 文案必须和右键菜单一致：菜单上叫「显示主页面」就别说成「显示窗口」。
        body: '双击托盘图标显示主页面；右键可设置 / $kControlledStopLabel / 退出。'
            '图标可能收在任务栏的「隐藏的图标」里。',
      ),
      onCloseRequested: () async {
        // 关闭≠退出：先明确告诉用户"它去哪了、怎么回来、怎么真退出"，
        // 首次允许勾选"不再提示"。不解释就最小化，用户会以为程序坏了。
        final bool quiet = settingsStore.current?.closeToTrayNoticeDisabled ?? false;
        final BuildContext? context = navigatorKey.currentContext;
        if (!quiet && context != null) {
          final bool? dontAsk = await showDialog<bool>(
            context: context,
            builder: (BuildContext dialogContext) => _CloseToTrayDialog(),
          );
          if (dontAsk == true) {
            final DesktopSettings current = settingsStore.current ?? const DesktopSettings();
            await settingsStore.save(current.copyWith(closeToTrayNoticeDisabled: true));
          }
        }
        // 主窗口收起来，漂在外面的文件管理窗口也要收：否则「关掉程序」之后
        // 桌面上还留着一扇翻不了目录的窗（它拿不到会话，只会报连接断了）。
        await OsFileManagerWindowLauncher.instance?.closeAll();
        await windowManager.hide();
      },
      onTrayUnavailable: () async {
        // 托盘坏掉时关窗会退出程序：必须当面说清，否则用户点"关闭"得到的是"程序没了"。
        final BuildContext? context = navigatorKey.currentContext;
        if (context == null) {
          return;
        }
        await showDialog<void>(
          context: context,
          barrierDismissible: false,
          builder: (BuildContext dialogContext) => AlertDialog(
            key: const Key('trayUnavailableDialog'),
            title: const Text('本机托盘不可用，本次关闭将退出程序'),
            content: const Text('这台机器上放不了托盘图标（Windows 托盘被系统或安全软件挡住），'
                '窗口一关就没有任何入口把它找回来，所以关闭等于退出。\n\n'
                '要接着用：重新打开 NYCDesk 即可，被控状态不会因为关闭而保留。'),
            actions: <Widget>[
              TextButton(
                key: const Key('trayUnavailableConfirm'),
                onPressed: () => Navigator.of(dialogContext).pop(),
                child: const Text('退出 NYCDesk'),
              ),
            ],
          ),
        );
      },
      onMissingPairCode: () async {
        // 用户是从托盘点「开启监听」进来的，窗口刚回来；只在被控页留一行红字
        // 等于让他再找一次。直接说清 + 给一个去设置的入口。
        final BuildContext? context = navigatorKey.currentContext;
        if (context == null) {
          return;
        }
        final bool goSettings = await showConfirmDialog(
          context,
          dialogKey: const Key('trayMissingPairCodeDialog'),
          title: const Text('需要先设定配对码'),
          content: const Text('配对码是唯一的进门凭证，没设码就没法被控。'
              '它长期有效，直到你修改——设好之后把配对码告诉对方即可。'),
          cancelLabel: '知道了',
          confirmLabel: '去设置',
          confirmKey: const Key('trayMissingPairCodeGoSettings'),
        );
        if (goSettings) {
          tabRequest.request(ShellTab.settings);
        }
      },
      openSettingsPage: () => tabRequest.request(ShellTab.settings),
      // 被控页只有**壳内**这一种渲染：托盘把窗口叫回来之后切页签，而不是 push 一个
      // 没有状态栏的第二份被控页。两套渲染意味着两处状态词，那正是这次要删的东西。
      openControlledPage: () => tabRequest.request(ShellTab.controlled),
    );
    try {
      await tray.init();
    } catch (error) {
      // 托盘不可用（缺 AppIndicator 之类）不拦启动，但被控页与顶部指示仍然可用。
      debugPrint('托盘初始化失败：$error');
      tray = null;
    }
    // 「图标在但点不动」这类现象，先看这行日志判它是不是被判成不可用（关窗会退出而不是隐藏）。
    debugPrint('[nycdesk] 托盘可用=${tray?.trayReady}');
  }

  // 登录自启：`--autostart` 表示这次是自启拉起来的 —— 直接停在托盘，不抢前台。
  // 写这个入口的是安装脚本注册的计划任务 / Run 键；它只影响"谁把进程叫起来"，不影响授权。
  final bool startedByAutostart = Platform.executableArguments.contains('--autostart');
  if (startedByAutostart && tray != null) {
    debugPrint('[nycdesk] 登录自启：窗口保持隐藏，停在托盘');
    await windowManager.hide();
  }

  // 配对与文件通道共用同一个原生实例：`createPlatformGateways` 只能调一次，
  // 调两次就是两个 `nycdesk_create`、两条会话。
  final PlatformGateways platform = createPlatformGateways();
  runApp(NycDeskApp(
    tabRequest: tabRequest,
    gateway: platform.pairing,
    // 文件通道挂在会话线程上；库里没有 v1.16 的 transfer 导出时为 null，
    // 界面据此禁用入口而不是给一个按下去必失败的按钮。
    fileTransfer: platform.fileTransfer,
    camera: platform.camera,
    audioChannel: platform.audioChannel,
    videoChannel: platform.videoChannel,
    hostAudioChannel: platform.hostAudioChannel,
    privacyScreenChannel: platform.privacyScreenChannel,
    lockScreenChannel: platform.lockScreenChannel,
    unlockServiceChannel: platform.unlockServiceChannel,
    unlockChannel: platform.unlockChannel,
    recordingChannel: platform.recordingChannel,
    clipboardChannel: platform.clipboardChannel,
    // 端点三层来源（内置默认 < %PROGRAMDATA%/nycdesk/endpoint.json < 用户填写）在这里接线：
    // 只有真实进程入口读文件，widget 测试注入自己的 store。
    endpointStore: EndpointStore(paths: paths),
    serverBookStore: ServerBookStore(paths: ServerBookPaths.forCurrentPlatform()),
    // 「成功连接过的设备」：与服务器簿同目录的另一份文件。它由连接成功写入，
    // 用户不在这里手填——混进服务器簿，删一条历史就等于删掉一个可选目标。
    deviceHistoryStore: FileDeviceHistoryStore(paths: DeviceHistoryPaths.forCurrentPlatform()),
    // 信令服务器列表：与服务器簿同目录的另一份文件 —— 那是**被控端**的簿，
    // 信令地址写进去就会重演 NYCD-151（把信令服务器当被控端去拨）。
    signalingServers: signalingServers,
    settingsStore: settingsStore,
    initialSettings: settings,
    // 身份（pin）来源：只看签名 manifest（W1.5）。验签走 native DLL 的 v1.11 原语；
    // DLL 缺失时 verifier 返回 null，信任取值会以「本机无法验签」明确失败——
    // 绝不会因此"放行任意证书"。
    trust: DesktopTrust(
      paths: paths,
      verifier: CallbackEcdsaVerifier(platform.manifestVerifier ?? (_, __, ___) => null),
      devTrust: devTrustEnabled(),
      // 随包内置的签名 manifest（pki/manifest.json 的副本）。没有运维下发时它就是身份来源，
      // 这样新装的客户端第一次打开就有可信身份，而不是先红一条"没有可信的下发身份"再等人放文件。
      bundled: await loadBundledManifest(),
    ),
    identityProbe: IdentityProbe(),
    unlockService: UnlockServiceControl(),
    panelLayoutStore: FileControlPanelLayoutStore(settings: SettingsPaths.forCurrentPlatform()),
    fullscreen: const WindowManagerSessionFullscreen(),
    logBuffer: log,
    logDirectory: logDirectory,
    // 宿主日志目录与桌面 UI 的日志目录是**两处**（前者是 `%LOCALAPPDATA%\NYCDesk`）：
    // 日志页打开时要从前者补读宿主的历史，所以两个路径都显式给进去。
    hostLogDirectory: hostLogDirectory().path,
    autoHost: autoHost,
    autoPort: autoPort,
    autoCode: autoCode,
    autoSignaling: autoSignaling,
    controlled: controlled,
    autostart: autostart,
    initialTab: shellTabFromName(kInitialTabDefine),
    navigatorKey: navigatorKey,
  ));

  if (kOpenFileManagerDefine == '1') {
    unawaited(OsFileManagerWindowLauncher.instance!.open(null));
  }
}

/// 应用壳：主题（跟随系统）+ 导航 + 状态条。
///
/// [controlled] 为 null 时保持旧行为（只有连接页）——widget 测试与旧的嵌入点靠这条路径，
/// 真实进程入口一定传它，于是走带导航的 [AppShell]。
class NycDeskApp extends StatelessWidget {
  const NycDeskApp({
    super.key,
    this.gateway = const NativeUnavailablePairingGateway(),
    this.autoHost,
    this.autoPort,
    this.autoCode,
    this.autoSignaling = false,
    this.endpointStore,
    this.serverBookStore,
    this.deviceHistoryStore,
    this.signalingServers,
    this.settingsStore,
    this.initialSettings = const DesktopSettings(),
    this.identityProbe,
    this.logBuffer,
    this.logDirectory,
    this.hostLogDirectory,
    this.trust,
    this.controlled,
    this.autostart,
    this.initialTab,
    this.navigatorKey,
    this.unlockService,
    this.panelLayoutStore,
    this.tabRequest,
    this.fileTransfer,
    this.camera,
    this.audioChannel,
    this.videoChannel,
    this.hostAudioChannel,
    this.privacyScreenChannel,
    this.lockScreenChannel,
    this.unlockServiceChannel,
    this.unlockChannel,
    this.recordingChannel,
    this.clipboardChannel,
    this.fullscreen,
  });

  /// 托盘菜单「设置」把壳切到设置页用的请求通道；null = 外部不切页（测试）。
  final ShellTabRequest? tabRequest;

  final PairingGateway gateway;

  /// 文件互传通道；null = 原生库没有 v1.16 的 transfer 导出（或测试没注入），
  /// 会话页据此禁用「发送文件…」。
  final FileTransferGateway? fileTransfer;

  /// 摄像头通道；null = 原生库没有 v1.20 的 camera 导出（或测试没注入）。
  /// 会话页据此不显示摄像头入口 —— 这是 NYCD-140 之前的状态：入口永远不出现。
  final CameraGateway? camera;

  /// 声音与被控端外放静音通道（v1.22）。null = 本版本没有这条能力。
  final AudioChannel? audioChannel;

  /// 画面开关通道（NYCD-433 任务 B），透传给壳 → 会话页。
  final VideoControlChannel? videoChannel;

  /// 剪贴板通道（v1.27，schema_rev 34）。null = 老 DLL 没有这组导出，界面不显示剪贴板区。
  final ClipboardChannel? clipboardChannel;
  final HostAudioChannel? hostAudioChannel;

  /// 隐私屏通道（v1.32，schema_rev 12），透传给壳 → 会话页。
  final PrivacyScreenChannel? privacyScreenChannel;

  /// 锁屏远端通道（v1.34，schema_rev 12/13/32），透传给壳 → 会话页。
  final LockScreenChannel? lockScreenChannel;

  /// 被控端解锁服务通道（v1.35，schema_rev 14），透传给壳 → 会话页。
  final UnlockServiceChannel? unlockServiceChannel;

  /// 远程解锁通道（v1.36，schema_rev 14），透传给壳 → 会话页。
  final UnlockChannel? unlockChannel;

  /// 录像通道（v1.37，NYCD-498），透传给壳 → 会话页。
  final RecordingChannel? recordingChannel;

  /// D3（NYCD-450）：会话页全屏/窗口切换能力；null = 不提供入口（测试/旧环境）。
  final SessionFullscreen? fullscreen;

  /// 仅进程启动时由 NYCDESK_AUTOCONNECT 注入；widget 测试保持 null。
  final String? autoHost;
  final String? autoPort;
  final String? autoCode;

  /// 自动连接走信令服务器（`NYCDESK_AUTOCONNECT=码@服务器:端口`）。
  final bool autoSignaling;

  /// 端点配置来源；null = 不读写配置（测试默认）。
  final EndpointStore? endpointStore;

  /// 服务器簿（多服务器 + 每台的对端身份）。
  final ServerBookStore? serverBookStore;

  /// 成功连接过的设备（连接记录）；null = 不记录也不显示那张卡（测试默认）。
  final DeviceHistoryStore? deviceHistoryStore;

  /// 信令服务器列表；null = 不显示相关入口（测试默认）。
  final SignalingServersController? signalingServers;

  /// 本机设置（被控参数）的读写与缓存。
  final SettingsStore? settingsStore;
  final DesktopSettings initialSettings;

  /// 设备身份探针；null = 设置页不显示身份分区（widget 测试）。
  final IdentityProbe? identityProbe;

  final LogBuffer? logBuffer;
  final String? logDirectory;

  /// 宿主日志目录（`%LOCALAPPDATA%\NYCDesk`）；null = 日志页不补读宿主历史（测试默认）。
  final String? hostLogDirectory;

  /// 身份（pin）来源；null = 该入口不做信任取值（widget 测试默认）。
  final DesktopTrust? trust;

  /// 被控状态机；null = 本壳不提供被控入口（widget 测试的默认路径）。
  final ControlledSessionController? controlled;

  /// 开机自启的查询/开关；null = 这台机器没有这条能力（设置页照实说明）。
  final AutostartController? autostart;

  /// 壳的初始页签；null = 跟设置文件里的 `last_tab` 走（见 [kInitialTabDefine]）。
  final ShellTab? initialTab;

  final GlobalKey<NavigatorState>? navigatorKey;

  /// 设置页「远程解锁服务」的控制器（null = 不显示那一节，测试默认）。
  final UnlockServiceControl? unlockService;

  /// 会话浮动面板的布局落盘；null = 只在这一次会话里记住位置。
  final ControlPanelLayoutStore? panelLayoutStore;

  @override
  Widget build(BuildContext context) {
    final ControlledSessionController? session = controlled;
    return MaterialApp(
      title: 'NYCDesk',
      debugShowCheckedModeBanner: false,
      navigatorKey: navigatorKey,
      theme: nycDeskLightTheme,
      darkTheme: nycDeskDarkTheme,
      // 跟随系统：桌面 App 与系统设置并排看，不跟随会显得"这软件坏了"。
      themeMode: ThemeMode.system,
      // 被控状态不再画在顶部常驻条上：状态词由壳的底部状态栏唯一持有（全五屏可见），
      // 断开按钮在被控页与托盘菜单各有一个 —— 顶部那条与它们说的是同一件事。
      home: session == null
          ? PairingPage(
              gateway: gateway,
              fileTransfer: fileTransfer,
              camera: camera,
              audioChannel: audioChannel,
              videoChannel: videoChannel,
              hostAudioChannel: hostAudioChannel,
              privacyScreenChannel: privacyScreenChannel,
              lockScreenChannel: lockScreenChannel,
              unlockServiceChannel: unlockServiceChannel,
              unlockChannel: unlockChannel,
              recordingChannel: recordingChannel,
              clipboardChannel: clipboardChannel,
              endpointStore: endpointStore,
              serverBookStore: serverBookStore,
              deviceHistoryStore: deviceHistoryStore,
              signalingServers: signalingServers,
              settingsStore: settingsStore,
              trust: trust,
              autoHost: autoHost,
              autoPort: autoPort,
              autoCode: autoCode,
              autoSignaling: autoSignaling,
              fullscreen: fullscreen,
            )
          : AppShell(
              tabRequest: tabRequest,
              initialTab: initialTab,
              gateway: gateway,
              fileTransfer: fileTransfer,
              camera: camera,
              audioChannel: audioChannel,
              videoChannel: videoChannel,
              hostAudioChannel: hostAudioChannel,
              privacyScreenChannel: privacyScreenChannel,
              lockScreenChannel: lockScreenChannel,
              unlockServiceChannel: unlockServiceChannel,
              unlockChannel: unlockChannel,
              recordingChannel: recordingChannel,
              clipboardChannel: clipboardChannel,
              controlled: session,
              autostart: autostart,
              endpointStore: endpointStore,
              serverBookStore: serverBookStore,
              deviceHistoryStore: deviceHistoryStore,
              settingsStore: settingsStore,
              trust: trust,
              identityProbe: identityProbe,
              initialSettings: initialSettings,
              autoHost: autoHost,
              autoPort: autoPort,
              autoCode: autoCode,
              autoSignaling: autoSignaling,
              signalingServers: signalingServers,
              logBuffer: logBuffer,
              logDirectory: logDirectory,
              hostLogDirectory: hostLogDirectory,
              unlockService: unlockService,
              panelLayoutStore: panelLayoutStore,
              fullscreen: fullscreen,
            ),
    );
  }
}

/// 首次关闭窗口时的提示：关闭＝最小化到托盘，不是退出。
///
/// 为什么需要它：Windows 11 默认把新托盘图标收进「隐藏的图标」溢出区，
/// 用户点了关闭之后在任务栏上找不到任何痕迹，看起来就是程序自己消失了。
class _CloseToTrayDialog extends StatefulWidget {
  @override
  State<_CloseToTrayDialog> createState() => _CloseToTrayDialogState();
}

class _CloseToTrayDialogState extends State<_CloseToTrayDialog> {
  bool _dontAsk = false;

  @override
  Widget build(BuildContext context) {
    return AlertDialog(
      key: const Key('closeToTrayDialog'),
      title: const Text('已最小化到托盘'),
      content: Column(
        mainAxisSize: MainAxisSize.min,
        crossAxisAlignment: CrossAxisAlignment.start,
        children: <Widget>[
          const Text('关闭窗口不会退出程序：被控状态仍然有效，托盘图标在任务栏右下角，'
              'Windows 11 上可能收在「隐藏的图标」里。'),
          const SizedBox(height: 8),
          Text('要真正退出：右键托盘图标 →「$kControlledQuitLabel」——它会先停掉被控端再退出。'),
          const SizedBox(height: 12),
          CheckboxListTile(
            key: const Key('closeToTrayDontAsk'),
            value: _dontAsk,
            dense: true,
            contentPadding: EdgeInsets.zero,
            title: const Text('不再提示'),
            onChanged: (bool? value) => setState(() => _dontAsk = value ?? false),
          ),
        ],
      ),
      actions: <Widget>[
        TextButton(
          key: const Key('closeToTrayConfirm'),
          onPressed: () => Navigator.of(context).pop(_dontAsk),
          child: const Text('知道了'),
        ),
      ],
    );
  }
}
