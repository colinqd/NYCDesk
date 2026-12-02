// 跨进程验收：真的起 `nycdesk_host.exe`，用**桌面壳那一份**盘点代码去读它的锁记录。
//
// 为什么不用替身：锁记录是 C++ 写、Dart 读的，两边的命名/摘要规则必须逐字节一致。
// 只在单元测试里对 Dart 自己造的串，验证不了这一点（NYCD-18：夹具与实现错在同一个假设上，
// 单测会永远绿）。这里的两段进程是真的：宿主写、壳读。
//
// 需要一份本机构建的宿主：`NYCDESK_HOST_E2E_EXE=<path to nycdesk_host.exe>`；
// 没给就 skip（CI 的 Linux 任务与没构建过的机器都不该因此变红）。

import 'dart:async';
import 'dart:convert';
import 'dart:io';

import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/controlled/controlled_host.dart';
import 'package:nycdesk_desktop_ui/src/controlled/duplicate_host_probe.dart';

/// 一个真的被控端宿主进程 + 它的输出行。
class _HostProcess {
  _HostProcess(this.process, this.label);

  final Process process;
  final String label;
  final List<String> lines = <String>[];
  final Completer<int> exited = Completer<int>();
  int? exitCode;

  List<String> get output => List<String>.unmodifiable(lines);

  String get text => lines.join('\n');

  static Future<_HostProcess> start(String exe, List<String> arguments, String label) async {
    final Process process = await Process.start(exe, arguments);
    final _HostProcess host = _HostProcess(process, label);
    process.stdout.transform(utf8.decoder).transform(const LineSplitter()).listen(host.lines.add);
    process.stderr.transform(utf8.decoder).transform(const LineSplitter()).listen(host.lines.add);
    process.exitCode.then((int code) {
      if (!host.exited.isCompleted) {
        host.exitCode = code;
        host.exited.complete(code);
      }
    });
    return host;
  }

  bool get alive => exitCode == null;

  Future<String> waitFor(RegExp pattern, {Duration timeout = const Duration(seconds: 20)}) async {
    final DateTime deadline = DateTime.now().add(timeout);
    while (DateTime.now().isBefore(deadline)) {
      for (final String line in lines) {
        if (pattern.hasMatch(line)) {
          return line;
        }
      }
      if (exitCode != null) {
        throw StateError('$label 已退出（code=$exitCode），没等到 $pattern；输出：\n$text');
      }
      await Future<void>.delayed(const Duration(milliseconds: 50));
    }
    throw StateError('$label 超时没等到 $pattern；输出：\n$text');
  }

  Future<int> waitExit({Duration timeout = const Duration(seconds: 20)}) =>
      exited.future.timeout(timeout);

  void kill() {
    if (alive) {
      process.kill();
    }
  }
}

void main() {
  final String? hostExe = Platform.environment['NYCDESK_HOST_E2E_EXE'];

  if (!Platform.isWindows || hostExe == null || !File(hostExe).existsSync()) {
    test('宿主单实例跨进程验收（需要 NYCDESK_HOST_E2E_EXE）', () {
      // 没有宿主二进制就跳过：这条用例证的是"两份进程跨语言同口径"，
      // 拿替身来跑等于把被测对象短路掉。
    }, skip: 'Windows + NYCDESK_HOST_E2E_EXE 才跑');
    return;
  }

  late Directory root;
  late Directory instanceDir;
  final List<_HostProcess> started = <_HostProcess>[];

  setUp(() {
    root = Directory.systemTemp.createTempSync('nycdesk_host_e2e_');
    instanceDir = Directory('${root.path}${Platform.pathSeparator}instances')..createSync();
  });

  tearDown(() {
    for (final _HostProcess host in started) {
      host.kill();
    }
    // 等所有自己起的进程真的退出，再删目录：Windows 上被占用的文件删不掉。
    for (final _HostProcess host in started) {
      try {
        host.waitExit(timeout: const Duration(seconds: 10));
      } on Object {
        // 已经退了。
      }
    }
    try {
      root.deleteSync(recursive: true);
    } on Object {
      // 临时目录留着不影响结论（系统会清），但要在这里说清楚为什么没删。
    }
  });

  Future<int> freePort() async {
    final ServerSocket socket = await ServerSocket.bind(InternetAddress.loopbackIPv4, 0);
    final int port = socket.port;
    await socket.close();
    return port;
  }

  List<String> hostArgs({
    required int port,
    required String identityDir,
    bool testProfile = false,
  }) =>
      <String>[
        if (testProfile) ...<String>['--profile', 'test'],
        '--serve',
        '--listen',
        '127.0.0.1:$port',
        '--print-port',
        '--echo-only',
        '--instance-dir',
        instanceDir.path,
        '--identity-dir',
        identityDir,
      ];

  test('acquired → 同参数再起一个被拒绝（exit 3）→ 壳按同一份记录判为可接管', () async {
    final int port = await freePort();
    final String identity = '${root.path}${Platform.pathSeparator}prod-identity';
    final List<String> args = hostArgs(port: port, identityDir: identity);

    final _HostProcess first = await _HostProcess.start(hostExe, args, 'first');
    started.add(first);
    expect(await first.waitFor(RegExp(r'^host_instance pid=\d+ lock=acquired ')), contains('lock=acquired'));
    expect(await first.waitFor(RegExp(r'^port=\d+$')), 'port=$port');

    final HostLaunchDescriptor descriptor =
        HostLaunchDescriptor(executable: hostExe, arguments: args);
    final HostInstanceSurvey survey = await surveyHostInstances(
      directory: instanceDir.path,
      expected: descriptor,
    );
    expect(survey.adoptable?.pid, first.process.pid,
        reason: 'C++ 写的记录必须能被 Dart 认成"本版本、同配置"');
    expect(survey.adoptable?.record?.port, port);
    expect(survey.blocking, isEmpty);

    final _HostProcess second = await _HostProcess.start(hostExe, args, 'second');
    started.add(second);
    expect(await second.waitExit(), 3, reason: '第二个同身份宿主不该抢锁，也不该当成普通失败');
    expect(second.text, contains('lock=refused'));
    expect(second.text, contains('owner_pid=${first.process.pid}'));
    expect(first.alive, isTrue, reason: '被拒绝的那个不能把先起的顶掉');
  });

  test('测试档位与生产互不影响；生产在跑时测试档位拒绝启动（exit 4）', () async {
    final int prodPort = await freePort();
    final int testPort = await freePort();
    final String prodIdentity = '${root.path}${Platform.pathSeparator}prod-identity';
    final String testIdentity = '${root.path}${Platform.pathSeparator}test-identity';

    final _HostProcess production = await _HostProcess.start(
      hostExe,
      hostArgs(port: prodPort, identityDir: prodIdentity),
      'production',
    );
    started.add(production);
    await production.waitFor(RegExp(r'lock=acquired'));

    final _HostProcess test = await _HostProcess.start(
      hostExe,
      hostArgs(port: testPort, identityDir: testIdentity, testProfile: true),
      'test',
    );
    started.add(test);
    // 生产在跑 → 测试档位必须自己退出，而不是占着身份跑起来。
    expect(await test.waitExit(), 4);
    expect(test.text, contains('reason=production_running'));

    // 没有生产宿主时，测试档位的记录在壳的眼里是"提示"，不是冲突。
    production.kill();
    await production.waitExit();
    final _HostProcess testOnly = await _HostProcess.start(
      hostExe,
      hostArgs(port: testPort, identityDir: testIdentity, testProfile: true),
      'test-only',
    );
    started.add(testOnly);
    expect(await testOnly.waitFor(RegExp(r'lock=acquired')), contains('profile=test'));

    final HostInstanceSurvey survey = await surveyHostInstances(
      directory: instanceDir.path,
      expected: HostLaunchDescriptor(
        executable: hostExe,
        arguments: hostArgs(port: await freePort(), identityDir: prodIdentity),
      ),
    );
    expect(survey.notices.map((HostInstanceConflict c) => c.pid), contains(testOnly.process.pid));
    expect(survey.blocking, isEmpty);
  });

  test('宿主被强杀留下无主记录：下一个宿主接管并打 stale_owner', () async {
    final int port = await freePort();
    final String identity = '${root.path}${Platform.pathSeparator}prod-identity';
    final List<String> args = hostArgs(port: port, identityDir: identity);

    final _HostProcess victim = await _HostProcess.start(hostExe, args, 'victim');
    started.add(victim);
    await victim.waitFor(RegExp(r'lock=acquired'));
    final int victimPid = victim.process.pid;
    victim.kill();
    await victim.waitExit();

    // 记录还躺在盘上（TerminateProcess 不给清理机会）——壳把它当成 stale，而不是冲突。
    final HostInstanceSurvey before = await surveyHostInstances(
      directory: instanceDir.path,
      expected: HostLaunchDescriptor(executable: hostExe, arguments: args),
    );
    expect(before.stale.map((HostInstanceRecord record) => record.pid), contains(victimPid));
    expect(before.blocking, isEmpty);

    final _HostProcess adopted = await _HostProcess.start(hostExe, args, 'adopted');
    started.add(adopted);
    expect(
      await adopted.waitFor(RegExp(r'lock=adopted ')),
      contains('stale_owner=$victimPid'),
      reason: '无主锁必须走这个分支，而不是拒绝启动',
    );
  });
}
