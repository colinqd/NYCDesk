// 设置页「启动与远程服务」：值实查、开关落到实处、无权限要说清。
//
// 这些用例用假命令行（真的 reg/schtasks/ctl 会改这台机器的登录与服务状态），
// 但断言的文案与判据必须和真机一致：用户看到的就是这些字。

import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/controlled/autostart.dart';
import 'package:nycdesk_desktop_ui/src/settings/settings_page.dart';
import 'package:nycdesk_desktop_ui/src/settings/unlock_service_control.dart';

import 'support/fake_commands.dart';

Future<void> pumpSettings(
  WidgetTester tester, {
  AutostartController? autostart,
  UnlockServiceControl? unlockService,
}) async {
  tester.view.devicePixelRatio = 1.0;
  tester.view.physicalSize = const Size(1200, 2400);
  addTearDown(tester.view.reset);
  await tester.pumpWidget(MaterialApp(
    home: Scaffold(
      body: SettingsPage(
        autostart: autostart,
        unlockService: unlockService,
      ),
    ),
  ));
  await tester.pumpAndSettle();
}

void main() {
  testWidgets('两格都不接线时不渲染这一节（widget 测试的默认路径）', (WidgetTester tester) async {
    await pumpSettings(tester);
    expect(find.byKey(const Key('settingsStartupSection')), findsNothing);
  });

  testWidgets('未开启 → 副标题为「未开启」，打开后写 Run 键并变「已开启」',
      (WidgetTester tester) async {
    final FakeCommandRunner commands = autostartRunner();
    await pumpSettings(
      tester,
      autostart: AutostartController(
        commands: commands,
        executablePath: r'C:\app\nycdesk_desktop_ui.exe',
        isWindows: true,
      ),
    );

    expect(find.textContaining('未开启'), findsWidgets);
    // 设置页多了「画面质量」分区后这一节更靠下：先滚到可见再点（断言不变）。
    final Finder autostartSwitch = find.byKey(const Key('settingsAutostartSwitch'));
    await tester.scrollUntilVisible(autostartSwitch, 200, scrollable: find.byType(Scrollable).first);
    await tester.tap(autostartSwitch);
    await tester.pumpAndSettle();

    expect(
      commands.calls.any((call) => call.arguments.contains('add')),
      isTrue,
      reason: '开关必须真的写 Run 键，而不是只改界面',
    );
    expect(find.textContaining('用户级登录自启'), findsWidgets);
  });

  testWidgets('计划任务在管时开关禁用（避免登录起两份进程）', (WidgetTester tester) async {
    await pumpSettings(
      tester,
      autostart: AutostartController(
        commands: autostartRunner(taskExists: true),
        executablePath: r'C:\app\nycdesk_desktop_ui.exe',
        isWindows: true,
      ),
    );
    final SwitchListTile tile =
        tester.widget<SwitchListTile>(find.byKey(const Key('settingsAutostartSwitch')));
    expect(tile.onChanged, isNull);
    expect(tile.value, isTrue);
    expect(find.textContaining('计划任务'), findsWidgets);
  });

  testWidgets('服务未安装 → 显示「不可用（未安装）」且开关禁用', (WidgetTester tester) async {
    await pumpSettings(
      tester,
      unlockService: UnlockServiceControl(
        ctlPath: r'C:\app\unlock_service\nycdesk_unlock_ctl.exe',
        isWindows: true,
        commands: queuedRunner(<CtlResponse>[
          (
            args: <String>['status', '--json'],
            code: 3,
            output: '{"service":"unreachable","running":false,"available":false,'
                '"reason":"服务未安装"}'
          ),
        ]),
      ),
    );

    expect(find.textContaining('不可用（未安装）'), findsWidgets);
    final SwitchListTile tile =
        tester.widget<SwitchListTile>(find.byKey(const Key('settingsUnlockServiceSwitch')));
    expect(tile.onChanged, isNull);
  });

  testWidgets('服务运行中 → 开关为开；关掉时真的调 service off', (WidgetTester tester) async {
    final FakeCommandRunner commands =
        queuedRunner(<CtlResponse>[
      (
        args: <String>['status', '--json'],
        code: 0,
        output: '{"service":"running","running":true,"available":true,"reason":"正在运行"}'
      ),
      (
        args: <String>['service', 'off', '--json'],
        code: 0,
        output: '{"service":"unreachable","running":false,"available":true,"reason":"已停止"}'
      ),
    ]);
    await pumpSettings(
      tester,
      unlockService: UnlockServiceControl(
        ctlPath: r'C:\app\unlock_service\nycdesk_unlock_ctl.exe',
        isWindows: true,
        commands: commands,
      ),
    );

    final SwitchListTile before =
        tester.widget<SwitchListTile>(find.byKey(const Key('settingsUnlockServiceSwitch')));
    expect(before.value, isTrue);

    // 设置页加了「画面质量」分区后这一项在折叠区更下面了：先滚到可见再点，
    // 断言本身没变（还是在问"开关是否真的调了 SCM"）。
    final Finder unlockSwitch = find.byKey(const Key('settingsUnlockServiceSwitch'));
    await tester.scrollUntilVisible(unlockSwitch, 200, scrollable: find.byType(Scrollable).first);
    await tester.tap(unlockSwitch);
    await tester.pumpAndSettle();

    expect(
      commands.calls.any((call) => call.arguments.contains('off')),
      isTrue,
      reason: '开关必须真的调 SCM 启停（经 ctl），不是只改本地偏好',
    );
    final SwitchListTile after =
        tester.widget<SwitchListTile>(find.byKey(const Key('settingsUnlockServiceSwitch')));
    expect(after.value, isFalse);
  });

  testWidgets('没有权限 → 明说「需要管理员」并给一次性重新授权入口', (WidgetTester tester) async {
    await pumpSettings(
      tester,
      unlockService: UnlockServiceControl(
        ctlPath: r'C:\app\unlock_service\nycdesk_unlock_ctl.exe',
        isWindows: true,
        commands: queuedRunner(<CtlResponse>[
          (
            args: <String>['status', '--json'],
            code: 4,
            output: '{"service":"unreachable","running":false,"available":true,'
                '"reason":"安装时未授予该账户权限"}'
          ),
          (
            args: <String>['service', 'on', '--json'],
            code: 4,
            output: '{"service":"unreachable","running":false,"available":true,'
                '"reason":"安装时未授予该账户权限：以管理员重新运行一次 install-service.cmd 即可补上"}'
          ),
        ]),
      ),
    );

    // 状态 4 下开关是禁用的，直接断言提示与入口都在（不去点一个禁用控件）。
    expect(find.textContaining('需要管理员权限'), findsWidgets);
    expect(find.byKey(const Key('settingsUnlockServiceElevate')), findsOneWidget);
  });
}
