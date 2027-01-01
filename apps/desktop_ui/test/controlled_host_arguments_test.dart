import 'dart:io';

import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/connect/link_mode.dart';
import 'package:nycdesk_desktop_ui/src/connect/signaling_servers.dart';
import 'package:nycdesk_desktop_ui/src/controlled/controlled_host.dart';
import 'package:nycdesk_desktop_ui/src/settings/desktop_settings.dart';

/// 64 位 hex：测试里**造**一个 pin，不是仓库里的生产 pin。
const String kTestServerPin =
    'b4dda2d562468a1ef4bace50bd49b6cc7d7bcafc5aa009c22d6512cd683d5d9f';

void main() {
  List<String> argsFor(ControlledSettings settings) =>
      controlledHostArguments(pairCode: '310002', settings: settings);

  /// 取某个 flag 后面跟的值；不存在返回 null。
  String? valueOf(List<String> args, String flag) {
    final int index = args.indexOf(flag);
    return index < 0 || index + 1 >= args.length ? null : args[index + 1];
  }

  test('默认设置：只传画面参数 + 配对码，不带任何"关掉安全"的开关', () {
    final List<String> args = argsFor(const ControlledSettings());
    expect(args, contains('--video'));
    // 0（内核分配）在 --serve 下不成立：宿主会直接拒绝，故落固定端口。
    expect(valueOf(args, '--listen'), '0.0.0.0:7812');
    expect(valueOf(args, '--fps'), '30');
    expect(valueOf(args, '--require-code'), '310002');
    // 默认 TLS：不传 --insecure-plaintext 就是加密（宿主默认开）。
    expect(args, isNot(contains('--insecure-plaintext')));
    // 默认自动捕获：不传 --capture，交给宿主的平台档位表。
    expect(args, isNot(contains('--capture')));
    expect(args, isNot(contains('--no-input')));
    // 摄像头 / 麦克风 / 键鼠注入：桌面壳**一律显式放行**（用户 2026-12-10 定：
    // 界面上没有这三个开关，被控端默认授权）。参数缺一个，宿主就默认拒绝，症状是
    // 「界面说已授权、对方点了没反应」。
    expect(args, contains('--allow-camera'));
    expect(args, contains('--allow-audio'));
    expect(args, contains('--allow-input'));
    expect(args, isNot(contains('--deny-media')));
  });

  test('捕获档位落到 --capture；auto 不传（宿主自己选档）', () {
    for (final CapturePreference capture in <CapturePreference>[
      CapturePreference.wgc,
      CapturePreference.dxgi,
      CapturePreference.gdi,
    ]) {
      expect(valueOf(argsFor(ControlledSettings(capture: capture)), '--capture'), capture.hostFlag);
    }
    expect(argsFor(const ControlledSettings()), isNot(contains('--capture')));
  });

  test('帧率三档原样传给宿主', () {
    for (final int fps in kAllowedFps) {
      expect(valueOf(argsFor(ControlledSettings(fps: fps)), '--fps'), '$fps');
    }
  });

  test('固定监听端口：0 之外的值写进 --listen', () {
    expect(valueOf(argsFor(const ControlledSettings(listenPort: 47000)), '--listen'), '0.0.0.0:47000');
  });

  test('远程输入没有任何设置项：--allow-input 恒在，--no-input 恒不在', () {
    // 设置里已经没有"关掉远程输入"这一位（COL-249，用户 2026-12-10）。
    // 反方向只有宿主的 CLI（--no-input），桌面壳永远不传。
    expect(argsFor(const ControlledSettings()), contains('--allow-input'));
    expect(argsFor(const ControlledSettings()), isNot(contains('--no-input')));
  });

  test('明文不是设置项：任何设置都不许传 --insecure-plaintext', () {
    // 2026-12-12（COL-38/COL-40）：加密不可关。桌面壳不提供开关，参数里也不许出现
    // 明文入口——这条用例是防止它被"顺手加回来"的闸门。
    for (final ControlledSettings settings in <ControlledSettings>[
      const ControlledSettings(),
      const ControlledSettings(capture: CapturePreference.dxgi, fps: 60, listenPort: 47000),
    ]) {
      expect(argsFor(settings), isNot(contains('--insecure-plaintext')));
    }
  });

  test('每一项设置都能在参数里找到落点（防"改了但没作用"的假开关）', () {
    final List<String> args = argsFor(const ControlledSettings(
      capture: CapturePreference.dxgi,
      fps: 15,
      listenPort: 40123,
    ));
    expect(valueOf(args, '--capture'), 'dxgi');
    expect(valueOf(args, '--fps'), '15');
    expect(valueOf(args, '--listen'), '0.0.0.0:40123');
    expect(args, contains('--allow-camera'));
    expect(args, contains('--allow-audio'));
    expect(args, contains('--allow-input'));
  });
  test('选中一台有 pin 的服务器：--via-signaling 带地址，--tls-pin 带 pin，码两处同值', () {
    const SignalingServerEntry server = SignalingServerEntry(
      name: '生产',
      addr: '100.27.204.28:8443',
      pin: kTestServerPin,
    );
    final List<String> args = controlledHostArguments(
      pairCode: '739214',
      settings: const ControlledSettings(),
      signalingServer: server,
    );
    expect(args, contains('--via-signaling'));
    expect(valueOf(args, '--via-signaling'), '100.27.204.28:8443');
    expect(valueOf(args, '--tls-pin'), kTestServerPin);
    expect(valueOf(args, '--require-code'), '739214');
    expect(valueOf(args, '--pair-code'), '739214');
    // 信令模式同样不传剪贴板开关：宿主默认开启，直连/信令一致（用户 2026-12-27）。
    expect(args, isNot(contains('--allow-clipboard')));
    expect(args, isNot(contains('--deny-clipboard')));
  });

  test('没有选中服务器：不加任何信令参数（列表为空 = 直连部署）', () {
    final List<String> args =
        controlledHostArguments(pairCode: '739214', settings: const ControlledSettings());
    expect(args, isNot(contains('--via-signaling')));
    expect(args, isNot(contains('--tls-pin')));
  });

  test('列表里那条没有 pin：绝不挂信令（不校验服务端身份 = 任何人都能冒充服务器）', () {
    // 列表层本来就不会让无 pin 的条目被选中；这里钉住"就算绕过了列表也不给参数"。
    final List<String> args = controlledHostArguments(
      pairCode: '739214',
      settings: const ControlledSettings(),
      signalingServer: const SignalingServerEntry(addr: '100.27.204.28:8443'),
    );
    expect(args, isNot(contains('--via-signaling')));
    expect(args, isNot(contains('--tls-pin')));
  });

  test('媒体与注入恒放行：三个 --allow-* 一条不少，且不带任何反方向开关', () {
    // 这一条是"界面没有开关"的直接对照：既然用户改不了，参数就必须是常量。
    final List<String> args = argsFor(const ControlledSettings());
    for (final String flag in <String>['--allow-camera', '--allow-audio', '--allow-input']) {
      expect(args, contains(flag), reason: '$flag 必须在默认参数里');
    }
    for (final String flag in <String>['--no-input', '--deny-media', '--camera-synthetic',
      '--audio-synthetic']) {
      expect(args, isNot(contains(flag)), reason: '$flag 是测试/取证用的反方向开关');
    }
  });

  group('文件通道：用户 2026-12-14 定，默认开启且没有界面开关', () {
    // 宿主侧 --allow-file-transfer 是**默认拒绝**的唯一入口（native/host/main.cpp）。
    // 桌面壳漏传它的症状不是"少一个功能"，而是主控端每次浏览/传输都拿到 FILE_DENIED。
    const Map<String, String> environment = <String, String>{
      'USERPROFILE': r'C:\Users\probe',
      'HOME': '/home/probe',
    };

    test('三条参数一条不少，接收目录按 Windows 口径拼；浏览根不写死（整机）', () {
      final List<String> args = controlledHostArguments(
        pairCode: '310002',
        settings: const ControlledSettings(),
        environment: environment,
        isWindows: true,
      );
      expect(args, contains('--allow-file-transfer'));
      // NYCD-512：浏览根不再写死成用户主目录，宿主缺省 = 整机（全部盘符）。
      expect(args, isNot(contains('--browse-root')));
      expect(valueOf(args, '--file-recv-dir'), r'C:\Users\probe\Downloads\NYCDesk-recv');
      // 发文件是主控端的动作：宿主这里没有要主动发的东西。
      expect(args, isNot(contains('--send-file')));
    });

    test('Linux 用 HOME 拼，不许出现反斜杠', () {
      final List<String> args = controlledHostArguments(
        pairCode: '310002',
        settings: const ControlledSettings(),
        environment: environment,
        isWindows: false,
      );
      expect(args, isNot(contains('--browse-root')));
      expect(valueOf(args, '--file-recv-dir'), '/home/probe/Downloads/NYCDesk-recv');
    });

    test('拿不到主目录时不编路径：只留 --allow-file-transfer，由宿主如实拒绝或用自己的缺省', () {
      final List<String> args = controlledHostArguments(
        pairCode: '310002',
        settings: const ControlledSettings(),
        environment: const <String, String>{},
        isWindows: true,
      );
      expect(args, contains('--allow-file-transfer'));
      expect(args, isNot(contains('--browse-root')));
      expect(args, isNot(contains('--file-recv-dir')));
    });

    test('接收目录不存在时提前创建（用户要能看见文件落在哪）', () {
      final Directory root = Directory.systemTemp.createTempSync('nycdesk-recv-');
      try {
        final String? created = ensureControlledFileReceiveDirectory(
          environment: <String, String>{'HOME': root.path},
          isWindows: false,
        );
        expect(created, '${root.path}/Downloads/NYCDesk-recv');
        expect(Directory(created!).existsSync(), isTrue);
      } finally {
        root.deleteSync(recursive: true);
      }
    });
  });

  group('宿主参数反查：任何一侧新增/删除 --allow-* 都必须红', () {
    // 宿主真正接受的 --allow-* 以 `is("...")` 的解析分支为准（帮助文本不算），
    // 这样"宿主加了新授权位、桌面壳没接"和"壳传了宿主不认识的位"都会被抓到。
    final Set<String> hostAllowFlags = RegExp(r'is\("(--allow-[a-z0-9-]+)"\)')
        .allMatches(File('../../native/host/main.cpp').readAsStringSync())
        .map((Match match) => match.group(1)!)
        .toSet();

    // 桌面壳**必须**传的授权位：产品默认开、界面上没有开关。
    // 剪贴板（用户 2026-12-27）默认开启、不设启用闸门，因此不在参数表里。
    const Set<String> mustPass = <String>{
      '--allow-input',
      '--allow-camera',
      '--allow-audio',
      '--allow-file-transfer',
    };

    // 宿主支持但产品路径**刻意不传**的位；每一条都要能说出为什么。
    const Set<String> mustNotPass = <String>{
      // 会关掉 SRP/配对码闸门，只给回环自测与协议测试。
      '--allow-unauthenticated',
    };

    test('宿主 --allow-* 集合与桌面壳的处置一一对应', () {
      expect(hostAllowFlags, containsAll(mustPass));
      expect(hostAllowFlags, containsAll(mustNotPass));
      expect(hostAllowFlags.length, mustPass.length + mustNotPass.length,
          reason: '宿主新增/删除 --allow-* 时，这里必须同步更新处置表');

      final Set<String> passed = controlledHostArguments(
        pairCode: '310002',
        settings: const ControlledSettings(),
        environment: const <String, String>{
          'USERPROFILE': r'C:\Users\probe',
        },
        isWindows: true,
      ).where((String argument) => argument.startsWith('--allow-')).toSet();
      expect(passed, mustPass);
      expect(passed.intersection(mustNotPass), isEmpty);
    });

    test('剪贴板默认开启：不传 --allow-clipboard，也不传 --deny-clipboard', () {
      // 用户 2026-12-27：三端各模式剪贴板默认开启，不设启用闸门。
      // 宿主不再接受 --allow-clipboard（传了会按未知选项 exit 2），桌面壳也不传任何剪贴板开关。
      expect(hostAllowFlags, isNot(contains('--allow-clipboard')));
      final List<String> args = controlledHostArguments(
        pairCode: '310002',
        settings: const ControlledSettings(),
        environment: const <String, String>{'USERPROFILE': r'C:\Users\probe'},
        isWindows: true,
      );
      expect(args, isNot(contains('--allow-clipboard')));
      expect(args, isNot(contains('--deny-clipboard')));
    });
  });

  test('旧设置文件里的 allow_remote_* 键不再被读：不再影响参数，也不再写回', () {
    // 只留互不牵连的旧值也要能读进来（未知键忽略），且写出去时它们已经消失。
    final ControlledSettings decoded = ControlledSettings.fromJson(<String, Object?>{
      'allow_remote_input': false,
      'allow_remote_camera': 'yes',
      'allow_remote_audio': false,
    });
    expect(decoded.toJson().keys, isNot(contains('allow_remote_input')));
    expect(decoded.toJson().keys, isNot(contains('allow_remote_camera')));
    expect(decoded.toJson().keys, isNot(contains('allow_remote_audio')));
    final List<String> args = argsFor(decoded);
    expect(args, contains('--allow-camera'));
    expect(args, contains('--allow-audio'));
    expect(args, contains('--allow-input'));
  });

  test('端口 0 在 --serve 下落到固定 7812（宿主拒绝端口 0）', () {
    expect(valueOf(argsFor(const ControlledSettings()), '--listen'), '0.0.0.0:7812');
  });
  test('降规格：给了才传 --max-width / --bitrate；0 一律不传（宿主会拒或语义未定）', () {
    final List<String> plain = argsFor(const ControlledSettings());
    expect(plain, isNot(contains('--max-width')));
    expect(plain, isNot(contains('--bitrate')));

    final List<String> scaled = argsFor(const ControlledSettings(maxWidth: 640, bitrateKbps: 300, fps: 15));
    expect(valueOf(scaled, '--max-width'), '640');
    expect(valueOf(scaled, '--bitrate'), '300');
    expect(valueOf(scaled, '--fps'), '15');
  });
  test('直连模式也带 --pair-code：用户在两条路径上只记一套参数', () {
    final List<String> args = argsFor(const ControlledSettings());
    expect(valueOf(args, '--pair-code'), '310002');
    expect(valueOf(args, '--require-code'), '310002');
    expect(args, isNot(contains('--via-signaling')));
  });

  group('生命周期参数：宿主跟着桌面端死', () {
    test('--parent-pid 走 describe 与 start 的同一条路（传本进程 PID）', () {
      // 夹具用**真的可执行文件**（就是跑测试的 dart 本身）：Linux 上的解析器会查可执行位，
      // 一个没 +x 的同名文件会被跳过，而这个用例只关心参数接线。
      final String hostExe = Platform.resolvedExecutable;
      final ProcessControlledHostLauncher launcher = ProcessControlledHostLauncher(
        appDirectory: File(hostExe).parent.path,
        environment: <String, String>{'NYCDESK_HOST_EXE': hostExe},
        settings: () => const ControlledSettings(),
        currentPid: () => 4242,
      );
      final HostLaunchDescriptor? plan = launcher.describe(pairCode: '310002', mode: LinkMode.signaling);
      expect(plan, isNotNull);
      expect(valueOf(plan!.arguments, kHostParentPidFlag), '4242');
      expect(plan.arguments.first, '--serve');
    });

    test('文件通道走 describe 的同一条路：接管判定看到的就是会启动的那串', () {
      final String hostExe = Platform.resolvedExecutable;
      final ProcessControlledHostLauncher launcher = ProcessControlledHostLauncher(
        appDirectory: File(hostExe).parent.path,
        environment: <String, String>{'NYCDESK_HOST_EXE': hostExe},
        settings: () => const ControlledSettings(),
        currentPid: () => 4242,
      );
      final HostLaunchDescriptor? plan = launcher.describe(pairCode: '310002', mode: LinkMode.signaling);
      expect(plan, isNotNull);
      final ControlledFileDirectories expected = controlledFileDirectories();
      expect(plan!.arguments, isNot(contains('--browse-root')));
      expect(valueOf(plan.arguments, '--file-recv-dir'), expected.receiveDirectory);
      expect(plan.arguments, contains('--allow-file-transfer'));
    });

    test('摘要只覆盖配置参数：换一个父 PID 不能改变摘要（否则永远无法接管）', () {
      const List<String> config = <String>['--serve', '--listen', '0.0.0.0:7812'];
      const HostLaunchDescriptor first = HostLaunchDescriptor(
        executable: 'x',
        arguments: <String>['--serve', '--listen', '0.0.0.0:7812', '--parent-pid', '100'],
      );
      const HostLaunchDescriptor second = HostLaunchDescriptor(
        executable: 'x',
        arguments: <String>['--serve', '--listen', '0.0.0.0:7812', '--parent-pid', '200'],
      );
      const HostLaunchDescriptor legacy = HostLaunchDescriptor(
        executable: 'x',
        arguments: config,
      );
      expect(first.argumentsDigest, second.argumentsDigest);
      // 旧版本（没有 --parent-pid）留下的记录仍要能被判成"同配置"：
      // 否则老孤儿的处置路径会退化成"版本不符"，而不是"孤儿"。
      expect(legacy.argumentsDigest, first.argumentsDigest);
      expect(configurationArguments(first.arguments), config);

      // 配置本身变了，摘要必须跟着变（剔除不能顺手把别的参数也吃掉）。
      const HostLaunchDescriptor other = HostLaunchDescriptor(
        executable: 'x',
        arguments: <String>['--serve', '--listen', '0.0.0.0:7813', '--parent-pid', '100'],
      );
      expect(other.argumentsDigest, isNot(first.argumentsDigest));
    });
  });
}
