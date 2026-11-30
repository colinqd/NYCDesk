import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/settings/desktop_settings.dart';
import 'package:nycdesk_desktop_ui/src/settings/signaling_file.dart';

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

    test('手填设置优先，文件只补空位', () {
      const SignalingConfig fromFile =
          SignalingConfig(host: '100.27.204.28', port: 8443, caPin: _pin);
      const ControlledSettings empty = ControlledSettings();
      expect(empty.signalingEnabled, isFalse);
      final ControlledSettings filled = empty.withSignalingDefaults(fromFile);
      expect(filled.signalingHost, '100.27.204.28');
      expect(filled.signalingPort, 8443);
      expect(filled.signalingEnabled, isTrue);

      const ControlledSettings manual = ControlledSettings(
        signalingHost: '10.0.0.5',
        signalingPort: 9443,
        signalingPin: _pin,
      );
      final ControlledSettings kept = manual.withSignalingDefaults(fromFile);
      expect(kept.signalingHost, '10.0.0.5');
      expect(kept.signalingPort, 9443);
    });
  });
}
