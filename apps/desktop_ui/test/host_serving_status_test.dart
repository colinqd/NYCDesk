// 「本机有另一个宿主在服务」的如实显示与接管提示（COL-266）。
//
// 现场（2026-12-11）：命令行起的 `nycdesk_host.exe --serve --listen 0.0.0.0:7812` 正在服务，
// 手机连得上、能出画面，而桌面端停在被控页写着「未启动 / 本机不监听任何端口」。
// 用户的第一反应是「我没开被控，它怎么连上的？」
//
// 这里把五种情形钉在界面上：外部实例在服务 → 点允许 → 提示 → 取消 / 接管 → 外部实例消失 →
// 本 App 自己的宿主。
//
// **夹具走生产侧那一份**：锁记录是按 native/common/src/platform/host_instance_meta.cpp 的
// `FormatHostInstanceOwner` 逐字段写出来的（同一份 schema、同一批字段名），判据跑的是真的
// `surveyHostInstances`（真的读文件），只把 powershell 进程清单与 TCP 探活换成假的。
// 若只拿 Dart 自己编的 HostInstanceSurvey 喂控制器，就没有任何用例在检验"读锁 + 探活"这条链——
// 那正是本次要修的东西。

import 'dart:io';

import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/controlled/controlled_session_controller.dart';
import 'package:nycdesk_desktop_ui/src/controlled/duplicate_host_probe.dart';

import 'support/controlled_fakes.dart';
import 'support/controlled_page_harness.dart';
import 'support/expect_keys.dart';
import 'support/window.dart';

/// 本机"已经有一个宿主在跑"的假现场：一份锁记录 + 一条进程清单 + 一个端口探活。
class _FakeHostBox {
  _FakeHostBox._(this.directory);

  static const int pid = 7856;
  static const int port = 7812;

  /// 与 Windows 的 FILETIME 同一口径（100ns 自 1601）：宿主自己写的就是这个量。
  static const int startTime = 134414422650000000; // 2026-12-11 05:57:45 UTC
  static const String exe = r'C:\pkg\nycdesk_host.exe';

  final Directory directory;

  /// 进程还在吗。false = 被 kill 了：进程清单与端口一起消失（真实现里是同一个事实）。
  bool alive = true;
  bool listening = true;
  final List<int> probedPorts = <int>[];

  /// 盘点问过几次进程清单（证明"界面收回去之后真的又盘了一次"）。
  int processQueries = 0;

  /// 同步建/写/删：widget 测试跑在假时钟里，真实 I/O 的 Future 不会被推进，
  /// 一个 await 就能把整个文件挂到超时（本文件第一版就挂在这里）。
  static _FakeHostBox create() {
    final Directory dir = Directory.systemTemp.createTempSync('nycdesk-col266-');
    addTearDown(() {
      if (dir.existsSync()) {
        dir.deleteSync(recursive: true);
      }
    });
    final _FakeHostBox box = _FakeHostBox._(dir);
    box.writeLock();
    return box;
  }

  void writeLock() {
    // 字段与顺序抄自 FormatHostInstanceOwner；手工起的宿主没有 --parent-pid（0）。
    final String text = <String>[
      'schema=1',
      'profile=prod',
      'pid=$pid',
      'parent_pid=0',
      'start_time=$startTime',
      'scope_key=abc',
      'exe=$exe',
      'exe_size=1000',
      'exe_mtime=1700000000000',
      'port=$port',
      'args_sha256=${'b' * 64}',
      '',
    ].join('\n');
    File('${directory.path}${Platform.pathSeparator}host-instance-prod-abc.lock')
        .writeAsStringSync(text);
  }

  void removeLock() {
    for (final FileSystemEntity entity in directory.listSync()) {
      if (entity is File) {
        entity.deleteSync();
      }
    }
  }

  /// 宿主盘点用的 `run`：powershell 那条查询与 tasklist 的存活查询。
  Future<ProcessResult> run(String executable, List<String> arguments) async {
    if (executable == 'powershell') {
      processQueries++;
      if (!alive) {
        return ProcessResult(0, 0, '', '');
      }
      return ProcessResult(
        0,
        0,
        '$pid|$startTime|$exe|0|nycdesk_host.exe --serve --listen 0.0.0.0:$port\n',
        '',
      );
    }
    // tasklist /FI PID eq <pid> /FO CSV /NH
    final bool askedAlive = alive && arguments.contains('$pid');
    return ProcessResult(0, 0, askedAlive ? 'nycdesk_host.exe,$pid,Console,1,10 K' : '', '');
  }

  HostInstanceService service() => SystemHostInstanceService(
        directory: directory.path,
        run: run,
        portProbe: (int value) async {
          probedPorts.add(value);
          return listening && alive && value == port;
        },
      );
}

void main() {
  late FakeLauncher launcher;
  late _FakeHostBox box;
  late ControlledSessionController controller;

  /// 端起被控页。[watch] 是页面之外那条探活的间隔：除情形④（要验"被杀之后多久反映"）外
  /// 一律 null——假时钟下留一个周期计时器只会在用例结束时变成「A Timer is still pending」。
  Future<void> pumpPage(WidgetTester tester, {Duration? watch}) async {
    useFixedWindow(tester, const Size(1200, 2400));
    controller = ControlledSessionController(
      hostInstances: box.service(),
      launcher: launcher,
      fixedPairCode: () => '246810',
      adoptedProbeInterval: null,
      externalWatchInterval: watch,
    );
    addTearDown(controller.dispose);
    await pumpControlledPage(tester, controller);
    await tester.pump();
    await tester.pump();
  }

  setUp(() {
    launcher = FakeLauncher();
    box = _FakeHostBox.create();
  });

  testWidgets('① 外部实例在跑、没点被控：状态如实写「在服务（外部）」并带端口与 PID',
      (WidgetTester tester) async {
    await pumpPage(tester);

    // 状态词归壳的底部状态栏（本次去重：页头徽标已删）。这一页负责解释「谁在服务」。
    expect(find.text('在服务（外部）'), findsNothing);
    expect(find.textContaining('本机有另一个宿主在服务'), findsOneWidget);
    expect(find.textContaining('端口 7812'), findsWidgets);
    expect(find.textContaining('来源：外部实例'), findsOneWidget);
    expect(find.textContaining('PID 7856'), findsWidgets);
    expect(find.textContaining('启动于 2026-12-11'), findsWidgets, reason: '启动那一刻必须来自进程创建时间');
    expect(find.text('未启动'), findsNothing, reason: '在服务的时候说「未启动」就是在说假话');
    expect(controller.serving.source, HostServingSource.external);
    expect(controller.serving.port, _FakeHostBox.port);
    expect(controller.serving.pid, _FakeHostBox.pid);
    expect(box.probedPorts, contains(_FakeHostBox.port), reason: '端口必须真的被连过一次');
  });

  testWidgets('② 点「允许被控」：弹接管提示，文案含端口、PID 与来源', (WidgetTester tester) async {
    await pumpPage(tester);

    await tapStartListening(tester);
    await tester.pump();
    await tester.pump();

    expectKey('controlledTakeoverDialog');
    final String prompt =
        tester.widget<Text>(find.byKey(const Key('controlledTakeoverPrompt'))).data!;
    expect(prompt, contains('端口 7812'));
    expect(prompt, contains('PID 7856'));
    expect(prompt, contains('外部实例'));
    expect(prompt, contains('是否接管？'));
    expect(launcher.started, isEmpty, reason: '提示期间不许起进程');
  });

  testWidgets('③ 提示里选「取消」：不起新进程、状态仍是「在服务（外部）」', (WidgetTester tester) async {
    await pumpPage(tester);
    await tapStartListening(tester);
    await tester.pump();
    await tester.pump();

    await tester.tap(find.byKey(const Key('controlledTakeoverCancel')));
    await tester.pump();
    await tester.pump();

    expectNoKey('controlledTakeoverDialog');
    expect(launcher.started, isEmpty);
    expect(controller.phase, ControlledPhase.idle);
    expect(find.textContaining('本机有另一个宿主在服务'), findsOneWidget,
        reason: '取消之后界面的说法不许变');
  });

  testWidgets('④ 外部实例被杀：3 秒内从「在服务」变回「未开启」', (WidgetTester tester) async {
    // 探活 2 秒一次：外部宿主没有交给我们的退出事件，唯一的信号是它的 PID 没了。
    await pumpPage(tester, watch: const Duration(seconds: 2));
    expect(find.textContaining('本机有另一个宿主在服务'), findsOneWidget);

    // 被 kill：端口不再应答，进程清单里也没有它了（真实现里这是同一个事实的两面）。
    box.alive = false;
    box.listening = false;
    box.removeLock();
    box.probedPorts.clear();
    final int queries = box.processQueries;

    // 只推进 2 秒：要求是"3 秒内变回未开启"，多给的时间等于把这条要求放宽。
    await tester.pump(const Duration(seconds: 2));
    await tester.pump();
    await tester.pump();

    expect(box.processQueries, greaterThan(queries), reason: '界面收回去之后还要重盘一次，确认真的没人在服务');
    // 未监听态不再有那张「本机不监听任何端口」的卡（用户 2026-12-19 整张删掉）；
    // 状态词（未启动）在壳的状态栏，这一页不印。
    expect(find.textContaining('本机不监听任何端口'), findsNothing);
    expect(find.textContaining('在服务'), findsNothing);
    expect(controller.serving.isServing, isFalse);
  });

  testWidgets('⑤ 本 App 起的宿主：来源标「本 App 启动」，端口与配对码同源', (WidgetTester tester) async {
    // 本机没有别的宿主：这次是 App 自己起的。
    box.alive = false;
    box.removeLock();
    await pumpPage(tester);

    await tapStartListening(tester);
    await tester.pump();
    await tester.pump();
    final FakeHostProcess process = launcher.started.single;
    await process.emit('port=7812');
    await tester.pump();

    expect(controller.serving.source, HostServingSource.selfApp);
    expect(find.text('在线'), findsNothing, reason: '状态词归状态栏');
    // 「已授权：端口 / 配对码 / 来源 / 已运行…」那张卡整卡删了（用户 2026-12-19）：
    // 监听中由黄灯 + 红色「断开被控」按钮说，端口与配对码在各自卡片里。
    expect(find.textContaining('来源：本 App 启动'), findsNothing);
    expectNoKey('controlledStatusCard');
    expect(
      tester.widget<Text>(find.byKey(const Key('controlledConnectionLampLabel'))).data,
      '等待连接',
    );
    expect(find.textContaining('配对码 246810'), findsNothing);
  });
}
