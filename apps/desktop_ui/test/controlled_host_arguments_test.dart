import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/controlled/controlled_host.dart';
import 'package:nycdesk_desktop_ui/src/settings/desktop_settings.dart';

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
  test('走信令：注册码与会话码同值，两个参数都出现（否则远端查到的码和 SRP 用的不是同一个）', () {
    const ControlledSettings settings = ControlledSettings(
      signalingHost: '100.27.204.28',
      signalingPort: 8443,
      signalingPin: 'b4dda2d562468a1ef4bace50bd49b6cc7d7bcafc5aa009c22d6512cd683d5d9f',
    );
    final List<String> args = controlledHostArguments(pairCode: '739214', settings: settings);
    expect(args, contains('--via-signaling'));
    expect(valueOf(args, '--via-signaling'), '100.27.204.28:8443');
    expect(valueOf(args, '--require-code'), '739214');
    expect(valueOf(args, '--pair-code'), '739214');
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
}
