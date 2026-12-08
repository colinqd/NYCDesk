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
      final Map<String, Object?>? parsed =
          parseUnlockJson('log line\n${runningJson()}\ntrailing');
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
          (args: <String>['status', '--json'], code: 3, output: stoppedJson(available: false)),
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
            output: '{"service":"unreachable","running":false,"available":true,'
                '"reason":"无查询权限：安装时未授予该账户权限"}'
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
      final FakeCommandRunner commands =
          queuedRunner(<CtlResponse>[
        (args: <String>['service', 'on', '--json'], code: 0, output: runningJson()),
      ]);
      final UnlockServiceControl control =
          UnlockServiceControl(ctlPath: kCtl, isWindows: true, commands: commands);

      final UnlockServiceResult result = await control.start();
      expect(result.ok, isTrue);
      expect(result.status.state, UnlockServiceState.running);
      expect(commands.calls.single.arguments, <String>['service', 'on', '--json']);
    });

    test('service off 回 4：不假装成功，给出「需要管理员」与一次性授权入口', () async {
      final FakeCommandRunner commands =
          queuedRunner(<CtlResponse>[
        (
          args: <String>['service', 'off', '--json'],
          code: 4,
          output: '{"service":"running","running":true,"available":true,'
              '"reason":"安装时未授予该账户权限：以管理员重新运行一次 install-service.cmd 即可补上"}'
        ),
      ]);
      final UnlockServiceControl control =
          UnlockServiceControl(ctlPath: kCtl, isWindows: true, commands: commands);

      final UnlockServiceResult result = await control.stop();
      expect(result.ok, isFalse);
      expect(result.needsAdmin, isTrue);
      expect(result.message, contains('install-service.cmd'));
      // 服务仍在跑：界面不该把开关显示成"关掉了"。
      expect(result.status.running, isTrue);
    });

    test('没有安装脚本时，提权入口如实说"找不到脚本"而不是静默失败', () async {
      final Directory dir = tempDirForTest('nycd-unlock-');
      final String ctl = '${dir.path}${Platform.pathSeparator}nycdesk_unlock_ctl.exe';
      File(ctl).writeAsStringSync('');

      final UnlockServiceControl control = UnlockServiceControl(
        ctlPath: ctl,
        isWindows: true,
        commands: queuedRunner(<CtlResponse>[]),
      );
      expect(control.installScriptPath, isNull);
      final String? error = await control.elevateAndGrant();
      expect(error, contains('install-service.cmd'));
    });
  });

  group('ctl 路径解析', () {
    test('Windows：环境变量优先，其次同目录，再是 unlock_service 子目录与上一级', () {
      final List<String> candidates = unlockCtlCandidates(
        appDirectory: r'C:\pkg\desktop',
        environment: <String, String>{'NYCDESK_UNLOCK_CTL_EXE': r'D:\dev\ctl.exe'},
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
        environment: const <String, String>{'ProgramFiles': r'C:\Program Files'},
        isWindows: true,
      );
      expect(
        windows,
        contains(r'C:\Program Files\NYCDesk\unlock\nycdesk_unlock_ctl.exe'),
      );
      final List<String> linux = unlockCtlCandidates(
        appDirectory: '/opt/nycdesk/app',
        environment: const <String, String>{'ProgramFiles': r'C:\Program Files'},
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
          exists: (String path) => path.endsWith(r'unlock_service\nycdesk_unlock_ctl.exe'),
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
}
