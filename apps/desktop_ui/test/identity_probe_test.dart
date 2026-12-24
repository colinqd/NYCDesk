import 'dart:async';
import 'dart:convert';
import 'dart:io';

import 'package:flutter_test/flutter_test.dart';
import 'support/fixtures.dart';

import 'package:nycdesk_desktop_ui/src/settings/identity_probe.dart';
import 'package:nycdesk_desktop_ui/src/settings/log_buffer.dart';

/// 假进程：stdout/stderr 由测试控制，exitCode 可先于输出完成（复现管道截断窗口）。
class _FakeProcess implements Process {
  _FakeProcess({
    required this.stdout,
    required this.stderr,
    required Future<int> exitCode,
  }) : _exitCode = exitCode;

  @override
  final Stream<List<int>> stdout;

  @override
  final Stream<List<int>> stderr;

  final Future<int> _exitCode;
  bool killed = false;

  @override
  int get pid => 4242;

  @override
  Future<int> get exitCode => _exitCode;

  @override
  bool kill([ProcessSignal signal = ProcessSignal.sigterm]) {
    killed = true;
    return true;
  }

  @override
  IOSink get stdin => throw UnimplementedError();
}

void main() {
  group('身份输出解析', () {
    test('ready：短指纹 / 设备 ID / 目录 / 容器名都取到', () {
      final IdentitySnapshot snapshot = parseIdentityOutput(<String>[
        r'identity_dir=C:\Users\x\AppData\Local\NYCDesk\identity',
        'identity_meta container=NYCDesk.DeviceIdentity.0123456789abcdef',
        'identity=ready fingerprint=0123456789abcdef device_id=nycdesk-host-0123456789abcdef',
      ]);
      expect(snapshot.ready, isTrue);
      expect(snapshot.shortFingerprint, '0123456789abcdef');
      expect(snapshot.deviceId, 'nycdesk-host-0123456789abcdef');
      expect(snapshot.directory, r'C:\Users\x\AppData\Local\NYCDesk\identity');
      expect(snapshot.containerName, 'NYCDesk.DeviceIdentity.0123456789abcdef');
      expect(snapshot.error, isNull);
    });

    test('目录带空格时不会被截断（路径取到行尾）', () {
      final IdentitySnapshot snapshot = parseIdentityOutput(<String>[
        r'identity_dir=C:\Users\Zhang San\AppData\Local\NYCDesk\identity',
        'identity=ready fingerprint=aaaa device_id=d',
      ]);
      expect(snapshot.directory, r'C:\Users\Zhang San\AppData\Local\NYCDesk\identity');
    });

    test('absent：原因原样带出来，指纹为空', () {
      final IdentitySnapshot snapshot =
          parseIdentityOutput(<String>['identity=absent reason=无法确定设备身份目录（LOCALAPPDATA 缺失）']);
      expect(snapshot.ready, isFalse);
      expect(snapshot.shortFingerprint, isNull);
      expect(snapshot.error, contains('LOCALAPPDATA'));
    });

    test('reset-failed：原因带出来', () {
      final IdentitySnapshot snapshot =
          parseIdentityOutput(<String>['identity=reset-failed reason=NCryptOpenKey 失败']);
      expect(snapshot.ready, isFalse);
      expect(snapshot.error, contains('NCryptOpenKey'));
    });

    test('什么都没输出：明确说"宿主没有返回身份信息"，不猜一个空身份', () {
      final IdentitySnapshot snapshot = parseIdentityOutput(const <String>[]);
      expect(snapshot.ready, isFalse);
      expect(snapshot.error, contains('没有返回身份信息'));
    });
  });

  group('进程输出收集（D-16）', () {
    test('exitCode 先到、stdout 后到：等流收完再返回，不截断身份输出', () async {
      final StreamController<List<int>> out = StreamController<List<int>>();
      final StreamController<List<int>> err = StreamController<List<int>>();
      final _FakeProcess process = _FakeProcess(
        stdout: out.stream,
        stderr: err.stream,
        exitCode: Future<int>.value(0),
      );
      final Future<ProcessResult> resultFuture =
          collectProcessOutput(process, timeout: const Duration(seconds: 5));
      await Future<void>.delayed(const Duration(milliseconds: 10));
      out.add(utf8.encode('identity=ready fingerprint=0123456789abcdef device_id=d\n'));
      await out.close();
      await err.close();
      final ProcessResult result = await resultFuture;
      expect(result.exitCode, 0);
      expect(result.stdout as String, contains('fingerprint=0123456789abcdef'));
    });

    test('超时：杀进程、抛 IdentityProbeException，并取消两条管道订阅', () async {
      bool outCancelled = false;
      bool errCancelled = false;
      final StreamController<List<int>> out =
          StreamController<List<int>>(onCancel: () => outCancelled = true);
      final StreamController<List<int>> err =
          StreamController<List<int>>(onCancel: () => errCancelled = true);
      final _FakeProcess process = _FakeProcess(
        stdout: out.stream,
        stderr: err.stream,
        exitCode: Completer<int>().future,
      );
      await expectLater(
        collectProcessOutput(process, timeout: const Duration(milliseconds: 20)),
        throwsA(isA<IdentityProbeException>()),
      );
      expect(process.killed, isTrue);
      expect(outCancelled, isTrue);
      expect(errCancelled, isTrue);
    });
  });

  group('日志缓冲', () {
    test('只保留最近 N 行（超出后丢最旧的）', () {
      final LogBuffer buffer = LogBuffer(capacity: 3);
      for (int index = 0; index < 5; index++) {
        buffer.add('line $index');
      }
      expect(buffer.lines, <String>['line 2', 'line 3', 'line 4']);
      expect(buffer.text, 'line 2\nline 3\nline 4');
    });

    test('一条多行消息拆成多行（异常栈也要能逐行定位）', () {
      final LogBuffer buffer = LogBuffer(capacity: 10);
      buffer.add('第一行\n第二行');
      expect(buffer.lines, <String>['第一行', '第二行']);
    });

    test('落盘时每行一条，读回来的内容与面板一致', () async {
      final Directory dir = tempDir('nycdesk-log-');
      addTearDown(() => dir.deleteSync(recursive: true));
      final LogBuffer buffer = LogBuffer(filePath: '${dir.path}/desktop-ui.log');
      buffer.add('a');
      buffer.add('b');
      // _append 是 unawaited 的：给它一个事件循环的窗口。
      await Future<void>.delayed(const Duration(milliseconds: 50));
      final String text = File('${dir.path}/desktop-ui.log').readAsStringSync();
      expect(text, 'a\nb\n');
      expect(buffer.directory, dir.path);
    });

    test('默认日志目录在 LOCALAPPDATA 下（Windows），否则落到 XDG 状态目录', () {
      expect(
        defaultLogDirectory(<String, String>{'LOCALAPPDATA': r'C:\Users\x\AppData\Local'}),
        Platform.isWindows ? r'C:\Users\x\AppData\Local\NYCDesk\logs' : contains('nycdesk'),
      );
      expect(
        defaultLogDirectory(<String, String>{'HOME': '/home/x'}),
        Platform.isWindows ? contains('nycdesk') : '/home/x/.local/state/nycdesk/logs',
      );
    });
  });
}
