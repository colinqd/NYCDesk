// 设置页「启动」卡（用户 2026-12-18）：开机自启 + 监听自启。
//
// 这一节在 NYCD-189 曾被整段删除（当时判定"自启归安装脚本管"），2026-12-18 用户要求加回来，
// 并追加一条：**不生效要能看得出来**。所以这里的断言都盯着"开关位置由查询结果决定"，
// 而不是"点完就地乐观翻个身"。
//
// 下面其余用例是「远程解锁服务」那一节：值实查、开关落到实处、无权限要说清。

import 'dart:io';

import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/controlled/autostart.dart';
import 'package:nycdesk_desktop_ui/src/settings/desktop_settings.dart';
import 'package:nycdesk_desktop_ui/src/settings/unlock_service_control.dart';

import 'support/expect_keys.dart';
import 'support/fake_commands.dart';
import 'support/fake_settings_store.dart';
import 'support/fixtures.dart';
import 'support/settings_page_harness.dart';

/// 自启命令行里那个"可执行文件"：测试给固定值，别读本机真实路径（换机器就变）。
const String testExe = r'C:\app\NYCDesk\nycdesk_desktop_ui.exe';

AutostartController autostartWith(FakeCommandRunner commands) =>
    AutostartController(commands: commands, executablePath: testExe, isWindows: true);

Future<void> pumpSettings(
  WidgetTester tester, {
  UnlockServiceControl? unlockService,
  AutostartController? autostart,
  SettingsStore? settingsStore,
  ValueChanged<DesktopSettings>? onSettingsChanged,
}) => pumpSettingsPage(
  tester,
  unlockService: unlockService,
  autostart: autostart,
  settingsStore: settingsStore,
  onSettingsChanged: onSettingsChanged,
);

void main() {
  testWidgets('开机自启：开关位置来自注册表查询，开/关都真的落到 Run 键', (WidgetTester tester) async {
    final FakeCommandRunner commands = autostartRunner();
    final FakeSettingsStore store = FakeSettingsStore();
    await pumpSettings(tester, autostart: autostartWith(commands), settingsStore: store);

    expectKey('settingsStartupCard');
    expectKey('settingsAutostartSwitch');
    // 查询结果先到：未写入时开关必须是关的，副标题写清"未开启"。
    expect(find.text('未开启：登录后不会自动运行本程序'), findsOneWidget);
    expect(tester.widget<SwitchListTile>(find.byKey(const Key('settingsAutostartSwitch'))).value, isFalse);

    await tapVisible(tester, 'settingsAutostartSwitch');
    // 真写注册表：命令行带 --autostart（与安装脚本注册的那一条同一个口径）。
    expect(commands.flat, contains(autostartCommandLine(testExe)));
    expect(commands.flat, contains(kAutostartRunValueName));
    expect(
      tester.widget<SwitchListTile>(find.byKey(const Key('settingsAutostartSwitch'))).value,
      isTrue,
      reason: '开关位置只能是查询结果：查回 Run 键在，才允许显示"开"',
    );
    expect(find.textContaining('用户级登录自启'), findsWidgets);
    expectKey('settingsAutostartDetail');

    await tapVisible(tester, 'settingsAutostartSwitch');
    expect(commands.flat, contains('delete'));
    expect(
      tester.widget<SwitchListTile>(find.byKey(const Key('settingsAutostartSwitch'))).value,
      isFalse,
    );
  });

  testWidgets('计划任务在管：开关禁用，并说明要求管理员而不是假装能关', (WidgetTester tester) async {
    await pumpSettings(
      tester,
      autostart: autostartWith(autostartRunner(taskExists: true)),
      settingsStore: FakeSettingsStore(),
    );

    final SwitchListTile tile = tester.widget<SwitchListTile>(
      find.byKey(const Key('settingsAutostartSwitch')),
    );
    expect(tile.value, isTrue);
    expect(tile.onChanged, isNull, reason: '计划任务是最权威的那份，这里不给开关');
    expectKey('settingsAutostartManagedByTask');
    expect(find.textContaining('需要管理员权限'), findsOneWidget);
  });

  testWidgets('写不进去（注册表被拒）→ 明说没生效，开关留在未开启', (WidgetTester tester) async {
    // add 永远失败、query 永远查不到值：这正是"点了没落地"的样子。
    final FakeCommandRunner commands = FakeCommandRunner((String executable, List<String> arguments) =>
        (code: 1, output: 'ERROR: 拒绝访问。'));
    await pumpSettings(tester, autostart: autostartWith(commands), settingsStore: FakeSettingsStore());

    await tapVisible(tester, 'settingsAutostartSwitch');
    expectKey('settingsAutostartNotice');
    expect(find.textContaining('没能写入自启项'), findsOneWidget);
    expect(
      tester.widget<SwitchListTile>(find.byKey(const Key('settingsAutostartSwitch'))).value,
      isFalse,
    );
  });

  testWidgets('监听自启：默认关；打开写盘，方式默认信令，切直连也落盘', (WidgetTester tester) async {
    final FakeSettingsStore store = FakeSettingsStore();
    await pumpSettings(tester, settingsStore: store);

    expectKey('settingsAutoListenSwitch');
    expect(
      tester.widget<SwitchListTile>(find.byKey(const Key('settingsAutoListenSwitch'))).value,
      isFalse,
      reason: '默认关：启动就监听是个安全决定，不能由默认值替用户做',
    );
    // 关着的时候不显示方式选择器：一个看不到效果的选择器只会让人以为已经开了。
    expectNoKey('settingsAutoListenMode');

    await tapVisible(tester, 'settingsAutoListenSwitch');
    expect(store.savedSettings?.autoListen, isTrue);
    expect(
      store.savedSettings?.autoListenMode.name,
      'signaling',
      reason: '用户 2026-12-18：默认自启信令服务器模式',
    );
    expectKey('settingsAutoListenMode');
    expectKey('settingsAutoListenMode_signaling');

    await tapVisible(tester, 'settingsAutoListenMode_direct');
    expect(store.savedSettings?.autoListenMode.name, 'direct');
    expect(store.savedSettings?.autoListen, isTrue, reason: '改方式不许把开关关掉');
  });

  testWidgets('没有自启能力（非 Windows）：如实说明，不留一个假开关', (WidgetTester tester) async {
    await pumpSettings(tester, settingsStore: FakeSettingsStore());

    expectNoKey('settingsAutostartSwitch');
    expectKey('settingsStartupUnavailable');
    // 「监听自启」与平台无关，仍然在。
    expectKey('settingsAutoListenSwitch');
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
            output:
                '{"service":"unreachable","running":false,"available":false,'
                '"reason":"服务未安装"}',
          ),
          (
            args: <String>['auto-unlock', 'status', '--json'],
            code: 0,
            output:
                '{"enabled":false,"learned":false,"available":true,'
                '"reason":"自动解锁已关闭"}',
          ),
        ]),
      ),
    );

    expect(find.textContaining('不可用（未安装）'), findsWidgets);
    final SwitchListTile tile = tester.widget<SwitchListTile>(
      find.byKey(const Key('settingsUnlockServiceSwitch')),
    );
    expect(tile.onChanged, isNull);
  });

  testWidgets('服务运行中 → 开关为开；关掉时真的调 service off', (WidgetTester tester) async {
    final FakeCommandRunner commands = queuedRunner(<CtlResponse>[
      (
        args: <String>['status', '--json'],
        code: 0,
        output:
            '{"service":"running","running":true,"available":true,"reason":"正在运行"}',
      ),
      (
        args: <String>['auto-unlock', 'status', '--json'],
        code: 0,
        output:
            '{"enabled":false,"learned":false,"available":true,'
            '"reason":"自动解锁已关闭"}',
      ),
      (
        args: <String>['service', 'off', '--json'],
        code: 0,
        output:
            '{"service":"unreachable","running":false,"available":true,"reason":"已停止"}',
      ),
      (
        args: <String>['auto-unlock', 'status', '--json'],
        code: 0,
        output:
            '{"enabled":false,"learned":false,"available":false,'
            '"reason":"自动解锁已关闭"}',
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

    final SwitchListTile before = tester.widget<SwitchListTile>(
      find.byKey(const Key('settingsUnlockServiceSwitch')),
    );
    expect(before.value, isTrue);

    // 设置页加了「画面质量」分区后这一项在折叠区更下面了：先滚到可见再点，
    // 断言本身没变（还是在问"开关是否真的调了 SCM"）。
    final Finder unlockSwitch = find.byKey(
      const Key('settingsUnlockServiceSwitch'),
    );
    await tester.scrollUntilVisible(
      unlockSwitch,
      200,
      scrollable: find.byType(Scrollable).first,
    );
    await tester.tap(unlockSwitch);
    await tester.pumpAndSettle();

    expect(
      commands.calls.any((call) => call.arguments.contains('off')),
      isTrue,
      reason: '开关必须真的调 SCM 启停（经 ctl），不是只改本地偏好',
    );
    final SwitchListTile after = tester.widget<SwitchListTile>(
      find.byKey(const Key('settingsUnlockServiceSwitch')),
    );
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
            output:
                '{"service":"unreachable","running":false,"available":true,'
                '"reason":"安装时未授予该账户权限"}',
          ),
          (
            args: <String>['auto-unlock', 'status', '--json'],
            code: 0,
            output:
                '{"enabled":false,"learned":false,"available":true,'
                '"reason":"自动解锁已关闭"}',
          ),
          (
            args: <String>['service', 'on', '--json'],
            code: 4,
            output:
                '{"service":"unreachable","running":false,"available":true,'
                '"reason":"安装时未授予该账户权限：以管理员重新运行一次 install-service.cmd 即可补上"}',
          ),
        ]),
      ),
    );

    // 状态 4 下开关是禁用的，直接断言提示与入口都在（不去点一个禁用控件）。
    expect(find.textContaining('需要管理员权限'), findsWidgets);
    expectKey('settingsUnlockServiceElevate');
  });

  testWidgets('UAC 被拒 → 说清是「取消」并原地保留重试入口', (WidgetTester tester) async {
    final Directory dir = tempDirForTest('nycd-unlock-widget-');
    final String ctl =
        '${dir.path}${Platform.pathSeparator}nycdesk_unlock_ctl.exe';
    File(ctl).writeAsStringSync('');
    File(
      '${dir.path}${Platform.pathSeparator}install-service.cmd',
    ).writeAsStringSync('@echo off\r\n');

    await pumpSettings(
      tester,
      unlockService: UnlockServiceControl(
        ctlPath: ctl,
        isWindows: true,
        commands: queuedRunner(<CtlResponse>[
          (
            args: <String>['status', '--json'],
            code: 3,
            output:
                '{"service":"absent","running":false,"available":false,"reason":"服务未安装"}',
          ),
          (
            args: <String>['auto-unlock', 'status', '--json'],
            code: 0,
            output:
                '{"enabled":false,"learned":false,"available":true,'
                '"reason":"自动解锁已关闭"}',
          ),
          (
            args: <String>[],
            code: 1223,
            output:
                'NYCDESK_UAC_CODE=1223\r\nThe operation was canceled by the user.\r\n',
          ),
          (
            args: <String>['auto-unlock', 'status', '--json'],
            code: 0,
            output:
                '{"enabled":false,"learned":false,"available":false,'
                '"reason":"自动解锁已关闭"}',
          ),
        ]),
      ),
    );

    final Finder install = find.byKey(
      const Key('settingsUnlockServiceElevate'),
    );
    await tester.scrollUntilVisible(
      install,
      200,
      scrollable: find.byType(Scrollable).first,
    );
    expect(find.text('安装远程解锁服务'), findsOneWidget);
    await tester.tap(install);
    await tester.pumpAndSettle();

    // 「取消」不是「失败」：用户要知道自己点了「否」，而且按钮还在原地可重试。
    expect(find.textContaining('UAC'), findsWidgets);
    expect(find.textContaining('服务没有安装'), findsWidgets);
    expect(find.text('重新安装'), findsOneWidget);
    expectKey('settingsUnlockServiceElevate');
  });

  testWidgets('自动解锁默认关闭：状态行如实写「已关闭」，且不出现密码框', (WidgetTester tester) async {
    await pumpSettings(
      tester,
      unlockService: UnlockServiceControl(
        ctlPath: r'C:\app\unlock_service\nycdesk_unlock_ctl.exe',
        isWindows: true,
        commands: queuedRunner(<CtlResponse>[
          (
            args: <String>['status', '--json'],
            code: 0,
            output:
                '{"service":"running","running":true,"available":true,"reason":"正在运行"}',
          ),
          (
            args: <String>['auto-unlock', 'status', '--json'],
            code: 0,
            output:
                '{"enabled":false,"learned":false,"available":true,'
                '"reason":"自动解锁已关闭"}',
          ),
        ]),
      ),
    );

    final SwitchListTile tile = tester.widget<SwitchListTile>(
      find.byKey(const Key('settingsAutoUnlockSwitch')),
    );
    expect(tile.value, isFalse);
    expect(find.textContaining('状态：已关闭'), findsOneWidget);
    // 设置页没有密码框：口令只能由宿主在第一次成功的远程解锁时学走。
    expect(find.textContaining('下一次用主控端手动解锁成功后'), findsNothing);
  });

  testWidgets('打开自动解锁 = 待学习；关掉时真的调 auto-unlock off', (WidgetTester tester) async {
    final FakeCommandRunner commands = queuedRunner(<CtlResponse>[
      (
        args: <String>['status', '--json'],
        code: 0,
        output:
            '{"service":"running","running":true,"available":true,"reason":"正在运行"}',
      ),
      (
        args: <String>['auto-unlock', 'status', '--json'],
        code: 0,
        output:
            '{"enabled":false,"learned":false,"available":true,'
            '"reason":"自动解锁已关闭"}',
      ),
      (
        args: <String>['auto-unlock', 'on', '--json'],
        code: 0,
        output:
            '{"enabled":true,"learned":false,"available":true,'
            '"reason":"自动解锁已开启（待学习）"}',
      ),
      (
        args: <String>['auto-unlock', 'off', '--json'],
        code: 0,
        output:
            '{"enabled":false,"learned":true,"available":true,'
            '"reason":"自动解锁已关闭"}',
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

    final Finder autoSwitch = find.byKey(const Key('settingsAutoUnlockSwitch'));
    await tester.scrollUntilVisible(
      autoSwitch,
      200,
      scrollable: find.byType(Scrollable).first,
    );
    await tester.tap(autoSwitch);
    await tester.pumpAndSettle();
    expect(
      commands.calls.any((call) => call.arguments.contains('on')),
      isTrue,
      reason: '打开必须经 ctl 落到凭据文件，不是只改本地偏好',
    );
    expect(find.textContaining('状态：待学习'), findsOneWidget);
    // 待学习时要把「下一步做什么」写出来：手动解锁一次。
    expect(find.textContaining('下一次用主控端手动解锁成功后'), findsOneWidget);

    await tester.tap(autoSwitch);
    await tester.pumpAndSettle();
    expect(commands.calls.any((call) => call.arguments.contains('off')), isTrue);
    // 关掉之后「已学习」的密文仍在（重开不要求重学）：状态词只说已关闭。
    expect(find.textContaining('状态：已关闭'), findsOneWidget);
  });

  testWidgets('已学密码可能过期：状态行与「清除已学密码」入口都必须出现', (WidgetTester tester) async {
    await pumpSettings(
      tester,
      unlockService: UnlockServiceControl(
        ctlPath: r'C:\app\unlock_service\nycdesk_unlock_ctl.exe',
        isWindows: true,
        commands: queuedRunner(<CtlResponse>[
          (
            args: <String>['status', '--json'],
            code: 0,
            output:
                '{"service":"running","running":true,"available":true,"reason":"正在运行"}',
          ),
          (
            args: <String>['auto-unlock', 'status', '--json'],
            code: 0,
            output:
                '{"enabled":true,"learned":true,"available":true,"stale":true,'
                '"reason":"自动解锁已开启（已学习）"}',
          ),
        ]),
      ),
    );

    final Finder forget = find.byKey(const Key('settingsAutoUnlockForget'));
    await tester.scrollUntilVisible(
      forget,
      200,
      scrollable: find.byType(Scrollable).first,
    );
    // stale 是「连续失败用满」的唯一信号：状态行与入口缺一个，用户就只能等账户被锁。
    expect(find.textContaining('状态：已学习（口令可能已过期）'), findsOneWidget);
    expect(find.textContaining('点下面的'), findsOneWidget);
    expect(forget, findsOneWidget);
  });

  testWidgets('清除失败：错误说明出现，状态与按钮都不许被改成「已清除」', (WidgetTester tester) async {
    await pumpSettings(
      tester,
      unlockService: UnlockServiceControl(
        ctlPath: r'C:\app\unlock_service\nycdesk_unlock_ctl.exe',
        isWindows: true,
        commands: queuedRunner(<CtlResponse>[
          (
            args: <String>['status', '--json'],
            code: 0,
            output:
                '{"service":"running","running":true,"available":true,"reason":"正在运行"}',
          ),
          (
            args: <String>['auto-unlock', 'status', '--json'],
            code: 0,
            output:
                '{"enabled":true,"learned":true,"available":true,"stale":true,'
                '"reason":"自动解锁已开启（已学习）"}',
          ),
          (
            args: <String>['auto-unlock', 'forget', '--json'],
            code: 5,
            output:
                '{"enabled":true,"learned":true,"available":true,"stale":true,'
                '"reason":"删除自动解锁凭据失败（win32=5）"}',
          ),
        ]),
      ),
    );

    final Finder forget = find.byKey(const Key('settingsAutoUnlockForget'));
    await tester.scrollUntilVisible(
      forget,
      200,
      scrollable: find.byType(Scrollable).first,
    );
    await tester.tap(forget);
    await tester.pumpAndSettle();
    await tester.tap(find.byKey(const Key('settingsAutoUnlockForgetConfirm')));
    await tester.pumpAndSettle();

    // 失败要写清原因，且状态行仍说「已学习（口令可能已过期）」、按钮仍在原位 ——
    // 把按钮藏掉等于把用户唯一的清除入口拿走了，而旧密文还在盘上。
    expect(find.byKey(const Key('settingsAutoUnlockMessage')), findsOneWidget);
    expect(find.textContaining('已学习'), findsWidgets);
    expect(forget, findsOneWidget);
  });

  testWidgets('还没学到口令时没有「清除已学密码」：没有东西可清', (WidgetTester tester) async {
    await pumpSettings(
      tester,
      unlockService: UnlockServiceControl(
        ctlPath: r'C:\app\unlock_service\nycdesk_unlock_ctl.exe',
        isWindows: true,
        commands: queuedRunner(<CtlResponse>[
          (
            args: <String>['status', '--json'],
            code: 0,
            output:
                '{"service":"running","running":true,"available":true,"reason":"正在运行"}',
          ),
          (
            args: <String>['auto-unlock', 'status', '--json'],
            code: 0,
            output:
                '{"enabled":true,"learned":false,"available":true,'
                '"reason":"自动解锁已开启（待学习）"}',
          ),
        ]),
      ),
    );

    await tester.scrollUntilVisible(
      find.byKey(const Key('settingsAutoUnlockSwitch')),
      200,
      scrollable: find.byType(Scrollable).first,
    );
    expect(find.byKey(const Key('settingsAutoUnlockForget')), findsNothing);
  });
}
