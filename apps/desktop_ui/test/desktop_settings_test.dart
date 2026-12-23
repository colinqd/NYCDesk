import 'dart:convert';
import 'dart:io';

import 'package:flutter_test/flutter_test.dart';
import 'support/fixtures.dart';

import 'package:nycdesk_desktop_ui/src/connect/link_mode.dart';
import 'package:nycdesk_desktop_ui/src/controlled/listen_port.dart';
import 'package:nycdesk_desktop_ui/src/endpoint/endpoint_config.dart';
import 'package:nycdesk_desktop_ui/src/settings/desktop_settings.dart';
import 'package:nycdesk_desktop_ui/src/settings/log_buffer.dart' show LogLevel;

void main() {
  group('默认值与 JSON 往返', () {
    test('默认：自动捕获 / 30fps / 默认端口 7812', () {
      const DesktopSettings settings = DesktopSettings();
      expect(settings.controlled.capture, CapturePreference.auto);
      expect(settings.controlled.fps, 30);
      // 首次安装就该是 7812：输入框里显示的就是这个数，"留空"只作为等价的写法保留。
      expect(settings.controlled.listenPort, kListenPortDefault);
      expect(settings.loadWarning, isNull);
    });

    test('每个字段都能往返（改完写盘、再读回来还是同一份）', () {
      const DesktopSettings settings = DesktopSettings(
        controlled: ControlledSettings(
          capture: CapturePreference.dxgi,
          fps: 60,
          listenPort: 47000,
        ),
      );
      final DesktopSettings decoded = DesktopSettings.decode(settings.encode());
      expect(decoded.loadWarning, isNull);
      expect(decoded.controlled, settings.controlled);
      expect(decoded.schema, kDesktopSettingsSchema);
    });

    test('配对码按 normalizePairCode 口径往返：8 位带连字符的码不再被静默丢掉', () {
      const DesktopSettings settings = DesktopSettings(
        controlled: ControlledSettings(pairCode: 'A1B2C3D4'),
      );
      final DesktopSettings decoded = DesktopSettings.decode(settings.encode());
      expect(decoded.controlled.pairCode, 'A1B2C3D4');

      // 手改文件里的带连字符/小写形态按同一份规则规范化后保留。
      final DesktopSettings raw = DesktopSettings.decode(
          '{"schema":1,"controlled":{"pair_code":"a1b2-c3d4"}}');
      expect(raw.controlled.pairCode, 'A1B2C3D4');

      // 非法形态（太短 / 带 @）仍回落空串，不把宿主会拒的值传下去。
      expect(
        DesktopSettings.decode('{"schema":1,"controlled":{"pair_code":"12345"}}')
            .controlled
            .pairCode,
        '',
      );
      expect(
        DesktopSettings.decode('{"schema":1,"controlled":{"pair_code":"abc@123"}}')
            .controlled
            .pairCode,
        '',
      );
    });

    test('ControlledSettings 相等性覆盖全部字段（配对码/画质改了不能判等）', () {
      const ControlledSettings base = ControlledSettings(pairCode: 'A1B2C3D4');
      expect(base, const ControlledSettings(pairCode: 'A1B2C3D4'));
      expect(base == base.copyWith(pairCode: 'ZZZZ9999'), isFalse);
      expect(base == base.copyWith(maxWidth: 640), isFalse);
      expect(base == base.copyWith(bitrateKbps: 800), isFalse);
    });

    test('日志过滤档位往返：「全部」不写键，认不出的值回落全部', () {
      // 2026-12-14：日志页的分段控件要记住上次选的档位（重启后接着看错误），
      // 而「全部」= 没有键——文件里留一个空值会让"没有设置"和"设置成全部"变成两种状态。
      const DesktopSettings error = DesktopSettings(logsFilter: LogLevel.error);
      expect(DesktopSettings.decode(error.encode()).logsFilter, LogLevel.error);

      final DesktopSettings cleared = error.withLogsFilter(null);
      expect(cleared.logsFilter, isNull);
      expect(cleared.encode(), isNot(contains('logs_filter')));

      // 改一个字段不许顺手把别的设置冲掉（这份文件还装着画质与端口）。
      const DesktopSettings base = DesktopSettings(
        controlled: ControlledSettings(fps: 15),
        closeToTrayNoticeDisabled: true,
      );
      final DesktopSettings switched = base.withLogsFilter(LogLevel.warning);
      expect(switched.controlled.fps, 15);
      expect(switched.closeToTrayNoticeDisabled, isTrue);
      expect(switched.logsFilter, LogLevel.warning);

      // 别的设置保存时（画质、端口、上次停留的页）不许把这个值顺手冲掉：
      // 用户改一次帧率就丢掉过滤档位，比"根本没记住"更难解释。
      expect(error.copyWith(closeToTrayNoticeDisabled: true).logsFilter, LogLevel.error);
      expect(error.copyWith(lastTab: 'logs').logsFilter, LogLevel.error);

      // 手改文件写错一个词：最坏结果是多点一次过滤，不报错、不挡进设置页。
      expect(DesktopSettings.decode('{"schema":1,"logs_filter":"verbose"}').logsFilter, isNull);
      expect(DesktopSettings.decode('{"schema":1,"logs_filter":3}').logsFilter, isNull);
    });

    test('启动项往返：监听自启默认关、方式默认信令；认不出的值回落', () {
      // 用户 2026-12-18：设置页要有「监听自启」，默认方式 = 信令服务器。
      const DesktopSettings defaults = DesktopSettings();
      expect(defaults.autoListen, isFalse);
      expect(defaults.autoListenMode, LinkMode.signaling);

      const DesktopSettings custom = DesktopSettings(autoListen: true, autoListenMode: LinkMode.direct);
      final DesktopSettings decoded = DesktopSettings.decode(custom.encode());
      expect(decoded.autoListen, isTrue);
      expect(decoded.autoListenMode, LinkMode.direct);
      // 改别的字段不许把这两项顺手冲掉。
      expect(custom.copyWith(lastTab: 'logs').autoListen, isTrue);
      expect(custom.copyWith(lastTab: 'logs').autoListenMode, LinkMode.direct);

      // 手改文件：开关写错类型按「关」（不许凭读不懂的值替用户打开监听），方式写错按信令。
      expect(DesktopSettings.decode('{"schema":1,"auto_listen":"yes"}').autoListen, isFalse);
      expect(
        DesktopSettings.decode('{"schema":1,"auto_listen_mode":"carrier-pigeon"}').autoListenMode,
        LinkMode.signaling,
      );
      expect(DesktopSettings.decode('{"schema":1,"auto_listen":true}').autoListen, isTrue);
    });

    test('旧文件里的 allow_remote_* 被忽略：授权已不是设置项（COL-249）', () {
      // 用户 2026-12-10：摄像头 / 麦克风 / 键鼠注入默认授权，界面上没有开关。
      // 旧文件里写着的 false 不许再变成"关掉"，保存一次之后这些键也应当消失。
      final DesktopSettings decoded = DesktopSettings.decode(
          '{"schema":1,"controlled":{"allow_remote_input":false,'
          '"allow_remote_camera":false,"allow_remote_audio":false}}');
      expect(decoded.loadWarning, isNull);
      expect(decoded.encode(), isNot(contains('allow_remote_input')));
      expect(decoded.encode(), isNot(contains('allow_remote_camera')));
      expect(decoded.encode(), isNot(contains('allow_remote_audio')));
    });

    test('旧文件里的 tls:plaintext 被忽略：加密不是设置项（COL-38/COL-40）', () {
      // 2026-12-12：桌面壳删掉了「会话通道使用 TLS」开关。旧文件里残留的
      // plaintext 不许再把宿主拉回明文；保存一次之后这个键也应当消失。
      final DesktopSettings decoded =
          DesktopSettings.decode('{"schema":1,"controlled":{"tls":"plaintext"}}');
      expect(decoded.loadWarning, isNull);
      expect(decoded.encode(), isNot(contains('"tls"')));
    });

    test('默认设置写出去就不带 allow_remote_*：授权没有"字段"了', () {
      const DesktopSettings defaults = DesktopSettings();
      final String json = defaults.encode();
      expect(json, isNot(contains('allow_remote')));
      // 往返之后仍然是同一份（不存在"读回来多一个默认关的字段"这种发散）。
      expect(DesktopSettings.decode(json).controlled, defaults.controlled);
    });

    test('缺字段的旧文件只回落缺的那几项，已写的值仍然生效', () {
      final DesktopSettings decoded =
          DesktopSettings.decode('{"schema":1,"controlled":{"fps":15}}');
      expect(decoded.loadWarning, isNull);
      expect(decoded.controlled.fps, 15);
      expect(decoded.controlled.capture, CapturePreference.auto);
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
          '{"schema":1,"controlled":{"fps":47,"listen_port":70000,"tls":"rot13"}}');
      expect(decoded.controlled.fps, 30);
      expect(decoded.controlled.listenPort, kListenPortDefault);
    });

    test('旧设置文件里的 listen_port:0 读出来是 7812（旧语义迁到默认端口）', () {
      final DesktopSettings decoded =
          DesktopSettings.decode('{"schema":1,"controlled":{"listen_port":0}}');
      expect(decoded.controlled.listenPort, kListenPortDefault);
      // 再写回去也是 7812，不会把 0 传下去再让宿主拒绝。
      expect(ControlledSettings.fromJson(decoded.controlled.toJson()).listenPort, kListenPortDefault);
    });

    test('写盘后另一个 store 实例读到同一份（跨进程口径：两个独立实例）', () async {
      final Directory dir = tempDir('nycdesk-settings-');
      addTearDown(() => dir.deleteSync(recursive: true));
      final SettingsStore writer = SettingsStore(paths: SettingsPaths(path: '${dir.path}/s.json'));
      const DesktopSettings settings = DesktopSettings(
        controlled: ControlledSettings(capture: CapturePreference.gdi, fps: 15, listenPort: 40123),
      );
      await writer.save(settings);

      final SettingsStore reader = SettingsStore(paths: SettingsPaths(path: '${dir.path}/s.json'));
      final DesktopSettings loaded = await reader.load();
      expect(loaded.controlled, settings.controlled);
      // 缓存也要跟着更新：宿主启动器读的是 current，而不是再读一次盘。
      expect(reader.current?.controlled.listenPort, 40123);
    });

    test('旧设置文件带 signaling_host/port/pin：忽略未知键，其它设置照旧读回', () async {
      final Directory dir = tempDir('nycdesk-settings-legacy-');
      addTearDown(() => dir.deleteSync(recursive: true));
      final File file = File('${dir.path}/s.json');
      // 上一版「设置 → 信令（可选）」写进去的三个键。信令现在由列表管，
      // 这三个键必须被当成未知键忽略：不崩、也不许把它们之外的东西清掉。
      file.writeAsStringSync('{"schema":1,"controlled":{"fps":15,"listen_port":40123,'
          '"pair_code":"310002","signaling_host":"10.0.0.5","signaling_port":9443,'
          '"signaling_pin":"abcd"}}');

      final SettingsStore store = SettingsStore(paths: SettingsPaths(path: file.path));
      final DesktopSettings loaded = await store.load();
      expect(loaded.loadWarning, isNull);
      expect(loaded.controlled.fps, 15);
      expect(loaded.controlled.listenPort, 40123);
      expect(loaded.controlled.pairCode, '310002');

      // 保存一次之后旧键自然消失（新版本不再写它们），其它值原样保留。
      await store.save(loaded);
      final String text = file.readAsStringSync();
      expect(text, isNot(contains('signaling_host')));
      expect(text, isNot(contains('signaling_port')));
      expect(text, isNot(contains('signaling_pin')));
      expect(text, contains('40123'));
    });

    test('文件不存在 = 默认值，不报错也不留警告', () async {
      final Directory dir = tempDir('nycdesk-settings-');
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

  });

  group('端点用户层写盘', () {
    test('没改 pin 时用户层只有 host/port（继承配置层）', () async {
      final Directory dir = tempDir('nycdesk-user-');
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
      final Directory dir = tempDir('nycdesk-user-');
      addTearDown(() => dir.deleteSync(recursive: true));
      final EndpointStore store = EndpointStore(
        paths: EndpointPaths(
          configPath: '${dir.path}/endpoint.json',
          userPath: '${dir.path}/endpoint-user.json',
        ),
      );
      final String pin = 'ab' * 32;
      await store.saveUser(EndpointSpec(host: 'b.example.com', port: 3001, pins: <String>[pin]));
      final EndpointSpec parsed = parseEndpointSpec(File('${dir.path}/endpoint-user.json').readAsStringSync());
      expect(parsed.host, 'b.example.com');
      expect(parsed.port, 3001);
      expect(parsed.pins, <String>[pin]);
      expect(parsed.sessionPins, isEmpty);
    });
  });
}
