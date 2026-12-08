import 'dart:io';

import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/settings/desktop_settings.dart';
import 'package:nycdesk_desktop_ui/src/settings/signaling_file.dart';
import 'package:nycdesk_desktop_ui/src/settings/signaling_probe.dart';

const String _pin = 'b4dda2d562468a1ef4bace50bd49b6cc7d7bcafc5aa009c22d6512cd683d5d9f';

void main() {
  group('signaling.json', () {
    test('合法文件解析出地址与 pin', () {
      final SignalingFileResult result = loadSignalingFile(
        'C:/app',
        readFile: (String path) => '{"addr": "100.27.204.28:8443", "ca_pin": "$_pin"}',
      );
      expect(result.available, isTrue);
      expect(result.error, isNull);
      expect(result.config!.host, '100.27.204.28');
      expect(result.config!.port, 8443);
      expect(result.config!.address, '100.27.204.28:8443');
      expect(result.config!.caPin, _pin);
    });

    test('文件缺失：明确说缺什么，并保留目录供"打开目录"用', () {
      final SignalingFileResult result = loadSignalingFile('C:/app', readFile: (_) => null);
      expect(result.available, isFalse);
      expect(result.error, contains('signaling.json'));
      expect(result.appDirectory, 'C:/app');
    });

    test('JSON 坏了 / addr 缺端口 / pin 不是 64 hex：各自报清楚，不退化成"没配置"', () {
      expect(loadSignalingFile('C:/app', readFile: (_) => '{oops').error, contains('JSON'));

      final SignalingFileResult noPort =
          loadSignalingFile('C:/app', readFile: (_) => '{"addr": "100.27.204.28", "ca_pin": "$_pin"}');
      expect(noPort.available, isFalse);
      expect(noPort.error, contains('addr'));

      final SignalingFileResult badPin = loadSignalingFile(
        'C:/app',
        readFile: (_) => '{"addr": "1.2.3.4:8443", "ca_pin": "abcd"}',
      );
      expect(badPin.available, isFalse);
      expect(badPin.error, contains('ca_pin'));
    });
  });

  group('信令连通性自检（只连不注册）', () {
    test('服务端回 PAIR_CODE_INVALID = 链路通（TLS + pin + 协议都成立）', () async {
      final SignalingProbeResult result = await probeSignaling(
        appDirectory: 'C:/app',
        address: '100.27.204.28:8443',
        caPin: _pin,
        resolveExecutable: (_) => 'C:/app/nycdesk_client.exe',
        run: (List<String> args, Duration timeout) async {
          expect(args, contains('--code'));
          // 必须是必然无效的码：真码会建注册，把在线那条顶掉。
          expect(args[args.indexOf('--code') + 1], '000000');
          return ProcessResult(0, 0, 'pairing_failed code=PAIR_CODE_INVALID message=配对码无效', '');
        },
      );
      expect(result.ok, isTrue);
      expect(result.summary, contains('PAIR_CODE_INVALID'));
    });

    test('pin 不对 / 连不上：各自给出能照着修的一句话', () async {
      final SignalingProbeResult badPin = await probeSignaling(
        appDirectory: 'C:/app',
        address: 'h:1',
        caPin: _pin,
        resolveExecutable: (_) => 'C:/app/nycdesk_client.exe',
        run: (_, __) async => ProcessResult(0, 3, '', 'tls: TLS_PIN_MISMATCH'),
      );
      expect(badPin.ok, isFalse);
      expect(badPin.summary, contains('pin'));

      final SignalingProbeResult unreachable = await probeSignaling(
        appDirectory: 'C:/app',
        address: 'h:1',
        caPin: _pin,
        resolveExecutable: (_) => 'C:/app/nycdesk_client.exe',
        run: (_, __) async => ProcessResult(0, 1, '', 'dial: connection refused'),
      );
      expect(unreachable.ok, isFalse);
      expect(unreachable.summary, contains('不可达'));

      final SignalingProbeResult missing = await probeSignaling(
        appDirectory: 'C:/app',
        address: 'h:1',
        caPin: _pin,
        resolveExecutable: (_) => null,
      );
      expect(missing.ok, isFalse);
      expect(missing.summary, contains('nycdesk_client.exe'));
    });
  });
  group('画质档位', () {
    test('JSON 往返保留 max_width / bitrate_kbps，越界值回落默认', () {
      const ControlledSettings settings = ControlledSettings(maxWidth: 640, bitrateKbps: 300, fps: 15);
      final ControlledSettings decoded =
          ControlledSettings.fromJson(settings.toJson());
      expect(decoded.maxWidth, 640);
      expect(decoded.bitrateKbps, 300);
      expect(decoded.fps, 15);

      final ControlledSettings bogus = ControlledSettings.fromJson(<String, Object?>{
        'max_width': 1920,
        'bitrate_kbps': 12000,
        'fps': 47,
      });
      expect(bogus.maxWidth, 0);
      expect(bogus.bitrateKbps, 0);
      expect(bogus.fps, 30);
    });

    test('被控页那行文案：不限制时说的是人话，不是 0', () {
      expect(describeControlledQuality(const ControlledSettings()), '不缩放 · 码率不限 · 30 fps');
      expect(
        describeControlledQuality(const ControlledSettings(maxWidth: 640, bitrateKbps: 300, fps: 15)),
        '≤ 640 宽 · ≤ 300 kbps · 15 fps',
      );
    });
  });
}
