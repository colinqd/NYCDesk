import 'dart:io';

import 'package:flutter/material.dart';
import 'package:flutter/services.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/connect/link_mode.dart';
import 'package:nycdesk_desktop_ui/src/connect/signaling_servers.dart';
import 'package:nycdesk_desktop_ui/src/connect/signaling_servers_controller.dart';
import 'package:nycdesk_desktop_ui/src/controlled/controlled_host.dart';
import 'package:nycdesk_desktop_ui/src/controlled/controlled_page.dart';
import 'package:nycdesk_desktop_ui/src/controlled/controlled_session_controller.dart';
import 'package:nycdesk_desktop_ui/src/controlled/duplicate_host_probe.dart';
import 'package:nycdesk_desktop_ui/src/controlled/lan_addresses.dart';
import 'package:nycdesk_desktop_ui/src/controlled/listen_port.dart';
import 'package:nycdesk_desktop_ui/src/settings/desktop_settings.dart';
import 'package:nycdesk_desktop_ui/src/theme/desktop_theme.dart' show kDanger, kSuccess;

import 'support/controlled_fakes.dart';
import 'support/fake_signaling_servers.dart';
import 'support/controlled_page_harness.dart';
import 'support/expect_keys.dart';
import 'support/fake_settings_store.dart';
import 'support/fixtures.dart';
import 'support/window.dart';

/// 造网卡：探测注入收的是**适配器**（分类与挑地址在同一层），用例直接编名字。
List<LanAdapter> lanAdapters(List<String> addresses, {String name = '以太网'}) => <LanAdapter>[
      LanAdapter(
        name,
        <InternetAddress>[for (final String address in addresses) InternetAddress(address)],
      ),
    ];

Future<void> _pumpPage(
  WidgetTester tester,
  ControlledSessionController controller, {
  Future<List<LanAdapter>> Function()? lanAdapterProbe,
  SettingsStore? settingsStore,
  ValueChanged<DesktopSettings>? onSettingsChanged,
  SignalingServersController? signalingServers,
}) =>
    pumpControlledPage(
      tester,
      controller,
      lanAdapterProbe: lanAdapterProbe,
      settingsStore: settingsStore,
      onSettingsChanged: onSettingsChanged,
      signalingServers: signalingServers,
    );

Future<void> _showSignaling(WidgetTester tester) => showControlledSignalingMode(tester);

/// 记下剪贴板写入的内容：复制按钮的价值全在"写进去的到底是什么串"，
/// 断言按钮存在而不看内容，等于没测。
Future<void> _captureClipboard(WidgetTester tester, void Function(String) onWrite) async {
  tester.binding.defaultBinaryMessenger.setMockMethodCallHandler(
    SystemChannels.platform,
    (MethodCall call) async {
      if (call.method == 'Clipboard.setData') {
        final Map<Object?, Object?> args = call.arguments as Map<Object?, Object?>;
        onWrite(args['text']! as String);
      }
      return null;
    },
  );
  addTearDown(() => tester.binding.defaultBinaryMessenger
      .setMockMethodCallHandler(SystemChannels.platform, null));
}

void main() {

  late FakeLauncher launcher;
  late FakeHostInstanceService hostInstances;
  late ControlledSessionController controller;

  setUp(() {
    launcher = FakeLauncher();
    hostInstances = FakeHostInstanceService();
    // adoptedProbeInterval: null —— widget 测试里不排周期计时器（假时钟下 must pump 才走，
    // 留着它只会在用例结束时变成"A Timer is still pending"）。
    controller = ControlledSessionController(
      hostInstances: hostInstances,
      launcher: launcher,
      fixedPairCode: () => '246810',
      adoptedProbeInterval: null,
    );
  });

  tearDown(() {
    controller.dispose();
  });

  test('截图步骤 `signaling-edit:<addr>`：取出地址；认不出的写法一律不做', () {
    expect(signalingEditAddressFromStep('signaling-edit:signal.example.com:8443'),
        'signal.example.com:8443');
    for (final String step in <String>['', 'signaling-edit:', 'open:x', 'signaling:y']) {
      expect(signalingEditAddressFromStep(step), isNull, reason: '认不出就不许打开对话框');
    }
  });

  testWidgets('连接方式只认控制器：自启/托盘把控制器设成信令时，页面就是信令（人审 finding 1）',
      (WidgetTester tester) async {
    // 现场：页面自己存了一份 _mode=direct，监听自启把控制器设成 signaling 之后，
    // 页面仍显示直连、信令组整块不渲染，再点一次「开启监听」还会把方式改回直连。
    // 修法是把控制器当唯一状态源，这里两条方向各钉一次。
    controller.setListenMode(LinkMode.signaling);
    await pumpControlledPage(tester, controller);

    // 页面显示的是控制器说的那个方式（这段话就是分段控件的视图投影）。
    expect(find.text(LinkMode.signaling.tagline), findsOneWidget);
    expect(find.text(LinkMode.direct.tagline), findsNothing);

    // 点分段回写控制器（视图 → 状态），而不是只改页面自己那份。
    await tapVisible(tester, 'controlledModeDirect');
    expect(controller.listenMode, LinkMode.direct);
  });

  testWidgets('默认页面只有「开启监听」一个入口，状态词归壳的状态栏', (WidgetTester tester) async {
    await _pumpPage(tester, controller);
    // 页面上不印状态词：它由壳的底部状态栏唯一持有（本次去重）。
    expect(find.text('未启动'), findsNothing);
    expectKey('controlledAllowButton');
    expectNoKey('controlledStopButton');
    // 默认态不该出现任何「怎么连进来」的信息。
    expectNoKey('controlledConnectionCard');
  });

  testWidgets('连接方式卡头是连接状态灯（用户 2026-12-18：删掉那段说明文字）',
      (WidgetTester tester) async {
    await _pumpPage(tester, controller);
    expect(find.text('被控端'), findsWidgets);
    expectKey('controlledModeDirect');
    expectKey('controlledModeSignaling');

    // 没监听时是灰灯 + 「未监听」。
    expectKey('controlledConnectionLamp');
    expect(
      tester.widget<Text>(find.byKey(const Key('controlledConnectionLampLabel'))).data,
      '未监听',
    );

    // 用户点名删掉的三行说明（页面结构用户已经看得见）：一行都不许留下。
    expect(find.textContaining('尚未监听：点下面的按钮开始'), findsNothing);
    expect(find.textContaining('正在注册到'), findsNothing);
    expect(find.textContaining('两条路同时成立'), findsNothing);
    expectNoKey('controlledRoleCard');
    expectNoKey('controlledRoleDirect');
    expectNoKey('controlledRoleSignaling');
    expectNoKey('controlledBothRoutesNote');
    expectNoKey('controlledBothRoutesTip');
  });

  testWidgets('点「开启监听」后进入等待，并把配对码/端口/pin 摆出来', (WidgetTester tester) async {
    await _pumpPage(tester, controller);
    await tapStartListening(tester);

    final FakeHostProcess process = launcher.started.single;
    await process.emit('port=52001');
    await process.emit('session_tls=on spki_pin=${'ef' * 32}');
    await tester.pump();

    // 状态词（等待配对/正在被控）归壳的底部状态栏：这一页自己不再印（本次去重）。
    expect(find.text('等待配对'), findsNothing);
    expect(find.text('246810'), findsOneWidget);
    // 宿主报的端口不再单独占一行（用户 2026-12-19 整条删）：端口在「监听端口」输入框与
    // 本机地址连接串里，地址那一格由「本机网络地址」卡的用例盯着。
    expectNoKey('controlledActualPort');
    expect(find.text('ef' * 32), findsOneWidget);
    // 与主控端 TOFU 弹窗同一串：前 8 组（前 16 字节）。用户要能当面核对。
    expect(
      find.textContaining('本机身份指纹（前 8 组）：efef:efef:efef:efef:efef:efef:efef:efef'),
      findsOneWidget,
    );
    expectKey('controlledStopButton');
  });

  testWidgets('升级后首次生成身份时，页面明说主控端要重新确认一次', (WidgetTester tester) async {
    await _pumpPage(tester, controller);
    await tapStartListening(tester);

    final FakeHostProcess process = launcher.started.single;
    await process.emit('port=52001');
    await process.emit('session_tls=on spki_pin=${'ef' * 32}');
    await process.emit('session_identity=stored created=1');
    await tester.pump();

    // 这条文案是「迁移不是攻击」的唯一现场解释：手机端会拒绝旧指纹并要求确认，
    // 没有这句话，用户看到的就是一次不明所以的安全告警。
    expect(find.textContaining('本次首次生成，主控端需重新确认一次'), findsOneWidget);
  });

  testWidgets('三态按钮：监听中有连接时是绿色「连接中」（用户 2026-12-18 定）',
      (WidgetTester tester) async {
    await _pumpPage(tester, controller);
    await tapStartListening(tester);
    final FakeHostProcess process = launcher.started.single;
    await process.emit('port=52001');
    await process.emit('srp_ok method=SRP-6a group=3072 role=host peer=null');
    await tester.pump();

    expect(find.text('正在被控'), findsNothing,
        reason: '状态词只在壳的底部状态栏出现一次');
    expect(
      find.descendant(
        of: find.byKey(const Key('controlledStopButton')),
        matching: find.text('连接中'),
      ),
      findsOneWidget,
      reason: '有连接时按钮说「连接中」；再点一次就是结束这次被控',
    );
    final FilledButton button =
        tester.widget<FilledButton>(find.byKey(const Key('controlledStopButton')));
    expect(button.style?.backgroundColor?.resolve(<WidgetState>{}), kSuccess,
        reason: '绿色 = 有主控端正连着');
    expect(find.byIcon(Icons.warning_amber_rounded), findsOneWidget);
  });

  testWidgets('三态按钮：监听中还没有连接时是红色「断开被控」（动作就是停止监听）', (WidgetTester tester) async {
    await _pumpPage(tester, controller);
    await tapStartListening(tester);
    final FakeHostProcess process = launcher.started.single;
    // 宿主报 port= 之后才叫"监听起来"（界面不许比宿主先说自己在线）。
    await process.emit('port=52001');
    await tester.pump();

    expect(
      find.descendant(
        of: find.byKey(const Key('controlledStopButton')),
        matching: find.text('断开被控'),
      ),
      findsOneWidget,
      reason: '按下去的动作是停止监听，按钮就写这件事（用户 2026-12-19）',
    );
    final FilledButton button =
        tester.widget<FilledButton>(find.byKey(const Key('controlledStopButton')));
    expect(button.style?.backgroundColor?.resolve(<WidgetState>{}), kDanger,
        reason: '红色 = 正在等，但此刻没有任何人连着');
    // 按钮自己已经写「断开被控」，那句"再点一次=停止监听"不再重复。
    expectNoKey('controlledListenHint');
    // 状态本身不丢：黄灯那行仍然写「等待连接」。
    expect(
      tester.widget<Text>(find.byKey(const Key('controlledConnectionLampLabel'))).data,
      '等待连接',
    );
    // 那张「已授权：端口 / 配对码 / 来源 / 已运行…」的状态卡整卡删了（用户 2026-12-19）。
    expectNoKey('controlledStatusCard');
  });

  testWidgets('三态灯跟着真实状态走：等待=黄、有连接=绿', (WidgetTester tester) async {
    await _pumpPage(tester, controller);
    expect(
      tester.widget<Text>(find.byKey(const Key('controlledConnectionLampLabel'))).data,
      '未监听',
    );

    await tapStartListening(tester);
    final FakeHostProcess process = launcher.started.single;
    await process.emit('port=52001');
    await tester.pump();
    expect(
      tester.widget<Text>(find.byKey(const Key('controlledConnectionLampLabel'))).data,
      '等待连接',
      reason: '端口开了但还没有人接进来',
    );

    await process.emit('srp_ok method=SRP-6a group=3072 role=host peer=phone');
    await tester.pump();
    expect(
      tester.widget<Text>(find.byKey(const Key('controlledConnectionLampLabel'))).data,
      '已连接',
      reason: '有一台主控端真的连上了（srp_ok 之后才是连接中）',
    );
  });

  testWidgets('信令模式没选中可用服务器：点「开启监听」当场挡下，不起进程、不说假话',
      (WidgetTester tester) async {
    useFixedWindow(tester, const Size(1200, 2400));
    // 只存了没确认身份的那台：选不上，也就没有"注册到谁"。
    final SignalingServersController servers = await loadedSignalingServers(
      list: SignalingServerList(servers: <SignalingServerEntry>[kPinlessServer]),
    );
    final FakeLauncher sigLauncher = FakeLauncher();
    final ControlledSessionController sigController = ControlledSessionController(
      hostInstances: FakeHostInstanceService(),
      launcher: sigLauncher,
      fixedPairCode: () => '246810',
      adoptedProbeInterval: null,
      signalingTickerInterval: null,
    );
    addTearDown(sigController.dispose);
    await _pumpPage(tester, sigController, signalingServers: servers);
    await tester.pump();
    await _showSignaling(tester);
    await tapStartListening(tester);

    expect(sigLauncher.started, isEmpty,
        reason: '没有可注册的服务器就不许起宿主：起了也只会静默退化成直连，界面却在说信令');
    expect(
      tester.widget<Text>(find.byKey(const Key('controlledListenBlocked'))).data,
      contains('确认身份'),
    );
    expect(sigController.phase, ControlledPhase.idle);
  });

  testWidgets('断开被控真的杀掉宿主，页面回到未被控', (WidgetTester tester) async {
    await _pumpPage(tester, controller);
    await tapStartListening(tester);
    final FakeHostProcess process = launcher.started.single;
    await process.emit('port=52001');
    await process.emit('srp_ok method=SRP-6a group=3072 role=host peer=null');
    await tester.pump();

    await tapKey(tester, 'controlledStopButton');

    expect(process.killed, isTrue);
    // 页面上没有状态词（归状态栏），但按钮换回了「开启监听」那一步。
    expect(find.text('未启动'), findsNothing);
    expectKey('controlledAllowButton');
    expectNoKey('controlledConnectionCard');
  });

  group('关窗 ≠ 停止被控', () {
    /// 起一条授权并推到指定阶段：只发 port= 是"在线等待"，再发 srp_ok 是"有会话"。
    /// 宿主会打的正是这两行（见 native/common/src/session/host_runner.cpp）。
    Future<FakeHostProcess> startSession(
      WidgetTester tester, {
      required bool connected,
    }) async {
      await _pumpPage(tester, controller);
      await tapStartListening(tester);
      final FakeHostProcess process = launcher.started.single;
      await process.emit('port=52001');
      if (connected) {
        await process.emit('srp_ok method=SRP-6a group=3072 role=host peer=null');
      }
      await tester.pump();
      return process;
    }

    testWidgets('未被控时不出现这格说明', (WidgetTester tester) async {
      await _pumpPage(tester, controller);
      expectNoKey('controlledStillControlledCard');
    });

    testWidgets('这一格说明已删除：状态只在状态卡与底部状态栏上出现（用户 2026-12-15）',
        (WidgetTester tester) async {
      await startSession(tester, connected: false);
      // 用户：「此卡片重复，没有实际作用」——删除的是整张卡，不是隐藏。
      expectNoKey('controlledStillControlledCard');
      expectNoKey('controlledStillControlledNotice');
      // 动作只剩状态卡那一颗，且它按阶段给颜色与文字。
      expect(find.byKey(const Key('controlledStopButton')), findsOneWidget);
    });

    testWidgets('有会话时也只有状态卡那一颗按钮（不再有第二个「断开被控」）',
        (WidgetTester tester) async {
      await startSession(tester, connected: true);
      expectNoKey('controlledStillControlledCard');
      expectNoKey('controlledStillControlledStop');
      expect(find.byKey(const Key('controlledStopButton')), findsOneWidget);
    });
  });

  testWidgets('启动失败时把原因写在页面上，仍保持未被控', (WidgetTester tester) async {
    controller.dispose();
    controller = ControlledSessionController(hostInstances: FakeHostInstanceService(), 
      launcher: FakeLauncher(
        error: const ControlledHostExecutableMissing(<String>[r'C:\pkg\nycdesk_host.exe']),
      ),
    );
    await _pumpPage(tester, controller);
    await tapStartListening(tester);
    await tester.pumpAndSettle();

    expect(find.text('被控未启动'), findsNothing, reason: '状态词归状态栏');
    expectKey('controlledFailure');
  });

  group('顶部常驻指示条已删（2026-12-13 去重）', () {
    // 原来 `ControlledIndicator` 挂在 `MaterialApp.builder` 上，于是**每一屏**顶部都有一条
    // 「本机已允许被控 / 本机正在被远程控制 · 已注入 N 条」，与底部状态栏说的是同一件事。
    // 现在：状态词与语气归状态栏，注入条数与时长归被控页「本次会话」那一格，断开动作归
    // 被控页的按钮与托盘菜单 —— 三条各有唯一出处。
    testWidgets('「正在被控」在页面上只出现一次，且不在顶部', (WidgetTester tester) async {
      await _pumpPage(tester, controller);
      await tapStartListening(tester);
      final FakeHostProcess process = launcher.started.single;
      await process.emit('port=52001');
      await process.emit('srp_ok method=SRP-6a group=3072 role=host peer=null');
      await tester.pump();

      // 指示条那一句与它的三个键都不在了（反方向：页面本身仍然说明了同一批事实）。
      expect(find.textContaining('本机正在被远程控制'), findsNothing);
      expectNoKey('controlledIndicatorControlling');
      expectNoKey('controlledIndicatorWaiting');
      expectNoKey('controlledIndicatorStop');
      expect(
        tester.widget<Text>(find.byKey(const Key('controlledApplied'))).data,
        contains('已注入'),
        reason: '注入条数没有丢：它搬到了「本次会话」那一格',
      );
      expectKey('controlledElapsed');
      expectKey('controlledStopButton');
    });

    testWidgets('未被控时也没有任何顶部条', (WidgetTester tester) async {
      await _pumpPage(tester, controller);
      expect(find.textContaining('本机已允许被控'), findsNothing);
      expectNoKey('controlledIndicatorWaiting');
    });
  });
  testWidgets('信令那一行说清楚「已注册 / 正在注册 / 未启用」', (WidgetTester tester) async {
    // 高视口：状态卡、分段、信令组同屏，断言不会被"滚没滚到"绑架。
    useFixedWindow(tester, const Size(1200, 2400));
    final FakeLauncher sigLauncher = FakeLauncher();
    final ControlledSessionController sigController = ControlledSessionController(
      hostInstances: FakeHostInstanceService(),
      launcher: sigLauncher,
      fixedPairCode: () => '246810',
      signalingServer: () => kPinnedServer,
      signalingTickerInterval: null,
      adoptedProbeInterval: null,
      now: () => DateTime(2026, 12, 2, 14, 30, 8),
    );
    await tester.pumpWidget(MaterialApp(home: ControlledPage(controller: sigController)));
    // 现在"选哪张卡片"决定宿主怎么起（用户 2026-12-18）：信令模式才会挂 --via-signaling。
    await _showSignaling(tester);
    await tapStartListening(tester);
    final FakeHostProcess process = sigLauncher.started.single;
    expect(sigLauncher.modes.single, LinkMode.signaling,
        reason: '在信令卡里点「开启监听」，起的宿主就必须是注册到信令的那一种');
    await process.emit('port=52001');
    await process.emit('signaling_state state=online attempt=0');
    await tester.pump();
    // 信令那一行只活在「信令服务器」这一组里：先切组再断言。
    await _showSignaling(tester);
    expect(
      tester.widget<Text>(find.byKey(const Key('controlledSignaling'))).data,
      '信令：已注册到 100.27.204.28:8443',
    );

    // P0 现场的那句话：宿主还活着，但信令上已经没有它 —— 界面必须说出来，还要说得出
    // 进度（第几次、几秒后），否则用户唯一的选择还是重启。
    await process.emit(
        'signaling_state state=reconnecting attempt=2 next_in_ms=4000 reason=IoError');
    await tester.pump();
    final String line =
        tester.widget<Text>(find.byKey(const Key('controlledSignaling'))).data!;
    expect(line, contains('正在注册到 100.27.204.28:8443'));
    expect(line, contains('第 2 次'));
    expect(line, contains('约 4 秒后重试'));
    expect(line, contains('IoError'));

    // 恢复：回到"已注册"。
    await process.emit('signaling_state state=online attempt=0');
    await tester.pump();
    expect(
      tester.widget<Text>(find.byKey(const Key('controlledSignaling'))).data,
      '信令：已注册到 100.27.204.28:8443',
    );
    sigController.dispose();
  });

  testWidgets('信令只有一句话一个状态：未配置 / 注册中 / 已注册 / 已停止 互斥且逐字钉住',
      (WidgetTester tester) async {
    useFixedWindow(tester, const Size(1200, 2400));
    // 事故：地址兜底 `(未配置)` 与状态词各拼一段，宿主报 online 却没报地址时出现
    // 「信令：(未配置)（已注册）」。这里四种状态各断言整句，并专门断言"未配置"那句不含"已注册"。
    final FakeLauncher sigLauncher = FakeLauncher();
    final ControlledSessionController sigController = ControlledSessionController(
      hostInstances: FakeHostInstanceService(),
      launcher: sigLauncher,
      fixedPairCode: () => '246810',
      signalingServer: () => kPinnedServer,
      signalingTickerInterval: null,
      adoptedProbeInterval: null,
    );
    await tester.pumpWidget(MaterialApp(home: ControlledPage(controller: sigController)));
    await _showSignaling(tester);
    await tapStartListening(tester);
    final FakeHostProcess process = sigLauncher.started.single;
    expect(sigLauncher.modes.single, LinkMode.signaling);
    await process.emit('port=52001');
    await tester.pump();

    String line() =>
        tester.widget<Text>(find.byKey(const Key('controlledSignaling'))).data!;

    await process.emit('signaling_state state=online attempt=0');
    await tester.pump();
    expect(line(), '信令：已注册到 100.27.204.28:8443');

    await process.emit(
        'signaling_state state=reconnecting attempt=2 next_in_ms=4000 reason=IoError');
    await tester.pump();
    expect(line(), '信令：正在注册到 100.27.204.28:8443（第 2 次约 4 秒后重试；原因 IoError）');

    await process.emit('signaling_state state=stopped');
    await tester.pump();
    expect(line(), startsWith('信令：已停止'));
    expect(line(), isNot(contains('已注册到')));
    expect(line(), isNot(contains('未配置')));

    // 本次启动根本没挂信令：只说直连，句子里不许出现任何"已注册"。
    final FakeLauncher directLauncher = FakeLauncher();
    final ControlledSessionController directController = ControlledSessionController(
      hostInstances: FakeHostInstanceService(),
      launcher: directLauncher,
      fixedPairCode: () => '246810',
      signalingTickerInterval: null,
      adoptedProbeInterval: null,
    );
    await tester.pumpWidget(MaterialApp(home: ControlledPage(controller: directController)));
    await tapStartListening(tester);
    final FakeHostProcess direct = directLauncher.started.single;
    await direct.emit('port=52001');
    await direct.emit('signaling_state state=disabled');
    await tester.pump();
    await _showSignaling(tester);
    final String disabled =
        tester.widget<Text>(find.byKey(const Key('controlledSignaling'))).data!;
    expect(disabled, '信令：未启用（本次启动没挂信令，主控端只能直连）');
    expect(disabled, isNot(contains('已注册')));
    expect(disabled, isNot(contains('未配置')));

    // 宿主说 online 但界面没拿到地址：也不许编"未配置"。
    final FakeLauncher noAddrLauncher = FakeLauncher();
    final ControlledSessionController noAddrController = ControlledSessionController(
      hostInstances: FakeHostInstanceService(),
      launcher: noAddrLauncher,
      fixedPairCode: () => '246810',
      signalingTickerInterval: null,
      adoptedProbeInterval: null,
    );
    await tester.pumpWidget(MaterialApp(home: ControlledPage(controller: noAddrController)));
    await tapStartListening(tester);
    final FakeHostProcess noAddr = noAddrLauncher.started.single;
    await noAddr.emit('port=52001');
    await noAddr.emit('signaling_state state=online attempt=0');
    await tester.pump();
    await _showSignaling(tester);
    final String online =
        tester.widget<Text>(find.byKey(const Key('controlledSignaling'))).data!;
    expect(online, '信令：已注册（宿主未报告服务器地址）');
    expect(online, isNot(contains('未配置')));

    sigController.dispose();
    directController.dispose();
    noAddrController.dispose();
  });

  testWidgets('没设配对码时「开启监听」不可点，并在旁边说明要先设码', (WidgetTester tester) async {
    final FakeLauncher noCodeLauncher = FakeLauncher();
    final ControlledSessionController noCodeController = ControlledSessionController(hostInstances: FakeHostInstanceService(), 
      launcher: noCodeLauncher,
      fixedPairCode: () => '',
    );
    await tester.pumpWidget(MaterialApp(home: ControlledPage(controller: noCodeController)));

    final FilledButton button = tester.widget<FilledButton>(
      find.byKey(const Key('controlledAllowButton')),
    );
    expect(button.onPressed, isNull, reason: '没有码就不该能点下去');
    expectKey('controlledPairCodeRequired');
    expect(noCodeLauncher.started, isEmpty);
    noCodeController.dispose();
  });

  testWidgets('打开被控页就看得见本机在跑的宿主：先给事实，再给能做的动作',
      (WidgetTester tester) async {
    // 孤儿（启动它的程序已经没了）：只给「停止它」。
    hostInstances.surveyResult = HostInstanceSurvey(
      blocking: <HostInstanceConflict>[
        runningHostConflict(kind: HostConflictKind.orphan, pid: 7856),
      ],
    );
    await _pumpPage(tester, controller);
    await tester.pump();
    expectKey('controlledRunningHostCard');
    // 一格里写清"是谁、哪一端口、什么时候起的"——这三个数正是用户去任务管理器核对时要的。
    expect(
      tester.widget<Text>(find.byKey(const Key('controlledRunningHostFacts'))).data,
      'PID 7856 · 端口 7812 · 启动于 2026-12-02 09:02:11',
    );
    // 接管一个没有主人的宿主，等于把同一个坑留给下一次：这里不给这个按钮。
    expectNoKey('controlledAdoptRunningButton');
    expect(find.textContaining('它不会自己退出'), findsOneWidget);
    await tester.tap(find.byKey(const Key('controlledStopRunningButton')));
    await tester.pump();
    expect(hostInstances.stopped.single.$1, 7856);

    // 同版本同配置：换成可接管，点「接管它」直接进入在线（不新起进程）。
    hostInstances.surveyResult = HostInstanceSurvey(
      adoptable: runningHostConflict(pid: 7856),
    );
    await controller.refreshInventory();
    await tester.pump();
    await tester.tap(find.byKey(const Key('controlledAdoptRunningButton')));
    await tester.pump();
    expect(controller.isAdopted, isTrue);
    // 「实际生效端口」整条删了（用户 2026-12-19：与端口输入、地址行重复）。
    expectNoKey('controlledActualPort');
    expect(launcher.started, isEmpty);
    // 已经在用那个宿主了，卡片不该继续推销"接管"。
    expectNoKey('controlledRunningHostCard');
  });

  group('对方怎么连我', () {
    /// 起一条授权并推到「在线等待」，同时固定本机地址探测结果。
    Future<FakeHostProcess> listening(
      WidgetTester tester, {
      required List<String> lan,
      List<LanAdapter>? adapters,
    }) async {
      await _pumpPage(
        tester,
        controller,
        lanAdapterProbe: () async => adapters ?? lanAdapters(lan),
      );
      await tester.pump();
      await tapStartListening(tester);
      final FakeHostProcess process = launcher.started.single;
      await process.emit('port=7812');
      await tester.pump();
      return process;
    }

    testWidgets('多网卡：每块一张完整「地址:端口」，复制出来是整条连接串', (WidgetTester tester) async {
      String? copied;
      await _captureClipboard(tester, (String text) => copied = text);
      await listening(tester, lan: <String>['192.168.1.5', '10.0.0.7']);

      // 主控端看到的必须是「地址:端口」，而不是只有端口。
      expect(find.text('192.168.1.5:7812'), findsOneWidget);
      expect(find.text('10.0.0.7:7812'), findsOneWidget);

      final Finder firstCopy = find.byKey(const Key('controlledCopyAddress-192.168.1.5'));
      await tester.ensureVisible(firstCopy);
      await tester.pump();
      await tester.tap(firstCopy);
      await tester.pump();
      expect(
        copied,
        '246810@192.168.1.5:7812',
        reason: '粘到主控端「连接与配对」里必须能直接解析：配对码@主机:端口',
      );

      final Finder copyAll = find.byKey(const Key('controlledCopyAll'));
      await tester.ensureVisible(copyAll);
      await tester.pump();
      await tester.tap(copyAll);
      await tester.pump();
      expect(copied, '246810@192.168.1.5:7812\n246810@10.0.0.7:7812');
    });

    testWidgets('WSL / Hyper-V 的 vEthernet 不进列表：同一批地址长在虚拟网卡上就不算可选',
        (WidgetTester tester) async {
      // 用户 2026-12-19 04:59 真机截图：172.30.64.1 / 172.30.96.1 被当成"局域网地址"念给对方，
      // 对方永远连不上。判定按**网卡名**做，不按网段：172.16/12 本身是合法私网。
      await listening(tester, lan: const <String>[], adapters: <LanAdapter>[
        ...lanAdapters(<String>['192.168.1.5']),
        ...lanAdapters(<String>['172.30.64.1', '172.30.96.1'], name: 'vEthernet (WSL)'),
        ...lanAdapters(<String>['192.168.56.1'], name: 'VirtualBox Host-Only Network'),
      ]);

      expect(find.text('192.168.1.5:7812'), findsOneWidget);
      expect(find.text('172.30.64.1:7812'), findsNothing, reason: 'WSL 的地址对端连不到');
      expect(find.text('192.168.56.1:7812'), findsNothing, reason: 'VirtualBox Host-Only 同理');
      expectNoKey('controlledVirtualOnlyNotice');
      expect(
        tester.widget<Text>(find.byKey(const Key('controlledAddressTag-192.168.1.5'))).data,
        '局域网',
      );
    });

    testWidgets('只找到虚拟网卡：兜底列出来，但每行都写明"对端通常连不到"',
        (WidgetTester tester) async {
      await listening(tester, lan: const <String>[], adapters: <LanAdapter>[
        ...lanAdapters(<String>['172.30.64.1'], name: 'vEthernet (WSL)'),
      ]);

      final String notice =
          tester.widget<Text>(find.byKey(const Key('controlledVirtualOnlyNotice'))).data!;
      expect(notice, contains('只找到虚拟网卡'));
      expect(notice, contains('对端通常连不到'));
      // 兜底列出比显示"未探测到"更有用：用户至少能判断"该连的那块网卡没起来"。
      expect(find.text('172.30.64.1:7812'), findsOneWidget);
      expect(
        tester.widget<Text>(find.byKey(const Key('controlledAddressTag-172.30.64.1'))).data,
        '虚拟网卡（对端通常连不到）',
      );
      // 兜底不等于可以推荐：复制按钮照旧给（用户可能就是想在这台机器上自测）。
      expect(find.byKey(const Key('controlledCopyAddress-172.30.64.1')), findsOneWidget);
    });

    testWidgets('只有回环：明说没有可被局域网访问的地址，不给拨不通的地址', (WidgetTester tester) async {
      await listening(tester, lan: const <String>[]);

      final String notice =
          tester.widget<Text>(find.byKey(const Key('controlledNoLanAddress'))).data!;
      expect(notice, contains('请检查网络'));
      expect(find.textContaining('127.0.0.1'), findsNothing);
      expect(find.text('192.168.1.5:7812'), findsNothing);
      expectNoKey('controlledCopyAll');
    });

    testWidgets('IPv6 字面量不进列表：枚举只收 IPv4，界面不给一个主控端填不进去的地址',
        (WidgetTester tester) async {
      // 换了适配器注入之后这条用例的口径跟着改了：地址枚举（`NetworkInterface.list(type: IPv4)`
      // 与 `lanIpv4`）只可能产出 IPv4，IPv6 字面量根本到不了这一行。
      // 所以这里钉的是"到不了"：不给它一个格子，也不给复制按钮，而是明说没有可用地址。
      await listening(tester, lan: const <String>[], adapters: <LanAdapter>[
        ...lanAdapters(<String>['fe80::1']),
      ]);

      expect(find.textContaining('fe80::1'), findsNothing);
      expectNoKey('controlledCopyAddress-fe80::1');
      expectKey('controlledNoLanAddress');
    });

    testWidgets('设置里改了端口而宿主还在听老端口：页面说清要重新允许', (WidgetTester tester) async {
      controller.dispose();
      controller = ControlledSessionController(
        hostInstances: hostInstances,
        launcher: launcher,
        fixedPairCode: () => '246810',
        adoptedProbeInterval: null,
        configuredListenPort: () => 9000,
      );
      await listening(tester, lan: <String>['192.168.1.5']);

      final String note =
          tester.widget<Text>(find.byKey(const Key('controlledPortRestartNotice'))).data!;
      expect(note, contains('9000'));
      expect(note, contains('7812'));
      expect(note, contains('开启监听'));
    });

    testWidgets('已注册信令：状态行写清注册到哪台，服务器只在行里出现一次', (WidgetTester tester) async {
      controller.dispose();
      controller = ControlledSessionController(
        hostInstances: hostInstances,
        launcher: launcher,
        fixedPairCode: () => '246810',
        adoptedProbeInterval: null,
        signalingServer: () => kPinnedServer,
      );
      await _pumpPage(tester, controller, lanAdapterProbe: () async => lanAdapters(<String>['192.168.1.5']));
      await tester.pump();
      // 「经服务器」是信令组里的事：先在信令卡里开始监听，才谈得上注册到哪台。
      await _showSignaling(tester);
      await tapStartListening(tester);
      final FakeHostProcess process = launcher.started.single;
      expect(launcher.modes.single, LinkMode.signaling);
      await process.emit('port=7812');
      await process.emit('signaling_state state=online attempt=0');
      await tester.pump();

      // 「经服务器」那行长句删了：注册到哪台由状态行说，服务器本身只在管理行里出现一次。
      expectNoKey('controlledServerRoute');
      expect(
        tester.widget<Text>(find.byKey(const Key('controlledSignaling'))).data,
        contains('100.27.204.28:8443'),
      );
      // 这个用例没有挂 SignalingServers 控制器（列表行来自它），所以只断言状态行；
      // 行的呈现由「一行一台」那组用例盯着。
      expectNoKey('controlledServerRoute');
    });
  });

  // 用户 2026-12-10（COL-244）：配对码不要藏在设置里，直连与信令两张卡片下面各放一格，
  // 两格绑的是同一个值；改完立刻生效（能重启监听就重启，正在被控就不替用户断线）。
  group('配对码：两张卡片下各一格，同一个值', () {
    late FakeSettingsStore store;
    late ControlledSessionController pairController;

    setUp(() {
      store = FakeSettingsStore(
        initial: const DesktopSettings(
          controlled: ControlledSettings(pairCode: '246810'),
        ),
      );
      pairController = ControlledSessionController(
        hostInstances: hostInstances,
        launcher: launcher,
        // 生产入口（main.dart）就是从这里读设置里的码：替身照抄，页面与控制器才看同一个值。
        fixedPairCode: () => store.current!.controlled.pairCode,
        adoptedProbeInterval: null,
        restart: const ControlledRestartPolicy(),
        configuredListenPort: () => store.current!.controlled.listenPort,
      );
      launcher.settings = () => store.current!.controlled;
    });

    tearDown(() => pairController.dispose());

    Future<void> pumpPair(
      WidgetTester tester, {
      SignalingServersController? signalingServers,
    }) async {
      useFixedWindow(tester, const Size(1200, 2200));
      await pumpControlledPage(
        tester,
        pairController,
        settingsStore: store,
        signalingServers: signalingServers,
      );
    }

    TextField directField(WidgetTester tester) =>
        tester.widget<TextField>(find.byKey(const Key('controlledPairCodeField')));

    /// 失焦即保存：点一下别处让输入框交出焦点（用户 2026-12-10 定：不要中间那颗保存按钮）。
    Future<void> commit(WidgetTester tester) async {
      FocusManager.instance.primaryFocus?.unfocus();
      await tester.pump();
      await tester.pump();
    }

    testWidgets('直连卡下的那一格显示设置里的码，改完失焦即写盘并说明何时生效',
        (WidgetTester tester) async {
      await pumpPair(tester);
      expect(directField(tester).controller!.text, '246810');

      // 规范化只有一份（connect_string.dart 的 normalizePairCode）：空格与连字符忽略、字母折大写。
      await tester.enterText(find.byKey(const Key('controlledPairCodeField')), 'abc 12-3');
      await commit(tester);

      expect(store.savedSettings?.controlled.pairCode, 'ABC123',
          reason: '写盘的是规范化之后的码，界面不该自己写第二套规则');
      expect(directField(tester).controller!.text, 'ABC123');
      expect(
        tester.widget<Text>(find.byKey(const Key('controlledPairCodeSaved'))).data,
        contains('下次「开启监听」时使用 ABC123'),
        reason: '没在监听时如实说"下次生效"，不假装已经生效',
      );
    });

    testWidgets('按界面示例保存 A1B2-C3D4：监听按钮可用、重启后码仍在（D-01）',
        (WidgetTester tester) async {
      await pumpPair(tester);
      await tester.enterText(
          find.byKey(const Key('controlledPairCodeField')), 'A1B2-C3D4');
      await commit(tester);

      expect(store.savedSettings?.controlled.pairCode, 'A1B2C3D4');
      expect(pairController.hasPairCode, isTrue,
          reason: '界面示例必须被 hasPairCode 认（否则监听按钮永久变灰）');
      final FilledButton button =
          tester.widget<FilledButton>(find.byKey(const Key('controlledAllowButton')));
      expect(button.onPressed, isNotNull, reason: '合法码保存后「开启监听」必须可点');

      // 重启口径：写盘再读回来，码仍在（fromJson 不再按 ^[0-9]{6}$ 丢掉）。
      final DesktopSettings reloaded =
          DesktopSettings.decode(store.savedSettings!.encode());
      expect(reloaded.controlled.pairCode, 'A1B2C3D4');
    });

    testWidgets('配对码格的文案与主控端同源：label / hint / 规则来自同一份常量',
        (WidgetTester tester) async {
      await pumpPair(tester);
      final InputDecoration decoration = directField(tester).decoration!;

      // 用户 2026-12-19：两端「配对码」那一格必须长一样。共用链接文档里的常量
      // （link_mode.dart）而不是各写一句，改了这边那边自动跟着变。
      expect(decoration.labelText, kPairCodeFieldLabel);
      expect(decoration.hintText, kPairCodeFieldHint);
      // 设码端不能教用户写「码@主机:端口」：`@` 是连接串分隔符，normalizePairCode 会拒
      // （人审 M1）。示例只给码本身，两种写法那句留给主控端。
      expect(decoration.hintText, isNot(contains('@')));
      expect(kPairCodeFieldHint, isNot(contains('@')));
      expect(kPairCodeConnectHint, contains('@主机:端口'));
      expect(decoration.helperText, startsWith(kPairCodeFieldHelper));
      expect(decoration.helperText, contains('改完立即保存'),
          reason: '被控端这一格多一句"改完立即保存"：它是真的立即落盘，不说清楚用户会去找按钮');
    });

    testWidgets('不合规的码就地报错且不写盘（文案来自同一份判据）', (WidgetTester tester) async {
      await pumpPair(tester);
      await tester.enterText(find.byKey(const Key('controlledPairCodeField')), '23456');
      await commit(tester);

      expect(store.savedSettings, isNull, reason: '不合规不许落盘');
      // 错误挂在输入格的 errorText 上（与主控端那一格同一个位置），而不是另起一行红字：
      // 同一个字段的错在两端的落点必须一样，否则用户会以为其中一处是别的控件在报错。
      expect(
        tester
            .widget<TextField>(find.byKey(const Key('controlledPairCodeField')))
            .decoration
            ?.errorText,
        contains('配对码至少 6 位'),
      );

      // @ 是连接串的分隔符，宿主也不收：这条判据同样来自 normalizePairCode。
      await tester.enterText(find.byKey(const Key('controlledPairCodeField')), 'abc@123');
      await commit(tester);
      expect(
        tester
            .widget<TextField>(find.byKey(const Key('controlledPairCodeField')))
            .decoration
            ?.errorText,
        contains('不能包含 @'),
      );
      expect(store.savedSettings, isNull);
    });

    testWidgets('信令卡下那一格与直连卡是同一个值：改一处，另一处立刻同步',
        (WidgetTester tester) async {
      final SignalingServersController servers = await loadedSignalingServers();
      await pumpPair(tester, signalingServers: servers);

      await tester.enterText(find.byKey(const Key('controlledPairCodeField')), 'sig12345');
      await commit(tester);
      expect(store.savedSettings?.controlled.pairCode, 'SIG12345');

      await showControlledSignalingMode(tester);
      await tester.pump();
      expect(
        tester.widget<TextField>(find.byKey(const Key('controlledPairCodeField')))
            .controller!
            .text,
        'SIG12345',
        reason: '一台被控机对同一台主控不该有两套码：两格绑的是同一个 controller',
      );
    });

    testWidgets('正在监听且没有会话：改码后立刻重启监听，新码当场生效', (WidgetTester tester) async {
      await pumpPair(tester);
      await tester.pump();
      await tapStartListening(tester);
      final FakeHostProcess first = launcher.started.single;
      await first.emit('port=7812');
      await tester.pump();

      await tester.enterText(find.byKey(const Key('controlledPairCodeField')), 'abc123');
      await commit(tester);

      expect(launcher.started.length, 2, reason: '没有会话在跑，就该重启监听让新码生效');
      expect(launcher.codes.last, 'ABC123', reason: '新起的宿主必须带新的码');
      expect(
        tester.widget<Text>(find.byKey(const Key('controlledPairCodeSaved'))).data,
        contains('现在生效'),
      );
    });

    testWidgets('正在被控：只保存不重启（重启 = 掐断当前会话），并如实说明断开后生效',
        (WidgetTester tester) async {
      await pumpPair(tester);
      await tester.pump();
      await tapStartListening(tester);
      final FakeHostProcess first = launcher.started.single;
      await first.emit('port=7812');
      await first.emit('srp_ok peer=phone');
      await tester.pump();
      expect(pairController.isBeingControlled, isTrue);

      await tester.enterText(find.byKey(const Key('controlledPairCodeField')), 'abc123');
      await commit(tester);

      expect(launcher.started.length, 1, reason: '正在被控时不许替用户断线');
      expect(first.killed, isFalse);
      expect(store.savedSettings?.controlled.pairCode, 'ABC123');
      expect(
        tester.widget<Text>(find.byKey(const Key('controlledPairCodeSaved'))).data,
        contains('当前会话仍在用旧码 246810'),
      );
    });
  });

  group('直连区块：端口就地可改，默认 7812', () {
    late FakeSettingsStore store;
    late ControlledSessionController directController;

    setUp(() {
      store = FakeSettingsStore(initial: const DesktopSettings());
      directController = ControlledSessionController(
        hostInstances: hostInstances,
        launcher: launcher,
        fixedPairCode: () => '246810',
        adoptedProbeInterval: null,
        // 生产入口（main.dart）打开了自愈重启；这里照抄，"端口冲突不许被重试洗掉"才有意义。
        restart: const ControlledRestartPolicy(),
        // 生产入口在 main.dart 里用同一份设置接这一位；替身照抄，页面才知道"设置里写的"是多少。
        configuredListenPort: () => store.current!.controlled.listenPort,
      );
      // 新起的宿主带的是**当前设置**里的端口：改完端口后能在这里看到 --listen 换没换。
      launcher.settings = () => store.current!.controlled;
    });

    tearDown(() => directController.dispose());

    /// 这一格在页面下半部分：给一个足够高的视口，断言才不会被"滚没滚到"绑架。
    Future<void> pumpDirect(
      WidgetTester tester, {
      Future<List<LanAdapter>> Function()? lanAdapterProbe,
    }) async {
      useFixedWindow(tester, const Size(1200, 2200));
      await _pumpPage(
        tester,
        directController,
        settingsStore: store,
        lanAdapterProbe: lanAdapterProbe,
      );
    }


    Future<FakeHostProcess> listening(
      WidgetTester tester, {
      List<String> lan = const <String>[],
      List<LanAdapter>? adapters,
    }) async {
      await pumpDirect(tester, lanAdapterProbe: () async => adapters ?? lanAdapters(lan));
      await tester.pump();
      await tapStartListening(tester);
      final FakeHostProcess process = launcher.started.single;
      await process.emit('port=7812');
      await tester.pump();
      return process;
    }

    TextField portField(WidgetTester tester) =>
        tester.widget<TextField>(find.byKey(const Key('controlledDirectPortField')));

    Future<void> applyPort(WidgetTester tester, String text) async {
      await tester.enterText(find.byKey(const Key('controlledDirectPortField')), text);
      await tester.tap(find.byKey(const Key('controlledDirectPortApply')));
      await tester.pump();
    }

    Future<void> tapRestart(WidgetTester tester) async {
      await tester.tap(find.byKey(const Key('controlledRestartHostButton')));
      // 不用 pumpAndSettle：重启后停在「启动中」，那一格有无限转的进度圈，settle 永远等不到。
      for (int i = 0; i < 6; ++i) {
        await tester.pump(const Duration(milliseconds: 10));
      }
    }

    testWidgets('分段：默认只摆「直连」一组，端口输入默认 7812', (WidgetTester tester) async {
      await pumpDirect(tester);
      expectKey('controlledModeSelector');
      expectKey('controlledDirectCard');
      // 两组字段不同时出现：切到哪组只显示哪组的字段与状态。
      expectNoKey('controlledSignalingCard');
      // 「本机网络地址」卡头已表意，不再有「对方要连的地址」这个小标题（用户 2026-12-19）。
      expect(find.text('对方要连的地址'), findsNothing);
      expect(find.text('直连'), findsWidgets);
      expect(find.text('信令服务器'), findsWidgets);
      expect(portField(tester).controller!.text, '7812', reason: '首次安装就该看到 7812，不是空框也不是 0');
      // 宿主没报端口时这一行整行不出现（用户 2026-12-19：屏幕上那行
      // 「实际生效端口（宿主未报告端口）」只是噪声，不报告 = 不说）；地址区也不给连不上的地址。
      expectNoKey('controlledActualPort');
      expect(find.textContaining(':0'), findsNothing);
    });

    testWidgets('切到「信令服务器」只摆那一组；状态灯在两种分组下都看得见',
        (WidgetTester tester) async {
      await pumpDirect(tester, lanAdapterProbe: () async => lanAdapters(<String>['192.168.1.5']));
      await tester.pump();

      await _showSignaling(tester);
      expectKey('controlledSignalingCard');
      expectNoKey('controlledDirectCard');
      expectNoKey('controlledDirectPortField');
      // 分段只切"看哪一组设置"：状态与"现在哪条路在跑"无关，灯必须一直在。
      expectKey('controlledConnectionLamp');
      expect(
        tester.widget<Text>(find.byKey(const Key('controlledConnectionLampLabel'))).data,
        '未监听',
      );

      await tester.tap(find.byKey(const Key('controlledModeDirect')));
      await tester.pump();
      expectKey('controlledDirectCard');
      expectNoKey('controlledSignalingCard');
      expectKey('controlledConnectionLamp');
    });

    testWidgets('改端口 → 应用：写进设置，并提示下次「开启监听」才生效',
        (WidgetTester tester) async {
      await listening(tester, lan: <String>['192.168.1.5']);
      await applyPort(tester, '9000');

      expect(store.savedSettings, isNotNull, reason: '点「应用」必须真的写盘，不能只改界面');
      expect(store.savedSettings!.controlled.listenPort, 9000);
      final String saved =
          tester.widget<Text>(find.byKey(const Key('controlledDirectPortSaved'))).data!;
      expect(saved, contains('开启监听'), reason: '不能让用户以为改完就换了端口');

      // 页面不许把新端口说成已生效：连接串仍是宿主报的 7812（端口那一格已删，
      // 真值只剩地址行与重启提示在说）。
      expect(find.text('192.168.1.5:7812'), findsOneWidget);
      expect(find.text('192.168.1.5:9000'), findsNothing);

      final String notice =
          tester.widget<Text>(find.byKey(const Key('controlledPortRestartNotice'))).data!;
      expect(notice, contains('9000'));
      expect(notice, contains('7812'));
      expect(notice, contains('开启监听'));
      expectKey('controlledRestartHostButton');
    });

    testWidgets('「立即重启被控」：断开后按新端口重新允许，旧进程不再占着老端口',
        (WidgetTester tester) async {
      final FakeHostProcess first = await listening(tester, lan: <String>['192.168.1.5']);
      await applyPort(tester, '9000');
      await tapRestart(tester);

      expect(first.killed, isTrue);
      expect(launcher.started.length, 2, reason: '重启 = 真的再起一个宿主，不是改个界面数字');
      expect(launcher.argSets.last, contains('0.0.0.0:9000'),
          reason: '新宿主的 --listen 必须就是刚保存的那个端口');

      final FakeHostProcess second = launcher.started.last;
      await second.emit('port=9000');
      await tester.pump();
      expect(find.text('192.168.1.5:9000'), findsOneWidget);
      expectNoKey('controlledPortRestartNotice');
      expectNoKey('controlledRestartHostButton');
    });

    testWidgets('端口留空 = 默认 7812；填 0 当场拒绝（0 不再有"自动分配"的意思）',
        (WidgetTester tester) async {
      await pumpDirect(tester);
      await applyPort(tester, '0');
      expect(store.savedSettings, isNull, reason: '判不过就不写盘');
      expect(find.text(kListenPortErrorText), findsOneWidget);

      await applyPort(tester, '');
      expect(store.savedSettings!.controlled.listenPort, 7812);
      expect(portField(tester).controller!.text, '7812',
          reason: '存下的是 7812，框里也要显示 7812，否则用户下次看到空框以为没存');
      expect(find.text(kListenPortErrorText), findsNothing);
    });

    testWidgets('宿主绑不上端口：页面写「端口 7812 已被占用（原因）」，不是停在「注册中」',
        (WidgetTester tester) async {
      await pumpDirect(tester);
      await tapStartListening(tester);
      final FakeHostProcess process = launcher.started.single;
      await process.emitError('host: 监听 0.0.0.0:7812 失败（IoError）');
      await tester.pump();

      final String failure =
          tester.widget<Text>(find.byKey(const Key('controlledPortFailure'))).data!;
      expect(failure, contains('端口 7812 已被占用'));
      expect(failure, contains('IoError'));
      // 页头徽标已删：这句「为什么停在那儿」现在只在这张卡里说一次，
      // 而状态栏那边由 `controlledPortFailure` 给出同一句原因（见 status_bar_test）。
      expectNoKey('controlledPhaseLabel');
      expectNoKey('controlledPhaseBadge');
      // 宿主还活着、只是绑不上：用户下一步是"换个端口并让宿主重试"，
      // 所以这里必须给一键重启，不能只留一句"宿主会自动重试"。
      expectKey('controlledRestartHostButton');
      expect(launcher.started.single.killed, isFalse,
          reason: '宿主还在自动重试，不该被界面悄悄杀掉');
    });

    testWidgets('端口冲突导致的退出不进自愈重启（确定性失败不许被重试洗掉）',
        (WidgetTester tester) async {
      await pumpDirect(tester);
      await tapStartListening(tester);
      final FakeHostProcess process = launcher.started.single;
      await process.emitError('host: 监听 0.0.0.0:7812 失败（IoError）');
      process.finish(1);
      // 不用 pumpAndSettle：若实现进了自愈重启，页面停在"启动中"的无限进度圈上，settle 会超时，
      // 那样看到的红是"超时"而不是"它其实去重试了"。
      for (int i = 0; i < 4; ++i) {
        await tester.pump(const Duration(milliseconds: 10));
      }

      expect(directController.phase, ControlledPhase.failed);
      expect(directController.failureMessage, contains('端口 7812 已被占用'));
      expect(launcher.started.length, 1, reason: '端口被占是确定性的，重试三次只会晚三倍才说真话');
    });

    testWidgets('宿主报 port=0 / 还没报端口：不显示一条假的「地址:0」',
        (WidgetTester tester) async {
      await pumpDirect(tester, lanAdapterProbe: () async => lanAdapters(<String>['192.168.1.5']));
      await tester.pump();
      // 先断言"没有假地址"：换成"先看提示在不在"，这条用法就只在提示上红，看不见假地址本身。
      expect(find.text('192.168.1.5:0'), findsNothing);
      expectKey('controlledPortUnknown');
      expectNoKey('controlledCopyAddress-192.168.1.5');

      await tapStartListening(tester);
      final FakeHostProcess process = launcher.started.single;
      await process.emit('port=0');
      await tester.pump();
      expect(find.text('192.168.1.5:0'), findsNothing);
      expectKey('controlledPortUnknown');
      expectNoKey('controlledCopyAddress-192.168.1.5');
    });

    testWidgets('媒体授权整段删除：没有卡、没有开关、没有状态行、没有文案',
        (WidgetTester tester) async {
      await pumpDirect(tester);
      // 用户 2026-12-10（COL-249）：摄像头 / 麦克风 / 键鼠注入默认授权，界面上不留任何东西。
      // 「不需要的没有用的不要留」——连一行只读状态都不留，所以这里连文案一起断言。
      expectNoKey('controlledMediaCard');
      expectNoKey('controlledMediaScopeNote');
      expectNoKey('controlledMediaScopeTip');
      expectNoKey('controlledMediaStateInputLabel');
      expectNoKey('controlledMediaStateCameraLabel');
      expectNoKey('controlledMediaStateAudioLabel');
      expectNoKey('controlledMediaOpenSettings');
      expectNoKey('controlledMediaRestartButton');
    });

    testWidgets('媒体授权整段删除：文案与状态词一个都不留', (WidgetTester tester) async {
      await pumpDirect(tester);
      expect(find.text('媒体授权'), findsNothing);
      expect(find.textContaining('摄像头'), findsNothing);
      expect(find.textContaining('麦克风'), findsNothing);
      expect(find.textContaining('远程输入'), findsNothing);
      // 注意：「键鼠」两个字在 TLS 开关的副标题里仍然出现（那是加密警告，不是授权开关），
      // 所以这里只钉授权那条路用的说法。
      expect(find.textContaining('已允许'), findsNothing);
      expect(find.textContaining('未允许'), findsNothing);

      // 切到信令那一组也不许冒出来：删的是整张卡，不是某一段里的一份。
      await _showSignaling(tester);
      expect(find.textContaining('摄像头'), findsNothing);
      expect(find.textContaining('麦克风'), findsNothing);
    });
  });

  group('画面质量（user 2026-12-18：搬回设置页「设备信息」下方）', () {
    late FakeSettingsStore store;

    setUp(() {
      store = FakeSettingsStore(initial: const DesktopSettings());
      launcher.settings = () => store.current!.controlled;
    });

    testWidgets('被控页不再画画质卡：这一页只剩「选方式 → 配对码 → 开启监听」三步',
        (WidgetTester tester) async {
      useFixedWindow(tester, const Size(1200, 2400));
      await _pumpPage(tester, controller, settingsStore: store);
      await tester.pump();

      // 反方向也要钉住：画质确实去了设置页（`quality_card_test` 里断言那张卡的行为），
      // 这一页连键都不许出现，否则"搬到设置页"只是多画了一份。
      expectNoKey('controlledQualityCard');
      expectNoKey('controlledQualityEffective');
      expectNoKey('controlledQualityPreset_sharp');
      expectNoKey('controlledQualityAdvanced');
      expectNoKey('controlledFpsSelector');
      await _showSignaling(tester);
      expectNoKey('controlledQualityCard');
    });

    testWidgets('会话通道加密没有开关：两种模式下都不出现', (WidgetTester tester) async {
      // 2026-12-12（COL-38/COL-40）：加密不可关。UI 上不留开关与文案，
      // 设置文件里的旧 plaintext 也由模型层忽略。
      useFixedWindow(tester, const Size(1200, 2400));
      await _pumpPage(tester, controller, settingsStore: store);
      await tester.pump();
      expectNoKey('controlledTlsSwitch');
      expectNoKey('controlledPlaintextWarning');
      await _showSignaling(tester);
      expectNoKey('controlledTlsSwitch');
      expectNoKey('controlledPlaintextWarning');
    });
  });

  group('信令服务器：一行一台（user 2026-12-19：同一信息不许在三个地方各写一遍）', () {
    testWidgets('下限：一台服务器就是一行；旁边是「添加服务器」，没有下拉也没有展开箭头',
        (WidgetTester tester) async {
      useFixedWindow(tester, const Size(1200, 2400));
      final SignalingServersController servers = await loadedSignalingServers(
        list: SignalingServerList(
          servers: <SignalingServerEntry>[kPinnedServer],
        ),
      );
      final ControlledSessionController sigController = ControlledSessionController(
        hostInstances: FakeHostInstanceService(),
        launcher: FakeLauncher(),
        fixedPairCode: () => '246810',
        adoptedProbeInterval: null,
        signalingTickerInterval: null,
      );
      addTearDown(sigController.dispose);
      await _pumpPage(tester, sigController, signalingServers: servers);
      await tester.pump();
      await _showSignaling(tester);

      // 默认显示「上次连接的那台」：一条都没选过时页面替用户选最近用过且已确认身份的那台。
      expect(servers.selectedAddress, kPinnedServer.addr);
      expectKey('controlledSignalingServerAdd');
      // 一台服务器只出现一次：名字 + 地址 + 身份状态都在这一行里。
      expectKey('controlledSignalingServerManage-${kPinnedServer.addr}');
      expect(
        find.descendant(
          of: find.byKey(Key('controlledSignalingServerManage-${kPinnedServer.addr}')),
          matching: find.text(kPinnedServer.title),
        ),
        findsOneWidget,
      );
      expectNoKey('controlledSignalingServerDropdown');
      // 「当前：地址 · 身份状态」那行已删（用户 2026-12-19：与管理行完全重复）；
      // 选中态改标在管理行自己身上。
      expectNoKey('controlledSignalingServerStatus');
      expectKey('controlledSignalingServerManageSelected-${kPinnedServer.addr}');

      // 两个向下箭头是用户看到的那个 bug：可收起整表那套控件与它的箭头都不许回来。
      expectNoKey('controlledSignalingServersToggle');
      expectNoKey('controlledSignalingServersBody');
      expect(
        find.descendant(
          of: find.byKey(const Key('controlledSignalingCard')),
          matching: find.byIcon(Icons.expand_more),
        ),
        findsNothing,
        reason: '信令这一组里不再有第二组展开箭头',
      );
    });

    testWidgets('没有 pin 的那台：选它会当面说明理由，选中项不变', (WidgetTester tester) async {
      useFixedWindow(tester, const Size(1200, 2400));
      final SignalingPageHarness page = await signalingPageHarness(
        list: SignalingServerList(servers: <SignalingServerEntry>[kPinlessServer]),
      );
      addTearDown(page.dispose);
      final SignalingServersController servers = page.servers;
      await _pumpPage(tester, page.controller, signalingServers: servers);
      await tester.pump();
      await _showSignaling(tester);

      // 没有身份的条目不能成为当前项：页面不会替用户选它（行上也没有「使用中」）。
      expect(servers.selectedAddress, isNull);
      expectNoKey('controlledSignalingServerManageSelected-${kPinlessServer.addr}');

      // 点这一行：拒绝的理由必须说出来（不是"灰着不解释"），并把它拨回原样。
      await tapVisible(tester, 'controlledSignalingServerManage-${kPinlessServer.addr}');
      await tester.pumpAndSettle();
      expect(find.text(kSignalingMissingPinReason), findsOneWidget);
      expect(servers.selectedAddress, isNull);
      expect(find.textContaining('跳过'), findsNothing);
    });

    testWidgets('添加一台：就地校验地址与 pin，保存后出现在列表里并被选中', (WidgetTester tester) async {
      useFixedWindow(tester, const Size(1200, 2400));
      final SignalingPageHarness page = await signalingPageHarness();
      addTearDown(page.dispose);
      final SignalingServersController servers = page.servers;
      await _pumpPage(tester, page.controller, signalingServers: servers);
      await tester.pump();
      await _showSignaling(tester);

      await tapVisible(tester, 'controlledSignalingServerAdd');
      await tester.pumpAndSettle();
      // 2026-12-08：pin 输入框收进「高级」折叠（正常人只填地址），要手填就得先展开。
      expect(find.byKey(const Key('signalingServerPinField')), findsNothing);
      await tapKey(tester, 'signalingServerAdvancedPin');
      await tester.enterText(find.byKey(const Key('signalingServerAddrField')), 'nope');
      await tester.enterText(find.byKey(const Key('signalingServerPinField')), 'abcd');
      await tester.tap(find.byKey(const Key('signalingServerSave')));
      await tester.pump();
      expect(find.textContaining('服务器地址要带端口'), findsOneWidget);
      expect(find.textContaining('必须是 64 位十六进制'), findsOneWidget);

      await tester.enterText(
          find.byKey(const Key('signalingServerAddrField')), 'new.example.com:8443');
      await tester.enterText(find.byKey(const Key('signalingServerPinField')), hexPin('cd'));
      await tapKey(tester, 'signalingServerSave');
      expect(servers.list.contains('new.example.com:8443'), isTrue);
      // 新加的那台有身份，页面直接选它（用户点「添加」就是为了用它注册）。
      expect(servers.selectedAddress, 'new.example.com:8443');
      expectKey('controlledSignalingServerManage-new.example.com:8443');
      expectKey('controlledSignalingServerManageSelected-new.example.com:8443');
    });

    testWidgets('每条服务器都有编辑/删除入口；编辑开对话框，删除要二次确认（用户 2026-12-19）',
        (WidgetTester tester) async {
      useFixedWindow(tester, const Size(1200, 2400));
      final SignalingPageHarness page = await signalingPageHarness(
        suggestion: SignalingSuggestion(addr: 'aisvr.example.com:8443', pin: hexPin('ef')),
      );
      addTearDown(page.dispose);
      await _pumpPage(tester, page.controller, signalingServers: page.servers);
      await tester.pump();
      await _showSignaling(tester);
      await tapVisible(tester, 'controlledSignalingSuggestionSave');
      await tester.pumpAndSettle();

      expectKey('controlledSignalingServerManage-aisvr.example.com:8443');
      // 结论会过期：行上必须有一条重新检测的入口（人审 NYCD-297）。
      expectKey('controlledSignalingServerManageProbe-aisvr.example.com:8443');
      await tapVisible(tester, 'controlledSignalingServerManageEdit-aisvr.example.com:8443');
      await tester.pumpAndSettle();
      expectKey('signalingServerDialog');
      await tapKey(tester, 'signalingServerCancel');

      await tapVisible(tester, 'controlledSignalingServerManageDelete-aisvr.example.com:8443');
      await tester.pumpAndSettle();
      expectKey('signalingServerDeleteDialog');
      await tapKey(tester, 'signalingServerDeleteCancel');
      expect(page.servers.list.contains('aisvr.example.com:8443'), isTrue,
          reason: '二次确认点了取消就不许删');

      await tapVisible(tester, 'controlledSignalingServerManageDelete-aisvr.example.com:8443');
      await tester.pumpAndSettle();
      await tapKey(tester, 'signalingServerDeleteConfirm');
      expect(page.servers.list.contains('aisvr.example.com:8443'), isFalse);
    });

    testWidgets('建议值：没保存时多一行，点「保存这台」之后成为普通记录', (WidgetTester tester) async {
      useFixedWindow(tester, const Size(1200, 2400));
      final SignalingPageHarness page = await signalingPageHarness(
        suggestion: SignalingSuggestion(addr: 'suggested.example.com:1', pin: hexPin('ef')),
      );
      addTearDown(page.dispose);
      final SignalingServersController servers = page.servers;
      await _pumpPage(tester, page.controller, signalingServers: servers);
      await tester.pump();
      await _showSignaling(tester);

      expectKey('controlledSignalingSuggestion');
      await tapVisible(tester, 'controlledSignalingSuggestionSave');
      await tester.pumpAndSettle();
      expect(servers.list.contains('suggested.example.com:1'), isTrue);
      expectNoKey('controlledSignalingSuggestion');
    });

    testWidgets('内置配置：在这页添加官方服务器，pin 由程序带上（用户看不到 pin 输入框）',
        (WidgetTester tester) async {
      // 卡片只从 controller.suggestion 取内置配置（与 main() 读 signaling.json 同一条路），
      // 所以这条用例钉的是"最后一跳接线"：页面 → 下拉旁按钮 → 对话框 → 保存后的记录。
      useFixedWindow(tester, const Size(1200, 2400));
      final String bundledAddr = 'official.example.com:8443';
      final String bundledPin = hexPin('aa');
      final SignalingPageHarness page = await signalingPageHarness(
        suggestion: SignalingSuggestion(addr: bundledAddr, pin: bundledPin),
      );
      addTearDown(page.dispose);
      final SignalingServersController servers = page.servers;
      await _pumpPage(tester, page.controller, signalingServers: servers);
      await tester.pump();
      await _showSignaling(tester);

      await tapVisible(tester, 'controlledSignalingServerAdd');
      await tester.pumpAndSettle();
      expect(find.byKey(const Key('signalingServerPinField')), findsNothing);
      await tester.enterText(find.byKey(const Key('signalingServerAddrField')), bundledAddr);
      await tester.pump();
      // 结论行跟着地址走：填上官方地址之后才说"内置配置"，填之前是"还没确认"。
      expect(find.textContaining('内置配置'), findsOneWidget);
      await tapKey(tester, 'signalingServerSave');

      expect(servers.list.entryFor(bundledAddr)?.pin, bundledPin);
      expect(servers.canSelect(bundledAddr), isTrue);
    });
  });

  testWidgets('设备信息不在这页：ID / 指纹 / 密钥容器只住在设置页', (WidgetTester tester) async {
    final ControlledSessionController controller = ControlledSessionController(
      hostInstances: FakeHostInstanceService(),
      launcher: FakeLauncher(),
      fixedPairCode: () => '246810',
    );
    await pumpControlledPage(tester, controller);
    await tester.pumpAndSettle();

    // 2026-12-08：被控端页与主控端页各画一份同样的设备信息，用户没法判断哪一份权威，
    // 于是整张卡搬到设置页「通用 → 设备信息」。
    expectNoKey('controlledIdentityCard');
    expectNoKey('controlledIdentityDeviceId');
    expectNoKey('controlledIdentityFingerprint');
    expect(find.text('设备 ID'), findsNothing);
    expect(find.textContaining('密钥容器'), findsNothing);
    controller.dispose();
  });

}
