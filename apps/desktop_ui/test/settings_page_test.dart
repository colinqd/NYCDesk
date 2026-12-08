import 'dart:typed_data';

import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/controlled/listen_port.dart';
import 'package:nycdesk_desktop_ui/src/shell/info_tip.dart';
import 'package:nycdesk_desktop_ui/src/endpoint/endpoint_config.dart';
import 'package:nycdesk_desktop_ui/src/settings/desktop_settings.dart';
import 'package:nycdesk_desktop_ui/src/settings/manifest_import.dart';
import 'package:nycdesk_desktop_ui/src/trust/desktop_trust.dart';
import 'package:nycdesk_desktop_ui/src/trust/manifest_trust.dart';
import 'support/expect_keys.dart';
import 'support/fake_settings_store.dart';
import 'support/settings_page_harness.dart';

/// 配置层自带一条 pin：用来证明"设置页不再把它抄进用户层"。
final String _pinA = 'aa' * 32;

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

// FakeSettingsStore 挪到 support/ 供被控页测试共用（同一份"写盘"断言）。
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
    bool advanced = true,
  }) {
    return pumpSettingsPage(
      tester,
      endpointStore: endpointStore,
      settingsStore: settingsStore,
      trust: trust,
      initial: initial,
      onSettingsChanged: onSettingsChanged,
      onEndpointChanged: onEndpointChanged,
      inspectManifest: inspectManifest,
      advanced: advanced,
    );
  }

  testWidgets('地址与端口收在「高级」里；高级默认收起', (WidgetTester tester) async {
    await pumpPage(tester, advanced: false);
    // 默认路径是"粘贴连接串就完事"：运维字段不该在第一屏。
    expectNoKey('settingsHostField');
    expectNoKey('settingsPortField');
    expectKey('settingsAdvancedSection');

    await expandAdvanced(tester);
    expectKey('settingsHostField');
    expectKey('settingsPortField');
  });

  testWidgets('初始状态：显示当前生效来源与配置层的地址', (WidgetTester tester) async {
    await pumpPage(tester);
    final Text source = tester.widget<Text>(find.byKey(const Key('settingsEndpointSource')));
    expect(source.data, contains('本地配置'));
    expect(source.data, contains('a.example.com:3000'));
    expect(
      tester.widget<TextField>(find.byKey(const Key('settingsHostField'))).controller!.text,
      'a.example.com',
    );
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

  testWidgets('非法端口：不让保存', (WidgetTester tester) async {
    await pumpPage(tester);
    await tester.enterText(find.byKey(const Key('settingsPortField')), '0');
    await tester.pumpAndSettle();
    expect(find.textContaining('越界'), findsWidgets);
    await tapKey(tester, 'settingsSaveEndpointButton');
    expect(endpointStore.saved, isNull);
  });

  testWidgets('改地址保存：用户层只有 host/port，不抄配置层的 pin，并通知配对页',
      (WidgetTester tester) async {
    int endpointChanges = 0;
    await pumpPage(tester, onEndpointChanged: () => endpointChanges++);
    await tester.enterText(find.byKey(const Key('settingsHostField')), 'b.example.com');
    await tester.pumpAndSettle();
    await tapKey(tester, 'settingsSaveEndpointButton');

    expect(endpointStore.saved?.host, 'b.example.com');
    expect(endpointStore.saved?.port, 3000);
    // 端点 pin 的读取方是信任层（manifest 覆盖端点层），设置页不再有编辑入口，
    // 也就不该把配置层那条 pin 抄进用户层——抄了就是给运维轮换留一个过期值。
    expect(endpointStore.saved?.pins, isEmpty);
    expect(endpointChanges, 1);
  });

  testWidgets('填成配置层的值 → 删除用户层（恢复配置默认）', (WidgetTester tester) async {
    endpointStore.resolvedValue = _resolved(host: 'b.example.com', port: 4000);
    endpointStore.baseValue = _resolved(host: 'a.example.com', port: 3000);
    await pumpPage(tester);
    await tester.enterText(find.byKey(const Key('settingsHostField')), 'a.example.com');
    await tester.enterText(find.byKey(const Key('settingsPortField')), '3000');
    await tester.pumpAndSettle();
    await tapKey(tester, 'settingsSaveEndpointButton');
    expect(endpointStore.cleared, isTrue);
    expect(find.textContaining('已恢复配置默认'), findsWidgets);
  });

  testWidgets('画质与帧率改完立刻写盘（首屏没有保存按钮）', (WidgetTester tester) async {
    await pumpPage(tester, advanced: false);
    expectNoKey('settingsSaveControlledButton');

    await tester.tap(find.byKey(const Key('settingsQualityPreset_economy')));
    await tester.pumpAndSettle();
    expect(settingsStore.savedSettings?.controlled.maxWidth, 960);
    expect(settingsStore.savedSettings?.controlled.bitrateKbps, 800);

    await tester.tap(find.byKey(const Key('settingsFpsSelector')));
    await tester.pumpAndSettle();
    await tester.tap(find.text('60 fps').last);
    await tester.pumpAndSettle();
    expect(settingsStore.savedSettings?.controlled.fps, 60);
  });

  testWidgets('首屏保存不会把「关窗提示已关闭」冲回默认（页面不显示的字段要原样带回去）',
      (WidgetTester tester) async {
    const DesktopSettings initial = DesktopSettings(closeToTrayNoticeDisabled: true);
    settingsStore.savedSettings = initial;
    await pumpPage(tester, initial: initial, advanced: false);

    await tester.tap(find.byKey(const Key('settingsQualityPreset_sharp')));
    await tester.pumpAndSettle();
    expect(settingsStore.savedSettings?.controlled.maxWidth, 0);
    expect(settingsStore.savedSettings?.closeToTrayNoticeDisabled, isTrue,
        reason: '托盘那边写下的字段不许被这一页的整份重建冲掉');
  });

  testWidgets('配对码：填满 6 位立刻写盘，不满 6 位不写', (WidgetTester tester) async {
    await pumpPage(tester, advanced: false);
    await tester.enterText(find.byKey(const Key('settingsPairCodeField')), '12345');
    await tester.pumpAndSettle();
    expect(settingsStore.savedSettings, isNull);
    expect(find.textContaining('需要 6 位数字'), findsOneWidget);

    await tester.enterText(find.byKey(const Key('settingsPairCodeField')), '123456');
    await tester.pumpAndSettle();
    expect(settingsStore.savedSettings?.controlled.pairCode, '123456');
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

  testWidgets('监听端口：默认显示 7812；说明写的是真实语义，越界不让保存', (WidgetTester tester) async {
    await pumpPage(tester, advanced: true);
    // 首次安装打开这一页，输入框里就是 7812（不是 0、不是空）。
    expect(
      tester.widget<TextField>(find.byKey(const Key('settingsListenPortField'))).controller!.text,
      '7812',
    );
    // 旧文案「0 = 由系统分配」与实际行为相反（宿主拒绝端口 0、落到 7812），这里钉住新文案。
    // 留在脸上的是动作（留空＝默认端口）；为什么不能随机、改完何时生效在问号里（NYCD-176），
    // 三条语义都要在，只是位置不同。
    expect(find.text('留空 = 默认端口 $kListenPortDefault。'), findsOneWidget);
    expect(
      tester.widget<InfoTip>(find.byKey(const Key('settingsListenPortTip'))).message,
      allOf(contains('宿主不接受随机端口'), contains('改完要重新「允许被控」才换端口')),
    );
    // 长说明只在问号里：界面上那一行是"留空 = 默认端口 7812。"，整段不再出现。
    expect(find.text(kListenPortHelperText), findsOneWidget);
    expect(find.text(kListenPortExplanation), findsNothing);
    expect(find.textContaining('由系统分配'), findsNothing);
    expect(find.textContaining('自动分配'), findsNothing);

    await tester.enterText(find.byKey(const Key('settingsListenPortField')), '70000');
    await tester.enterText(find.byKey(const Key('settingsPairCodeField')), '123456');
    await tapKey(tester, 'settingsSaveControlledButton');
    expect(
      tester.widget<Text>(find.byKey(const Key('settingsControlledError'))).data,
      kListenPortErrorText,
    );
    // 配对码是"填满即写盘"的独立入口；这里要断言的是**端口没被写进去**。
    expect(settingsStore.savedSettings?.controlled.listenPort, isNot(70000),
        reason: '判不过就不写盘，端口保持原值');
  });

  testWidgets('监听端口：0 被拒；清空 = 默认 7812（清空后输入框回到 7812）', (WidgetTester tester) async {
    await pumpPage(tester, advanced: true);
    await tester.enterText(find.byKey(const Key('settingsPairCodeField')), '123456');
    await tester.enterText(find.byKey(const Key('settingsListenPortField')), '0');
    await tapKey(tester, 'settingsSaveControlledButton');
    expect(
      tester.widget<Text>(find.byKey(const Key('settingsControlledError'))).data,
      kListenPortErrorText,
    );

    await tester.enterText(find.byKey(const Key('settingsListenPortField')), '');
    await tapKey(tester, 'settingsSaveControlledButton');
    expect(settingsStore.savedSettings?.controlled.listenPort, 7812);
    expect(
      tester.widget<TextField>(find.byKey(const Key('settingsListenPortField'))).controller!.text,
      '7812',
      reason: '留空保存后要显示它真正存下的值，不然下次看到空框会以为没生效',
    );
  });

  testWidgets('被控页改了端口后，设置页同一个字段跟着显示新值（同一份设置源）',
      (WidgetTester tester) async {
    await pumpPage(tester);
    expect(
      tester.widget<TextField>(find.byKey(const Key('settingsListenPortField'))).controller!.text,
      '7812',
    );

    // 壳把被控页写盘后的新设置传进来（`onSettingsChanged` → initialSettings）。
    const DesktopSettings updated = DesktopSettings(
      controlled: ControlledSettings(listenPort: 9000),
    );
    await pumpPage(tester, initial: updated);

    expect(
      tester.widget<TextField>(find.byKey(const Key('settingsListenPortField'))).controller!.text,
      '9000',
      reason: '两处显示同一个设置值；这里显示旧值，随后保存就会把被控页刚写的 9000 冲回去',
    );
  });

  testWidgets('媒体授权：设置页与被控页用同一个字段、同一份文案', (WidgetTester tester) async {
    await pumpPage(tester);
    // 文案是共享常量：被控页的断言读的是同一对常量，改了这里两边一起变。
    expect(find.text(kAllowRemoteCameraTitle), findsOneWidget);
    expect(find.text(kAllowRemoteCameraSubtitle), findsOneWidget);
    expect(find.text(kAllowRemoteAudioTitle), findsOneWidget);
    expect(find.text(kAllowRemoteAudioSubtitle), findsOneWidget);

    await tapKey(tester, 'settingsAllowCameraSwitch');
    await tapKey(tester, 'settingsAllowAudioSwitch');
    await tester.enterText(find.byKey(const Key('settingsPairCodeField')), '123456');
    await tester.pumpAndSettle();
    await tapKey(tester, 'settingsSaveControlledButton');
    expect(settingsStore.savedSettings?.controlled.allowRemoteCamera, isTrue);
    expect(settingsStore.savedSettings?.controlled.allowRemoteAudio, isTrue);
  });

  testWidgets('被控页改了媒体授权后，设置页不会拿旧值把它冲回去', (WidgetTester tester) async {
    // 设置页在 IndexedStack 里常驻：它的 `_controlled` 是本地副本，不同步就会在下一次
    // 保存时把被控页刚打开的授权写成 false —— 用户看到"开了又自己关"。
    await pumpPage(tester);
    expect(
      tester.widget<SwitchListTile>(find.byKey(const Key('settingsAllowCameraSwitch'))).value,
      isFalse,
    );

    const DesktopSettings updated = DesktopSettings(
      controlled: ControlledSettings(allowRemoteCamera: true, allowRemoteAudio: true),
    );
    // advanced: false —— 「高级」在同一个 State 里仍然是展开的；再点一次会点在子控件上。
    await pumpPage(tester, initial: updated, advanced: false);
    expect(
      tester.widget<SwitchListTile>(find.byKey(const Key('settingsAllowCameraSwitch'))).value,
      isTrue,
    );
    expect(
      tester.widget<SwitchListTile>(find.byKey(const Key('settingsAllowAudioSwitch'))).value,
      isTrue,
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
