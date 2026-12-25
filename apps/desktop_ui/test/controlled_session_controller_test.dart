import 'dart:async';
import 'dart:io';

import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/connect/link_mode.dart';
import 'package:nycdesk_desktop_ui/src/connect/signaling_servers.dart';
import 'package:nycdesk_desktop_ui/src/controlled/controlled_host.dart';
import 'package:nycdesk_desktop_ui/src/controlled/controlled_session_controller.dart';
import 'package:nycdesk_desktop_ui/src/controlled/duplicate_host_probe.dart';

import 'package:nycdesk_desktop_ui/src/settings/desktop_settings.dart';
import 'package:nycdesk_desktop_ui/src/settings/log_buffer.dart';

import 'support/controlled_fakes.dart';
import 'support/log_buffer_fixture.dart';

/// 停进程可挂起的假盘点：用来复现 deny 的 await 期间发生 dispose / 新一轮授权（D-09）。
class _GatedStopHostInstances extends FakeHostInstanceService {
  _GatedStopHostInstances({super.surveyResult, required this.stopGate});

  final Completer<bool> stopGate;

  @override
  Future<bool> stop(int pid, int? startFileTime) async {
    stopped.add((pid, startFileTime));
    return stopGate.future;
  }
}

void main() {
  // COL-244：配对码的判据只许有一份（connect_string.dart 的 normalizePairCode，
  // 与宿主 NormalizePairCode、服务端、Android 同一套）。这里原先是 `^[0-9]{6}$`：
  // 用户按界面允许的规则设一个带字母的码，点「允许被控」会被反过来说"还没有设定配对码"。
  group('usablePairCode 走同一份规范化', () {
    ControlledSessionController controllerFor(String code) => ControlledSessionController(
          hostInstances: FakeHostInstanceService(),
          launcher: FakeLauncher(),
          fixedPairCode: () => code,
          adoptedProbeInterval: null,
        );

    test('带字母/空格/连字符的码按同一份规则规范化后可用', () {
      final ControlledSessionController controller = controllerFor('abc 12-3');
      addTearDown(controller.dispose);
      expect(controller.usablePairCode, 'ABC123');
    });

    test('不足 6 位、太长、带 @ 或空白的码当没设（不猜，也不放行）', () {
      for (final String raw in <String>['', '12345', 'a' * 65, 'abc@123', 'ab　c123']) {
        final ControlledSessionController controller = controllerFor(raw);
        addTearDown(controller.dispose);
        expect(controller.usablePairCode, isNull, reason: 'raw=$raw 必须被判为不可用');
      }
    });

    test('hasPairCode 与 usablePairCode 同一判据：界面示例 A1B2-C3D4 可用', () {
      final ControlledSessionController ok = controllerFor('A1B2-C3D4');
      addTearDown(ok.dispose);
      expect(ok.hasPairCode, isTrue);
      expect(ok.usablePairCode, 'A1B2C3D4');

      final ControlledSessionController bad = controllerFor('12345');
      addTearDown(bad.dispose);
      expect(bad.hasPairCode, isFalse);
    });
  });

  group('宿主输出行解析', () {
    test('port= 行给端口，其余行返回 null', () {
      expect(parseControlledHostLine('port=51234')?.port, 51234);
      expect(parseControlledHostLine('host_state capture_level=wgc'), isNull);
      expect(parseControlledHostLine(''), isNull);
    });

    test('session_tls 行给出本端 SPKI pin', () {
      final ControlledHostSignal? signal =
          parseControlledHostLine('session_tls=on spki_pin=${'ab' * 32}');
      expect(signal?.spkiPin, 'ab' * 32);
    });

    test('srp_ok 行表示配对通过（注入路径已开）', () {
      expect(parseControlledHostLine('srp_ok method=SRP-6a group=3072 role=host peer=null')?.srpOk,
          isTrue);
    });

    test('input_stats 行带累计注入条数', () {
      expect(
        parseControlledHostLine(
                'input_stats applied=7 dropped_stale=1 merged_moves=2 rejected=0 release_all=0')
            ?.appliedInputs,
        7,
      );
    });

    test('video_live 心跳给出帧率/码率（被控端界面的唯一来源）', () {
      final ControlledHostSignal? signal =
          parseControlledHostLine('video_live fps=29.7 kbps=812.3 display_id=0');
      expect(signal?.framesPerSecond, closeTo(29.7, 0.001));
      expect(signal?.kilobitsPerSecond, closeTo(812.3, 0.001));
      // 缺数字就不认（不猜一个 0 出来）。
      expect(parseControlledHostLine('video_live display_id=0'), isNull);
    });

    test('srp_ok 的 peer= 带出对端设备名；peer=null 视为未自报', () {
      expect(
        parseControlledHostLine('srp_ok method=SRP-6a group=3072 role=host peer=colin-win')
            ?.peerName,
        'colin-win',
      );
      expect(
        parseControlledHostLine('srp_ok method=SRP-6a group=3072 role=host peer=null')?.peerName,
        isNull,
      );
    });

    test('signaling_state 行给出信令链路状态（在线/重连/未启用/已停）', () {
      final ControlledHostSignal? online =
          parseControlledHostLine('signaling_state state=online attempt=0');
      expect(online?.linkState, ControlledSignalingLinkState.online);

      // 重连中要带出「第几次」与「多久后」：界面那一行就是靠这两个数说话的。
      final ControlledHostSignal? retrying = parseControlledHostLine(
          'signaling_state state=reconnecting attempt=3 next_in_ms=4000 reason=Timeout code=DEVICE_OFFLINE');
      expect(retrying?.linkState, ControlledSignalingLinkState.reconnecting);
      expect(retrying?.linkAttempt, 3);
      expect(retrying?.linkNextInMs, 4000);
      expect(retrying?.linkReason, 'Timeout code=DEVICE_OFFLINE');

      expect(parseControlledHostLine('signaling_state state=disabled')?.linkState,
          ControlledSignalingLinkState.disabled);
      expect(parseControlledHostLine('signaling_state state=stopped')?.linkState,
          ControlledSignalingLinkState.stopped);
      // 不认识的 state 一律不猜（错的在线状态比不显示更糟）。
      expect(parseControlledHostLine('signaling_state state=maybe'), isNull);
      expect(parseControlledHostLine('signaling_state attempt=2'), isNull);
    });

    test('session.done 的 JSON 事件被识别，其它事件不误判', () {
      expect(
        parseControlledHostLine('{"event":"session.done","role":"host","timestamp":"x"}')
            ?.sessionDone,
        isTrue,
      );
      expect(
        parseControlledHostLine('{"event":"session.start","role":"host"}'),
        isNull,
      );
      expect(parseControlledHostLine('{ 不是 json'), isNull);
    });

    test('session_identity 行说明本次是否首次生成会话身份（迁移提示）', () {
      expect(
        parseControlledHostLine('session_identity=stored created=1')?.identityFirstCreated,
        isTrue,
      );
      expect(
        parseControlledHostLine('session_identity=stored created=0')?.identityFirstCreated,
        isFalse,
      );
      // 缺字段或非法值一律不认：把"没看懂"当成"首次"会让每次启动都弹迁移提示。
      expect(parseControlledHostLine('session_identity=stored'), isNull);
      expect(parseControlledHostLine('session_identity=stored created=2'), isNull);
    });

    test('指纹按主控端弹窗的 8 组形态折行（前 16 字节）', () {
      const String pin = '596b4fef547cfd4aeadf7eaf2ed64523c6bdf1d36e57c2115005883f07e30854';
      expect(
        fingerprintGroups(pin),
        '596b:4fef:547c:fd4a:eadf:7eaf:2ed6:4523',
      );
      // 不足 32 hex 时原样返回，不猜、不补零。
      expect(fingerprintGroups('abcd'), 'abcd');
    });
  });

  group('宿主可执行文件解析', () {
    test('Windows：环境变量优先，其次同目录，再是上一级（portable 布局）', () {
      final List<String> candidates = controlledHostCandidates(
        appDirectory: r'C:\pkg\desktop',
        environment: const <String, String>{'NYCDESK_HOST_EXE': r'C:\dev\host.exe'},
        isWindows: true,
      );
      expect(candidates, <String>[
        r'C:\dev\host.exe',
        r'C:\pkg\desktop\nycdesk_host.exe',
        r'C:\pkg\nycdesk_host.exe',
        r'C:\pkg\desktop\bin\nycdesk_host.exe',
        r'C:\pkg\bin\nycdesk_host.exe',
      ]);
    });

    test('Linux：无扩展名，环境变量 → 同目录 → 系统安装目录', () {
      final List<String> candidates = controlledHostCandidates(
        appDirectory: '/opt/nycdesk/app',
        environment: const <String, String>{'NYCDESK_HOST_EXE': '/srv/dev/nycdesk_host'},
        isWindows: false,
      );
      expect(candidates, <String>[
        '/srv/dev/nycdesk_host',
        '/opt/nycdesk/app/nycdesk_host',
        '/usr/local/bin/nycdesk_host',
        '/usr/bin/nycdesk_host',
        '/opt/nycdesk/bin/nycdesk_host',
      ]);
    });

    test('只返回真实存在的那个；都不存在时返回 null（两个平台各自断言）', () {
      expect(
        resolveControlledHostExecutable(
          appDirectory: r'C:\pkg\desktop',
          environment: const <String, String>{},
          isWindows: true,
          exists: (String path) => path == r'C:\pkg\nycdesk_host.exe',
        ),
        r'C:\pkg\nycdesk_host.exe',
      );
      expect(
        resolveControlledHostExecutable(
          appDirectory: '/opt/nycdesk/app',
          environment: const <String, String>{},
          isWindows: false,
          exists: (String path) => path == '/usr/bin/nycdesk_host',
          isExecutable: (_) => true,
        ),
        '/usr/bin/nycdesk_host',
      );
      expect(
        resolveControlledHostExecutable(
          appDirectory: r'C:\pkg\desktop',
          environment: const <String, String>{},
          isWindows: true,
          exists: (_) => false,
        ),
        isNull,
      );
      expect(
        resolveControlledHostExecutable(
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
        resolveControlledHostExecutable(
          appDirectory: '/opt/nycdesk/app',
          environment: const <String, String>{},
          isWindows: false,
          exists: (_) => true,
          isExecutable: (_) => false,
        ),
        isNull,
      );
      // 同一份"都存在"，只有 /usr/local/bin 那份可执行 → 必须跳过前两条候选。
      expect(
        resolveControlledHostExecutable(
          appDirectory: '/opt/nycdesk/app',
          environment: const <String, String>{},
          isWindows: false,
          exists: (_) => true,
          isExecutable: (String path) => path == '/usr/local/bin/nycdesk_host',
        ),
        '/usr/local/bin/nycdesk_host',
      );
    });
  });

  group('信令链路状态', () {
    test('心跳失败后界面说得出「第几次、几秒后」，恢复后回到在线', () async {
      final FakeLauncher launcher = FakeLauncher();
      final DateTime now = DateTime(2026, 12, 2, 14, 30, 8);
      final ControlledSessionController controller = ControlledSessionController(
        hostInstances: FakeHostInstanceService(),
        launcher: launcher,
        fixedPairCode: () => '246810',
        signalingTickerInterval: null,
        now: () => now,
      );
      await controller.allow();
      final FakeHostProcess process = launcher.started.single;
      await process.emit('port=52001');
      await process.emit('pair_code=<redacted> pair_code_len=6 device_id=dev signaling=100.27.204.28:8443 tls=1.3');
      await process.emit('signaling_state state=online attempt=0');
      expect(controller.signalingLinkState, ControlledSignalingLinkState.online);
      expect(controller.signalingOnline, isTrue);

      // 掉线：不再显示"在线"，并且说得出第 3 次、4 秒后（这里 now 是固定的，
      // 所以倒计时是确定的；真实界面由每秒一次的 ticker 刷新）。
      await process.emit(
          'signaling_state state=reconnecting attempt=3 next_in_ms=4000 reason=IoError');
      expect(controller.signalingOnline, isFalse);
      expect(controller.signalingLinkState, ControlledSignalingLinkState.reconnecting);
      expect(controller.signalingAttempt, 3);
      expect(controller.signalingRetryRemaining, const Duration(seconds: 4));
      expect(controller.signalingLinkReason, 'IoError');

      // 恢复：重试计数清零，界面回到"已注册"。
      await process.emit('signaling_state state=online attempt=0');
      expect(controller.signalingOnline, isTrue);
      expect(controller.signalingAttempt, 0);
      expect(controller.signalingRetryRemaining, isNull);
      controller.dispose();
    });

    test('直连模式（未挂信令）不许显示成在线', () async {
      final FakeLauncher launcher = FakeLauncher();
      final ControlledSessionController controller = ControlledSessionController(
        hostInstances: FakeHostInstanceService(),
        launcher: launcher,
        fixedPairCode: () => '246810',
        signalingTickerInterval: null,
      );
      await controller.allow();
      final FakeHostProcess process = launcher.started.single;
      await process.emit('port=52001');
      await process.emit('signaling_state state=disabled');
      expect(controller.signalingLinkState, ControlledSignalingLinkState.disabled);
      expect(controller.signalingOnline, isFalse);
      controller.dispose();
    });
  });

  group('被控授权状态机', () {
    test('默认是未被控：不起进程、没有端口', () {
      final FakeLauncher launcher = FakeLauncher();
      final ControlledSessionController controller =
          ControlledSessionController(hostInstances: FakeHostInstanceService(), launcher: launcher, fixedPairCode: () => '246810');
      expect(controller.phase, ControlledPhase.idle);
      expect(controller.isListening, isFalse);
      expect(controller.pairCode, isNull);
      expect(launcher.started, isEmpty);
      controller.dispose();
    });

    test('显式 allow 后进入 waiting，并暴露配对码/端口/pin', () async {
      final FakeLauncher launcher = FakeLauncher();
      final ControlledSessionController controller = ControlledSessionController(hostInstances: FakeHostInstanceService(), 
        launcher: launcher,
        fixedPairCode: () => '135790',
      );
      await controller.allow();
      expect(controller.phase, ControlledPhase.starting);
      expect(launcher.codes.single, '135790');

      final FakeHostProcess process = launcher.started.single;
      await process.emit('port=52001');
      expect(controller.phase, ControlledPhase.waiting);
      expect(controller.port, 52001);
      await process.emit('session_tls=on spki_pin=${'cd' * 32}');
      expect(controller.sessionPin, 'cd' * 32);
      expect(controller.isListening, isTrue);
      expect(controller.isBeingControlled, isFalse);
      controller.dispose();
    });

    test('配对通过后进入 controlling，注入计数跟着 input_stats 走', () async {
      final FakeLauncher launcher = FakeLauncher();
      final ControlledSessionController controller =
          ControlledSessionController(hostInstances: FakeHostInstanceService(), launcher: launcher, now: () => DateTime(2026, 11, 26, 12), fixedPairCode: () => '246810');
      await controller.allow();
      final FakeHostProcess process = launcher.started.single;
      await process.emit('port=52001');
      await process.emit('srp_ok method=SRP-6a group=3072 role=host peer=null');
      expect(controller.phase, ControlledPhase.controlling);
      expect(controller.isBeingControlled, isTrue);
      expect(controller.controllingSince, DateTime(2026, 11, 26, 12));

      await process.emit('input_stats applied=12 dropped_stale=0 merged_moves=0 rejected=0 '
          'release_all=0');
      expect(controller.appliedInputs, 12);
      controller.dispose();
    });

    test('deny 会真的杀进程，并等到它退出才回到 idle', () async {
      final FakeLauncher launcher = FakeLauncher();
      final ControlledSessionController controller =
          ControlledSessionController(hostInstances: FakeHostInstanceService(), launcher: launcher, fixedPairCode: () => '246810');
      await controller.allow();
      final FakeHostProcess process = launcher.started.single;
      await process.emit('port=52001');
      await process.emit('srp_ok method=SRP-6a group=3072 role=host peer=null');

      final Future<void> denied = controller.deny();
      expect(controller.phase, ControlledPhase.stopping);
      expect(process.killed, isTrue, reason: '断开必须真的终止宿主，不是只改 UI 状态');
      await denied;
      expect(controller.phase, ControlledPhase.idle);
      expect(controller.isListening, isFalse);
      expect(controller.pairCode, isNull);
      controller.dispose();
    });

    test('长驻宿主：会话正常结束（session.done）回到「在线」，新会话立刻能接上', () async {
      // 现场（2026-12-05）：主控端断开后，被控桌面端仍写着「当前状态：有会话」，还给一颗
      // 「断开被控」。宿主日志证明那一场是**正常收工**（`session.done` + `serve_session_end
      // index=1 status=Ok`），进程按 --serve 接着等下一场 —— 所以卡住的是壳的状态机。
      final FakeLauncher launcher = FakeLauncher();
      final ControlledSessionController controller =
          ControlledSessionController(hostInstances: FakeHostInstanceService(), launcher: launcher, fixedPairCode: () => '246810');
      await controller.allow();
      final FakeHostProcess process = launcher.started.single;
      await process.emit('port=52001');
      await process.emit('session_tls=on spki_pin=${'cd' * 32}');
      await process.emit('srp_ok method=SRP-6a group=3072 role=host peer=colin-win');
      await process.emit('input_stats applied=12 dropped_stale=0 merged_moves=0 rejected=0 '
          'release_all=0');
      expect(controller.phase, ControlledPhase.controlling);

      // 会话结束只打一行事件，进程**不退出**（长驻）。断言必须在这一刻就回头看状态：
      // 等进程退出再断言，就会被 _onExit 的收尾掩盖掉「界面停在有会话」这个缺陷。
      await process.emit('{"event":"session.done","role":"host","error_code":null}');
      await Future<void>.delayed(Duration.zero);

      expect(controller.phase, ControlledPhase.waiting,
          reason: '宿主还在等下一场会话，界面必须回到「在线」，不能停在「有会话」');
      expect(controller.isBeingControlled, isFalse);
      expect(controller.isListening, isTrue);
      expect(controller.controllingSince, isNull);
      expect(controller.peerName, isNull);
      expect(controller.appliedInputs, 0);
      // 授权的两样（配对码、端口）留着：新会话要能立刻建起来。
      expect(controller.port, 52001);
      expect(controller.pairCode, '246810');

      // 新会话能立刻建立：不需要重新点「允许被控」。
      await process.emit('srp_ok method=SRP-6a group=3072 role=host peer=null');
      expect(controller.phase, ControlledPhase.controlling);
      controller.dispose();
    });

    test('会话自然结束（宿主退出）回到 idle，授权不残留', () async {
      final FakeLauncher launcher = FakeLauncher();
      final ControlledSessionController controller =
          ControlledSessionController(hostInstances: FakeHostInstanceService(), launcher: launcher, fixedPairCode: () => '246810');
      await controller.allow();
      final FakeHostProcess process = launcher.started.single;
      await process.emit('port=52001');
      await process.emit('srp_ok method=SRP-6a group=3072 role=host peer=null');
      await process.emit('{"event":"session.done","role":"host"}');
      process.finish(0);
      await Future<void>.delayed(Duration.zero);
      expect(controller.phase, ControlledPhase.idle);
      expect(controller.port, isNull);
      controller.dispose();
    });

    test('宿主异常退出且拿不到启动原因时报 failed，并保留 stderr 文案', () async {
      final FakeLauncher launcher = FakeLauncher();
      final ControlledSessionController controller =
          ControlledSessionController(hostInstances: FakeHostInstanceService(), launcher: launcher, fixedPairCode: () => '246810');
      await controller.allow();
      final FakeHostProcess process = launcher.started.single;
      process.err.add('host: 媒体引擎初始化失败（Internal）');
      await Future<void>.delayed(Duration.zero);
      process.finish(1);
      await Future<void>.delayed(Duration.zero);
      expect(controller.phase, ControlledPhase.failed);
      expect(controller.failureMessage, contains('媒体引擎初始化失败'));
      controller.dispose();
    });

    test('找不到宿主程序时不假装启动成功，错误里点名找过的路径', () async {
      final FakeLauncher launcher = FakeLauncher(
        error: const ControlledHostExecutableMissing(<String>[r'C:\a\nycdesk_host.exe']),
      );
      final ControlledSessionController controller =
          ControlledSessionController(hostInstances: FakeHostInstanceService(), launcher: launcher, fixedPairCode: () => '246810');
      await controller.allow();
      expect(controller.phase, ControlledPhase.failed);
      expect(controller.failureMessage, contains(r'C:\a\nycdesk_host.exe'));
      expect(controller.isListening, isFalse);
      controller.dispose();
    });

    test('宿主 stdout/stderr 都 tee 进日志缓冲（带 [host] 前缀）', () async {
      final FakeLauncher launcher = FakeLauncher();
      final LogBuffer log = memoryLogBuffer();
      final ControlledSessionController controller = ControlledSessionController(
          hostInstances: FakeHostInstanceService(),
          launcher: launcher,
          fixedPairCode: () => '246810',
          uiLog: log);
      await controller.allow();
      final FakeHostProcess process = launcher.started.single;
      await process.emit('port=52001');
      process.err.add('host: 媒体引擎初始化失败');
      await Future<void>.delayed(Duration.zero);

      expect(log.lines, contains('[host] port=52001'));
      expect(log.lines.any((String line) => line.startsWith('[host] [stderr] ')), isTrue,
          reason: 'stderr 与 stdout 混在一份日志里时，必须能分清哪一行是报错');
      controller.dispose();
    });

    test('自愈：宿主异常退出时在同一授权内重启，配对码不变', () async {
      final FakeLauncher launcher = FakeLauncher();
      final LogBuffer log = memoryLogBuffer();
      final ControlledSessionController controller = ControlledSessionController(hostInstances: FakeHostInstanceService(), 
        launcher: launcher,
        fixedPairCode: () => '135790',
        uiLog: log,
        restart: const ControlledRestartPolicy(
          maxAttempts: 1,
          delay: Duration.zero,
        ),
      );
      await controller.allow();
      final FakeHostProcess first = launcher.started.single;
      await first.emit('port=52001');
      expect(controller.phase, ControlledPhase.waiting);

      first.finish(1);
      // delay 是零，但重启仍是异步的（Future.delayed(0)）——让出一拍。
      await Future<void>.delayed(Duration.zero);
      await Future<void>.delayed(Duration.zero);

      expect(launcher.started.length, 2, reason: '异常退出后必须真的再起一个宿主');
      expect(launcher.codes, <String>['135790', '135790'],
          reason: '重启不能换配对码：用户可能不在旁边，码变了等于让他口头转的数字作废');
      expect(controller.restartCount, 1);
      expect(log.lines.any((String line) => line.contains('重启第 1/1 次')), isTrue);

      final FakeHostProcess second = launcher.started[1];
      await second.emit('port=52002');
      expect(controller.phase, ControlledPhase.waiting);
      expect(controller.pairCode, '135790');
      controller.dispose();
    });

    test('自愈次数用尽后如实报失败（不再无限重启）', () async {
      final FakeLauncher launcher = FakeLauncher();
      final ControlledSessionController controller = ControlledSessionController(hostInstances: FakeHostInstanceService(), 
        launcher: launcher,
        fixedPairCode: () => '246810',
        restart: const ControlledRestartPolicy(maxAttempts: 1, delay: Duration.zero),
      );
      await controller.allow();
      launcher.started.single.finish(1);
      await Future<void>.delayed(Duration.zero);
      await Future<void>.delayed(Duration.zero);
      expect(launcher.started.length, 2);

      launcher.started[1].finish(2);
      await Future<void>.delayed(Duration.zero);
      await Future<void>.delayed(Duration.zero);
      expect(launcher.started.length, 2, reason: '上限到了就不再有第三次');
      expect(controller.phase, ControlledPhase.failed);
      controller.dispose();
    });

    // 2026-12-10 现场：宿主崩了三次之后，界面只剩「被控未启动」和「重新允许」，
    // 用户明明还在同一场授权里，却要重做一遍刚才的动作。授权没被撤回，
    // 一键重启这条路就必须通（`_failAfterCrash` 保 `_pairCode`、`restartHost` 认 failed）。
    test('自愈用尽后「重启被控」还能用，不必让用户重新授权', () async {
      final FakeLauncher launcher = FakeLauncher();
      final LogBuffer log = memoryLogBuffer();
      final ControlledSessionController controller = ControlledSessionController(hostInstances: FakeHostInstanceService(),
        launcher: launcher,
        fixedPairCode: () => '135790',
        uiLog: log,
        restart: const ControlledRestartPolicy(maxAttempts: 1, delay: Duration.zero),
      );
      await controller.allow();
      launcher.started.single.finish(1);
      await Future<void>.delayed(Duration.zero);
      await Future<void>.delayed(Duration.zero);
      launcher.started[1].finish(2);
      await Future<void>.delayed(Duration.zero);
      await Future<void>.delayed(Duration.zero);
      expect(controller.phase, ControlledPhase.failed);
      expect(controller.pairCode, '135790', reason: '失败的只是进程，授权仍然是用户点的那一次');
      expect(log.lines.any((String line) => line.contains('── 宿主退出 code=2')), isTrue,
          reason: '退出码与阶段要进日志：现场只有 `meta host exited code=-1` 一行，事后查不动');

      await controller.restartHost();
      expect(launcher.started.length, 3, reason: 'failed 也要能从界面上重启，不该逼用户重走授权');
      expect(launcher.codes.last, '135790');
      expect(controller.phase, ControlledPhase.starting);
      controller.dispose();
    });

    test('启动途中断开：迟到的进程被立刻收掉，状态停在 idle', () async {
      final Completer<ControlledHostProcess> pending = Completer<ControlledHostProcess>();
      final _SlowLauncher launcher = _SlowLauncher(pending);
      final ControlledSessionController controller =
          ControlledSessionController(hostInstances: FakeHostInstanceService(), launcher: launcher, fixedPairCode: () => '246810');
      final Future<void> allowing = controller.allow();
      await Future<void>.delayed(Duration.zero);
      expect(controller.phase, ControlledPhase.starting);
      await controller.deny();
      expect(controller.phase, ControlledPhase.idle);

      final FakeHostProcess late = FakeHostProcess();
      pending.complete(late);
      await allowing;
      expect(late.killed, isTrue, reason: '授权已经撤回，这一轮进程不该继续存在');
      expect(controller.phase, ControlledPhase.idle);
      controller.dispose();
    });
    test('没有配对码就不起宿主：码是唯一凭证，自动编一个等于没人知道凭证是什么', () async {
      final FakeLauncher launcher = FakeLauncher();
      final ControlledSessionController controller = ControlledSessionController(hostInstances: FakeHostInstanceService(), 
        launcher: launcher,
        fixedPairCode: () => '',
      );
      expect(controller.hasPairCode, isFalse);
      await controller.allow();
      expect(controller.phase, ControlledPhase.failed);
      expect(controller.failureMessage, contains('还没有设定配对码'));
      expect(launcher.started, isEmpty);
      controller.dispose();
    });

  });

  test('信令状态以宿主自报为准：选了直连也不许把"其实在线"说成未启用（2026-12-18 现场）', () async {
    // 现场：宿主日志里 signaling_state state=online、signaling=100.27.204.28:8443，
    // 界面却写「信令：未启用（本次启动没挂信令…）」。根因是界面拿"自己选的直连"当事实。
    // 这条用例钉住新的顺序：宿主说过就按它说。
    final FakeLauncher launcher = FakeLauncher(
      settings: () => const ControlledSettings(pairCode: '246810'),
      signalingServer: () => null,
    );
    final ControlledSessionController controller = makeControlledController(
      launcher: launcher,
      signalingServer: () => null,
    );
    addTearDown(controller.dispose);
    controller.setListenMode(LinkMode.direct);
    await controller.allow();

    final FakeHostProcess process = launcher.started.single;
    await process.emit(
      'pair_code=<redacted> pair_code_len=6 device_id=host-1 candidate=10.0.0.2:7812 signaling=100.27.204.28:8443 tls=TLSv1.3',
    );
    await process.emit('signaling_state state=online attempt=0');
    await pumpEventQueue();

    expect(controller.signalingAddress, '100.27.204.28:8443',
        reason: '宿主说它挂在哪台，界面就该显示哪台');
    expect(controller.signalingLinkState?.name, 'online');
    expect(controller.signalingOnline, isTrue);

    // 宿主说这次没挂（signaling=:0 + disabled）：界面才可以说未启用。
    await process.emit(
      'pair_code=<redacted> pair_code_len=6 device_id=host-1 candidate=10.0.0.2:7812 signaling=:0 tls=TLSv1.3',
    );
    await process.emit('signaling_state state=disabled');
    await pumpEventQueue();
    expect(controller.signalingLinkState?.name, 'disabled');
    expect(controller.signalingOnline, isFalse);
  });

  group('连接方式决定这一轮怎么监听（用户 2026-12-18）', () {
    late FakeLauncher launcher;

    ControlledSessionController controllerIn(
      LinkMode mode, {
      SignalingServerEntry? server,
    }) {
      launcher = FakeLauncher(
        settings: () => const ControlledSettings(pairCode: '246810'),
        signalingServer: () => server,
      );
      final ControlledSessionController controller = ControlledSessionController(
        hostInstances: FakeHostInstanceService(),
        launcher: launcher,
        fixedPairCode: () => '246810',
        signalingServer: () => server,
        adoptedProbeInterval: null,
        externalWatchInterval: null,
        signalingTickerInterval: null,
      );
      addTearDown(controller.dispose);
      controller.setListenMode(mode);
      return controller;
    }

    test('直连：宿主只开端口，不带 --via-signaling（换服务器也不影响这一轮）', () async {
      final ControlledSessionController controller = controllerIn(
        LinkMode.direct,
        server: SignalingServerEntry(name: '生产', addr: '100.27.204.28:8443', pin: 'ab' * 32),
      );
      await controller.allow();
      await pumpEventQueue();

      expect(launcher.modes.single, LinkMode.direct);
      expect(launcher.argSets.single, isNot(contains('--via-signaling')));
      expect(launcher.argSets.single, isNot(contains('--tls-pin')));
      expect(launcher.argSets.single, contains('--listen'));
      // 直连时"注册到哪台"这个事实就是"没有"：界面不许再显示一个地址。
      expect(controller.signalingAddress, isNull);
    });

    test('信令：同一个按钮起出来的宿主带上服务器地址与 pin', () async {
      final SignalingServerEntry server =
          SignalingServerEntry(name: '生产', addr: '100.27.204.28:8443', pin: 'ab' * 32);
      final ControlledSessionController controller =
          controllerIn(LinkMode.signaling, server: server);
      await controller.allow();
      await pumpEventQueue();

      expect(launcher.modes.single, LinkMode.signaling);
      final List<String> args = launcher.argSets.single;
      expect(args, contains('--via-signaling'));
      expect(args[args.indexOf('--via-signaling') + 1], '100.27.204.28:8443');
      expect(args[args.indexOf('--tls-pin') + 1], 'ab' * 32);
      expect(controller.signalingAddress, '100.27.204.28:8443');
    });

    test('正在监听时换模式只影响下一次；本轮仍按启动时那条路显示', () async {
      final SignalingServerEntry server =
          SignalingServerEntry(name: '生产', addr: '100.27.204.28:8443', pin: 'ab' * 32);
      final ControlledSessionController controller =
          controllerIn(LinkMode.signaling, server: server);
      await controller.allow();
      await pumpEventQueue();
      await launcher.started.single.emit('port=7812');
      await pumpEventQueue();

      controller.setListenMode(LinkMode.direct);
      expect(controller.listenMode, LinkMode.direct);
      expect(controller.activeListenMode, LinkMode.signaling,
          reason: '这一轮已经按信令起了，界面不许立刻改口说自己是直连');
      expect(controller.signalingAddress, '100.27.204.28:8443');
      expect(launcher.started, hasLength(1), reason: '换模式本身不重启宿主');

      // 「立即重启」才让新模式生效。
      await controller.restartHost();
      await pumpEventQueue();
      expect(launcher.modes, <LinkMode>[LinkMode.signaling, LinkMode.direct]);
      expect(launcher.argSets.last, isNot(contains('--via-signaling')));
    });

    test('停止监听之后模式标注回到"没有这一轮"（下一次从头选）', () async {
      final ControlledSessionController controller = controllerIn(LinkMode.direct);
      await controller.allow();
      await pumpEventQueue();
      await launcher.started.single.emit('port=7812');
      await pumpEventQueue();
      expect(controller.activeListenMode, LinkMode.direct);

      await controller.deny();
      await pumpEventQueue();
      expect(controller.activeListenMode, isNull);
      expect(controller.listenMode, LinkMode.direct, reason: '用户选的那一档留着，下次还用');
    });
  });

  group('本机已在运行的被控端：看得见、能接管、能停掉', () {
    test('进入被控页盘点一次就能看见它（不再"界面说未启动、进程却在跑"）', () async {
      final FakeHostInstanceService hostInstances = FakeHostInstanceService(
        surveyResult: HostInstanceSurvey(adoptable: runningHostConflict(kind: HostConflictKind.adoptable)),
      );
      final ControlledSessionController controller = ControlledSessionController(
        hostInstances: hostInstances,
        launcher: FakeLauncher(),
        fixedPairCode: () => '246810',
        adoptedProbeInterval: null,
      );
      addTearDown(controller.dispose);

      expect(controller.runningHost, isNull, reason: '还没盘点过就不该编一个出来');
      await controller.refreshInventory();
      expect(controller.runningHost?.pid, 4242);
      expect(controller.runningHost?.record?.port, 7812);
      expect(controller.phase, ControlledPhase.idle, reason: '只是盘点，不改授权状态');
    });

    test('deny 在途时 dispose：旧 deny 返回后不许再改阶段/挂探活（D-09）', () async {
      final Completer<bool> stopGate = Completer<bool>();
      final _GatedStopHostInstances hostInstances = _GatedStopHostInstances(
        surveyResult: HostInstanceSurvey(
            adoptable: runningHostConflict(kind: HostConflictKind.adoptable)),
        stopGate: stopGate,
      );
      final ControlledSessionController controller = ControlledSessionController(
        hostInstances: hostInstances,
        launcher: FakeLauncher(),
        fixedPairCode: () => '246810',
        adoptedProbeInterval: null,
        externalWatchInterval: const Duration(seconds: 2),
      );
      await controller.refreshInventory();
      await controller.adoptRunningHost();
      expect(controller.phase, ControlledPhase.waiting);

      final Future<void> denying = controller.deny();
      await Future<void>.delayed(Duration.zero);
      expect(controller.phase, ControlledPhase.stopping);
      controller.dispose();
      stopGate.complete(true);
      await denying;
      expect(controller.phase, ControlledPhase.stopping,
          reason: 'dispose 之后旧 deny 不许把阶段改回 idle（也不许重新挂探活定时器）');
    });

    test('deny 在途时新一轮接管：旧 deny 返回后不许把新授权清掉（D-09）', () async {
      final Completer<bool> stopGate = Completer<bool>();
      final _GatedStopHostInstances hostInstances = _GatedStopHostInstances(
        surveyResult: HostInstanceSurvey(
            adoptable: runningHostConflict(kind: HostConflictKind.adoptable)),
        stopGate: stopGate,
      );
      final ControlledSessionController controller = ControlledSessionController(
        hostInstances: hostInstances,
        launcher: FakeLauncher(),
        fixedPairCode: () => '246810',
        adoptedProbeInterval: null,
      );
      addTearDown(controller.dispose);
      await controller.refreshInventory();
      await controller.adoptRunningHost();
      final Future<void> denying = controller.deny();
      await Future<void>.delayed(Duration.zero);
      expect(controller.phase, ControlledPhase.stopping);

      // 用户在 stop 还没回来时又接管了一次（新一轮授权）。
      await controller.adoptRunningHost();
      expect(controller.phase, ControlledPhase.waiting);
      expect(controller.pairCode, '246810');

      stopGate.complete(true);
      await denying;
      expect(controller.phase, ControlledPhase.waiting, reason: '旧 deny 不许把新一轮打回 idle');
      expect(controller.pairCode, '246810');
    });

    test('「接管它」走 exit 3 同一条判定：不新起进程，状态进入等待', () async {
      final FakeLauncher launcher = FakeLauncher();
      final FakeHostInstanceService hostInstances = FakeHostInstanceService(
        surveyResult: HostInstanceSurvey(adoptable: runningHostConflict(kind: HostConflictKind.adoptable)),
      );
      final ControlledSessionController controller = ControlledSessionController(
        hostInstances: hostInstances,
        launcher: launcher,
        fixedPairCode: () => '246810',
        adoptedProbeInterval: null,
      );
      addTearDown(controller.dispose);

      await controller.refreshInventory();
      await controller.adoptRunningHost();
      expect(controller.isAdopted, isTrue);
      expect(controller.adoptedHostPid, 4242);
      expect(controller.phase, ControlledPhase.waiting);
      expect(launcher.started, isEmpty, reason: '接管＝用已在的那个，不是再起一个');
    });

    test('接管之后日志从磁盘追读：有动态、新行仍然进来', () async {
      // 用户 2026-12-11 现场：接管一台已在跑的宿主之后，「宿主日志」空白、清空按钮还是灰的。
      // 根因是接管路径没有进程句柄 → 没有 stdout → 日志缓冲永远空。修法是按 PID 追读磁盘上的
      // 那一份 host-<ts>.log；这条用例把「有动态 / 新行还能来」两件事钉在一起。
      final Directory dir = Directory.systemTemp.createTempSync('nycdesk-adopt-log-');
      addTearDown(() {
        if (dir.existsSync()) {
          dir.deleteSync(recursive: true);
        }
      });
      final File logFile = File('${dir.path}${Platform.pathSeparator}host-20261211-170000.log');
      logFile.writeAsStringSync(
        '2026-12-11T17:00:00.000000 out host_instance pid=4242 lock=adopted owner_pid=4242\n'
        '2026-12-11T17:00:00.100000 out port=7812\n',
      );

      final LogBuffer log = memoryLogBuffer();
      final ControlledSessionController controller = ControlledSessionController(
        hostInstances: FakeHostInstanceService(
          surveyResult: HostInstanceSurvey(adoptable: runningHostConflict(kind: HostConflictKind.adoptable)),
        ),
        launcher: FakeLauncher(),
        fixedPairCode: () => '246810',
        uiLog: log,
        adoptedProbeInterval: null,
        // null = 关掉定时器，由用例手动 drain（否则断言在跟 1 秒的节拍赛跑）。
        adoptedLogPollInterval: null,
        adoptedLogPath: (int pid) async => logFile.path,
      );
      addTearDown(controller.dispose);

      await controller.refreshInventory();
      await controller.adoptRunningHost();
      await Future<void>.delayed(const Duration(milliseconds: 20));

      expect(log.lines.join('\n'), contains('[host] port=7812'),
          reason: '接管之后日志必须有动态，否则界面就是「一直空白」');

      logFile.writeAsStringSync('2026-12-11T17:00:05.000000 out session.start\n', mode: FileMode.append);
      await controller.adoptedLogTail?.drainOnce();
      expect(log.lines.join('\n'), contains('[host] session.start'),
          reason: '新行仍要追得到');
    });

    test('「停止它」核对 PID 后停掉，并把界面收回未启动', () async {
      final FakeHostInstanceService hostInstances = FakeHostInstanceService(
        surveyResult: HostInstanceSurvey(
          blocking: <HostInstanceConflict>[runningHostConflict(kind: HostConflictKind.orphan)],
        ),
      );
      final ControlledSessionController controller = ControlledSessionController(
        hostInstances: hostInstances,
        launcher: FakeLauncher(),
        fixedPairCode: () => '246810',
        adoptedProbeInterval: null,
      );
      addTearDown(controller.dispose);

      await controller.refreshInventory();
      expect(controller.runningHost?.kind, HostConflictKind.orphan);
      // 停完之后再盘点：本机就没有宿主了（真实实现同一个 PID 不会回来）。
      hostInstances.surveyResult = const HostInstanceSurvey();
      await controller.stopRunningHost();
      expect(hostInstances.stopped.single.$1, 4242);
      expect(hostInstances.stopped.single.$2, 99);
      expect(controller.runningHost, isNull);
      expect(controller.phase, ControlledPhase.idle);
    });

    test('停不掉就如实报失败，不假装它没了', () async {
      final FakeHostInstanceService hostInstances = FakeHostInstanceService(
        surveyResult: HostInstanceSurvey(
          blocking: <HostInstanceConflict>[runningHostConflict(kind: HostConflictKind.orphan)],
        ),
        stopResult: false,
      );
      final ControlledSessionController controller = ControlledSessionController(
        hostInstances: hostInstances,
        launcher: FakeLauncher(),
        fixedPairCode: () => '246810',
        adoptedProbeInterval: null,
      );
      addTearDown(controller.dispose);

      await controller.refreshInventory();
      await controller.stopRunningHost();
      expect(controller.phase, ControlledPhase.failed);
      expect(controller.failureMessage, contains('没能停掉'));
    });

    test('没有配对码就不接管：接管要显示配对码，猜一个等于伪造凭证', () async {
      final FakeHostInstanceService hostInstances = FakeHostInstanceService(
        surveyResult: HostInstanceSurvey(adoptable: runningHostConflict(kind: HostConflictKind.adoptable)),
      );
      final ControlledSessionController controller = ControlledSessionController(
        hostInstances: hostInstances,
        launcher: FakeLauncher(),
        fixedPairCode: () => '',
        adoptedProbeInterval: null,
      );
      addTearDown(controller.dispose);

      await controller.refreshInventory();
      await controller.adoptRunningHost();
      expect(controller.isAdopted, isFalse);
      expect(controller.phase, ControlledPhase.failed);
    });
  });
}

class _SlowLauncher implements ControlledHostLauncher {
  _SlowLauncher(this.pending);

  final Completer<ControlledHostProcess> pending;

  @override
  HostLaunchDescriptor? describe({required String pairCode, required LinkMode mode}) => null;

  @override
  Future<ControlledHostProcess> start({required String pairCode, required LinkMode mode}) =>
      pending.future;
}
