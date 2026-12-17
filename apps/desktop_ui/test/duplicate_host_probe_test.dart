import 'dart:io';

import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/controlled/controlled_host.dart';
import 'package:nycdesk_desktop_ui/src/controlled/controlled_session_controller.dart';
import 'package:nycdesk_desktop_ui/src/controlled/duplicate_host_probe.dart';

import 'support/controlled_fakes.dart';

void main() {
  group('进程盘点', () {
    test('Windows：解析 PID|创建时间|镜像|父 PID|命令行', () async {
      final List<RunningHostProcess> found = await findRunningHostProcesses(
        isWindows: true,
        run: (String exe, List<String> args) async => ProcessResult(
          0,
          0,
          r'4102|133456789012345678|C:\app\nycdesk_host.exe|900|'
              r'C:\app\nycdesk_host.exe --serve --listen 0.0.0.0:7812' '\r\n',
          '',
        ),
      );
      expect(found.single.pid, 4102);
      expect(found.single.startFileTime, 133456789012345678);
      expect(found.single.exePath, r'C:\app\nycdesk_host.exe');
      expect(found.single.parentPid, 900);
      expect(found.single.commandLine, contains('--serve'));
      expect(found.single.usesDefaultIdentity, isTrue);
    });

    test('Linux：解析 ps 的 PID|父 PID|命令行，创建时间与镜像来自 /proc', () async {
      final List<RunningHostProcess> found = await findRunningHostProcesses(
        isWindows: false,
        run: (String exe, List<String> args) async {
          expect(exe, 'ps');
          expect(args, <String>['-eo', 'pid=,ppid=,args=']);
          return ProcessResult(
            0,
            0,
            '  4102   900 /opt/nycdesk/bin/nycdesk_host --serve --listen 0.0.0.0:7812\n'
                '    77     1 /usr/bin/bash -lc make\n',
            '',
          );
        },
        startTicks: (int pid) => pid == 4102 ? 987654321 : 0,
        executablePath: (int pid) => pid == 4102
            ? '/opt/nycdesk/bin/nycdesk_host'
            : '/usr/bin/bash',
      );
      expect(found.single.pid, 4102);
      // 与宿主写进锁记录的是同一个量：/proc/<pid>/stat 的 starttime（不是 FILETIME）。
      expect(found.single.startFileTime, 987654321);
      expect(found.single.exePath, '/opt/nycdesk/bin/nycdesk_host');
      expect(found.single.parentPid, 900);
      expect(found.single.commandLine, contains('--serve'));
      expect(found.single.usesDefaultIdentity, isTrue);
      // Linux 上 FILETIME 换算是错的：宁可空着，也不要显示 1970。
      expect(found.single.startedAt, isNull);
    });

    test('没有宿主时是空表（两个平台）', () async {
      final List<RunningHostProcess> windowsEmpty = await findRunningHostProcesses(
        isWindows: true,
        run: (String exe, List<String> args) async => ProcessResult(0, 0, '', ''),
      );
      expect(windowsEmpty, isEmpty);

      final List<RunningHostProcess> linuxEmpty = await findRunningHostProcesses(
        isWindows: false,
        run: (String exe, List<String> args) async =>
            ProcessResult(0, 0, '    1     0 /sbin/init\n', ''),
        startTicks: (int pid) => 1,
        executablePath: (int pid) => '/sbin/init',
      );
      expect(linuxEmpty, isEmpty);
    });

    test('盘点命令失败 / 不存在 → 空表，不抛（两个平台）', () async {
      Future<ProcessResult> failing(String exe, List<String> args) async =>
          throw ProcessException(exe, args);
      expect(
        await findRunningHostProcesses(isWindows: true, run: failing),
        isEmpty,
      );
      expect(
        await findRunningHostProcesses(isWindows: false, run: failing),
        isEmpty,
      );
    });

    test('别人的宿主不算冲突：--echo-only、自带 --identity-dir、--profile test 都跟本机身份无关', () {
      expect(hostCommandUsesDefaultIdentity('nycdesk_host.exe --serve --listen 0.0.0.0:7812'), isTrue);
      expect(hostCommandUsesDefaultIdentity('nycdesk_host.exe --echo-only --video'), isFalse);
      expect(
        hostCommandUsesDefaultIdentity(r'nycdesk_host.exe --identity-dir C:\tmp\id-a --serve'),
        isFalse,
      );
      expect(
        hostCommandUsesDefaultIdentity('nycdesk_host.exe --profile test --listen 127.0.0.1:25591'),
        isFalse,
      );
    });
  });

  group('实例记录', () {
    test('键值行解析出全部身份字段；schema/pid/档位不对一律不认', () {
      final HostInstanceRecord? record = parseHostInstanceRecord(
        'schema=1\nprofile=prod\npid=4321\nstart_time=133456789012345678\n'
        'scope_key=abcdef0123456789\nexe=C:\\pkg\\nycdesk_host.exe\nexe_size=12345678\n'
        'exe_mtime=1764500000123\nport=7812\nargs_sha256=${'a' * 64}\n',
      );
      expect(record, isNotNull);
      expect(record!.pid, 4321);
      expect(record.startFileTime, 133456789012345678);
      expect(record.exePath, r'C:\pkg\nycdesk_host.exe');
      expect(record.port, 7812);
      // 没有 parent_pid 这一行的旧记录：解析成 0（"没有生命周期绑定"），不是解析失败。
      expect(record.parentPid, 0);
      expect(record.hasParentBinding, isFalse);

      expect(parseHostInstanceRecord('schema=2\nprofile=prod\npid=1\n'), isNull);
      expect(parseHostInstanceRecord('schema=1\nprofile=camera\npid=1\n'), isNull);
      expect(parseHostInstanceRecord('schema=1\nprofile=prod\n'), isNull);
      expect(parseHostInstanceRecord(''), isNull);
    });

    test('parent_pid 读得出来；没有这一位时是"无绑定"而不是损坏', () {
      final HostInstanceRecord? bound = parseHostInstanceRecord(
        'schema=1\nprofile=prod\npid=4321\nparent_pid=9876\nport=7812\n',
      );
      expect(bound?.parentPid, 9876);
      expect(bound?.hasParentBinding, isTrue);
      final HostInstanceRecord? manual = parseHostInstanceRecord(
        'schema=1\nprofile=prod\npid=4321\nport=7812\n',
      );
      expect(manual?.hasParentBinding, isFalse);
    });

    test('CRLF 也认（Windows 上手写/替换过文件的常见形态）', () {
      final HostInstanceRecord? record = parseHostInstanceRecord(
        'schema=1\r\nprofile=test\r\npid=7\r\nport=25591\r\n',
      );
      expect(record?.isTest, isTrue);
    });
  });

  group('分类', () {
    late Directory directory;
    late File exe;
    late FileStat stat;
    late HostLaunchDescriptor descriptor;

    setUp(() {
      directory = Directory.systemTemp.createTempSync('nycdesk_probe_');
      exe = File('${directory.path}${Platform.pathSeparator}nycdesk_host.exe')
        ..writeAsBytesSync(List<int>.filled(4096, 7));
      stat = exe.statSync();
      descriptor = HostLaunchDescriptor(
        executable: exe.path,
        arguments: <String>['--serve', '--listen', '0.0.0.0:7812'],
      );
    });

    tearDown(() {
      directory.deleteSync(recursive: true);
    });

    HostInstanceRecord recordFor({
      int pid = 10,
      String profile = 'prod',
      int port = 7812,
      String? argsDigest,
      int? mtime,
      int parentPid = 0,
    }) =>
        HostInstanceRecord(
          pid: pid,
          startFileTime: 99,
          profile: profile,
          scopeKey: 'abc',
          exePath: exe.path,
          exeSize: stat.size,
          exeMtimeMs: mtime ?? stat.modified.millisecondsSinceEpoch,
          port: port,
          argsSha256: argsDigest ?? descriptor.argumentsDigest,
          parentPid: parentPid,
        );

    RunningHostProcess processFor({
      int pid = 10,
      String commandLine = 'nycdesk_host.exe --serve',
      int parentPid = 0,
    }) =>
        RunningHostProcess(
          pid: pid,
          startFileTime: 99,
          commandLine: commandLine,
          parentPid: parentPid,
        );

    test('本版本、同配置 → adoptable（不新起）', () {
      final HostInstanceSurvey survey = classifyHostInstances(
        HostInstanceSources(processes: <RunningHostProcess>[processFor()], records: <HostInstanceRecord>[recordFor()]),
        expected: descriptor,
        expectedStat: stat,
      );
      expect(survey.adoptable?.pid, 10);
      expect(survey.blocking, isEmpty);
    });

    test('参数或二进制不同 → blocking(mismatched)，不能接管', () {
      final HostInstanceSurvey survey = classifyHostInstances(
        HostInstanceSources(
          processes: <RunningHostProcess>[processFor()],
          records: <HostInstanceRecord>[recordFor(argsDigest: 'f' * 64)],
        ),
        expected: descriptor,
        expectedStat: stat,
      );
      expect(survey.adoptable, isNull);
      expect(survey.blocking.single.kind, HostConflictKind.mismatched);
    });

    test('端口未知（listen 0）→ 不可接管', () {
      final HostInstanceSurvey survey = classifyHostInstances(
        HostInstanceSources(
          processes: <RunningHostProcess>[processFor()],
          records: <HostInstanceRecord>[recordFor(port: 0)],
        ),
        expected: descriptor,
        expectedStat: stat,
      );
      expect(survey.adoptable, isNull);
      expect(survey.blocking, isNotEmpty);
    });

    test('没有记录但占着默认身份（旧版本/别的测试台残留）→ blocking(unmanaged)', () {
      final HostInstanceSurvey survey = classifyHostInstances(
        HostInstanceSources(
          processes: <RunningHostProcess>[
            processFor(commandLine: 'nycdesk_host.exe --video --duration-ms 320000'),
          ],
          records: <HostInstanceRecord>[],
        ),
        expected: descriptor,
        expectedStat: stat,
      );
      expect(survey.blocking.single.kind, HostConflictKind.unmanaged);
      expect(survey.blocking.single.pid, 10);
    });

    test('测试档位只提示、不阻止（身份隔离生效）', () {
      final HostInstanceSurvey survey = classifyHostInstances(
        HostInstanceSources(
          processes: <RunningHostProcess>[
            processFor(commandLine: 'nycdesk_host.exe --profile test --listen 127.0.0.1:25591'),
          ],
          records: <HostInstanceRecord>[recordFor(profile: 'test', port: 25591)],
        ),
        expected: descriptor,
        expectedStat: stat,
      );
      expect(survey.notices.single.kind, HostConflictKind.testProcess);
      expect(survey.blocking, isEmpty);
      expect(survey.adoptable, isNull);
    });

    test('记录在、进程没了 → stale（下一个宿主接管，不需要用户动作）', () {
      final HostInstanceSurvey survey = classifyHostInstances(
        HostInstanceSources(
          processes: <RunningHostProcess>[],
          records: <HostInstanceRecord>[recordFor()],
        ),
        expected: descriptor,
        expectedStat: stat,
      );
      expect(survey.stale.single.pid, 10);
      expect(survey.blocking, isEmpty);
    });

    test('PID 被复用（创建时间对不上）→ 当成 stale，绝不按 PID 认进程', () {
      final HostInstanceSurvey survey = classifyHostInstances(
        HostInstanceSources(
          processes: <RunningHostProcess>[
            RunningHostProcess(
              pid: 10,
              startFileTime: 133400000000000000,
              commandLine: 'other.exe',
            ),
          ],
          records: <HostInstanceRecord>[recordFor()],
        ),
        expected: descriptor,
        expectedStat: stat,
      );
      expect(survey.stale.single.pid, 10);
      expect(survey.adoptable, isNull);
    });
    test('主人还活着 → 照旧可接管（同版本同配置）', () {
      final HostInstanceSurvey survey = classifyHostInstances(
        HostInstanceSources(
          processes: <RunningHostProcess>[processFor(parentPid: 900)],
          records: <HostInstanceRecord>[recordFor(parentPid: 900)],
          liveProcessIds: <int>{10, 900},
        ),
        expected: descriptor,
        expectedStat: stat,
      );
      expect(survey.adoptable?.pid, 10);
      expect(survey.blocking, isEmpty);
    });

    test('主人没了 → orphan，即使参数一模一样也不静默接管', () {
      final HostInstanceSurvey survey = classifyHostInstances(
        HostInstanceSources(
          processes: <RunningHostProcess>[processFor(parentPid: 900)],
          records: <HostInstanceRecord>[recordFor(parentPid: 900)],
          liveProcessIds: <int>{10},
        ),
        expected: descriptor,
        expectedStat: stat,
      );
      expect(survey.adoptable, isNull, reason: '没人管的宿主不该被当成"我自己起的那一个"');
      expect(survey.blocking.single.kind, HostConflictKind.orphan);
      expect(survey.blocking.single.pid, 10);
    });

    test('记录里没有绑定、父进程也说不出来 → orphan', () {
      final HostInstanceSurvey survey = classifyHostInstances(
        HostInstanceSources(
          processes: <RunningHostProcess>[processFor()],
          records: <HostInstanceRecord>[recordFor()],
          liveProcessIds: <int>{10},
        ),
        expected: descriptor,
        expectedStat: stat,
      );
      expect(survey.blocking.single.kind, HostConflictKind.orphan);
    });

    test('没有记录的宿主：主人活着算 unmanaged，主人没了算 orphan', () {
      HostInstanceSurvey classify(int owner, Set<int> live) => classifyHostInstances(
            HostInstanceSources(
              processes: <RunningHostProcess>[processFor(parentPid: owner)],
              records: const <HostInstanceRecord>[],
              liveProcessIds: live,
            ),
            expected: descriptor,
            expectedStat: stat,
          );
      expect(classify(900, <int>{10, 900}).blocking.single.kind, HostConflictKind.unmanaged);
      expect(classify(900, <int>{10}).blocking.single.kind, HostConflictKind.orphan);
      expect(classify(0, <int>{10}).blocking.single.kind, HostConflictKind.orphan);
    });

    test('没查过主人（null）就不断言孤儿：宁可漏判，不要指向健康宿主的「停止它」', () {
      final HostInstanceSurvey survey = classifyHostInstances(
        HostInstanceSources(
          processes: <RunningHostProcess>[processFor(parentPid: 900)],
          records: <HostInstanceRecord>[recordFor(parentPid: 900)],
        ),
        expected: descriptor,
        expectedStat: stat,
      );
      expect(survey.adoptable?.pid, 10);
      expect(survey.blocking, isEmpty);
    });
  });

  group('控制器的三级处置', () {
    test('同版本同配置且正在服务：点允许先给接管提示，确认后才停掉它并按自己的参数重起', () async {
      final FakeLauncher launcher = FakeLauncher();
      final FakeHostInstanceService hostInstances = FakeHostInstanceService(
        surveyResult: HostInstanceSurvey(adoptable: runningHostConflict(port: 52001)),
      );
      final ControlledSessionController controller = ControlledSessionController(
        hostInstances: hostInstances,
        launcher: launcher,
        fixedPairCode: () => '246810',
        adoptedProbeInterval: null,
        externalWatchInterval: null,
      );
      addTearDown(controller.dispose);

      await controller.allow();

      // 2026-12-11 用户裁决：不许静默抢占，也不许静默失败——先问一句。
      expect(controller.takeoverPending, isTrue);
      expect(controller.takeoverPromptText, contains('端口 52001'));
      expect(controller.takeoverPromptText, contains('PID 4242'));
      expect(launcher.started, isEmpty, reason: '提示期间一个进程都不许起');
      expect(hostInstances.stopped, isEmpty, reason: '提示期间一个进程都不许停');

      await controller.confirmTakeover();

      expect(hostInstances.stopped.single.$1, 4242, reason: '接管＝停掉它');
      expect(launcher.started.length, 1, reason: '再用自己的参数起一个');
      expect(launcher.codes.single, '246810', reason: '配对码沿用设置');
      expect(controller.phase, ControlledPhase.starting);
    });

    test('有挡路宿主：自动停掉并起自己那份（用户 2026-12-15：只需要一个，不再问）', () async {
      final FakeLauncher launcher = FakeLauncher();
      final FakeHostInstanceService hostInstances = FakeHostInstanceService(
        surveyResult: const HostInstanceSurvey(
          blocking: <HostInstanceConflict>[
            HostInstanceConflict(kind: HostConflictKind.mismatched, pid: 4242),
          ],
        ),
      );
      final ControlledSessionController controller = ControlledSessionController(
        hostInstances: hostInstances,
        launcher: launcher,
        fixedPairCode: () => '246810',
      );
      addTearDown(controller.dispose);

      await controller.allow();

      // 用户 2026-12-15 明令「只需要一个」：发现非本次拉起的实例直接停掉再起自己那份，
      // 不再让用户在「停止并重新启动 / 取消」之间做选择（conflict 相位只留给停不掉的死路）。
      expect(hostInstances.stopped.single.$1, 4242);
      expect(controller.conflicts, isEmpty, reason: '能自动处理的不该留在冲突列表里');
      expect(controller.failureMessage, isNull, reason: '可处理的事不该显示成失败');
      expect(launcher.codes.single, '246810');
      expect(controller.phase, ControlledPhase.starting);
    });

    test('无主宿主同样自动替换：停掉后起自己那份', () async {
      final FakeLauncher launcher = FakeLauncher();
      final FakeHostInstanceService hostInstances = FakeHostInstanceService(
        surveyResult: const HostInstanceSurvey(
          blocking: <HostInstanceConflict>[
            HostInstanceConflict(kind: HostConflictKind.unmanaged, pid: 4242),
          ],
        ),
      );
      final ControlledSessionController controller = ControlledSessionController(
        hostInstances: hostInstances,
        launcher: launcher,
        fixedPairCode: () => '246810',
      );
      addTearDown(controller.dispose);

      await controller.allow();
      expect(hostInstances.stopped.single.$1, 4242);
      expect(launcher.codes.single, '246810');
      expect(controller.phase, ControlledPhase.starting);

      // resolveConflict 保留给「停不掉」的路径（见下一条），自动替换成功后不该再需要它。
      expect(controller.conflicts, isEmpty);
    });

    test('停不掉旧的：如实报失败（这一条才是红字该出现的地方）', () async {
      final FakeLauncher launcher = FakeLauncher();
      final FakeHostInstanceService hostInstances = FakeHostInstanceService(
        surveyResult: const HostInstanceSurvey(
          blocking: <HostInstanceConflict>[
            HostInstanceConflict(kind: HostConflictKind.unmanaged, pid: 4242),
          ],
        ),
        stopResult: false,
      );
      final ControlledSessionController controller = ControlledSessionController(
        hostInstances: hostInstances,
        launcher: launcher,
        fixedPairCode: () => '246810',
      );
      addTearDown(controller.dispose);

      await controller.allow();
      await controller.resolveConflict();

      expect(controller.phase, ControlledPhase.failed);
      expect(controller.failureMessage, contains('4242'));
      expect(launcher.started, isEmpty);
    });

    test('测试进程只提示：照常启动，一键停止后提示消失', () async {
      final FakeLauncher launcher = FakeLauncher();
      final FakeHostInstanceService hostInstances = FakeHostInstanceService(
        surveyResult: const HostInstanceSurvey(
          notices: <HostInstanceConflict>[
            HostInstanceConflict(kind: HostConflictKind.testProcess, pid: 777),
          ],
        ),
      );
      final ControlledSessionController controller = ControlledSessionController(
        hostInstances: hostInstances,
        launcher: launcher,
        fixedPairCode: () => '246810',
      );
      addTearDown(controller.dispose);

      await controller.allow();
      expect(launcher.codes.single, '246810');
      expect(controller.hostNotices.single.pid, 777);

      await controller.stopTestHosts();
      expect(hostInstances.stopped.single.$1, 777);
      expect(controller.hostNotices, isEmpty);
      expect(controller.phase, ControlledPhase.starting);
    });

    test('接管后一键断开：按 PID 停掉那个宿主，再回到 idle', () async {
      final FakeHostInstanceService hostInstances = FakeHostInstanceService(
        surveyResult: HostInstanceSurvey(adoptable: runningHostConflict()),
      );
      final ControlledSessionController controller = ControlledSessionController(
        hostInstances: hostInstances,
        launcher: FakeLauncher(),
        fixedPairCode: () => '246810',
        adoptedProbeInterval: null,
      );
      addTearDown(controller.dispose);

      // 走被控页那张「接管它」卡：接管＝直接用已在的那个（不新起、不停它）。
      await controller.adoptRunningHost();
      await controller.deny();

      expect(hostInstances.stopped.single.$1, 4242);
      expect(controller.phase, ControlledPhase.idle);
      expect(controller.isAdopted, isFalse);
    });

    test('宿主以 exit 3 退出（锁被别人抢先）：改走接管判定，而不是自愈重启', () async {
      final FakeLauncher launcher = FakeLauncher();
      final FakeHostInstanceService hostInstances = FakeHostInstanceService()
        ..queue.addAll(<HostInstanceSurvey>[
          const HostInstanceSurvey(),
          HostInstanceSurvey(adoptable: runningHostConflict(pid: 5150, port: 52002)),
        ]);
      final ControlledSessionController controller = ControlledSessionController(
        hostInstances: hostInstances,
        launcher: launcher,
        fixedPairCode: () => '246810',
        adoptedProbeInterval: null,
        restart: const ControlledRestartPolicy(maxAttempts: 3, delay: Duration.zero),
      );
      addTearDown(controller.dispose);

      await controller.allow();
      launcher.started.single.finish(3);
      await Future<void>.delayed(Duration.zero);
      await Future<void>.delayed(Duration.zero);

      expect(controller.isAdopted, isTrue);
      expect(controller.adoptedHostPid, 5150);
      expect(launcher.started.length, 1, reason: 'exit 3 不是异常，不该再起一个');
    });
  });

}
