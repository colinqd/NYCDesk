import 'dart:io';

import 'package:flutter_test/flutter_test.dart';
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

  test('关掉「允许远程输入」→ --no-input；开着不传', () {
    expect(argsFor(const ControlledSettings(allowRemoteInput: false)), contains('--no-input'));
    expect(argsFor(const ControlledSettings(allowRemoteInput: true)), isNot(contains('--no-input')));
    // 2026-11-30 事故后：开着必须**显式** --allow-input（宿主两个平台都不再默认放权）。
    expect(
      argsFor(const ControlledSettings(allowRemoteInput: true)),
      contains('--allow-input'),
    );
    expect(
      argsFor(const ControlledSettings(allowRemoteInput: false)),
      isNot(contains('--allow-input')),
    );
  });

  test('明文是显式开关：只有选了明文才传 --insecure-plaintext', () {
    expect(
      argsFor(const ControlledSettings(tls: SessionTlsMode.plaintext)),
      contains('--insecure-plaintext'),
    );
    expect(
      argsFor(const ControlledSettings(tls: SessionTlsMode.tls)),
      isNot(contains('--insecure-plaintext')),
    );
  });

  test('每一项设置都能在参数里找到落点（防"改了但没作用"的假开关）', () {
    final List<String> args = argsFor(const ControlledSettings(
      capture: CapturePreference.dxgi,
      fps: 15,
      listenPort: 40123,
      allowRemoteInput: false,
      tls: SessionTlsMode.plaintext,
    ));
    expect(valueOf(args, '--capture'), 'dxgi');
    expect(valueOf(args, '--fps'), '15');
    expect(valueOf(args, '--listen'), '0.0.0.0:40123');
    expect(args, contains('--no-input'));
    expect(args, contains('--insecure-plaintext'));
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

  test('摄像头默认不给：不加 --allow-camera（长驻被控 ≠ 默认把摄像头交出去）', () {
    expect(argsFor(const ControlledSettings()), isNot(contains('--allow-camera')));
  });

  test('用户显式打开摄像头才传 --allow-camera', () {
    expect(
      argsFor(const ControlledSettings(allowRemoteCamera: true)),
      contains('--allow-camera'),
    );
  });

  test('麦克风默认不给：不加 --allow-audio（与摄像头互不牵连）', () {
    expect(argsFor(const ControlledSettings()), isNot(contains('--allow-audio')));
    expect(
      argsFor(const ControlledSettings(allowRemoteAudio: true)),
      contains('--allow-audio'),
    );
    // 两个开关各自独立：只开一个时另一个不许被顺手带上。
    final List<String> cameraOnly = argsFor(const ControlledSettings(allowRemoteCamera: true));
    expect(cameraOnly, contains('--allow-camera'));
    expect(cameraOnly, isNot(contains('--allow-audio')));
    final List<String> audioOnly = argsFor(const ControlledSettings(allowRemoteAudio: true));
    expect(audioOnly, contains('--allow-audio'));
    expect(audioOnly, isNot(contains('--allow-camera')));
  });

  test('麦克风开关随设置落盘并可读回；旧配置缺字段按 false（fail-closed）', () {
    const ControlledSettings defaults = ControlledSettings();
    expect(defaults.allowRemoteAudio, isFalse);
    expect(ControlledSettings.fromJson(defaults.toJson()).allowRemoteAudio, isFalse);
    final ControlledSettings on = defaults.copyWith(allowRemoteAudio: true);
    expect(ControlledSettings.fromJson(on.toJson()).allowRemoteAudio, isTrue);
    // 2026-12-07 之前的设置文件里没有这个键：读不出来时必须当"不同意"。
    expect(ControlledSettings.fromJson(<String, Object?>{}).allowRemoteAudio, isFalse);
    expect(
      ControlledSettings.fromJson(<String, Object?>{'allow_remote_audio': 'yes'})
          .allowRemoteAudio,
      isFalse,
    );
    // copyWith 只改点名的那一位，另一位保持原值。
    const ControlledSettings both = ControlledSettings(
      allowRemoteCamera: true,
      allowRemoteAudio: true,
    );
    expect(both.copyWith(allowRemoteAudio: false).allowRemoteCamera, isTrue);
    expect(both.copyWith(allowRemoteCamera: false).allowRemoteAudio, isTrue);
  });

  test('摄像头开关随设置落盘并可读回（默认关闭）', () {
    const ControlledSettings defaults = ControlledSettings();
    expect(defaults.allowRemoteCamera, isFalse);
    expect(ControlledSettings.fromJson(defaults.toJson()).allowRemoteCamera, isFalse);
    final ControlledSettings on = defaults.copyWith(allowRemoteCamera: true);
    expect(ControlledSettings.fromJson(on.toJson()).allowRemoteCamera, isTrue);
    // 类型不对时回落默认（关），绝不把"读不懂"当成"同意"。
    expect(
      ControlledSettings.fromJson(<String, Object?>{'allow_remote_camera': 'yes'})
          .allowRemoteCamera,
      isFalse,
    );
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
      final Directory appDir = Directory.systemTemp.createTempSync('nycdesk_launch_');
      addTearDown(() => appDir.deleteSync(recursive: true));
      final File exe = File('${appDir.path}${Platform.pathSeparator}nycdesk_host.exe')
        ..writeAsBytesSync(<int>[1, 2, 3]);
      final ProcessControlledHostLauncher launcher = ProcessControlledHostLauncher(
        appDirectory: appDir.path,
        environment: <String, String>{'NYCDESK_HOST_EXE': exe.path},
        settings: () => const ControlledSettings(),
        currentPid: () => 4242,
      );
      final HostLaunchDescriptor? plan = launcher.describe(pairCode: '310002');
      expect(plan, isNotNull);
      expect(valueOf(plan!.arguments, kHostParentPidFlag), '4242');
      expect(plan.arguments.first, '--serve');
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
