// 「说明文字收进问号」的对照表：每一条都同时断言三件事——
//   ① 这个位置有 InfoTip；② 气泡里的文字含着原文的关键句（没有搬丢信息）；
//   ③ 那段长文字已经不在界面上（真的离开了，而不是又抄了一份）。
//
// 为什么必须三条一起：只断言图标存在，把原文留在页面上也能绿；只断言原文消失，删掉整段
// 说明也能绿。三条合起来才等于「搬走了且没丢」。
//
// 判据（写进 docs/ui-ia.md §8）：能改变用户下一步动作的信息留在界面；只影响理解的搬进问号。

import 'package:flutter/gestures.dart';
import 'package:flutter/material.dart';
import 'package:flutter/services.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/connect/signaling_servers_controller.dart';
import 'package:nycdesk_desktop_ui/src/controlled/controlled_session_controller.dart';
import 'package:nycdesk_desktop_ui/src/endpoint/endpoint_config.dart';
import 'package:nycdesk_desktop_ui/src/pairing/pairing_gateway.dart';
import 'package:nycdesk_desktop_ui/src/pairing/pairing_page.dart';
import 'package:nycdesk_desktop_ui/src/session/control_panel.dart';
import 'package:nycdesk_desktop_ui/src/settings/desktop_settings.dart';
import 'package:nycdesk_desktop_ui/src/shell/info_tip.dart';
import 'package:nycdesk_desktop_ui/src/transfer/file_transfer.dart';
import 'package:nycdesk_desktop_ui/src/transfer/file_transfer_ui.dart';

import 'support/controlled_fakes.dart';
import 'support/expect_keys.dart';
import 'support/controlled_page_harness.dart';
import 'support/fake_signaling_servers.dart';
import 'support/fake_settings_store.dart';
import 'support/pairing_fakes.dart';
import 'support/session_page.dart';
import 'support/settings_page_harness.dart';
import 'support/window.dart';

/// 一条搬迁：图标在哪（[key]）、气泡里必须有的话（[sentence]）、界面上必须消失的原文
/// （[removed]）。三者取自同一段原始说明，改文案时一起改。
class _TipCase {
  const _TipCase(this.key, this.sentence, this.removed);

  final String key;
  final String sentence;
  final String removed;
}

const List<_TipCase> _kSettingsTips = <_TipCase>[
  // NYCD-184（第二批）：端点配置整段删除、监听端口只读，两条问号随之离开设置页；
  // 新增的是「信令服务器」管理面板的作用域说明。
  _TipCase('settingsServersTip', '唯一的管理面板', '这是唯一的管理面板'),
  _TipCase('settingsCaptureTip', '画不出画面时才逐级换', '默认「自动」；画不出画面时才逐级换'),
  _TipCase('settingsBitrateTip', '省流量请降分辨率', '比地板低会被当场抬到地板'),
  _TipCase('settingsManifestTip', '先验签再写入', '选择一份运维下发的 manifest，先验签再写入'),
  // NYCD-184（第三批）：媒体三项的唯一可编辑处搬到通用组，作用域与安全后果收进这张卡的问号。
  _TipCase('settingsMediaSupportTip', '被控端尚未允许', '这些开关关闭时，对方一直转圈'),
];

const List<_TipCase> _kSessionTips = <_TipCase>[
  _TipCase('sessionTextureTip', 'FFI 纹理 #42', 'FFI 纹理 #42'),
  _TipCase('controlPanelTextTip', '物理键盘与输入法在会话页获得焦点时直接生效', '文本框每次点击发送一段'),
  _TipCase('controlPanelLocalImeTip', '关闭时按键原样发给远端', '关闭时按键原样发给远端'),
];

const List<_TipCase> _kTransferTips = <_TipCase>[
  _TipCase('incomingFileNameTip', '重名会自动加序号', '重名会自动加序号'),
];

/// 被控页里**跟着分段走**的两条：端口说明在「直连」组，地址行也在「直连」组。
const List<_TipCase> _kControlledDirectTips = <_TipCase>[
  _TipCase('controlledDirectPortTip', '宿主不接受随机端口', '宿主不接受随机端口'),
  // 2026-12-10（COL-244）：配对码的说明从设置页搬到这张卡片的输入格上。
  _TipCase('controlledDirectPairCodeTip', '改码后旧码立即失效', '长期有效，直到你修改'),
  _TipCase('controlledTellHostTip', '粘一行就能连', '粘一行就能连'),
];

/// 被控页里**在分段之外**的四条：媒体授权卡那两条是重点（两个开关下面原本各压着
/// 2–3 行），加上「两条路同时成立」的摘要与卡片的作用域。这四条在直连与信令
/// 两种分段下都必须成立。
const List<_TipCase> _kControlledSharedTips = <_TipCase>[
  _TipCase('controlledBothRoutesTip', '两者同时生效', '宿主一边听本机端口，一边（可选）注册信令'),
  // 2026-12-08：媒体三项的可编辑处搬到设置页，这张卡的问号改成"为什么这里只读"。
  _TipCase(
    'controlledMediaScopeTip',
    '改的地方在「设置 → 通用 → 媒体支持」',
    '只显示这次会话允许了什么',
  ),
];

/// 三条一起查：图标在、气泡文对、原文已离开界面。
void _expectRelocated(WidgetTester tester, _TipCase testCase) {
  final Finder finder = find.byKey(Key(testCase.key));
  expect(finder, findsOneWidget, reason: '缺少问号：${testCase.key}');
  expect(
    tester.widget<InfoTip>(finder).message,
    contains(testCase.sentence),
    reason: '${testCase.key} 的气泡文字没有含着原话',
  );
  expect(
    find.textContaining(testCase.removed),
    findsNothing,
    reason: '${testCase.key} 的原文字仍然摆在界面上',
  );
}

void main() {
  testWidgets('设置页：五处说明收进问号，原文不再占版面', (WidgetTester tester) async {
    await pumpSettingsPage(tester, advanced: true);
    for (final _TipCase testCase in _kSettingsTips) {
      _expectRelocated(tester, testCase);
    }
    // 2026-12-08 起反过来：媒体开关搬到设置页通用组，它们的副标题（后果）就留在这里；
    // 被控端页只剩只读状态。作用域与"重启才生效"收进这张卡的问号。
    expect(find.text(kAllowRemoteCameraSubtitle), findsOneWidget);
    expect(find.text(kAllowRemoteAudioSubtitle), findsOneWidget);
    expect(find.text('改完在下一次「允许被控」时生效；正在运行的宿主按启动时的授权执行。'),
        findsOneWidget);
  });

  testWidgets('连接页：详情卡整张删除，那三个问号随之离开（旧 key 与原文都 findsNothing）',
      (WidgetTester tester) async {
    // 这三条原来挂在「详情」卡的三行上（配对码格式 / FFI 备注 / 信令作用域）。
    // 卡片删掉之后没有"新位置"，所以只断言删除：旧 key 与原文都不再出现在界面上
    // ——留一条 findsNothing，是防止以后有人把同一段说明又贴回来。
    useFixedWindow(tester, const Size(1200, 1400));
    await tester.pumpWidget(MaterialApp(
      home: PairingPage(
        gateway: FakePairingGateway(<Future<PairingResult> Function()>[
          () async => const PairingTimeout(),
        ]),
        endpointStore: FakeEndpointStore(
          resolved: ResolvedEndpoint(
            spec: const EndpointSpec(host: 'signal.example.com', port: 8443),
            source: EndpointSource.file,
            pinSource: EndpointSource.file,
            sessionPinSource: EndpointSource.file,
            version: 1,
          ),
        ),
        serverBookStore: FakeServerBookStore(),
      ),
    ));
    await tester.pumpAndSettle();
    expectNoKey('pairingCodeFormatTip');
    expectNoKey('pairingFfiNoteTip');
    expectNoKey('pairingSignalingTip');
    expect(find.textContaining('旧式 6 位数字仍可用'), findsNothing);
    expect(find.textContaining('不分大小写、忽略空格与 -'), findsNothing);
    expect(find.textContaining('nycdesk_ffi.dll'), findsNothing);
    expect(find.textContaining('本次连哪台'), findsNothing);
  });

  testWidgets('会话页与控制面板：纹理读数、键盘说明、输入法默认值收进问号', (WidgetTester tester) async {
    await pumpSessionShellPage(
      tester,
      session: sessionSummaryForTests(textureId: 42),
      enterCapture: false,
    );
    _expectRelocated(tester, _kSessionTips[0]);

    await tester.pumpWidget(MaterialApp(
      home: Scaffold(
        body: ControlPanel(
          layout: const ControlPanelLayout(),
          onLayoutChanged: (ControlPanelLayout _) {},
          session: sessionSummaryForTests(textureId: 42),
          diagnosticsVisible: false,
          onDiagnosticsChanged: (bool _) {},
          localImeEnabled: false,
          onLocalImeChanged: (bool _) {},
        ),
      ),
    ));
    await tester.pumpAndSettle();
    _expectRelocated(tester, _kSessionTips[1]);
    _expectRelocated(tester, _kSessionTips[2]);
  });

  testWidgets('文件互传：重名规则收进问号，「不选就是拒绝」留在弹窗上', (WidgetTester tester) async {
    useFixedWindow(tester, const Size(720, 480));
    await tester.pumpWidget(MaterialApp(
      home: Scaffold(
        body: Builder(
          builder: (BuildContext context) => TextButton(
            key: const Key('openIncoming'),
            onPressed: () => showIncomingFileDialog(
              context,
              const IncomingFileRequest(
                id: 'recv-1',
                fileName: '会议纪要.pdf',
                totalBytes: 1024,
                peerName: 'DESKTOP-ABC',
                savePath: 'unused',
              ),
              defaultDirectory: r'C:\Users\DHL\Downloads',
              pickDirectory: () async => null,
            ),
            child: const Text('对端发来文件'),
          ),
        ),
      ),
    ));
    await tester.tap(find.byKey(const Key('openIncoming')));
    await tester.pumpAndSettle();
    for (final _TipCase testCase in _kTransferTips) {
      _expectRelocated(tester, testCase);
    }
    // 没有收走的那半句必须还在：它决定用户按不按「接收」。
    expect(find.textContaining('不选就是拒绝'), findsOneWidget);
  });

  testWidgets('被控页：说明收进问号，两种连接方式下媒体授权卡都在', (WidgetTester tester) async {
    useFixedWindow(tester, const Size(1200, 2400));
    final FakeLauncher launcher = FakeLauncher();
    final ControlledSessionController controller = ControlledSessionController(
      hostInstances: FakeHostInstanceService(),
      launcher: launcher,
      fixedPairCode: () => '246810',
      // widget 测试里不排周期计时器：留着它只会在用例结束时变成"A Timer is still pending"。
      adoptedProbeInterval: null,
    );
    addTearDown(controller.dispose);
    // 信令服务器列表在分段之外：给它一份真实的（内存）控制器，那一格的问号才存在。
    final SignalingServersController servers = await loadedSignalingServers();
    addTearDown(servers.dispose);
    await pumpControlledPage(
      tester,
      controller,
      settingsStore: FakeSettingsStore(),
      signalingServers: servers,
    );
    await tester.pump();

    for (final _TipCase testCase in _kControlledDirectTips) {
      _expectRelocated(tester, testCase);
    }
    for (final _TipCase testCase in _kControlledSharedTips) {
      _expectRelocated(tester, testCase);
    }
    // 2026-12-08：开关本身搬到设置页，被控端页只剩只读状态行——
    // 所以这里断言的是"状态写出来了"，而不是"开关的副标题还在"。
    expect(find.text(kAllowRemoteCameraSubtitle), findsNothing);
    expect(find.text(kAllowRemoteAudioSubtitle), findsNothing);
    for (final String key in <String>[
      'controlledMediaStateInputLabel',
      'controlledMediaStateCameraLabel',
      'controlledMediaStateAudioLabel',
    ]) {
      expect(find.byKey(Key(key)), findsOneWidget, reason: '缺少状态行：$key');
    }

    // 切到信令那一组：卡片与分段外的四个问号一个都不许跟着分段走；
    // 直连组的两个问号必须跟着它那一组消失（否则信令页上挂着直连的说明）。
    await showControlledSignalingMode(tester);
    expect(find.byKey(const Key('controlledSignalingCard')), findsOneWidget);
    for (final _TipCase testCase in _kControlledSharedTips) {
      _expectRelocated(tester, testCase);
    }
    for (final _TipCase testCase in _kControlledDirectTips) {
      expect(find.byKey(Key(testCase.key)), findsNothing,
          reason: '${testCase.key} 属于直连组，不该出现在信令组');
    }
  });

  testWidgets('InfoTip 可点按展开，且宽度受限（不是拉满整窗的一段正文）', (WidgetTester tester) async {
    useFixedWindow(tester, const Size(900, 600));
    await tester.pumpWidget(const MaterialApp(
      home: Scaffold(
        body: Center(
          child: InfoTip(key: Key('tipTap'), message: '点按才展开的说明文字，用来确认气泡真的出现。'),
        ),
      ),
    ));

    expect(find.textContaining('点按才展开'), findsNothing);
    await tester.tap(find.byKey(const Key('tipTap')));
    await tester.pump(const Duration(milliseconds: 300));
    expect(find.textContaining('点按才展开'), findsOneWidget);
    final Size tipSize = tester.getSize(find.textContaining('点按才展开'));
    expect(tipSize.width, lessThanOrEqualTo(InfoTip.maxWidth));
    expect(tipSize.width, lessThan(900));
  });

  testWidgets('InfoTip 鼠标停留就展开；触摸长按也能看到', (WidgetTester tester) async {
    useFixedWindow(tester, const Size(900, 600));
    await tester.pumpWidget(const MaterialApp(
      home: Scaffold(
        body: Center(child: InfoTip(key: Key('tipHover'), message: '悬停展开的说明文字。')),
      ),
    ));

    final TestGesture mouse =
        await tester.createGesture(kind: PointerDeviceKind.mouse);
    await mouse.addPointer(location: Offset.zero);
    addTearDown(mouse.removePointer);
    await mouse.moveTo(tester.getCenter(find.byKey(const Key('tipHover'))));
    await tester.pump(const Duration(milliseconds: 400));
    expect(find.textContaining('悬停展开'), findsOneWidget);

    Tooltip.dismissAllToolTips();
    await tester.pumpAndSettle();
    expect(find.textContaining('悬停展开'), findsNothing);

    await tester.longPress(find.byKey(const Key('tipHover')));
    await tester.pump(const Duration(milliseconds: 300));
    expect(find.textContaining('悬停展开'), findsOneWidget);
  });

  testWidgets('InfoTip 键盘聚焦即展开，且读屏能拿到全文', (WidgetTester tester) async {
    final SemanticsHandle semantics = tester.ensureSemantics();
    useFixedWindow(tester, const Size(900, 600));
    await tester.pumpWidget(const MaterialApp(
      home: Scaffold(
        body: Center(child: InfoTip(key: Key('tipFocus'), message: '键盘用户也必须能读到这段。')),
      ),
    ));

    // 读屏用户：图标节点自带整段正文，不需要先展开气泡。
    expect(
      tester.getSemantics(find.byKey(const Key('tipFocus'))),
      matchesSemantics(
        label: '键盘用户也必须能读到这段。',
        isButton: true,
        hasTapAction: true,
      ),
    );
    semantics.dispose();

    await tester.sendKeyEvent(LogicalKeyboardKey.tab);
    await tester.pump(const Duration(milliseconds: 300));
    expect(find.textContaining('键盘用户也必须能读到这段。'), findsOneWidget);
  });

  test('对照表不是空的：每一页至少有一条搬迁', () {
    expect(_kSettingsTips, isNotEmpty);
    expect(_kSessionTips, isNotEmpty);
    expect(_kTransferTips, isNotEmpty);
    expect(_kControlledDirectTips, isNotEmpty);
    expect(_kControlledSharedTips, isNotEmpty);
  });
}
