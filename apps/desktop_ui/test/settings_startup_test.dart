// 设置页「远程解锁服务」：值实查、开关落到实处、无权限要说清。
//
// 这些用例用假命令行（真的 ctl 会改这台机器的服务状态），
// 但断言的文案与判据必须和真机一致：用户看到的就是这些字。
//
// 「启动」小节（开机自启 + 启动后最小化）在 NYCD-189 整段删除：自启由安装脚本注册的
// 计划任务 / Run 键负责，界面不再提供开关（`AutostartController` 仍由托盘那一侧引用）。

import 'dart:io';

import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/settings/unlock_service_control.dart';

import 'support/expect_keys.dart';
import 'support/fake_commands.dart';
import 'support/fixtures.dart';
import 'support/settings_page_harness.dart';

Future<void> pumpSettings(
  WidgetTester tester, {
  UnlockServiceControl? unlockService,
}) => pumpSettingsPage(tester, unlockService: unlockService);

void main() {
  testWidgets('「启动」小节已删：旧 key 全部 findsNothing，同组其余仍在', (
    WidgetTester tester,
  ) async {
    await pumpSettings(tester);
    expectNoKey('settingsStartupSection');
    expectNoKey('settingsStartupUnavailable');
    expectNoKey('settingsAutostartSwitch');
    expect(find.text('登录时自动启动'), findsNothing);
    // 删的是这一小节，不是整张通用卡：安全与身份、远程解锁都还在。
    expectKey('settingsManifestPathField');
    expectKey('settingsUnlockUnavailable');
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
        args: <String>['service', 'off', '--json'],
        code: 0,
        output:
            '{"service":"unreachable","running":false,"available":true,"reason":"已停止"}',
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
            args: <String>[],
            code: 1223,
            output:
                'NYCDESK_UAC_CODE=1223\r\nThe operation was canceled by the user.\r\n',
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
}
