import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/controlled/controlled_host.dart';
import 'package:nycdesk_desktop_ui/src/controlled/controlled_page.dart';
import 'package:nycdesk_desktop_ui/src/controlled/controlled_session_controller.dart';

import 'support/controlled_fakes.dart';

Future<void> _pumpPage(WidgetTester tester, ControlledSessionController controller) async {
  await tester.pumpWidget(MaterialApp(
    theme: ThemeData(colorScheme: ColorScheme.fromSeed(seedColor: const Color(0xFF2F81F7))),
    home: ControlledPage(controller: controller),
  ));
}

void main() {
  late FakeLauncher launcher;
  late ControlledSessionController controller;

  setUp(() {
    launcher = FakeLauncher();
    controller = ControlledSessionController(hostInstances: FakeHostInstanceService(), launcher: launcher, fixedPairCode: () => '246810');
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

}
