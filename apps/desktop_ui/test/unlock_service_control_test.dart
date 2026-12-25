// 远程解锁服务：ctl JSON 契约、状态映射、以及"无能权限要说清"。
//
// 契约来自 NYCD-61（`nycdesk_unlock_ctl.exe status --json` / `service on|off --json`）：
//   {"service":"running","running":true,"available":true,"reason":"..."}
//   退出码 0 在跑 / 3 未运行或未安装 / 4 无权限 / 5 其它失败。
//
// 全部用假命令行：真的启停会动本机服务，测试不许有这种副作用。

import 'dart:io';

import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/settings/unlock_service_control.dart';

import 'support/fake_commands.dart';

import 'support/fixtures.dart';

const String kCtl = r'C:\NYCDesk\unlock_service\nycdesk_unlock_ctl.exe';

String runningJson({String? reason}) =>
    '{"service":"running","running":true,"available":true,'
    '"reason":"${reason ?? '远程解锁服务正在运行'}"}';

String stoppedJson({bool available = true}) =>
    '{"service":"unreachable","running":false,"available":$available,'
    '"reason":"远程解锁服务未运行"}';

void main() {
  group('解析 ctl 的 JSON', () {
    test('取第一行 JSON（前后有别的行也不影响）', () {
      final Map<String, Object?>? parsed = parseUnlockJson(
        'log line\n${runningJson()}\ntrailing',
      );
      expect(parsed?['running'], isTrue);
      expect(parsed?['available'], isTrue);
    });

    test('不是 JSON / 空输出 → null（不猜状态）', () {
      expect(parseUnlockJson(''), isNull);
      expect(parseUnlockJson('ERROR: something'), isNull);
      expect(parseUnlockJson('{oops'), isNull);
    });
  });

  group('状态映射', () {
    test('退出码 0 + running=true → 运行中，可控', () async {
      final UnlockServiceControl control = UnlockServiceControl(
        ctlPath: kCtl,
        isWindows: true,
        commands: queuedRunner(<CtlResponse>[
          (args: <String>['status', '--json'], code: 0, output: runningJson()),
        ]),
      );
      final UnlockServiceStatus status = await control.query();
      expect(status.state, UnlockServiceState.running);
      expect(status.manageable, isTrue);
      expect(status.label, '运行中');
    });

    test('退出码 3 + available=true → 已安装未启动（可以开）', () async {
      final UnlockServiceControl control = UnlockServiceControl(
        ctlPath: kCtl,
        isWindows: true,
        commands: queuedRunner(<CtlResponse>[
          (args: <String>['status', '--json'], code: 3, output: stoppedJson()),
        ]),
      );
      final UnlockServiceStatus status = await control.query();
      expect(status.state, UnlockServiceState.stopped);
      expect(status.manageable, isTrue);
    });

    test('退出码 3 + available=false → 未安装（界面必须说"不可用"，不是"未启动"）', () async {
      final UnlockServiceControl control = UnlockServiceControl(
        ctlPath: kCtl,
        isWindows: true,
        commands: queuedRunner(<CtlResponse>[
          (
            args: <String>['status', '--json'],
            code: 3,
            output: stoppedJson(available: false),
          ),
        ]),
      );
      final UnlockServiceStatus status = await control.query();
      expect(status.state, UnlockServiceState.notInstalled);
      expect(status.manageable, isFalse);
      expect(status.label, contains('不可用'));
    });

    test('退出码 4 → 需要管理员，并把 ctl 的 reason 原样带给界面', () async {
      final UnlockServiceControl control = UnlockServiceControl(
        ctlPath: kCtl,
        isWindows: true,
        commands: queuedRunner(<CtlResponse>[
          (
            args: <String>['status', '--json'],
            code: 4,
            output:
                '{"service":"unreachable","running":false,"available":true,'
                '"reason":"无查询权限：安装时未授予该账户权限"}',
          ),
        ]),
      );
      final UnlockServiceStatus status = await control.query();
      expect(status.state, UnlockServiceState.inaccessible);
      expect(status.reason, contains('未授予'));
      expect(status.label, contains('需要管理员权限'));
    });

    test('找不到 ctl（code=-1）→ 状态未知并点名 ctl，不是"服务未安装"', () async {
      final UnlockServiceControl control = UnlockServiceControl(
        ctlPath: kCtl,
        isWindows: true,
        commands: queuedRunner(<CtlResponse>[]),
      );
      final UnlockServiceStatus status = await control.query();
      expect(status.state, UnlockServiceState.unknown);
      expect(status.reason, contains('ctl'));
    });
  });

  group('启停', () {
    test('service on：成功时再报动作之后的实查值', () async {
      final FakeCommandRunner commands = queuedRunner(<CtlResponse>[
        (
          args: <String>['service', 'on', '--json'],
          code: 0,
          output: runningJson(),
        ),
      ]);
      final UnlockServiceControl control = UnlockServiceControl(
        ctlPath: kCtl,
        isWindows: true,
        commands: commands,
      );

      final UnlockServiceResult result = await control.start();
      expect(result.ok, isTrue);
      expect(result.status.state, UnlockServiceState.running);
      expect(commands.calls.single.arguments, <String>[
        'service',
        'on',
        '--json',
      ]);
    });

    test('service off 回 4：不假装成功，给出「需要管理员」与一次性授权入口', () async {
      final FakeCommandRunner commands = queuedRunner(<CtlResponse>[
        (
          args: <String>['service', 'off', '--json'],
          code: 4,
          output:
              '{"service":"running","running":true,"available":true,'
              '"reason":"安装时未授予该账户权限：以管理员重新运行一次 install-service.cmd 即可补上"}',
        ),
      ]);
      final UnlockServiceControl control = UnlockServiceControl(
        ctlPath: kCtl,
        isWindows: true,
        commands: commands,
      );

      final UnlockServiceResult result = await control.stop();
      expect(result.ok, isFalse);
      expect(result.needsAdmin, isTrue);
      expect(result.message, contains('install-service.cmd'));
      // 服务仍在跑：界面不该把开关显示成"关掉了"。
      expect(result.status.running, isTrue);
    });

    test('没有安装脚本时，提权入口如实说"找不到脚本"而不是静默失败', () async {
      final Directory dir = tempDirForTest('nycd-unlock-');
      final String ctl =
          '${dir.path}${Platform.pathSeparator}nycdesk_unlock_ctl.exe';
      File(ctl).writeAsStringSync('');

      final UnlockServiceControl control = UnlockServiceControl(
        ctlPath: ctl,
        isWindows: true,
        commands: queuedRunner(<CtlResponse>[]),
      );
      expect(control.installScriptPath, isNull);
      final UnlockInstallResult result = await control.install();
      expect(result.outcome, UnlockInstallOutcome.scriptMissing);
      expect(result.message, contains('install-service.cmd'));
    });
  });

  group('ctl 路径解析', () {
    test('Windows：环境变量优先，其次同目录，再是 unlock_service 子目录与上一级', () {
      final List<String> candidates = unlockCtlCandidates(
        appDirectory: r'C:\pkg\desktop',
        environment: <String, String>{
          'NYCDESK_UNLOCK_CTL_EXE': r'D:\dev\ctl.exe',
        },
        isWindows: true,
      );
      expect(candidates, <String>[
        r'D:\dev\ctl.exe',
        r'C:\pkg\desktop\nycdesk_unlock_ctl.exe',
        r'C:\pkg\desktop\unlock_service\nycdesk_unlock_ctl.exe',
        r'C:\pkg\nycdesk_unlock_ctl.exe',
        r'C:\pkg\unlock_service\nycdesk_unlock_ctl.exe',
      ]);
    });

    test('Linux：无扩展名，unlock_service 子目录与系统目录都在候选里', () {
      final List<String> candidates = unlockCtlCandidates(
        appDirectory: '/opt/nycdesk/app',
        environment: const <String, String>{},
        isWindows: false,
      );
      expect(candidates, <String>[
        '/opt/nycdesk/app/nycdesk_unlock_ctl',
        '/opt/nycdesk/app/unlock_service/nycdesk_unlock_ctl',
        '/usr/local/bin/nycdesk_unlock_ctl',
        '/usr/bin/nycdesk_unlock_ctl',
        '/opt/nycdesk/bin/nycdesk_unlock_ctl',
      ]);
    });

    test('管理员安装目录（Program Files）只在 Windows 上追加', () {
      // 安装器把 ctl 放进 <ProgramFiles>\NYCDesk\unlock，桌面端不在那个目录里；
      // 少了这条候选，装好服务之后设置页照样报「找不到 ctl」。
      final List<String> windows = unlockCtlCandidates(
        appDirectory: r'C:\pkg\desktop',
        environment: const <String, String>{
          'ProgramFiles': r'C:\Program Files',
        },
        isWindows: true,
      );
      expect(
        windows,
        contains(r'C:\Program Files\NYCDesk\unlock\nycdesk_unlock_ctl.exe'),
      );
      final List<String> linux = unlockCtlCandidates(
        appDirectory: '/opt/nycdesk/app',
        environment: const <String, String>{
          'ProgramFiles': r'C:\Program Files',
        },
        isWindows: false,
      );
      expect(linux.where((String path) => path.contains(r'\')), isEmpty);
      expect(linux.every((String path) => path.startsWith('/')), isTrue);
    });

    test('只返回真实存在的那个；都不存在返回 null（两个平台各自断言）', () {
      expect(
        resolveUnlockCtl(
          appDirectory: r'C:\pkg\desktop',
          environment: const <String, String>{},
          isWindows: true,
          exists:
              (String path) =>
                  path.endsWith(r'unlock_service\nycdesk_unlock_ctl.exe'),
        ),
        r'C:\pkg\desktop\unlock_service\nycdesk_unlock_ctl.exe',
      );
      expect(
        resolveUnlockCtl(
          appDirectory: '/opt/nycdesk/app',
          environment: const <String, String>{},
          isWindows: false,
          exists: (String path) => path == '/usr/local/bin/nycdesk_unlock_ctl',
          isExecutable: (_) => true,
        ),
        '/usr/local/bin/nycdesk_unlock_ctl',
      );
      expect(
        resolveUnlockCtl(
          appDirectory: r'C:\pkg\desktop',
          environment: const <String, String>{},
          isWindows: true,
          exists: (_) => false,
        ),
        isNull,
      );
      expect(
        resolveUnlockCtl(
          appDirectory: '/opt/nycdesk/app',
          environment: const <String, String>{},
          isWindows: false,
          exists: (_) => false,
        ),
        isNull,
      );
    });

    test('Linux：存在但没有可执行位的不算（Process.start 只会给 EACCES）', () {
      expect(
        resolveUnlockCtl(
          appDirectory: '/opt/nycdesk/app',
          environment: const <String, String>{},
          isWindows: false,
          exists: (_) => true,
          isExecutable: (_) => false,
        ),
        isNull,
      );
    });
  });

  group('安装（UAC）的确定状态', () {
    ({UnlockServiceControl control, FakeCommandRunner commands}) withScript(
      List<CtlResponse> responses,
    ) {
      final Directory dir = tempDirForTest('nycd-unlock-install-');
      final String ctl =
          '${dir.path}${Platform.pathSeparator}nycdesk_unlock_ctl.exe';
      File(ctl).writeAsStringSync('');
      File(
        '${dir.path}${Platform.pathSeparator}install-service.cmd',
      ).writeAsStringSync('@echo off\r\n');
      final FakeCommandRunner commands = queuedRunner(responses);
      return (
        control: UnlockServiceControl(
          ctlPath: ctl,
          isWindows: true,
          commands: commands,
        ),
        commands: commands,
      );
    }

    test('UAC 被拒（1223）：给确定状态与重试入口，不伪装成"安装失败"', () async {
      final (:control, :commands) = withScript(<CtlResponse>[
        (
          args: <String>[],
          code: 1223,
          output:
              'NYCDESK_UAC_CODE=1223\r\nThe operation was canceled by the user.\r\n',
        ),
      ]);

      final UnlockInstallResult result = await control.install();

      expect(result.outcome, UnlockInstallOutcome.cancelled);
      expect(result.ok, isFalse);
      expect(result.retryable, isTrue);
      expect(result.message, contains('UAC'));
      expect(result.message, contains('重新安装'));
      expect(commands.calls.single.executable, 'powershell');
      // 取消之后不能去查状态：服务还是没装，查了也只是多一条噪音。
      expect(commands.calls.length, 1);
    });

    test('安装成功：提权脚本退出 0 之后再实查 SCM，状态是 running', () async {
      final (:control, :commands) = withScript(<CtlResponse>[
        (args: <String>[], code: 0, output: ''),
        (args: <String>['status', '--json'], code: 0, output: runningJson()),
      ]);

      final UnlockInstallResult result = await control.install();

      expect(result.outcome, UnlockInstallOutcome.installed);
      expect(result.ok, isTrue);
      expect(result.status?.state, UnlockServiceState.running);
      expect(commands.calls.length, 2);
      expect(commands.calls.first.arguments, contains('-Command'));
    });

    test('安装脚本失败：保留退出码与最后一行输出', () async {
      final (:control, :commands) = withScript(<CtlResponse>[
        (
          args: <String>[],
          code: 5,
          output: 'sc sdset failed: access denied\r\n',
        ),
      ]);

      final UnlockInstallResult result = await control.install();

      expect(result.outcome, UnlockInstallOutcome.failed);
      expect(result.message, contains('退出码 5'));
      expect(result.message, contains('access denied'));
    });

    test('脚本退出 0 但服务仍不可用：不报「已安装」', () async {
      final (:control, :commands) = withScript(<CtlResponse>[
        (args: <String>[], code: 0, output: ''),
        (
          args: <String>['status', '--json'],
          code: 3,
          output:
              '{"service":"absent","running":false,"available":false,"reason":"服务不存在"}',
        ),
      ]);

      final UnlockInstallResult result = await control.install();

      expect(result.outcome, UnlockInstallOutcome.failed);
      expect(result.status?.state, UnlockServiceState.notInstalled);
      expect(result.message, contains('仍不可用'));
    });
  });

  group('自动解锁（功能 2）', () {
    test('状态三个维度分开：关 / 待学习 / 已学习（服务未运行）', () async {
      final UnlockServiceControl off = unlockControlWith(<CtlResponse>[
        (
          args: <String>['auto-unlock', 'status', '--json'],
          code: 0,
          output:
              '{"enabled":false,"learned":false,"available":true,'
              '"reason":"自动解锁已关闭"}',
        ),
      ]);
      final AutoUnlockStatus offStatus = await off.queryAutoUnlock();
      expect(offStatus.enabled, isFalse);
      expect(offStatus.label, '已关闭');
      expect(offStatus.hint, isEmpty);

      final UnlockServiceControl waiting = unlockControlWith(<CtlResponse>[
        (
          args: <String>['auto-unlock', 'status', '--json'],
          code: 0,
          output:
              '{"enabled":true,"learned":false,"available":true,'
              '"reason":"自动解锁已开启（待学习）"}',
        ),
      ]);
      final AutoUnlockStatus waitingStatus = await waiting.queryAutoUnlock();
      expect(waitingStatus.label, '待学习');
      expect(waitingStatus.hint, contains('下一次用主控端手动解锁成功后'));

      final UnlockServiceControl learned = unlockControlWith(<CtlResponse>[
        (
          args: <String>['auto-unlock', 'status', '--json'],
          code: 0,
          output:
              '{"enabled":true,"learned":true,"available":false,'
              '"reason":"自动解锁已开启（已学习）"}',
        ),
      ]);
      final AutoUnlockStatus learnedStatus = await learned.queryAutoUnlock();
      expect(learnedStatus.label, '已学习（服务未运行）');
      expect(learnedStatus.hint, contains('接受远程解锁请求'));
    });

    test('打开：真的调 auto-unlock on，并把回包当新状态', () async {
      final FakeCommandRunner commands = queuedRunner(<CtlResponse>[
        (
          args: <String>['auto-unlock', 'on', '--json'],
          code: 0,
          output:
              '{"enabled":true,"learned":false,"available":true,'
              '"reason":"自动解锁已开启（待学习）"}',
        ),
      ]);
      final UnlockServiceControl control = UnlockServiceControl(
        ctlPath: kCtl,
        isWindows: true,
        commands: commands,
      );
      final AutoUnlockResult result = await control.setAutoUnlock(true);
      expect(result.ok, isTrue);
      expect(result.status.enabled, isTrue);
      expect(result.status.learned, isFalse);
      expect(commands.flat, contains('auto-unlock'));
      expect(commands.flat, contains('on'));
    });

    test('旧 ctl 不认识 auto-unlock：说「重新安装组件」而不是「保存失败」', () async {
      final UnlockServiceControl control = unlockControlWith(<CtlResponse>[
        (
          args: <String>['auto-unlock', 'on', '--json'],
          code: 2,
          output: '用法：nycdesk_unlock_ctl.exe ...',
        ),
      ]);
      final AutoUnlockResult result = await control.setAutoUnlock(true);
      expect(result.ok, isFalse);
      expect(result.status.enabled, isFalse);
      expect(result.message, contains('重新安装解锁服务'));
    });

    test('stale：状态词与下一步动作都来自宿主的连续失败事实', () async {
      final UnlockServiceControl stale = unlockControlWith(<CtlResponse>[
        (
          args: <String>['auto-unlock', 'status', '--json'],
          code: 0,
          output:
              '{"enabled":true,"learned":true,"available":true,"stale":true,'
              '"reason":"自动解锁已开启（已学习）"}',
        ),
      ]);
      final AutoUnlockStatus status = await stale.queryAutoUnlock();
      expect(status.stale, isTrue);
      expect(status.label, '已学习（口令可能已过期）');
      // 提示必须同时含「清除」与「重新学习」：少任何一步，用户都会卡在半路。
      expect(status.hint, contains('清除已学密码'));
      expect(status.hint, contains('重新学习'));
    });

    test('清除已学密码：真的调 auto-unlock forget，并把回包当新状态', () async {
      final FakeCommandRunner commands = queuedRunner(<CtlResponse>[
        (
          args: <String>['auto-unlock', 'forget', '--json'],
          code: 0,
          output:
              '{"enabled":false,"learned":false,"available":true,"stale":false,'
              '"reason":"已清除已学密码（下次手动解锁成功后重新学习）"}',
        ),
      ]);
      final UnlockServiceControl control = UnlockServiceControl(
        ctlPath: kCtl,
        isWindows: true,
        commands: commands,
      );
      final AutoUnlockResult result = await control.forgetAutoUnlock();
      expect(result.ok, isTrue);
      expect(result.status.learned, isFalse);
      expect(result.status.label, '已关闭');
      expect(commands.flat, contains('forget'));
    });

    test('清除失败：非零退出 + 回包仍是盘上的真实状态（不许变成「已关闭」）', () async {
      // ctl 删失败时会回一行「盘上此刻的真状态」：learned 仍是 true。界面若把它当新状态，
      // 就会显示已关闭并把清除入口藏起来，而旧密文还在盘上、每次锁屏撞一次账户锁定。
      final UnlockServiceControl control = unlockControlWith(<CtlResponse>[
        (
          args: <String>['auto-unlock', 'forget', '--json'],
          code: 5,
          output:
              '{"enabled":true,"learned":true,"available":true,"stale":true,'
              '"reason":"删除自动解锁凭据失败（win32=5）"}',
        ),
      ]);
      final AutoUnlockResult result = await control.forgetAutoUnlock();
      expect(result.ok, isFalse);
      expect(result.status.learned, isTrue);
      expect(result.message, contains('删除自动解锁凭据失败'));
    });

    test('旧 ctl 不认识 auto-unlock forget：说「重新安装组件」', () async {
      final UnlockServiceControl control = unlockControlWith(<CtlResponse>[
        (
          args: <String>['auto-unlock', 'forget', '--json'],
          code: 2,
          output: '用法：nycdesk_unlock_ctl.exe ...',
        ),
      ]);
      final AutoUnlockResult result = await control.forgetAutoUnlock();
      expect(result.ok, isFalse);
      expect(result.message, contains('重新安装解锁服务'));
    });

    test('Linux 上没有自动解锁：如实说平台不支持，不假装已关闭', () async {
      final UnlockServiceControl control = UnlockServiceControl(
        ctlPath: '/usr/bin/nycdesk_unlock_ctl',
        isWindows: false,
        commands: queuedRunner(<CtlResponse>[]),
      );
      final AutoUnlockStatus status = await control.queryAutoUnlock();
      expect(status.available, isFalse);
      expect(status.reason, contains('仅 Windows'));
    });
  });
}
