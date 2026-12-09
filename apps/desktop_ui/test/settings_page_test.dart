// 设置页的行为口径（NYCD-184 第二批）：写盘时机、错误提示、去重后的落点。
//
// 与旧版的差别（IA 重排，规格 `nycd-settings-ia-spec.md`）：
//   * 端点地址（host/port/pin 手填）整段删除 → 那四条 UI 用例随之删除。它们的**底层行为**
//     （EndpointStore 的 saveUser / clearUser / 三级优先级）仍由 pairing_page_test 与
//     desktop_settings_test 直接覆盖；删掉的只是"在设置页里编辑它"这条路，而这条路
//     被规格明确取消（信令服务器列表取代）。
//   * 三个媒体开关与监听端口从设置页删除 → 覆盖搬到 controlled_page_test（同一个 store、
//     同一份写盘断言，且那才是唯一可编辑处）。这里改为断言"设置页不再出现它们、并说明去哪改"。
//   * 画面质量四项进「高级」折叠 → 用例先 expandAdvanced 再操作。

import 'dart:typed_data';

import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/connect/server_book.dart';
import 'package:nycdesk_desktop_ui/src/connect/signaling_servers.dart';
import 'package:nycdesk_desktop_ui/src/connect/signaling_servers_controller.dart';
import 'package:nycdesk_desktop_ui/src/settings/desktop_settings.dart';
import 'package:nycdesk_desktop_ui/src/settings/identity_probe.dart';
import 'package:nycdesk_desktop_ui/src/settings/manifest_import.dart';
import 'package:nycdesk_desktop_ui/src/trust/desktop_trust.dart';
import 'package:nycdesk_desktop_ui/src/trust/manifest_trust.dart';
import 'package:nycdesk_desktop_ui/src/endpoint/endpoint_config.dart';

import 'support/expect_keys.dart';
import 'support/fake_settings_store.dart';
import 'support/fake_signaling_servers.dart';
import 'support/pairing_fakes.dart';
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
    SignalingServersController? signalingServers,
    ServerBookStore? serverBookStore,
    IdentityProbe? identityProbe,
    bool advanced = true,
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
      signalingServers: signalingServers,
      serverBookStore: serverBookStore,
      advanced: advanced,
    );
  }

  testWidgets('画面质量改完立刻写盘（不用按保存）；帧率在「高级」里也立即写盘',
      (WidgetTester tester) async {
    await pumpPage(tester, advanced: false);

    await tester.tap(find.byKey(const Key('settingsQualityPreset_economy')));
    await tester.pumpAndSettle();
    expect(settingsStore.savedSettings?.controlled.maxWidth, 960);
    expect(settingsStore.savedSettings?.controlled.bitrateKbps, 800,
        reason: '预设不是"一次只改一个字段"，改完这一次就已经落盘');

    await expandAdvanced(tester);
    await tester.tap(find.byKey(const Key('settingsFps-60')));
    await tester.pumpAndSettle();
    expect(settingsStore.savedSettings?.controlled.fps, 60);
  });

  testWidgets('写盘不会把「关窗提示已关闭」「上次停在哪一页」冲回默认（页面不显示的字段要原样带回去）',
      (WidgetTester tester) async {
    const DesktopSettings initial =
        DesktopSettings(closeToTrayNoticeDisabled: true, lastTab: 'controlled');
    settingsStore.savedSettings = initial;
    await pumpPage(tester, initial: initial, advanced: false);

    await tester.tap(find.byKey(const Key('settingsQualityPreset_sharp')));
    await tester.pumpAndSettle();
    expect(settingsStore.savedSettings?.controlled.maxWidth, 0);
    expect(settingsStore.savedSettings?.closeToTrayNoticeDisabled, isTrue,
        reason: '托盘那边写下的字段不许被这一页的整份重建冲掉');
    expect(settingsStore.savedSettings?.lastTab, 'controlled',
        reason: '壳写下的"上次停在哪一页"同样不许被冲掉');
  });

  testWidgets('配对码：填够 6 位立刻写盘，不满 6 位不写；字母与特殊字符都收', (WidgetTester tester) async {
    await pumpPage(tester, advanced: false);
    await tester.enterText(find.byKey(const Key('settingsPairCodeField')), '12345');
    await tester.pumpAndSettle();
    expect(settingsStore.savedSettings, isNull);
    expect(find.textContaining('需要 6 位以上'), findsOneWidget);

    // 用户 2026-12-09：两个模式的配对码要求必须一致，6 位以上、字母数字与特殊字符都收。
    await tester.enterText(find.byKey(const Key('settingsPairCodeField')), 'abc!@#123');
    await tester.pumpAndSettle();
    expect(settingsStore.savedSettings?.controlled.pairCode, 'abc!@#123');
  });

  testWidgets('配对码：空着不报错，开始填但不足 6 位才红', (WidgetTester tester) async {
    await pumpPage(tester, advanced: false);

    // 用户还没输入就红字 = "一进设置页就报错"，2026-12-08 实测截图就是这样。
    expect(find.text('需要 6 位以上'), findsNothing);
    expect(find.text('填够 6 位即保存（字母、数字、特殊字符都可以）。'), findsOneWidget);

    await tester.enterText(find.byKey(const Key('settingsPairCodeField')), '123');
    await tester.pumpAndSettle();
    expect(find.text('需要 6 位以上'), findsOneWidget);

    // 填够之后红字必须消失（不是"一直红到写盘成功"）。
    await tester.enterText(find.byKey(const Key('settingsPairCodeField')), '123456');
    await tester.pumpAndSettle();
    expect(find.text('需要 6 位以上'), findsNothing);
  });

  testWidgets('保存被控端参数：写盘并回调新值；明文带红字警告', (WidgetTester tester) async {
    DesktopSettings? pushed;
    await pumpPage(tester, onSettingsChanged: (DesktopSettings value) => pushed = value);

    await tapKey(tester, 'settingsTlsSwitch');
    expectKey('settingsPlaintextWarning');

    await tester.enterText(find.byKey(const Key('settingsPairCodeField')), '123456');
    await tapKey(tester, 'settingsSaveControlledButton');

    expect(settingsStore.savedSettings?.controlled.tls, SessionTlsMode.plaintext);
    expect(settingsStore.savedSettings?.controlled.pairCode, '123456');
    expect(pushed?.controlled.tls, SessionTlsMode.plaintext);
    expect(
      tester.widget<Text>(find.byKey(const Key('settingsControlledMessage'))).data,
      contains('下次点「允许被控」时生效'),
    );
  });

  testWidgets('监听端口在设置页只读：显示当前值并指向被控端页（唯一可编辑处）',
      (WidgetTester tester) async {
    await pumpPage(
      tester,
      initial: const DesktopSettings(controlled: ControlledSettings(listenPort: 9000)),
      advanced: false,
    );
    expectNoKey('settingsListenPortField');
    expect(
      tester.widget<Text>(find.byKey(const Key('settingsListenPortFact'))).data,
      '9000',
    );
    expect(find.textContaining('在被控端页修改'), findsOneWidget);
  });

  testWidgets('媒体支持：三个开关在通用组，切一下立刻写盘', (WidgetTester tester) async {
    await pumpPage(tester, advanced: false);
    expectKey('settingsMediaSupportCard');
    expectKey('settingsMediaRestartHint');

    // 默认：远程输入开、摄像头与麦克风关（长驻被控 ≠ 默认把摄像头交出去）。
    expect(
      tester.widget<SwitchListTile>(find.byKey(const Key('settingsAllowCameraSwitch'))).value,
      isFalse,
    );
    expect(
      tester.widget<SwitchListTile>(find.byKey(const Key('settingsAllowAudioSwitch'))).value,
      isFalse,
    );

    await tester.tap(find.byKey(const Key('settingsAllowCameraSwitch')));
    await tester.pumpAndSettle();
    expect(settingsStore.savedSettings?.controlled.allowRemoteCamera, isTrue);
    expect(settingsStore.savedSettings?.controlled.allowRemoteAudio, isFalse,
        reason: '开摄像头不许顺手把麦克风也开了');

    await tester.tap(find.byKey(const Key('settingsAllowAudioSwitch')));
    await tester.pumpAndSettle();
    expect(settingsStore.savedSettings?.controlled.allowRemoteAudio, isTrue);

    await tester.tap(find.byKey(const Key('settingsAllowInputSwitch')));
    await tester.pumpAndSettle();
    expect(settingsStore.savedSettings?.controlled.allowRemoteInput, isFalse);
  });

  testWidgets('端点配置整段删除（信令服务器列表取代）；配对页仍读端点层', (WidgetTester tester) async {
    await pumpPage(tester, advanced: false);
    expectNoKey('settingsEndpointSection');
    expectNoKey('settingsEndpointSource');
    expectNoKey('settingsHostField');
    expectNoKey('settingsPortField');
    expectNoKey('settingsSaveEndpointButton');
    expectNoKey('settingsEndpointMessage');
    // 留下的是唯一的管理面板。
    expectKey('settingsServersGroup');
  });

  testWidgets('信令服务器：管理面板三操作都在；两个选择器用的是同一份数据',
      (WidgetTester tester) async {
    final SignalingServersController servers = await loadedSignalingServers(
      list: SignalingServerList(
        servers: <SignalingServerEntry>[kPinnedServer, kPinlessServer],
      ),
    );
    addTearDown(servers.dispose);
    await pumpPage(tester, signalingServers: servers);

    // 管理面板（唯一一份可编辑列表）。
    expectKey('settingsSignalingServerRow-${kPinnedServer.addr}');
    expectKey('settingsSignalingServerSelect-${kPinnedServer.addr}');
    expectKey('settingsSignalingServerEdit-${kPinnedServer.addr}');
    expectKey('settingsSignalingServerDelete-${kPinnedServer.addr}');

    // 被控端模式的选择器：点一台有 pin 的即选中（与宿主启动参数读同一份）。
    await tester.tap(
        find.byKey(Key('settingsControlledSignalingChip-${kPinnedServer.addr}')));
    await tester.pump();
    expect(servers.selectedAddress, kPinnedServer.addr);
    expect(
      tester.widget<Text>(find.byKey(const Key('settingsSignalingSelected'))).data,
      contains('生产'),
    );

    // 主控端模式的选择器：同一份数据；没有 pin 的那台点了要给理由、且选中项不变。
    await tester.tap(
        find.byKey(Key('settingsControllerSignalingChip-${kPinlessServer.addr}')));
    await tester.pump();
    expect(find.text(kSignalingMissingPinReason), findsOneWidget);
    expect(servers.selectedAddress, kPinnedServer.addr);
  });

  testWidgets('主控端历史连接：列出记录，清空要真的写盘', (WidgetTester tester) async {
    final FakeServerBookStore books = FakeServerBookStore(const ServerBook(
      servers: <ServerEntry>[ServerEntry(host: '192.168.1.20', port: 7812)],
      selectedAddress: '192.168.1.20:7812',
    ));
    await pumpPage(tester, serverBookStore: books, advanced: false);

    expectKey('settingsHistoryRow-192.168.1.20:7812');
    await tapVisible(tester, 'settingsClearHistoryButton');

    expect(books.book.servers, isEmpty, reason: '清空必须写回服务器簿，不是只改界面');
    expectKey('settingsHistoryEmpty');
  });

  testWidgets('诊断开关立即保存（本端界面开关，不经过宿主进程）', (WidgetTester tester) async {
    await pumpPage(tester, advanced: false);
    await tapKey(tester, 'settingsDiagnosticsSwitch');
    expect(settingsStore.savedSettings?.diagnosticsOverlay, isTrue);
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
    await tester.scrollUntilVisible(preview, 240, scrollable: find.byType(Scrollable).first);
    await tester.tap(preview);
    await tester.pumpAndSettle();
    expect(started, isTrue, reason: '按钮必须真的交给壳去起预览，而不是只画一个按钮');
  });
}
