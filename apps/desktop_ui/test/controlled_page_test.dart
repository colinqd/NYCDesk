import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/controlled/controlled_host.dart';
import 'package:nycdesk_desktop_ui/src/controlled/controlled_page.dart';
import 'package:nycdesk_desktop_ui/src/controlled/controlled_session_controller.dart';
import 'package:nycdesk_desktop_ui/src/controlled/duplicate_host_probe.dart';

import 'support/controlled_fakes.dart';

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
    expect(find.byKey(const Key('controlledAllowButton')), findsOneWidget);
    expect(find.byKey(const Key('controlledStopButton')), findsNothing);
    // 默认态不该出现任何「怎么连进来」的信息。
    expect(find.byKey(const Key('controlledConnectionCard')), findsNothing);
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
    expect(find.byKey(const Key('controlledStopButton')), findsOneWidget);
  });

  testWidgets('被控中显示醒目警示与已注入条数，按钮变成「立即断开」', (WidgetTester tester) async {
    await _pumpPage(tester, controller);
    await tester.tap(find.byKey(const Key('controlledAllowButton')));
    await tester.pump();
    final FakeHostProcess process = launcher.started.single;
    await process.emit('port=52001');
    await process.emit('srp_ok method=SRP-6a group=3072 role=host peer=null');
    await tester.pump();

    expect(find.text('有会话'), findsOneWidget);
    expect(find.text('立即断开'), findsOneWidget);
    expect(find.byIcon(Icons.warning_amber_rounded), findsOneWidget);
  });

  testWidgets('一键断开真的杀掉宿主，页面回到未被控', (WidgetTester tester) async {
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
    expect(find.byKey(const Key('controlledConnectionCard')), findsNothing);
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
    expect(find.byKey(const Key('controlledFailure')), findsOneWidget);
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
      expect(find.byKey(const Key('controlledIndicatorWaiting')), findsNothing);
      expect(find.byKey(const Key('controlledIndicatorControlling')), findsNothing);
    });

    testWidgets('等待与被控期间指示条常驻，断开后消失', (WidgetTester tester) async {
      await pumpIndicator(tester);
      await controller.allow();
      final FakeHostProcess process = launcher.started.single;
      await process.emit('port=52001');
      await tester.pump();
      expect(find.byKey(const Key('controlledIndicatorWaiting')), findsOneWidget);

      await process.emit('srp_ok method=SRP-6a group=3072 role=host peer=null');
      await tester.pump();
      expect(find.byKey(const Key('controlledIndicatorControlling')), findsOneWidget);
      expect(find.textContaining('本机正在被远程控制'), findsOneWidget);

      await controller.deny();
      await tester.pump();
      expect(find.byKey(const Key('controlledIndicatorControlling')), findsNothing);
      expect(find.byKey(const Key('controlledIndicatorWaiting')), findsNothing);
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
    expect(find.byKey(const Key('controlledPairCodeRequired')), findsOneWidget);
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
    expect(find.byKey(const Key('controlledRunningHostCard')), findsOneWidget);
    // 一格里写清"是谁、哪一端口、什么时候起的"——这三个数正是用户去任务管理器核对时要的。
    expect(
      tester.widget<Text>(find.byKey(const Key('controlledRunningHostFacts'))).data,
      'PID 7856 · 端口 7812 · 启动于 2026-12-02 09:02:11',
    );
    // 接管一个没有主人的宿主，等于把同一个坑留给下一次：这里不给这个按钮。
    expect(find.byKey(const Key('controlledAdoptRunningButton')), findsNothing);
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
    expect(find.byKey(const Key('controlledRunningHostCard')), findsNothing);
  });
}
