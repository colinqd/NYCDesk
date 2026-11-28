import 'dart:convert';
import 'dart:io';

import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/endpoint/endpoint_config.dart';
import 'package:nycdesk_desktop_ui/src/settings/desktop_settings.dart';

String _pin(String hex) => hex * (64 ~/ hex.length);

void main() {
  group('默认值与 JSON 往返', () {
    test('默认：自动捕获 / 30fps / 内核分配端口 / TLS / 允许输入', () {
      const DesktopSettings settings = DesktopSettings();
      expect(settings.controlled.capture, CapturePreference.auto);
      expect(settings.controlled.fps, 30);
      expect(settings.controlled.listenPort, 0);
      expect(settings.controlled.allowRemoteInput, isTrue);
      expect(settings.controlled.tls, SessionTlsMode.tls);
      expect(settings.diagnosticsOverlay, isFalse);
      expect(settings.loadWarning, isNull);
    });

    test('每个字段都能往返（改完写盘、再读回来还是同一份）', () {
      const DesktopSettings settings = DesktopSettings(
        controlled: ControlledSettings(
          capture: CapturePreference.dxgi,
          fps: 60,
          listenPort: 47000,
          allowRemoteInput: false,
          tls: SessionTlsMode.plaintext,
        ),
        diagnosticsOverlay: true,
      );
      final DesktopSettings decoded = DesktopSettings.decode(settings.encode());
      expect(decoded.loadWarning, isNull);
      expect(decoded.controlled, settings.controlled);
      expect(decoded.diagnosticsOverlay, isTrue);
      expect(decoded.schema, kDesktopSettingsSchema);
    });

    test('缺字段的旧文件只回落缺的那几项，已写的值仍然生效', () {
      final DesktopSettings decoded =
          DesktopSettings.decode('{"schema":1,"controlled":{"fps":15}}');
      expect(decoded.loadWarning, isNull);
      expect(decoded.controlled.fps, 15);
      expect(decoded.controlled.capture, CapturePreference.auto);
      expect(decoded.controlled.tls, SessionTlsMode.tls);
      expect(decoded.diagnosticsOverlay, isFalse);
    });

    test('未知字段被忽略（向前兼容：新版本写的文件不该让旧版本炸）', () {
      final DesktopSettings decoded = DesktopSettings.decode(
          '{"schema":1,"controlled":{"fps":60,"future_flag":true},"unknown":1}');
      expect(decoded.loadWarning, isNull);
      expect(decoded.controlled.fps, 60);
    });

    test('未知 schema 整体回落默认值并留下警告（不猜新格式的含义）', () {
      final DesktopSettings decoded =
          DesktopSettings.decode('{"schema":2,"controlled":{"fps":60}}');
      expect(decoded.controlled.fps, 30);
      expect(decoded.loadWarning, contains('schema=2'));
    });

    test('坏 JSON 回落默认值并留下警告', () {
      final DesktopSettings decoded = DesktopSettings.decode('{oops');
      expect(decoded.controlled.fps, 30);
      expect(decoded.loadWarning, contains('不是合法 JSON'));
    });

    test('越界/非法的单字段回落默认值（不让手滑编辑挡住设置页）', () {
      final DesktopSettings decoded = DesktopSettings.decode(
          '{"schema":1,"controlled":{"fps":47,"listen_port":70000,"tls":"rot13"},'
          '"diagnostics_overlay":"yes"}');
      expect(decoded.controlled.fps, 30);
      expect(decoded.controlled.listenPort, 0);
      expect(decoded.controlled.tls, SessionTlsMode.tls);
      expect(decoded.diagnosticsOverlay, isFalse);
    });

    test('写盘后另一个 store 实例读到同一份（跨进程口径：两个独立实例）', () async {
      final Directory dir = Directory.systemTemp.createTempSync('nycdesk-settings-');
      addTearDown(() => dir.deleteSync(recursive: true));
      final SettingsStore writer = SettingsStore(paths: SettingsPaths(path: '${dir.path}/s.json'));
      const DesktopSettings settings = DesktopSettings(
        controlled: ControlledSettings(capture: CapturePreference.gdi, fps: 15, listenPort: 40123),
        diagnosticsOverlay: true,
      );
      await writer.save(settings);

      final SettingsStore reader = SettingsStore(paths: SettingsPaths(path: '${dir.path}/s.json'));
      final DesktopSettings loaded = await reader.load();
      expect(loaded.controlled, settings.controlled);
      expect(loaded.diagnosticsOverlay, isTrue);
      // 缓存也要跟着更新：宿主启动器读的是 current，而不是再读一次盘。
      expect(reader.current?.controlled.listenPort, 40123);
    });

    test('文件不存在 = 默认值，不报错也不留警告', () async {
      final Directory dir = Directory.systemTemp.createTempSync('nycdesk-settings-');
      addTearDown(() => dir.deleteSync(recursive: true));
      final SettingsStore store =
          SettingsStore(paths: SettingsPaths(path: '${dir.path}/missing.json'));
      final DesktopSettings loaded = await store.load();
      expect(loaded.loadWarning, isNull);
      expect(loaded.controlled.fps, 30);
    });
  });

  group('端点草稿校验', () {
    test('host：空、带 scheme、带端口、带路径都不合法', () {
      for (final String host in <String>['', 'https://signal.example.com', 'a:3000', 'a/b']) {
        expect(EndpointDraft(host: host, port: '3000').hostError, isNotNull, reason: host);
      }
      expect(EndpointDraft(host: 'signal.example.com', port: '3000').hostError, isNull);
      expect(EndpointDraft(host: '203.0.113.10', port: '3000').hostError, isNull);
    });

    test('port：非数字 / 0 / 70000 不合法，1 与 65535 合法', () {
      expect(EndpointDraft(host: 'a.example.com', port: 'abc').portError, '端口必须是数字');
      expect(EndpointDraft(host: 'a.example.com', port: '0').portError, isNotNull);
      expect(EndpointDraft(host: 'a.example.com', port: '70000').portError, isNotNull);
      expect(EndpointDraft(host: 'a.example.com', port: '1').portError, isNull);
      expect(EndpointDraft(host: 'a.example.com', port: '65535').portError, isNull);
    });

    test('pin：63 位 / 非 hex / 超过 4 条都不合法；64 hex 归一化成小写', () {
      final String good = _pin('ab');
      expect(EndpointDraft(host: 'a.example.com', port: '1', pins: <String>['ab' * 31])
          .pinsError, isNotNull);
      expect(EndpointDraft(host: 'a.example.com', port: '1', pins: <String>['zz' * 32])
          .pinsError, isNotNull);
      expect(
        EndpointDraft(host: 'a.example.com', port: '1', pins: List<String>.filled(kMaxPins + 1, good))
            .pinsError,
        contains('最多 $kMaxPins 条'),
      );
      final EndpointDraft upper = EndpointDraft(host: 'a.example.com', port: '1', pins: <String>[
        good.toUpperCase(),
      ]);
      expect(upper.pinsError, isNull);
      expect(upper.spec!.pins.single, good);
    });

    test('空 pin 行被忽略（界面允许留空行）', () {
      final EndpointDraft draft =
          EndpointDraft(host: 'a.example.com', port: '1', pins: <String>['', '  ', _pin('cd')]);
      expect(draft.effectivePins, <String>[_pin('cd')]);
      expect(draft.pinsError, isNull);
    });

    test('改 host 而 pin 未动 → 提示 pin 很可能也要换', () {
      const EndpointSpec current = EndpointSpec(host: 'a.example.com', port: 3000, pins: <String>['aa']);
      expect(
        endpointPinsLikelyStale(
          current: current,
          draft: const EndpointDraft(host: 'b.example.com', port: '3000', pins: <String>['aa']),
        ),
        isTrue,
      );
      // 只改端口也算"换了入口"。
      expect(
        endpointPinsLikelyStale(
          current: current,
          draft: const EndpointDraft(host: 'a.example.com', port: '3001', pins: <String>['aa']),
        ),
        isTrue,
      );
    });

    test('pin 也一起改了 → 不再提示；地址没变 → 不提示', () {
      const EndpointSpec current = EndpointSpec(host: 'a.example.com', port: 3000, pins: <String>['aa']);
      expect(
        endpointPinsLikelyStale(
          current: current,
          draft: EndpointDraft(host: 'b.example.com', port: '3000', pins: <String>[_pin('ff')]),
        ),
        isFalse,
      );
      expect(
        endpointPinsLikelyStale(
          current: current,
          draft: const EndpointDraft(host: 'a.example.com', port: '3000', pins: <String>['aa']),
        ),
        isFalse,
      );
    });
  });

  group('端点用户层写盘', () {
    test('没改 pin 时用户层只有 host/port（继承配置层）', () async {
      final Directory dir = Directory.systemTemp.createTempSync('nycdesk-user-');
      addTearDown(() => dir.deleteSync(recursive: true));
      final EndpointStore store = EndpointStore(
        paths: EndpointPaths(
          configPath: '${dir.path}/endpoint.json',
          userPath: '${dir.path}/endpoint-user.json',
        ),
      );
      await store.saveUser(const EndpointSpec(host: 'b.example.com', port: 3001));
      final Map<String, Object?> raw =
          jsonDecode(File('${dir.path}/endpoint-user.json').readAsStringSync())
              as Map<String, Object?>;
      expect(raw.keys, <String>['host', 'port']);
    });

    test('手改过 pin 时才写 pins，且能被解析回同一份（往返）', () async {
      final Directory dir = Directory.systemTemp.createTempSync('nycdesk-user-');
      addTearDown(() => dir.deleteSync(recursive: true));
      final EndpointStore store = EndpointStore(
        paths: EndpointPaths(
          configPath: '${dir.path}/endpoint.json',
          userPath: '${dir.path}/endpoint-user.json',
        ),
      );
      final String pin = _pin('ab');
      await store.saveUser(EndpointSpec(host: 'b.example.com', port: 3001, pins: <String>[pin]));
      final EndpointSpec parsed = parseEndpointSpec(File('${dir.path}/endpoint-user.json').readAsStringSync());
      expect(parsed.host, 'b.example.com');
      expect(parsed.port, 3001);
      expect(parsed.pins, <String>[pin]);
      expect(parsed.sessionPins, isEmpty);
    });
  });
}
