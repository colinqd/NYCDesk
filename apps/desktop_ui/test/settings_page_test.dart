// 设置页的行为口径（NYCD-184 第二批 → COL-249）：写盘时机、错误提示、去重后的落点。
//
// COL-249（用户 2026-12-10）：设置页只剩全局项，角色相关的四组整段删除。被删掉的
// 行为并没有消失，只是换了家 —— 覆盖也一起搬走：
//   * 画面质量 / TLS / 监听端口 / 配对码 → `controlled_page_test` 与
//     `quality_preset_test`（同一个 store、同一份写盘断言，且那才是唯一可编辑处）；
//   * 历史连接 / 信令服务器列表 → `pairing_page_test`；
//   * 媒体与注入授权 → 设置项本身已删除，由 `controlled_host_arguments_test` 钉住
//     "宿主参数恒放行"。
// 这里保留的是**设置页自己**的行为：诊断开关写盘、不冲掉别处写的字段、身份 / 信任 /
// manifest 的读数与失败态。

import 'dart:typed_data';

import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/endpoint/endpoint_config.dart';
import 'package:nycdesk_desktop_ui/src/settings/desktop_settings.dart';
import 'package:nycdesk_desktop_ui/src/settings/identity_probe.dart';
import 'package:nycdesk_desktop_ui/src/settings/manifest_import.dart';
import 'package:nycdesk_desktop_ui/src/trust/desktop_trust.dart';
import 'package:nycdesk_desktop_ui/src/trust/manifest_trust.dart';

import 'support/expect_keys.dart';
import 'support/fake_settings_store.dart';
import 'support/settings_page_harness.dart';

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
  late FakeSettingsStore settingsStore;

  setUp(() {
    settingsStore = FakeSettingsStore();
  });

  Future<void> pumpPage(
    WidgetTester tester, {
    FakeTrust? trust,
    DesktopSettings initial = const DesktopSettings(),
    ValueChanged<DesktopSettings>? onSettingsChanged,
    VoidCallback? onEndpointChanged,
    Future<ManifestInspection> Function(String path)? inspectManifest,
    IdentityProbe? identityProbe,
  }) {
    return pumpSettingsPage(
      tester,
      settingsStore: settingsStore,
      trust: trust,
      identityProbe: identityProbe,
      initial: initial,
      onSettingsChanged: onSettingsChanged,
      onEndpointChanged: onEndpointChanged,
      inspectManifest: inspectManifest,
    );
  }

  testWidgets('诊断开关立即保存（本端界面开关，不经过宿主进程）', (WidgetTester tester) async {
    await pumpPage(tester);
    await tapVisible(tester, 'settingsDiagnosticsSwitch');
    expect(settingsStore.savedSettings?.diagnosticsOverlay, isTrue);
  });

  testWidgets('写盘不会把被控端页写的字段冲回默认（页面不显示的字段要原样带回去）',
      (WidgetTester tester) async {
    // 被控端页写下的端口 / 帧率 / 配对码、托盘写下的关窗提示、壳写下的 last_tab：
    // 设置页只改诊断开关，其余一个都不许动。
    const DesktopSettings initial = DesktopSettings(
      controlled: ControlledSettings(
        listenPort: 47000,
        fps: 15,
        pairCode: '123456',
        maxWidth: 1280,
        bitrateKbps: 2000,
      ),
      closeToTrayNoticeDisabled: true,
      lastTab: 'controlled',
    );
    settingsStore.savedSettings = initial;
    await pumpPage(tester, initial: initial);

    await tapVisible(tester, 'settingsDiagnosticsSwitch');

    final DesktopSettings? saved = settingsStore.savedSettings;
    expect(saved?.diagnosticsOverlay, isTrue);
    expect(saved?.controlled, initial.controlled,
        reason: '整份重建把别的页面写的值冲掉，是这一页最容易犯的错');
    expect(saved?.closeToTrayNoticeDisabled, isTrue);
    expect(saved?.lastTab, 'controlled');
  });

  testWidgets('配对码不在设置页里改：这一页没有那一格（改到被控端页两张卡片下）',
      (WidgetTester tester) async {
    await pumpPage(tester);
    // 用户 2026-12-10（COL-244）：配对码不要藏在设置里，改到被控端页。
    // 两个入口会让状态对不上，所以这里是**没有**输入框，不是只读回显。
    expect(find.byKey(const Key('settingsPairCodeField')), findsNothing);
    expect(find.textContaining('填够 6 位即保存'), findsNothing);
  });

  testWidgets('监听端口不在设置页里改：连只读那一格也删掉了', (WidgetTester tester) async {
    await pumpPage(tester,
        initial: const DesktopSettings(controlled: ControlledSettings(listenPort: 9000)));
    // COL-249：端口唯一可编辑处是被控端页「直连设置」；只读回显同样不留（它是第二个说法）。
    expectNoKey('settingsListenPortField');
    expectNoKey('settingsListenPortFact');
    expectNoKey('settingsListenPortHint');
  });

  testWidgets('媒体与注入授权：设置页没有任何开关（不是置灰、不是默认选中）',
      (WidgetTester tester) async {
    await pumpPage(tester);
    expectNoKey('settingsMediaSupportCard');
    expectNoKey('settingsMediaRestartHint');
    expectNoKey('settingsAllowInputSwitch');
    expectNoKey('settingsAllowCameraSwitch');
    expectNoKey('settingsAllowAudioSwitch');
  });

  testWidgets('媒体与注入授权：连文案都不留（用户 2026-12-10：「不要留」）',
      (WidgetTester tester) async {
    await pumpPage(tester);
    expect(find.textContaining('摄像头'), findsNothing);
    expect(find.textContaining('麦克风'), findsNothing);
    expect(find.textContaining('键鼠'), findsNothing);
  });

  testWidgets('画面质量不在设置页：这一页没有可写盘的画质入口', (WidgetTester tester) async {
    await pumpPage(tester);
    for (final String key in <String>[
      'settingsQualityGroup',
      'settingsQualityPreset_balanced',
      'settingsFpsSelector',
      'settingsBitrateDropdown',
    ]) {
      expectNoKey(key);
    }
    // 改一次诊断开关：写出去的那份设置里画质字段必须原样（这一页根本没碰它们）。
    await tapVisible(tester, 'settingsDiagnosticsSwitch');
    expect(settingsStore.savedSettings?.controlled.maxWidth, 0);
    expect(settingsStore.savedSettings?.controlled.bitrateKbps, 0);
  });

  testWidgets('端点配置整段删除（信令服务器列表取代）；设置页也没有那张管理面板',
      (WidgetTester tester) async {
    await pumpPage(tester);
    expectNoKey('settingsEndpointSection');
    expectNoKey('settingsEndpointSource');
    expectNoKey('settingsHostField');
    expectNoKey('settingsPortField');
    expectNoKey('settingsSaveEndpointButton');
    expectNoKey('settingsEndpointMessage');
    expectNoKey('settingsServersGroup');
  });

  testWidgets('manifest 验签失败：显示原因，且不提供写入按钮', (WidgetTester tester) async {
    await pumpPage(
      tester,
      trust: FakeTrust(
        result: ResolvedTrustAndEndpoint(
          endpoint: ResolvedEndpoint(
            spec: const EndpointSpec(host: 'a.example.com', port: 3000),
            source: EndpointSource.file,
            pinSource: EndpointSource.file,
            sessionPinSource: EndpointSource.file,
            version: 20261126,
          ),
        ),
      ),
      inspectManifest: (String path) async => const ManifestInspection(
        failure: ManifestFailure.unsigned,
        detail: '需要 signing_key_id 与 signature 两个字段都非空',
        keyringEmpty: true,
      ),
    );

    await tester.enterText(
        find.byKey(const Key('settingsManifestPathField')), r'D:\nycdesk\bad.json');
    await tapVisible(tester, 'settingsImportManifestButton');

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
    await tapVisible(tester, 'settingsImportManifestButton');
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

  testWidgets('设备信息卡：ID / 指纹 / 容器只读显示，两行都能复制', (WidgetTester tester) async {
    final IdentitySnapshot snapshot = readyIdentity();
    await pumpPage(tester, identityProbe: FakeIdentityProbe(snapshot));

    await tester.ensureVisible(find.byKey(const Key('settingsDeviceInfoCard')));
    await tester.pumpAndSettle();
    expectKey('settingsDeviceInfoCard');

    final SelectableText deviceId = tester.widget<SelectableText>(
      find.byKey(const Key('settingsDeviceId')),
    );
    expect(deviceId.data, snapshot.deviceId);
    final SelectableText fingerprint = tester.widget<SelectableText>(
      find.byKey(const Key('settingsDeviceFingerprint')),
    );
    expect(fingerprint.data, snapshot.shortFingerprint);
    final SelectableText container = tester.widget<SelectableText>(
      find.byKey(const Key('settingsDeviceContainer')),
    );
    expect(container.data, snapshot.containerName);

    expect(find.byKey(const Key('settingsDeviceIdCopy')), findsOneWidget);
    expect(find.byKey(const Key('settingsDeviceFingerprintCopy')), findsOneWidget);

    // 只读：这张卡里不许有可编辑控件（身份不是在这里改的，改它等于换一台机器）。
    expect(
      find.descendant(
        of: find.byKey(const Key('settingsDeviceInfoCard')),
        matching: find.byType(TextField),
      ),
      findsNothing,
    );
    expect(find.byKey(const Key('settingsDeviceContainerCopy')), findsNothing,
        reason: '容器名只给人看，不提供复制');
  });

  testWidgets('身份分区：没有探针时说明原因，不显示假的指纹', (WidgetTester tester) async {
    await pumpPage(tester);
    expectKey('settingsDeviceInfoCard');
    expectKey('settingsIdentityPending');
    // 指纹/设备 ID 只在真的读到身份时才出现：没有探针时一个都不许画（包括占位的 '—'）。
    expect(find.byKey(const Key('settingsDeviceFingerprint')), findsNothing);
    expect(find.byKey(const Key('settingsDeviceId')), findsNothing);
  });

  testWidgets('「界面预览（模拟）」在诊断里：点了交给壳，不在主控页的操作行', (WidgetTester tester) async {
    bool started = false;
    await pumpSettingsPage(tester, onStartPreview: () => started = true);

    // 主控页的操作行里没有它了（NYCD-189：演示不是连接，搬到设置 → 诊断）。
    expect(find.byKey(const Key('pairingPreviewButton')), findsNothing);
    final Finder preview = find.byKey(const Key('settingsPreviewButton'));
    expect(preview, findsOneWidget);
    await tester.scrollUntilVisible(preview, 240, scrollable: find.byType(Scrollable).first);
    await tester.tap(preview);
    await tester.pumpAndSettle();
    expect(started, isTrue, reason: '按钮必须真的交给壳去起预览，而不是只画一个按钮');
  });
}
