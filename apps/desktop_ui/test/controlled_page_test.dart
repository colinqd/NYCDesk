import 'package:flutter/material.dart';
import 'package:flutter/services.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/connect/signaling_servers.dart';
import 'package:nycdesk_desktop_ui/src/connect/signaling_servers_controller.dart';
import 'package:nycdesk_desktop_ui/src/controlled/controlled_host.dart';
import 'package:nycdesk_desktop_ui/src/controlled/controlled_page.dart';
import 'package:nycdesk_desktop_ui/src/controlled/controlled_session_controller.dart';
import 'package:nycdesk_desktop_ui/src/controlled/duplicate_host_probe.dart';
import 'package:nycdesk_desktop_ui/src/controlled/listen_port.dart';
import 'package:nycdesk_desktop_ui/src/settings/desktop_settings.dart';

import 'support/controlled_fakes.dart';
import 'support/fake_signaling_servers.dart';
import 'support/controlled_page_harness.dart';
import 'support/expect_keys.dart';
import 'support/fake_settings_store.dart';
import 'support/fixtures.dart';
import 'support/window.dart';

Future<void> _pumpPage(
  WidgetTester tester,
  ControlledSessionController controller, {
  Future<List<String>> Function()? lanAddressProbe,
  SettingsStore? settingsStore,
  ValueChanged<DesktopSettings>? onSettingsChanged,
  SignalingServersController? signalingServers,
}) =>
    pumpControlledPage(
      tester,
      controller,
      lanAddressProbe: lanAddressProbe,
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

  testWidgets('默认页面显示未被控，并且只有「允许被控」一个入口', (WidgetTester tester) async {
    await _pumpPage(tester, controller);
    expect(find.text('未启动'), findsOneWidget);
    expectKey('controlledAllowButton');
    expectNoKey('controlledStopButton');
    // 默认态不该出现任何「怎么连进来」的信息。
    expectNoKey('controlledConnectionCard');
  });

  testWidgets('角色与两种方式：本页明确是「被控端」，直连与信令各写一行事实', (WidgetTester tester) async {
    // 分段控件只切「看哪一组设置」，不改变两条路同时成立这个事实：状态摘要必须一直在。
    await _pumpPage(tester, controller);
    expectKey('controlledRoleCard');
    expect(find.text('被控端'), findsWidgets);
    expect(find.text('允许别人控制我'), findsOneWidget);
    expectKey('controlledModeDirect');
    expectKey('controlledModeSignaling');
    expectKey('controlledRoleDirect');
    expectKey('controlledRoleSignaling');
    expect(find.textContaining('两条路同时成立'), findsWidgets);
    expect(
      tester.widget<SelectableText>(find.byKey(const Key('controlledRoleDirect'))).data,
      contains('尚未监听'),
    );
    expect(
      tester.widget<SelectableText>(find.byKey(const Key('controlledRoleSignaling'))).data,
      contains('未启用'),
    );
  });

  testWidgets('点「允许被控」后进入等待，并把配对码/端口/pin 摆出来', (WidgetTester tester) async {
    await _pumpPage(tester, controller);
    await tester.tap(find.byKey(const Key('controlledAllowButton')));
    await tester.pump();

    final FakeHostProcess process = launcher.started.single;
    await process.emit('port=52001');
    await process.emit('session_tls=on spki_pin=${'ef' * 32}');
    await tester.pump();

    expect(find.text('在线'), findsOneWidget);
    expect(find.text('246810'), findsOneWidget);
    expect(find.text('52001'), findsOneWidget);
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
    await tester.tap(find.byKey(const Key('controlledAllowButton')));
    await tester.pump();

    final FakeHostProcess process = launcher.started.single;
    await process.emit('port=52001');
    await process.emit('session_tls=on spki_pin=${'ef' * 32}');
    await process.emit('session_identity=stored created=1');
    await tester.pump();

    // 这条文案是「迁移不是攻击」的唯一现场解释：手机端会拒绝旧指纹并要求确认，
    // 没有这句话，用户看到的就是一次不明所以的安全告警。
    expect(find.textContaining('本次首次生成，主控端需重新确认一次'), findsOneWidget);
  });

  testWidgets('被控中显示醒目警示与已注入条数，动作叫「断开被控」（与托盘同名）', (WidgetTester tester) async {
    await _pumpPage(tester, controller);
    await tester.tap(find.byKey(const Key('controlledAllowButton')));
    await tester.pump();
    final FakeHostProcess process = launcher.started.single;
    await process.emit('port=52001');
    await process.emit('srp_ok method=SRP-6a group=3072 role=host peer=null');
    await tester.pump();

    expect(find.text('有会话'), findsOneWidget);
    expect(
      find.descendant(
        of: find.byKey(const Key('controlledStopButton')),
        matching: find.text(kControlledStopLabel),
      ),
      findsOneWidget,
      reason: '托盘菜单里的断开项叫「$kControlledStopLabel」，页面上必须同名',
    );
    expect(find.byIcon(Icons.warning_amber_rounded), findsOneWidget);
  });

  testWidgets('断开被控真的杀掉宿主，页面回到未被控', (WidgetTester tester) async {
    await _pumpPage(tester, controller);
    await tester.tap(find.byKey(const Key('controlledAllowButton')));
    await tester.pump();
    final FakeHostProcess process = launcher.started.single;
    await process.emit('port=52001');
    await process.emit('srp_ok method=SRP-6a group=3072 role=host peer=null');
    await tester.pump();

    await tester.tap(find.byKey(const Key('controlledStopButton')));
    await tester.pumpAndSettle();

    expect(process.killed, isTrue);
    expect(find.text('未启动'), findsOneWidget);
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
      await tester.tap(find.byKey(const Key('controlledAllowButton')));
      await tester.pump();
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

    testWidgets('等待接入时就说清：关上窗口仍在被控，退出才停', (WidgetTester tester) async {
      await startSession(tester, connected: false);
      expect(
        find.byKey(const Key('controlledStillControlledCard')),
        findsOneWidget,
        reason: '关窗只是收起窗口，等待中的端口仍然开着',
      );
      expect(
        tester
            .widget<Text>(find.byKey(const Key('controlledStillControlledState')))
            .data,
        controlledStateLine(ControlledPhase.waiting),
        reason: '当前状态与托盘状态项取自同一份文案',
      );
      final String notice =
          tester
              .widget<Text>(
                find.byKey(const Key('controlledStillControlledNotice')),
              )
              .data!;
      expect(notice, kControlledCloseKeepsRunningNotice);
      // 两个动作必须点名，且名字就是托盘菜单上的那两个字面 —— 说法不许分叉。
      expect(notice, contains(kControlledStopLabel));
      expect(notice, contains(kControlledQuitLabel));
    });

    testWidgets('有会话时状态随之变化，且这一格里的动作是真断开', (WidgetTester tester) async {
      final FakeHostProcess process = await startSession(tester, connected: true);
      expect(
        tester
            .widget<Text>(find.byKey(const Key('controlledStillControlledState')))
            .data,
        controlledStateLine(ControlledPhase.controlling),
      );
      expect(find.text(controlledStateLine(ControlledPhase.controlling)), findsOneWidget);

      await tester.tap(find.byKey(const Key('controlledStillControlledStop')));
      await tester.pumpAndSettle();

      expect(process.killed, isTrue, reason: '这一格给的是动作，不是又一句提示');
      expect(controller.phase, ControlledPhase.idle);
      expectNoKey('controlledStillControlledCard');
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
    await tester.tap(find.byKey(const Key('controlledAllowButton')));
    await tester.pumpAndSettle();

    expect(find.text('被控未启动'), findsOneWidget);
    expectKey('controlledFailure');
  });

  group('常驻指示条', () {
    Future<void> pumpIndicator(WidgetTester tester) async {
      await tester.pumpWidget(MaterialApp(
        builder: (BuildContext context, Widget? child) =>
            ControlledIndicator(controller: controller, child: child ?? const SizedBox()),
        home: const Scaffold(body: Text('主页面')),
      ));
    }

    testWidgets('未被控时没有指示条', (WidgetTester tester) async {
      await pumpIndicator(tester);
      expectNoKey('controlledIndicatorWaiting');
      expectNoKey('controlledIndicatorControlling');
    });

    testWidgets('等待与被控期间指示条常驻，断开后消失', (WidgetTester tester) async {
      await pumpIndicator(tester);
      await controller.allow();
      final FakeHostProcess process = launcher.started.single;
      await process.emit('port=52001');
      await tester.pump();
      expectKey('controlledIndicatorWaiting');

      await process.emit('srp_ok method=SRP-6a group=3072 role=host peer=null');
      await tester.pump();
      expectKey('controlledIndicatorControlling');
      expect(find.textContaining('本机正在被远程控制'), findsOneWidget);

      await controller.deny();
      await tester.pump();
      expectNoKey('controlledIndicatorControlling');
      expectNoKey('controlledIndicatorWaiting');
    });

    testWidgets('指示条上的「断开」直接调用状态机', (WidgetTester tester) async {
      await pumpIndicator(tester);
      await controller.allow();
      final FakeHostProcess process = launcher.started.single;
      await process.emit('port=52001');
      await tester.pump();

      await tester.tap(find.byKey(const Key('controlledIndicatorStop')));
      await tester.pumpAndSettle();
      expect(process.killed, isTrue);
      expect(controller.phase, ControlledPhase.idle);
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
    await tester.tap(find.byKey(const Key('controlledAllowButton')));
    await tester.pump();
    final FakeHostProcess process = sigLauncher.started.single;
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
    await tester.tap(find.byKey(const Key('controlledAllowButton')));
    await tester.pump();
    final FakeHostProcess process = sigLauncher.started.single;
    await process.emit('port=52001');
    await tester.pump();
    await _showSignaling(tester);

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
    await tester.tap(find.byKey(const Key('controlledAllowButton')));
    await tester.pump();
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
    await tester.tap(find.byKey(const Key('controlledAllowButton')));
    await tester.pump();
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

  testWidgets('没设配对码时「允许被控」不可点，并在旁边说明要先设码', (WidgetTester tester) async {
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
    expect(
      tester.widget<SelectableText>(find.byKey(const Key('controlledActualPort'))).data,
      '7812',
      reason: '接管来的宿主报的是 7812；页面上的端口输入也写着 7812，按文本找会撞到两个',
    );
    expect(launcher.started, isEmpty);
    // 已经在用那个宿主了，卡片不该继续推销"接管"。
    expectNoKey('controlledRunningHostCard');
  });

  group('对方怎么连我', () {
    /// 起一条授权并推到「在线等待」，同时固定本机地址探测结果。
    Future<FakeHostProcess> listening(
      WidgetTester tester, {
      required List<String> lan,
    }) async {
      await _pumpPage(
        tester,
        controller,
        lanAddressProbe: () async => lan,
      );
      await tester.pump();
      await tester.tap(find.byKey(const Key('controlledAllowButton')));
      await tester.pump();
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

    testWidgets('只有回环：明说没有可被局域网访问的地址，不给拨不通的地址', (WidgetTester tester) async {
      await listening(tester, lan: const <String>[]);

      final String notice =
          tester.widget<Text>(find.byKey(const Key('controlledNoLanAddress'))).data!;
      expect(notice, contains('请检查网络'));
      expect(find.textContaining('127.0.0.1'), findsNothing);
      expect(find.text('192.168.1.5:7812'), findsNothing);
      expectNoKey('controlledCopyAll');
    });

    testWidgets('IPv6 只展示、不给复制：主控端的解析器收不了这个字面量', (WidgetTester tester) async {
      await listening(tester, lan: <String>['fe80::1']);

      expect(find.text('[fe80::1]:7812'), findsOneWidget, reason: '字面量要加方括号');
      final IconButton copy = tester.widget<IconButton>(
        find.byKey(const Key('controlledCopyAddress-fe80::1')),
      );
      expect(copy.onPressed, isNull);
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
      expect(note, contains('允许被控'));
    });

    testWidgets('已注册信令：单列一条「经服务器」，主控端不需要本机地址', (WidgetTester tester) async {
      controller.dispose();
      controller = ControlledSessionController(
        hostInstances: hostInstances,
        launcher: launcher,
        fixedPairCode: () => '246810',
        adoptedProbeInterval: null,
        signalingServer: () => kPinnedServer,
      );
      final FakeHostProcess process = await listening(tester, lan: <String>['192.168.1.5']);
      await process.emit('signaling_state state=online attempt=0');
      await tester.pump();
      // 「经服务器」是信令组里的事：切到那一组才该看到它。
      await _showSignaling(tester);

      expect(find.text('经服务器'), findsOneWidget);
      final String route =
          tester.widget<SelectableText>(find.byKey(const Key('controlledServerRoute'))).data!;
      expect(route, contains('100.27.204.28:8443'));
      expect(route, contains('已注册'));
      expect(route, contains('不需要本机地址'));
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
        tester.widget<TextField>(find.byKey(const Key('controlledDirectPairCodeField')));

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
      await tester.enterText(find.byKey(const Key('controlledDirectPairCodeField')), 'abc 12-3');
      await commit(tester);

      expect(store.savedSettings?.controlled.pairCode, 'ABC123',
          reason: '写盘的是规范化之后的码，界面不该自己写第二套规则');
      expect(directField(tester).controller!.text, 'ABC123');
      expect(
        tester.widget<Text>(find.byKey(const Key('controlledDirectPairCodeSaved'))).data,
        contains('下次「允许被控」时使用 ABC123'),
        reason: '没在监听时如实说"下次生效"，不假装已经生效',
      );
    });

    testWidgets('不合规的码就地报错且不写盘（文案来自同一份判据）', (WidgetTester tester) async {
      await pumpPair(tester);
      await tester.enterText(find.byKey(const Key('controlledDirectPairCodeField')), '23456');
      await commit(tester);

      expect(store.savedSettings, isNull, reason: '不合规不许落盘');
      expect(
        tester.widget<Text>(find.byKey(const Key('controlledDirectPairCodeError'))).data,
        contains('配对码至少 6 位'),
      );

      // @ 是连接串的分隔符，宿主也不收：这条判据同样来自 normalizePairCode。
      await tester.enterText(find.byKey(const Key('controlledDirectPairCodeField')), 'abc@123');
      await commit(tester);
      expect(
        tester.widget<Text>(find.byKey(const Key('controlledDirectPairCodeError'))).data,
        contains('不能包含 @'),
      );
      expect(store.savedSettings, isNull);
    });

    testWidgets('信令卡下那一格与直连卡是同一个值：改一处，另一处立刻同步',
        (WidgetTester tester) async {
      final SignalingServersController servers = await loadedSignalingServers();
      await pumpPair(tester, signalingServers: servers);

      await tester.enterText(find.byKey(const Key('controlledDirectPairCodeField')), 'sig12345');
      await commit(tester);
      expect(store.savedSettings?.controlled.pairCode, 'SIG12345');

      await showControlledSignalingMode(tester);
      await tester.pump();
      expect(
        tester.widget<TextField>(find.byKey(const Key('controlledSignalingPairCodeField')))
            .controller!
            .text,
        'SIG12345',
        reason: '一台被控机对同一台主控不该有两套码：两格绑的是同一个 controller',
      );
    });

    testWidgets('正在监听且没有会话：改码后立刻重启监听，新码当场生效', (WidgetTester tester) async {
      await pumpPair(tester);
      await tester.pump();
      await tester.tap(find.byKey(const Key('controlledAllowButton')));
      await tester.pump();
      final FakeHostProcess first = launcher.started.single;
      await first.emit('port=7812');
      await tester.pump();

      await tester.enterText(find.byKey(const Key('controlledDirectPairCodeField')), 'abc123');
      await commit(tester);

      expect(launcher.started.length, 2, reason: '没有会话在跑，就该重启监听让新码生效');
      expect(launcher.codes.last, 'ABC123', reason: '新起的宿主必须带新的码');
      expect(
        tester.widget<Text>(find.byKey(const Key('controlledDirectPairCodeSaved'))).data,
        contains('现在生效'),
      );
    });

    testWidgets('正在被控：只保存不重启（重启 = 掐断当前会话），并如实说明断开后生效',
        (WidgetTester tester) async {
      await pumpPair(tester);
      await tester.pump();
      await tester.tap(find.byKey(const Key('controlledAllowButton')));
      await tester.pump();
      final FakeHostProcess first = launcher.started.single;
      await first.emit('port=7812');
      await first.emit('srp_ok peer=phone');
      await tester.pump();
      expect(pairController.isBeingControlled, isTrue);

      await tester.enterText(find.byKey(const Key('controlledDirectPairCodeField')), 'abc123');
      await commit(tester);

      expect(launcher.started.length, 1, reason: '正在被控时不许替用户断线');
      expect(first.killed, isFalse);
      expect(store.savedSettings?.controlled.pairCode, 'ABC123');
      expect(
        tester.widget<Text>(find.byKey(const Key('controlledDirectPairCodeSaved'))).data,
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
      Future<List<String>> Function()? lanAddressProbe,
    }) async {
      useFixedWindow(tester, const Size(1200, 2200));
      await _pumpPage(
        tester,
        directController,
        settingsStore: store,
        lanAddressProbe: lanAddressProbe,
      );
    }


    Future<FakeHostProcess> listening(
      WidgetTester tester, {
      List<String> lan = const <String>[],
    }) async {
      await pumpDirect(tester, lanAddressProbe: () async => lan);
      await tester.pump();
      await tester.tap(find.byKey(const Key('controlledAllowButton')));
      await tester.pump();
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
      expect(find.text('直连'), findsWidgets);
      expect(find.text('信令服务器'), findsWidgets);
      expect(portField(tester).controller!.text, '7812', reason: '首次安装就该看到 7812，不是空框也不是 0');
      // 没有宿主时，端口行如实写"未报告"，地址区不给一条连不上的地址。
      expect(
        tester.widget<SelectableText>(find.byKey(const Key('controlledActualPort'))).data,
        contains('未报告'),
      );
      expect(find.textContaining(':0'), findsNothing);
    });

    testWidgets('切到「信令服务器」只摆那一组；两行状态摘要始终在（两条路同时成立）',
        (WidgetTester tester) async {
      await pumpDirect(tester, lanAddressProbe: () async => <String>['192.168.1.5']);
      await tester.pump();

      await _showSignaling(tester);
      expectKey('controlledSignalingCard');
      expectNoKey('controlledDirectCard');
      expectNoKey('controlledDirectPortField');
      // 分段只切"看哪一组设置"，不改变两条路同时成立：摘要两行必须还在。
      expectKey('controlledRoleDirect');
      expectKey('controlledRoleSignaling');
      expect(
        tester.widget<SelectableText>(find.byKey(const Key('controlledRoleDirect'))).data,
        contains('尚未监听'),
      );

      await tester.tap(find.byKey(const Key('controlledModeDirect')));
      await tester.pump();
      expectKey('controlledDirectCard');
      expectNoKey('controlledSignalingCard');
      expectKey('controlledRoleDirect');
      expectKey('controlledRoleSignaling');
    });

    testWidgets('改端口 → 应用：写进设置，并提示下次「允许被控」才生效',
        (WidgetTester tester) async {
      await listening(tester, lan: <String>['192.168.1.5']);
      await applyPort(tester, '9000');

      expect(store.savedSettings, isNotNull, reason: '点「应用」必须真的写盘，不能只改界面');
      expect(store.savedSettings!.controlled.listenPort, 9000);
      final String saved =
          tester.widget<Text>(find.byKey(const Key('controlledDirectPortSaved'))).data!;
      expect(saved, contains('允许被控'), reason: '不能让用户以为改完就换了端口');

      // 页面不许把新端口说成已生效：实际值仍是宿主报的 7812，连接串也还是 7812。
      expect(
        tester.widget<SelectableText>(find.byKey(const Key('controlledActualPort'))).data,
        '7812',
        reason: '设置里写 9000 ≠ 正在听的 7812；这一格必须写宿主报的真值',
      );
      expect(find.text('192.168.1.5:7812'), findsOneWidget);
      expect(find.text('192.168.1.5:9000'), findsNothing);

      final String notice =
          tester.widget<Text>(find.byKey(const Key('controlledPortRestartNotice'))).data!;
      expect(notice, contains('9000'));
      expect(notice, contains('7812'));
      expect(notice, contains('允许被控'));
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
      expect(tester.widget<SelectableText>(find.byKey(const Key('controlledActualPort'))).data, '9000');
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
      await tester.tap(find.byKey(const Key('controlledAllowButton')));
      await tester.pump();
      final FakeHostProcess process = launcher.started.single;
      await process.emitError('host: 监听 0.0.0.0:7812 失败（IoError）');
      await tester.pump();

      final String failure =
          tester.widget<Text>(find.byKey(const Key('controlledPortFailure'))).data!;
      expect(failure, contains('端口 7812 已被占用'));
      expect(failure, contains('IoError'));
      expect(
        tester.widget<Text>(find.byKey(const Key('controlledPhaseLabel'))).data,
        '被控端口被占用',
        reason: '这一格原来写「注册中」，正是用户抱怨的"停在那儿"',
      );
      // 宿主还活着、只是绑不上：用户下一步是"换个端口并让宿主重试"，
      // 所以这里必须给一键重启，不能只留一句"宿主会自动重试"。
      expectKey('controlledRestartHostButton');
      expect(launcher.started.single.killed, isFalse,
          reason: '宿主还在自动重试，不该被界面悄悄杀掉');
    });

    testWidgets('端口冲突导致的退出不进自愈重启（确定性失败不许被重试洗掉）',
        (WidgetTester tester) async {
      await pumpDirect(tester);
      await tester.tap(find.byKey(const Key('controlledAllowButton')));
      await tester.pump();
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
      await pumpDirect(tester, lanAddressProbe: () async => <String>['192.168.1.5']);
      await tester.pump();
      // 先断言"没有假地址"：换成"先看提示在不在"，这条用法就只在提示上红，看不见假地址本身。
      expect(find.text('192.168.1.5:0'), findsNothing);
      expectKey('controlledPortUnknown');
      expectNoKey('controlledCopyAddress-192.168.1.5');

      await tester.tap(find.byKey(const Key('controlledAllowButton')));
      await tester.pump();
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

  group('画面质量与 TLS：从设置页搬到被控页（COL-249）', () {
    late FakeSettingsStore store;

    setUp(() {
      store = FakeSettingsStore(initial: const DesktopSettings());
      launcher.settings = () => store.current!.controlled;
    });

    Future<void> pumpWithSettings(WidgetTester tester) async {
      useFixedWindow(tester, const Size(1200, 2400));
      await _pumpPage(tester, controller, settingsStore: store);
      await tester.pump();
    }

    testWidgets('画质卡：预设改完立刻写盘，高级四项默认收起', (WidgetTester tester) async {
      await pumpWithSettings(tester);
      expectKey('controlledQualityCard');
      expectKey('controlledQualityPreset_sharp');
      expectKey('controlledQualityEffective');
      // 高级四项默认不在树里（收起）。
      expectNoKey('controlledFpsSelector');
      expectNoKey('controlledBitrateDropdown');
      expectNoKey('controlledMaxWidthDropdown');
      expectNoKey('controlledCaptureDropdown');

      await tapVisible(tester, 'controlledQualityPreset_economy');
      expect(store.savedSettings?.controlled.maxWidth, 960);
      expect(store.savedSettings?.controlled.bitrateKbps, 800);

      await expandQualityAdvanced(tester);
      for (final String key in <String>[
        'controlledFpsSelector',
        'controlledBitrateDropdown',
        'controlledMaxWidthDropdown',
        'controlledCaptureDropdown',
      ]) {
        expectKey(key);
      }
      await tester.tap(find.byKey(const Key('controlledFps-60')));
      await tester.pumpAndSettle();
      expect(store.savedSettings?.controlled.fps, 60);
    });

    testWidgets('画质写盘经 onSettingsChanged 交回壳：壳据此更新宿主参数与其它页面',
        (WidgetTester tester) async {
      final List<DesktopSettings> pushed = <DesktopSettings>[];
      useFixedWindow(tester, const Size(1200, 2400));
      await _pumpPage(tester, controller,
          settingsStore: store, onSettingsChanged: pushed.add);
      await tester.pump();

      await tapVisible(tester, 'controlledQualityPreset_economy');

      expect(pushed, isNotEmpty, reason: '不回调的话，壳里那份设置还停在旧画质');
      expect(pushed.last.controlled.maxWidth, 960);
      expect(pushed.last.controlled.bitrateKbps, 800);
      // 只改画质：别的字段（配对码）不许被整份重建冲掉。
      expect(pushed.last.controlled.pairCode, store.current!.controlled.pairCode);
    });

    testWidgets('TLS 开关：两种模式下都在；关掉立刻写盘并带红字警告',
        (WidgetTester tester) async {
      await pumpWithSettings(tester);
      expectKey('controlledTlsSwitch');
      expect(
        tester.widget<SwitchListTile>(find.byKey(const Key('controlledTlsSwitch'))).value,
        isTrue,
        reason: '默认 TLS',
      );
      await _showSignaling(tester);
      expectKey('controlledTlsSwitch');
      expect(
        find.descendant(
          of: find.byKey(const Key('controlledDirectCard')),
          matching: find.byKey(const Key('controlledTlsSwitch')),
        ),
        findsNothing,
        reason: 'TLS 与走哪条路无关，不许塞进直连那一组',
      );

      await tapVisible(tester, 'controlledTlsSwitch');
      expect(store.savedSettings?.controlled.tls, SessionTlsMode.plaintext);
      expectKey('controlledPlaintextWarning');
    });

    testWidgets('没有设置存储时不画这两块：给一个改不动的控件更糟', (WidgetTester tester) async {
      useFixedWindow(tester, const Size(1200, 2400));
      await _pumpPage(tester, controller);
      await tester.pump();
      expectNoKey('controlledQualityCard');
      expectNoKey('controlledTlsSwitch');
    });
  });

  group('信令服务器列表（住在「经服务器注册」卡里，选中即注册）', () {
    testWidgets('列出/选择/删除都在「经服务器注册」这一格里，切到信令分段才出现',
        (WidgetTester tester) async {
      useFixedWindow(tester, const Size(1200, 2400));
      final SignalingServersController servers = await loadedSignalingServers(
        list: SignalingServerList(
          servers: <SignalingServerEntry>[kPinnedServer, kPinlessServer],
        ),
      );
      final ControlledSessionController sigController = ControlledSessionController(
        hostInstances: FakeHostInstanceService(),
        launcher: FakeLauncher(),
        fixedPairCode: () => '246810',
        adoptedProbeInterval: null,
        signalingTickerInterval: null,
      );
      await _pumpPage(tester, sigController, signalingServers: servers);
      await tester.pump();

      // 分段默认在「直连」：列表不画（它现在属于信令那一组字段），
      // 但"注册到哪台"这个事实仍然写在「连接方式」卡的两行摘要里，不会因此看不见。
      expectNoKey('controlledSignalingServerRow-${kPinnedServer.addr}');
      expectKey('controlledRoleSignaling');
      await _showSignaling(tester);
      expectKey('controlledSignalingServerRow-${kPinnedServer.addr}');
      expectKey('controlledSignalingServerRow-${kPinlessServer.addr}');
      // 结构性断言（不是 y 序）：列表是「经服务器注册」那张卡的子孙，不在别处。
      expect(
        find.descendant(
          of: find.byKey(const Key('controlledSignalingCard')),
          matching: find.byKey(const Key('controlledSignalingServersBody')),
        ),
        findsOneWidget,
        reason: '列表住在这张卡里，不是页面上另一段',
      );
      expectNoKey('controlledSignalingServersCard');
      // 可收起：收起后只剩标题行（「收起」是为了不让十几台服务器把页面撑长）。
      await tester.tap(find.byKey(const Key('controlledSignalingServersToggle')));
      await tester.pump();
      expectNoKey('controlledSignalingServerRow-${kPinnedServer.addr}');
      await tester.tap(find.byKey(const Key('controlledSignalingServersToggle')));
      await tester.pump();
      expectKey('controlledSignalingServerRow-${kPinnedServer.addr}');

      // 选中一台：选中项是**共享**控制器里的那一份（宿主启动参数读的就是它）。
      await tester.tap(find.byKey(Key('controlledSignalingServerSelect-${kPinnedServer.addr}')));
      await tester.pump();
      expect(servers.selectedAddress, kPinnedServer.addr);
      expect(
        find.descendant(
          of: find.byKey(Key('controlledSignalingServerRow-${kPinnedServer.addr}')),
          matching: find.text('使用中'),
        ),
        findsOneWidget,
      );

      // 删除（二次确认后真的从表和盘里消失）。
      await tester.tap(find.byKey(Key('controlledSignalingServerDelete-${kPinnedServer.addr}')));
      await tester.pumpAndSettle();
      expect(find.textContaining('已连接的会话不受影响'), findsOneWidget);
      await tester.tap(find.byKey(const Key('signalingServerDeleteConfirm')));
      await tester.pumpAndSettle();
      expect(servers.list.contains(kPinnedServer.addr), isFalse);
      expectNoKey('controlledSignalingServerRow-${kPinnedServer.addr}');
    });

    testWidgets('没有 pin 的那台：点「选择」给出明确理由，选中项不变', (WidgetTester tester) async {
      useFixedWindow(tester, const Size(1200, 2400));
      final SignalingPageHarness page = await signalingPageHarness(
        list: SignalingServerList(servers: <SignalingServerEntry>[kPinlessServer]),
      );
      addTearDown(page.dispose);
      final SignalingServersController servers = page.servers;
      await _pumpPage(tester, page.controller, signalingServers: servers);
      await tester.pump();
      // 列表住在「经服务器注册」卡里：先切到信令分段才画得出来。
      await _showSignaling(tester);

      await tester.tap(find.byKey(Key('controlledSignalingServerSelect-${kPinlessServer.addr}')));
      await tester.pump();
      expect(find.text(kSignalingMissingPinReason), findsOneWidget);
      expect(servers.selectedAddress, isNull);

      // 理由里不许出现"跳过校验"这类入口（规格 §4）。
      expect(find.textContaining('跳过'), findsNothing);
    });

    testWidgets('添加一台：就地校验地址与 pin，保存后出现在列表里', (WidgetTester tester) async {
      useFixedWindow(tester, const Size(1200, 2400));
      final SignalingPageHarness page = await signalingPageHarness();
      addTearDown(page.dispose);
      final SignalingServersController servers = page.servers;
      await _pumpPage(tester, page.controller, signalingServers: servers);
      await tester.pump();
      // 列表住在「经服务器注册」卡里：先切到信令分段才画得出来。
      await _showSignaling(tester);

      await tester.tap(find.byKey(const Key('controlledSignalingServerAdd')));
      await tester.pumpAndSettle();
      // 2026-12-08：pin 输入框收进「高级」折叠（正常人只填地址），要手填就得先展开。
      expect(find.byKey(const Key('signalingServerPinField')), findsNothing);
      await tester.tap(find.byKey(const Key('signalingServerAdvancedPin')));
      await tester.pumpAndSettle();
      await tester.enterText(find.byKey(const Key('signalingServerAddrField')), 'nope');
      await tester.enterText(find.byKey(const Key('signalingServerPinField')), 'abcd');
      await tester.tap(find.byKey(const Key('signalingServerSave')));
      await tester.pump();
      expect(find.textContaining('服务器地址要带端口'), findsOneWidget);
      expect(find.textContaining('必须是 64 位十六进制'), findsOneWidget);

      await tester.enterText(
          find.byKey(const Key('signalingServerAddrField')), 'new.example.com:8443');
      await tester.enterText(find.byKey(const Key('signalingServerPinField')), hexPin('cd'));
      await tester.tap(find.byKey(const Key('signalingServerSave')));
      await tester.pumpAndSettle();
      expect(servers.list.contains('new.example.com:8443'), isTrue);
      expectKey('controlledSignalingServerRow-new.example.com:8443');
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
      // 列表住在「经服务器注册」卡里：先切到信令分段才画得出来。
      await _showSignaling(tester);

      expect(find.text('建议值 · 还没保存'), findsOneWidget);
      await tester.tap(find.byKey(const Key('controlledSignalingSuggestionSave')));
      await tester.pumpAndSettle();
      expect(servers.list.contains('suggested.example.com:1'), isTrue);
      expect(find.text('建议值 · 还没保存'), findsNothing);
    });

    testWidgets('内置配置：在这页添加官方服务器，pin 由程序带上（用户看不到 pin 输入框）',
        (WidgetTester tester) async {
      // 卡片只从 controller.suggestion 取内置配置（与 main() 读 signaling.json 同一条路），
      // 所以这条用例钉的是"最后一跳接线"：页面 → 卡片 → 对话框 → 保存后的记录。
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
      // 列表住在「经服务器注册」卡里：先切到信令分段才画得出来。
      await _showSignaling(tester);

      await tester.tap(find.byKey(const Key('controlledSignalingServerAdd')));
      await tester.pumpAndSettle();
      expect(find.byKey(const Key('signalingServerPinField')), findsNothing);
      await tester.enterText(find.byKey(const Key('signalingServerAddrField')), bundledAddr);
      await tester.pump();
      // 结论行跟着地址走：填上官方地址之后才说"内置配置"，填之前是"还没确认"。
      expect(find.textContaining('内置配置'), findsOneWidget);
      await tester.tap(find.byKey(const Key('signalingServerSave')));
      await tester.pumpAndSettle();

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

  testWidgets('底部日志：一键清除只清界面缓冲，「查看全部」交给壳跳整页日志',
      (WidgetTester tester) async {
    final FakeLauncher launcher = FakeLauncher();
    final ControlledSessionController controller = ControlledSessionController(
      hostInstances: FakeHostInstanceService(),
      launcher: launcher,
      fixedPairCode: () => '246810',
    );
    await controller.allow();
    final FakeHostProcess process = launcher.started.single;
    await process.emit('port=52001');
    await process.emit('session_tls=tls');
    bool openedAll = false;
    await pumpControlledPage(tester, controller, onOpenLogs: () => openedAll = true);
    await tester.pumpAndSettle();
    expect(controller.hostLog, isNotEmpty);

    expect(find.byKey(const Key('controlledLogClear')), findsOneWidget);
    await tapVisible(tester, 'controlledLogClear');
    expect(controller.hostLog, isEmpty);
    expect(find.textContaining('还没有宿主日志'), findsOneWidget,
        reason: '清完必须当场回到空态，而不是留一屏旧行');

    await tester.tap(find.byKey(const Key('controlledLogOpenAll')));
    await tester.pumpAndSettle();
    expect(openedAll, isTrue);
    controller.dispose();
  });
}
