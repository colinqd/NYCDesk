import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/controlled/controlled_host.dart';
import 'package:nycdesk_desktop_ui/src/controlled/controlled_page.dart';
import 'package:nycdesk_desktop_ui/src/controlled/controlled_session_controller.dart';
import 'package:nycdesk_desktop_ui/src/controlled/duplicate_host_probe.dart';

import 'support/controlled_fakes.dart';
import 'support/expect_keys.dart';

Future<void> _pumpPage(WidgetTester tester, ControlledSessionController controller) async {
  await tester.pumpWidget(MaterialApp(
    theme: ThemeData(colorScheme: ColorScheme.fromSeed(seedColor: const Color(0xFF2F81F7))),
    home: ControlledPage(controller: controller),
  ));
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
    // 被控端不用分段控件：桌面宿主同时监听本机端口并（可选）注册信令，两条路同时成立。
    // 所以这里断言的是「两条路各自的现状」，而不是一个能切换的开关。
    await _pumpPage(tester, controller);
    expectKey('controlledRoleCard');
    expect(find.text('被控端'), findsWidgets);
    expect(find.text('允许别人控制我'), findsOneWidget);
    expectKey('controlledRoleDirect');
    expectKey('controlledRoleSignaling');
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
    expectKey('controlledStopButton');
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
  testWidgets('信令那一行说清楚「已注册 / 掉线重连中 / 未启用」', (WidgetTester tester) async {
    final FakeLauncher sigLauncher = FakeLauncher();
    final ControlledSessionController sigController = ControlledSessionController(
      hostInstances: FakeHostInstanceService(),
      launcher: sigLauncher,
      fixedPairCode: () => '246810',
      signalingAddress: '100.27.204.28:8443',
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
    expect(
      tester.widget<Text>(find.byKey(const Key('controlledSignaling'))).data,
      '信令：100.27.204.28:8443（已注册）',
    );

    // P0 现场的那句话：宿主还活着，但信令上已经没有它 —— 界面必须说出来，还要说得出
    // 进度（第几次、几秒后），否则用户唯一的选择还是重启。
    await process.emit(
        'signaling_state state=reconnecting attempt=2 next_in_ms=4000 reason=IoError');
    await tester.pump();
    final String line =
        tester.widget<Text>(find.byKey(const Key('controlledSignaling'))).data!;
    expect(line, contains('掉线重连中'));
    expect(line, contains('第 2 次'));
    expect(line, contains('约 4 秒后重试'));
    expect(line, contains('IoError'));

    // 恢复：回到"已注册"。
    await process.emit('signaling_state state=online attempt=0');
    await tester.pump();
    expect(
      tester.widget<Text>(find.byKey(const Key('controlledSignaling'))).data,
      '信令：100.27.204.28:8443（已注册）',
    );
    sigController.dispose();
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
    expect(find.text('7812'), findsOneWidget);
    expect(launcher.started, isEmpty);
    // 已经在用那个宿主了，卡片不该继续推销"接管"。
    expectNoKey('controlledRunningHostCard');
  });
}
