import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/controlled/controlled_host.dart';
import 'package:nycdesk_desktop_ui/src/controlled/signaling_line.dart';

// 本体：信令那一行是**一句话、一个状态**。
// 事故（NYCD-168 截图复核）：地址兜底 `(未配置)` 与状态词各自拼一段，宿主报 `online` 却没报
// 地址时，同一句里出现「(未配置)（已注册）」——用户没法判断到底挂没挂。
// 所以这里先钉四条互斥，再钉"任何一句里不许同时出现两个状态"。
void main() {
  const String addr = '100.27.204.28:8443';

  test('未配置（本次启动没挂信令）：只说直连，且不含任何"已注册/已停止"', () {
    final String line = controlledSignalingLine(
      address: null,
      state: ControlledSignalingLinkState.disabled,
    );
    expect(line, contains('未启用'));
    expect(line, contains('主控端只能直连'));
    expect(line, isNot(contains('已注册')));
    expect(line, isNot(contains('已停止')));
    expect(line, isNot(contains('正在注册')));
  });

  test('已配置、正在注册：说出地址与进度', () {
    final String line = controlledSignalingLine(
      address: addr,
      state: ControlledSignalingLinkState.reconnecting,
      attempt: 2,
      retryRemaining: const Duration(seconds: 4),
      reason: 'IoError',
    );
    expect(line, '正在注册到 $addr（第 2 次约 4 秒后重试；原因 IoError）');
    expect(line, isNot(contains('未配置')));
    expect(line, isNot(contains('未启用')));
    expect(line, isNot(contains('已注册')));
  });

  test('已注册：只说注册到哪台', () {
    expect(
      controlledSignalingLine(address: addr, state: ControlledSignalingLinkState.online),
      '已注册到 $addr',
    );
  });

  test('停止 / 失败：给出原因', () {
    expect(
      controlledSignalingLine(
        address: addr,
        state: ControlledSignalingLinkState.stopped,
        reason: 'IoError',
      ),
      '已停止：原注册到 $addr；原因 IoError',
    );
    final String failed = controlledSignalingLine(
      address: null,
      state: ControlledSignalingLinkState.reconnecting,
      attempt: 3,
      retryRemaining: const Duration(seconds: 8),
      reason: 'TlsPinMismatch',
    );
    expect(failed, contains('注册失败'));
    expect(failed, contains('原因 TlsPinMismatch'));
  });

  test('宿主报了 online 却没报地址：不说"(未配置)"，说"未报告服务器地址"', () {
    final String line = controlledSignalingLine(
      address: null,
      state: ControlledSignalingLinkState.online,
    );
    expect(line, contains('已注册'));
    expect(line, contains('宿主未报告服务器地址'));
    expect(line, isNot(contains('未配置')));
    expect(line, isNot(contains('未启用')));
  });

  test('还没收到状态行：有地址=正在注册（未报告结果），没地址=状态未知，都不许说未启用', () {
    // 用户 2026-12-18 现场：宿主日志写着 signaling_state state=online，界面却写「未启用」。
    // 根因之一就是这里——null（宿主还没说）= 被当成了"宿主说了没挂"。null 只表示不知道。
    expect(
      controlledSignalingLine(address: addr, state: null),
      '正在注册到 $addr（宿主尚未报告结果）',
    );
    expect(
      controlledSignalingLine(address: null, state: null, fileError: '缺少 signaling.json'),
      contains('缺少 signaling.json'),
    );
    final String unknown = controlledSignalingLine(address: null, state: null);
    expect(unknown, contains('状态未知'));
    expect(unknown, isNot(contains('未启用')));
  });

  test('任何一句话里不同时出现两个状态词（互斥）', () {
    const List<String> states = <String>['未启用', '状态未知', '正在注册', '已注册', '已停止', '注册失败'];
    final List<String?> addresses = <String?>[null, addr];
    final List<ControlledSignalingLinkState?> all = <ControlledSignalingLinkState?>[
      ControlledSignalingLinkState.disabled,
      ControlledSignalingLinkState.reconnecting,
      ControlledSignalingLinkState.online,
      ControlledSignalingLinkState.stopped,
      null,
    ];
    for (final String? address in addresses) {
      for (final ControlledSignalingLinkState? state in all) {
        final String line = controlledSignalingLine(
          address: address,
          state: state,
          attempt: 1,
          retryRemaining: const Duration(seconds: 3),
          reason: 'IoError',
        );
        final List<String> hits =
            states.where((String word) => line.contains(word)).toList(growable: false);
        // 「未启用」与「未配置」是同一件事的两种说法，允许同时出现；其余词必须唯一。
        final List<String> distinct = hits
            .where((String word) => word != '未启用')
            .toSet()
            .toList(growable: false);
        expect(distinct.length, lessThanOrEqualTo(1),
            reason: '「$line」同时说了 $distinct（address=$address state=$state）');
        expect(line, isNot(contains('(未配置)')));
      }
    }
  });

  test('状态词也是互斥的单个词（路由行用它）', () {
    expect(signalingStateWord(ControlledSignalingLinkState.online), '已注册');
    expect(signalingStateWord(ControlledSignalingLinkState.reconnecting), '注册中');
    expect(signalingStateWord(ControlledSignalingLinkState.stopped), '已停止');
    expect(signalingStateWord(ControlledSignalingLinkState.disabled), '未启用');
    expect(signalingStateWord(null), '注册中');
  });
}
