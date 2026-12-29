// 被控端解锁服务：控制器语义 + 面板入口（v1.35 / schema_rev 14，NYCD-469）。
//
// 这一份守的是本功能最坏几种错法：
//   * 请求发出就回显「已启动/已停止」—— 被控端 SCM 实际没变；
//   * set 失败（权限不足）时界面照着目标状态显示 —— 两个机器状态长期错位；
//   * running 与 available 合成一个 —— 「服务停了」与「服务在跑但无人登录」下一步不同；
//   * 迟到/重复 seq 覆盖当前状态；新会话 seq 从 1 重数被当成迟到丢掉；
//   * 与本机设置页的「远程解锁服务」开关混淆（文案必须写明被控端）。

import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/native/ffi.dart';
import 'package:nycdesk_desktop_ui/src/session/unlock_service_controller.dart';

import 'support/session_page.dart';
import 'support/unlock_service_fakes.dart';

Finder unlockKey(String key) => find.byKey(Key(key));

Future<void> settle() => Future<void>.delayed(Duration.zero);

void main() {
  test('refresh 只发 get，回包前不做乐观置位', () async {
    final FakeUnlockServiceChannel channel = FakeUnlockServiceChannel();
    final UnlockServiceController controller = UnlockServiceController(channel: channel);
    addTearDown(controller.dispose);

    expect(controller.available, isTrue);
    expect(controller.haveState, isFalse);
    expect(controller.canToggle, isFalse);

    expect(await controller.refresh(), isTrue);
    expect(channel.getRequests, 1);
    expect(controller.pending, isTrue);
    expect(controller.haveState, isFalse);
    expect(controller.running, isFalse);
    expect(controller.statusText, contains('正在查询被控端解锁服务'));

    channel.emitState(running: true, available: true, reason: '远程解锁服务正在运行', seq: 1);
    await settle();
    expect(controller.pending, isFalse);
    expect(controller.haveState, isTrue);
    expect(controller.running, isTrue);
    expect(controller.unlockAvailable, isTrue);
    expect(controller.statusText, '运行中（此刻可远程解锁）');
    expect(controller.detail, '远程解锁服务正在运行');
    expect(controller.message, isNull);
    expect(controller.canToggle, isTrue);
  });

  test('running 与 available 分开：在跑但无交互会话时下一步是去登录', () async {
    final FakeUnlockServiceChannel channel = FakeUnlockServiceChannel();
    final UnlockServiceController controller = UnlockServiceController(channel: channel);
    addTearDown(controller.dispose);

    await controller.refresh();
    channel.emitState(
      running: true,
      available: false,
      reason: '远程解锁服务在运行，但当前没有交互会话（无人登录）',
      seq: 1,
    );
    await settle();
    expect(controller.running, isTrue);
    expect(controller.unlockAvailable, isFalse);
    expect(controller.statusText, contains('没有交互会话'));
    expect(controller.statusText, contains('登录'));
    expect(controller.message, isNull, reason: '这是正常状态，不是失败');
  });

  test('服务已停止：状态与下一步分开说，未安装/无权限不冒充已停止', () async {
    final FakeUnlockServiceChannel channel = FakeUnlockServiceChannel();
    final UnlockServiceController controller = UnlockServiceController(channel: channel);
    addTearDown(controller.dispose);

    await controller.refresh();
    channel.emitState(running: false, available: false, reason: '远程解锁服务已停止', seq: 1);
    await settle();
    expect(controller.running, isFalse);
    expect(controller.unlockAvailable, isFalse);
    expect(controller.statusText, contains('已停止'));
    expect(controller.statusText, contains('启动'));

    await controller.refresh();
    channel.emitState(running: false, available: false, reason: '远程解锁服务未安装', seq: 2);
    await settle();
    expect(controller.statusText, contains('未安装'));

    await controller.refresh();
    channel.emitState(
      running: false,
      available: false,
      reason: '没有查询服务状态的权限（需要管理员重新授权）',
      seq: 3,
    );
    await settle();
    expect(controller.statusText, contains('管理员权限'));
  });

  test('set 不乐观置位：权限不足时以回包 SCM 真值为准并给 AccessDenied 分类提示', () async {
    final FakeUnlockServiceChannel channel = FakeUnlockServiceChannel();
    final UnlockServiceController controller = UnlockServiceController(channel: channel);
    addTearDown(controller.dispose);

    await controller.refresh();
    channel.emitState(running: false, available: false, reason: '远程解锁服务已停止', seq: 1);
    await settle();

    expect(await controller.setEnabled(true), isTrue);
    expect(channel.setTargets, <bool>[true]);
    expect(controller.pending, isTrue);
    expect(controller.running, isFalse, reason: '回包未到不许显示已启动');
    expect(controller.statusText, contains('正在请求启动被控端解锁服务'));

    channel.emitState(
      running: false,
      available: false,
      errorCode: nycdeskUnlockServiceErrFailed,
      reason: '需要管理员权限才能启动（安装时未授予该账户权限：以管理员重新运行一次 install-service.cmd 即可补上）',
      seq: 2,
    );
    await settle();
    expect(controller.pending, isFalse);
    expect(controller.running, isFalse, reason: '回包仍是 SCM 真值，不能乐观置位');
    expect(controller.unlockAvailable, isFalse);
    expect(controller.errorCode, nycdeskUnlockServiceErrFailed);
    expect(controller.warning, isTrue);
    expect(controller.message, contains('启动被控端解锁服务失败'));
    expect(controller.message, contains('权限不足（AccessDenied）'));
    expect(controller.message, contains('install-service.cmd'));
    expect(controller.canToggle, isTrue, reason: '失败后允许再点一次');
  });

  test('set 成功：停止服务后 running=false，提示已停止；启动但无会话时单独说明', () async {
    final FakeUnlockServiceChannel channel = FakeUnlockServiceChannel();
    final UnlockServiceController controller = UnlockServiceController(channel: channel);
    addTearDown(controller.dispose);

    await controller.refresh();
    channel.emitState(running: true, available: true, seq: 1);
    await settle();
    expect(await controller.setEnabled(false), isTrue);
    expect(controller.pending, isTrue);
    expect(controller.running, isTrue, reason: '回包未到不许显示已停止');
    channel.emitState(running: false, available: false, reason: '远程解锁服务已经停止', seq: 2);
    await settle();
    expect(controller.running, isFalse);
    expect(controller.message, '已停止被控端解锁服务');
    expect(controller.warning, isFalse);

    expect(await controller.setEnabled(true), isTrue);
    channel.emitState(
      running: true,
      available: false,
      reason: '远程解锁服务在运行，但当前没有交互会话（无人登录）',
      seq: 3,
    );
    await settle();
    expect(controller.running, isTrue);
    expect(controller.unlockAvailable, isFalse);
    expect(controller.message, contains('没有交互会话'));
    expect(controller.message, contains('仍不能远程解锁'));
  });

  test('按 seq 丢弃迟到/重复状态；新会话重置后 seq=1 仍被接受', () async {
    final FakeUnlockServiceChannel channel = FakeUnlockServiceChannel();
    final UnlockServiceController controller = UnlockServiceController(channel: channel);
    addTearDown(controller.dispose);

    await controller.refresh();
    channel.emitState(running: true, available: true, reason: '运行中', seq: 2);
    await settle();
    expect(controller.running, isTrue);

    channel.emitState(running: false, available: false, reason: '迟到的旧状态', seq: 1);
    await settle();
    expect(controller.running, isTrue, reason: '旧 seq 不许覆盖新状态');
    expect(controller.detail, '运行中');

    channel.emitState(running: false, available: false, reason: '重复回包', seq: 2);
    await settle();
    expect(controller.running, isTrue);
    expect(controller.detail, '运行中');

    channel.emitReset();
    await settle();
    expect(controller.haveState, isFalse);
    expect(controller.running, isFalse);
    expect(controller.detail, isEmpty);

    channel.emitState(running: true, available: false, reason: '新会话', seq: 1);
    await settle();
    expect(controller.haveState, isTrue);
    expect(controller.running, isTrue);
    expect(controller.unlockAvailable, isFalse);
  });

  test('老被控端不支持：状态与提示都写清需要更新', () async {
    final FakeUnlockServiceChannel channel = FakeUnlockServiceChannel();
    final UnlockServiceController controller = UnlockServiceController(channel: channel);
    addTearDown(controller.dispose);

    await controller.refresh();
    channel.emitState(
      running: false,
      available: false,
      errorCode: nycdeskUnlockServiceErrUnsupported,
      reason: 'peer too old',
      seq: 1,
    );
    await settle();
    expect(controller.errorCode, nycdeskUnlockServiceErrUnsupported);
    expect(controller.statusText, contains('不支持'));
    expect(controller.message, contains('不支持'));
    expect(controller.warning, isTrue);
  });

  test('超时复位 pending 并允许重试；busy 回包复位 pending', () async {
    final FakeUnlockServiceChannel channel = FakeUnlockServiceChannel();
    final UnlockServiceController controller = UnlockServiceController(
      channel: channel,
      pendingTimeout: const Duration(milliseconds: 20),
    );
    addTearDown(controller.dispose);

    expect(await controller.refresh(), isTrue);
    expect(controller.pending, isTrue);
    await Future<void>.delayed(const Duration(milliseconds: 40));
    expect(controller.pending, isFalse);
    expect(controller.message, contains('没有在超时前回应'));
    expect(controller.warning, isTrue);
    expect(await controller.refresh(), isTrue);
    expect(channel.getRequests, 2);

    final FakeUnlockServiceChannel busyChannel = FakeUnlockServiceChannel()
      ..requestResult = nycdeskErrBusy;
    final UnlockServiceController busy = UnlockServiceController(channel: busyChannel);
    addTearDown(busy.dispose);
    expect(await busy.refresh(), isFalse);
    expect(busy.pending, isFalse);
    expect(busy.message, contains('在途'));
  });

  test('不可用（会话未建立/老 DLL）与真值未知时拒绝发请求', () async {
    final FakeUnlockServiceChannel off = FakeUnlockServiceChannel(unlockServiceAvailable: false);
    final UnlockServiceController unavailable = UnlockServiceController(channel: off);
    addTearDown(unavailable.dispose);
    expect(unavailable.available, isFalse);
    expect(unavailable.canToggle, isFalse);
    expect(unavailable.statusText, contains('会话未建立'));
    expect(await unavailable.refresh(), isFalse);
    expect(await unavailable.setEnabled(true), isFalse);
    expect(off.getRequests, 0);
    expect(off.setTargets, isEmpty);

    final FakeUnlockServiceChannel channel = FakeUnlockServiceChannel();
    final UnlockServiceController unknown = UnlockServiceController(channel: channel);
    addTearDown(unknown.dispose);
    expect(await unknown.setEnabled(true), isFalse, reason: '真值未知时先查再改');
    expect(channel.setTargets, isEmpty);
    expect(await unknown.refresh(), isTrue);
    channel.emitState(running: false, available: false, seq: 1);
    await settle();
    expect(await unknown.setEnabled(false), isFalse, reason: '目标与当前相同不发请求');
    expect(channel.setTargets, isEmpty);
  });

  testWidgets('打开面板触发 get；面板文案写明被控端、与本机设置区分', (WidgetTester tester) async {
    final FakeUnlockServiceChannel channel = FakeUnlockServiceChannel();
    await pumpSessionShellPage(
      tester,
      session: sessionSummaryForTests(),
      unlockServiceChannel: channel,
      enterCapture: false,
      openDesktop: false,
    );
    await tester.pump();
    expect(channel.getRequests, 0, reason: '面板没开不查');

    await openSessionMore(tester);
    expect(channel.getRequests, 1, reason: '打开面板时查真值');
    expect(unlockKey('controlPanelUnlockServiceSwitch'), findsOneWidget);
    expect(unlockKey('controlPanelUnlockServiceNote'), findsOneWidget);
    expect(
      tester.widget<Text>(unlockKey('controlPanelUnlockServiceNote')).data,
      contains('不是本机设置'),
    );
    expect(
      tester.widget<Text>(unlockKey('controlPanelUnlockServiceStatus')).data,
      contains('正在查询被控端解锁服务'),
    );
    expect(
      tester.widget<Switch>(unlockKey('controlPanelUnlockServiceSwitch')).onChanged,
      isNull,
      reason: '真值未知时开关不可点',
    );

    channel.emitState(
      running: true,
      available: false,
      reason: '远程解锁服务在运行，但当前没有交互会话（无人登录）',
      seq: 1,
    );
    await tester.idle();
    await tester.pump();
    final String status =
        tester.widget<Text>(unlockKey('controlPanelUnlockServiceStatus')).data!;
    expect(status, contains('没有交互会话'));
    expect(status, contains('登录'));
    expect(
      tester.widget<Text>(unlockKey('controlPanelUnlockServiceDetail')).data,
      contains('无人登录'),
    );
    expect(
      tester.widget<Switch>(unlockKey('controlPanelUnlockServiceSwitch')).value,
      isTrue,
    );
    expect(
      tester.widget<Switch>(unlockKey('controlPanelUnlockServiceSwitch')).onChanged,
      isNotNull,
    );
  });

  testWidgets('点开关弹二次确认：取消不发 set，确认后发 set 且回包前不乐观置位',
      (WidgetTester tester) async {
    final FakeUnlockServiceChannel channel = FakeUnlockServiceChannel();
    await pumpSessionShellPage(
      tester,
      session: sessionSummaryForTests(),
      unlockServiceChannel: channel,
      enterCapture: false,
      openDesktop: false,
    );
    await tester.pump();
    await openSessionMore(tester);
    channel.emitState(running: true, available: true, seq: 1);
    await tester.idle();
    await tester.pump();

    await tester.tap(unlockKey('controlPanelUnlockServiceSwitch'));
    await tester.pump();
    expect(unlockKey('unlockServiceConfirmDialog'), findsOneWidget);
    expect(find.text('停止被控端解锁服务？'), findsOneWidget);
    expect(find.textContaining('不是本机设置'), findsWidgets);
    expect(channel.setTargets, isEmpty, reason: '确认之前不许发 set');

    await tester.tap(unlockKey('unlockServiceConfirmCancel'));
    await tester.pump();
    await tester.pump(const Duration(milliseconds: 300));
    expect(unlockKey('unlockServiceConfirmDialog'), findsNothing);
    expect(channel.setTargets, isEmpty);

    await tester.tap(unlockKey('controlPanelUnlockServiceSwitch'));
    await tester.pump();
    await tester.tap(unlockKey('unlockServiceConfirmOk'));
    await tester.pump();
    await tester.pump(const Duration(milliseconds: 300));
    expect(channel.setTargets, <bool>[false]);
    expect(
      tester.widget<Switch>(unlockKey('controlPanelUnlockServiceSwitch')).value,
      isTrue,
      reason: '回包未到不许显示已停止',
    );
    expect(
      tester.widget<Text>(unlockKey('controlPanelUnlockServiceStatus')).data,
      contains('正在请求停止被控端解锁服务'),
    );

    channel.emitState(running: false, available: false, reason: '远程解锁服务已经停止', seq: 2);
    await tester.idle();
    await tester.pump();
    expect(
      tester.widget<Switch>(unlockKey('controlPanelUnlockServiceSwitch')).value,
      isFalse,
    );
    expect(
      tester.widget<Text>(unlockKey('controlPanelUnlockServiceStatus')).data,
      contains('已停止'),
    );
    expect(
      tester.widget<Text>(unlockKey('controlPanelUnlockServiceMessage')).data,
      '已停止被控端解锁服务',
    );
  });

  testWidgets('set 失败（AccessDenied）：界面不乐观置位，显示分类提示', (WidgetTester tester) async {
    final FakeUnlockServiceChannel channel = FakeUnlockServiceChannel();
    await pumpSessionShellPage(
      tester,
      session: sessionSummaryForTests(),
      unlockServiceChannel: channel,
      enterCapture: false,
      openDesktop: false,
    );
    await tester.pump();
    await openSessionMore(tester);
    channel.emitState(running: false, available: false, reason: '远程解锁服务已停止', seq: 1);
    await tester.idle();
    await tester.pump();

    await tester.tap(unlockKey('controlPanelUnlockServiceSwitch'));
    await tester.pump();
    expect(find.text('启动被控端解锁服务？'), findsOneWidget);
    await tester.tap(unlockKey('unlockServiceConfirmOk'));
    await tester.pump();
    await tester.pump(const Duration(milliseconds: 300));
    expect(channel.setTargets, <bool>[true]);
    expect(
      tester.widget<Switch>(unlockKey('controlPanelUnlockServiceSwitch')).value,
      isFalse,
      reason: '回包前不置位',
    );

    channel.emitState(
      running: false,
      available: false,
      errorCode: nycdeskUnlockServiceErrFailed,
      reason: '需要管理员权限才能启动（安装时未授予该账户权限：以管理员重新运行一次 install-service.cmd 即可补上）',
      seq: 2,
    );
    await tester.idle();
    await tester.pump();
    expect(
      tester.widget<Switch>(unlockKey('controlPanelUnlockServiceSwitch')).value,
      isFalse,
      reason: '失败时以回包 SCM 真值为准',
    );
    final String message =
        tester.widget<Text>(unlockKey('controlPanelUnlockServiceMessage')).data!;
    expect(message, contains('权限不足（AccessDenied）'));
    expect(message, contains('install-service.cmd'));
  });

  testWidgets('刷新按钮重新查真值', (WidgetTester tester) async {
    final FakeUnlockServiceChannel channel = FakeUnlockServiceChannel();
    await pumpSessionShellPage(
      tester,
      session: sessionSummaryForTests(),
      unlockServiceChannel: channel,
      enterCapture: false,
      openDesktop: false,
    );
    await tester.pump();
    await openSessionMore(tester);
    expect(channel.getRequests, 1);
    channel.emitState(running: true, available: true, seq: 1);
    await tester.idle();
    await tester.pump();
    await tester.tap(unlockKey('controlPanelUnlockServiceRefresh'));
    await tester.pump();
    expect(channel.getRequests, 2);
    channel.emitState(running: true, available: true, seq: 2);
    await tester.idle();
    await tester.pump();
  });

  testWidgets('老 DLL 没有解锁服务通道：不显示入口', (WidgetTester tester) async {
    await pumpSessionShellPage(
      tester,
      session: sessionSummaryForTests(),
      enterCapture: false,
      openDesktop: false,
    );
    await tester.pump();
    await openSessionMore(tester);
    expect(unlockKey('controlPanelUnlockServiceSwitch'), findsNothing);
    expect(unlockKey('controlPanelUnlockServiceStatus'), findsNothing);
  });
}
