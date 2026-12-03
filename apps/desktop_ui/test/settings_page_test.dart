import 'dart:typed_data';

import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/endpoint/endpoint_config.dart';
import 'package:nycdesk_desktop_ui/src/settings/desktop_settings.dart';
import 'package:nycdesk_desktop_ui/src/settings/manifest_import.dart';
import 'package:nycdesk_desktop_ui/src/settings/settings_page.dart';
import 'package:nycdesk_desktop_ui/src/trust/desktop_trust.dart';
import 'package:nycdesk_desktop_ui/src/trust/manifest_trust.dart';
import 'support/expect_keys.dart';

final String _pinA = 'aa' * 32;
final String _pinB = 'bb' * 32;

ResolvedEndpoint _resolved({String host = 'a.example.com', int port = 3000}) {
  return ResolvedEndpoint(
    spec: EndpointSpec(host: host, port: port, pins: <String>[_pinA]),
    source: EndpointSource.file,
    pinSource: EndpointSource.file,
    sessionPinSource: EndpointSource.file,
    version: 20261126,
  );
}

/// 假的端点存储：widget 测试不碰真实文件 IO（`pumpAndSettle` 等不到 dart:io 的完成）。
/// 真实读写由 `desktop_settings_test.dart` 的普通 test 覆盖。
class FakeEndpointStore extends EndpointStore {
  FakeEndpointStore({this.resolvedValue, this.baseValue})
      : super(
          paths: const EndpointPaths(
            configPath: r'C:\fake\endpoint.json',
            userPath: r'C:\fake\endpoint-user.json',
          ),
        );

  ResolvedEndpoint? resolvedValue;
  ResolvedEndpoint? baseValue;
  EndpointSpec? saved;
  bool cleared = false;

  @override
  Future<ResolvedEndpoint> load() async => resolvedValue ?? _resolved();

  @override
  Future<ResolvedEndpoint> loadBase() async =>
      baseValue ?? resolvedValue ?? _resolved();

  @override
  Future<void> saveUser(EndpointSpec spec) async => saved = spec;

  @override
  Future<void> clearUser() async {
    cleared = true;
    saved = null;
  }
}

class FakeSettingsStore extends SettingsStore {
  FakeSettingsStore() : super(paths: const SettingsPaths(path: r'C:\fake\desktop-settings.json'));

  DesktopSettings? savedSettings;

  @override
  DesktopSettings? get current => savedSettings;

  @override
  Future<DesktopSettings> load() async => savedSettings ?? const DesktopSettings();

  @override
  Future<void> save(DesktopSettings settings) async => savedSettings = settings;
}

class FakeTrust extends DesktopTrust {
  FakeTrust({this.result, this.error})
      : super(
          paths: const EndpointPaths(
            configPath: r'C:\fake\endpoint.json',
            userPath: r'C:\fake\endpoint-user.json',
          ),
          verifier: const _RejectingVerifier(),
        );

  final ResolvedTrustAndEndpoint? result;
  final ManifestTrustException? error;

  @override
  Future<ResolvedTrustAndEndpoint> load() async {
    final ManifestTrustException? failure = error;
    if (failure != null) {
      throw failure;
    }
    return result!;
  }
}

class _RejectingVerifier implements EcdsaVerifier {
  const _RejectingVerifier();

  @override
  bool? verify(Uint8List signatureDer, Uint8List digest32, Uint8List publicKeySpki) => false;
}

void main() {
  late FakeEndpointStore endpointStore;
  late FakeSettingsStore settingsStore;

  setUp(() {
    endpointStore = FakeEndpointStore();
    settingsStore = FakeSettingsStore();
  });

  Future<void> pumpPage(
    WidgetTester tester, {
    FakeTrust? trust,
    DesktopSettings initial = const DesktopSettings(),
    ValueChanged<DesktopSettings>? onSettingsChanged,
    VoidCallback? onEndpointChanged,
    Future<ManifestInspection> Function(String path)? inspectManifest,
    bool expandAdvanced = true,
  }) async {
    await tester.pumpWidget(MaterialApp(
      home: Scaffold(
        body: SettingsPage(
          endpointStore: endpointStore,
          settingsStore: settingsStore,
          trust: trust,
          initialSettings: initial,
          onSettingsChanged: onSettingsChanged,
          onEndpointChanged: onEndpointChanged,
          inspectManifest: inspectManifest,
        ),
      ),
    ));
    await tester.pumpAndSettle();
    // 端点表单现在收在「高级」里（默认收起）：要碰主机/端口/pin 的用例先展开它。
    if (expandAdvanced) {
      await tester.tap(find.byKey(const Key('settingsEndpointAdvanced')));
      await tester.pumpAndSettle();
    }
  }

  Future<void> tapKey(WidgetTester tester, String key) async {
    final Finder finder = find.byKey(Key(key));
    await tester.ensureVisible(finder);
    await tester.pumpAndSettle();
    await tester.tap(finder);
    await tester.pumpAndSettle();
  }

  testWidgets('地址、端口、pin 默认收起在「高级」里；pin 的标签写「签发 CA 的 SPKI（可选）」',
      (WidgetTester tester) async {
    await pumpPage(tester, expandAdvanced: false);
    // 默认路径是"粘贴连接串就完事"：这三个字段不该在第一屏出现。
    expectNoKey('settingsHostField');
    expectNoKey('settingsPortField');
    expectNoKey('settingsPinField0');
    expectKey('settingsEndpointAdvanced');

    await tester.tap(find.byKey(const Key('settingsEndpointAdvanced')));
    await tester.pumpAndSettle();
    expectKey('settingsHostField');
    expect(find.textContaining('签发 CA 的 SPKI（可选'), findsWidgets);
  });

  testWidgets('初始状态：显示当前生效来源与配置层的地址', (WidgetTester tester) async {
    await pumpPage(tester);
    final Text source = tester.widget<Text>(find.byKey(const Key('settingsEndpointSource')));
    expect(source.data, contains('本地配置'));
    expect(source.data, contains('a.example.com:3000'));
    expectKey('settingsHostField');
    // pin 输入框按配置层预填。
    final TextField pin0 = tester.widget<TextField>(find.byKey(const Key('settingsPinField0')));
    expect(pin0.controller!.text, _pinA);
  });

  testWidgets('非法 host：就地报错且不保存', (WidgetTester tester) async {
    await pumpPage(tester);
    await tester.enterText(find.byKey(const Key('settingsHostField')), 'https://evil.example.com');
    await tester.pumpAndSettle();
    expect(find.textContaining('不许带 scheme'), findsOneWidget);

    await tapKey(tester, 'settingsSaveEndpointButton');
    expect(endpointStore.saved, isNull);
    expect(find.textContaining('未保存'), findsWidgets);
  });

  testWidgets('非法端口与非法 pin：都不让保存', (WidgetTester tester) async {
    await pumpPage(tester);
    await tester.enterText(find.byKey(const Key('settingsPortField')), '0');
    await tester.pumpAndSettle();
    expect(find.textContaining('越界'), findsWidgets);
    await tapKey(tester, 'settingsSaveEndpointButton');
    expect(endpointStore.saved, isNull);

    await tester.enterText(find.byKey(const Key('settingsPortField')), '3000');
    await tester.enterText(find.byKey(const Key('settingsPinField0')), 'zz');
    await tester.pumpAndSettle();
    expect(find.textContaining('64 位 hex'), findsWidgets);
    await tapKey(tester, 'settingsSaveEndpointButton');
    expect(endpointStore.saved, isNull);
  });

  testWidgets('改 host 而 pin 未动：保存前弹确认；取消则不保存', (WidgetTester tester) async {
    await pumpPage(tester);
    await tester.enterText(find.byKey(const Key('settingsHostField')), 'b.example.com');
    await tester.pumpAndSettle();
    await tapKey(tester, 'settingsSaveEndpointButton');

    expectKey('settingsPinStaleDialog');
    expect(find.textContaining('TLS_PIN_MISMATCH'), findsOneWidget);

    await tapKey(tester, 'settingsPinStaleCancel');
    expectNoKey('settingsPinStaleDialog');
    expect(endpointStore.saved, isNull);
  });

  testWidgets('改 host 而 pin 未动：确认后只写 host/port（pin 继承配置层）',
      (WidgetTester tester) async {
    int endpointChanges = 0;
    await pumpPage(tester, onEndpointChanged: () => endpointChanges++);
    await tester.enterText(find.byKey(const Key('settingsHostField')), 'b.example.com');
    await tester.pumpAndSettle();
    await tapKey(tester, 'settingsSaveEndpointButton');
    await tapKey(tester, 'settingsPinStaleConfirm');

    expect(endpointStore.saved?.host, 'b.example.com');
    expect(endpointStore.saved?.port, 3000);
    expect(endpointStore.saved?.pins, isEmpty);
    expect(endpointChanges, 1);
  });

  testWidgets('同时改了 pin：不弹确认，用户层带上 pins', (WidgetTester tester) async {
    await pumpPage(tester);
    await tester.enterText(find.byKey(const Key('settingsHostField')), 'b.example.com');
    await tester.enterText(find.byKey(const Key('settingsPinField0')), _pinB);
    await tester.pumpAndSettle();
    await tapKey(tester, 'settingsSaveEndpointButton');

    expectNoKey('settingsPinStaleDialog');
    expect(endpointStore.saved?.pins, <String>[_pinB]);
  });

  testWidgets('填成配置层的值 → 删除用户层（恢复配置默认）', (WidgetTester tester) async {
    endpointStore.resolvedValue = _resolved(host: 'b.example.com', port: 4000);
    endpointStore.baseValue = _resolved(host: 'a.example.com', port: 3000);
    await pumpPage(tester);
    await tester.enterText(find.byKey(const Key('settingsHostField')), 'a.example.com');
    await tester.enterText(find.byKey(const Key('settingsPortField')), '3000');
    await tester.pumpAndSettle();
    await tapKey(tester, 'settingsSaveEndpointButton');
    // 地址没变（与当前生效一致）→ 不弹 pin 提醒；值等于配置层 → 删用户层。
    expect(endpointStore.cleared, isTrue);
    expect(find.textContaining('已恢复配置默认'), findsWidgets);
  });

  testWidgets('保存被控端参数：写盘并回调新值；明文带红字警告', (WidgetTester tester) async {
    DesktopSettings? pushed;
    await pumpPage(tester, onSettingsChanged: (DesktopSettings value) => pushed = value);

    await tapKey(tester, 'settingsTlsSwitch');
    expectKey('settingsPlaintextWarning');

    await tester.enterText(find.byKey(const Key('settingsListenPortField')), '47000');
    // 配对码现在是必填项（服务端不再下发随机码），不填就保存不了。
    await tester.enterText(find.byKey(const Key('settingsPairCodeField')), '123456');
    await tapKey(tester, 'settingsSaveControlledButton');

    expect(settingsStore.savedSettings?.controlled.tls, SessionTlsMode.plaintext);
    expect(settingsStore.savedSettings?.controlled.pairCode, '123456');
    expect(settingsStore.savedSettings?.controlled.listenPort, 47000);
    expect(pushed?.controlled.listenPort, 47000);
    expect(
      tester.widget<Text>(find.byKey(const Key('settingsControlledMessage'))).data,
      contains('下次点「允许被控」时生效'),
    );
  });

  testWidgets('诊断开关立即保存（本端界面开关，不经过宿主进程）', (WidgetTester tester) async {
    await pumpPage(tester);
    await tapKey(tester, 'settingsDiagnosticsSwitch');
    expect(settingsStore.savedSettings?.diagnosticsOverlay, isTrue);
  });

  testWidgets('manifest 验签失败：显示原因，且不提供写入按钮', (WidgetTester tester) async {
    await pumpPage(
      tester,
      trust: FakeTrust(
        result: ResolvedTrustAndEndpoint(endpoint: _resolved()),
      ),
      inspectManifest: (String path) async => const ManifestInspection(
        failure: ManifestFailure.unsigned,
        detail: '需要 signing_key_id 与 signature 两个字段都非空',
        keyringEmpty: true,
      ),
    );

    await tester.enterText(
        find.byKey(const Key('settingsManifestPathField')), r'D:\nycdesk\bad.json');
    await tapKey(tester, 'settingsImportManifestButton');

    final Finder result = find.byKey(const Key('settingsManifestResult'));
    expect(result, findsOneWidget);
    final Text text =
        tester.widget<Text>(find.descendant(of: result, matching: find.byType(Text)));
    expect(text.data, contains('验签失败'));
    expect(text.data, contains('manifest 没有签名'));
    expect(text.data, contains('文件未导入'));
    expectNoKey('settingsApplyManifestButton');
  });

  testWidgets('没有信任来源时：导入明确说"没有验签能力"', (WidgetTester tester) async {
    await pumpPage(tester);
    await tester.enterText(
        find.byKey(const Key('settingsManifestPathField')), r'D:\nycdesk\x.json');
    await tapKey(tester, 'settingsImportManifestButton');
    final Finder result = find.byKey(const Key('settingsManifestResult'));
    expect(result, findsOneWidget);
    expect(
      tester.widget<Text>(find.descendant(of: result, matching: find.byType(Text))).data,
      contains('没有验签能力'),
    );
  });

  testWidgets('信任分区：没有可用身份时显示原因而不是空白', (WidgetTester tester) async {
    await pumpPage(
      tester,
      trust: FakeTrust(
        error: ManifestTrustException(
          ManifestFailure.noKeyring,
          '本构建没有内置 manifest 验签公钥（生产构建需随版本填入）',
        ),
      ),
    );
    expectKey('settingsTrustError');
    expect(find.textContaining('没有可用的身份'), findsOneWidget);
    expect(find.textContaining('没有内置 manifest 验签公钥'), findsOneWidget);
  });

  testWidgets('身份分区：没有探针时说明原因，不显示假的指纹', (WidgetTester tester) async {
    await pumpPage(tester);
    expectKey('settingsIdentityPending');
    final SelectableText fingerprint = tester.widget<SelectableText>(
      find.byKey(const Key('settingsFingerprint')),
    );
    expect(fingerprint.data, '—');
  });
}
