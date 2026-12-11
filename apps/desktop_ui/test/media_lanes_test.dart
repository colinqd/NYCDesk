// lane 状态机的穷举测试：迁移规则是「按钮灰/亮」的唯一来源，错一条界面就会
// 在错误的时候可点。这里不挂 widget（纯 Dart 类），每条用例只回答一个问题。

import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/protocol/gen/errors_gen.dart';
import 'package:nycdesk_desktop_ui/src/session/media_lanes.dart';

void main() {
  test('四路初始都是 off', () {
    final MediaLanes lanes = MediaLanes();
    for (final MediaLane lane in MediaLane.values) {
      expect(lanes.statusOf(lane), MediaLaneStatus.off, reason: '$lane 一开始不能是开着的');
    }
    expect(lanes.anyOn, isFalse);
  });

  test('off → starting → on 是合法链，每次变化只回调一次', () {
    int calls = 0;
    final MediaLanes lanes = MediaLanes(onChanged: () => calls++);

    expect(lanes.begin(MediaLane.desktop), isTrue);
    expect(lanes.statusOf(MediaLane.desktop).phase, MediaLanePhase.starting);
    expect(calls, 1);

    expect(lanes.succeed(MediaLane.desktop), isTrue);
    expect(lanes.statusOf(MediaLane.desktop).isOn, isTrue);
    expect(lanes.anyOn, isTrue);
    expect(calls, 2);
  });

  test('非法的成功/失败被拒绝，状态一个字节都不变', () {
    int calls = 0;
    final MediaLanes lanes = MediaLanes(onChanged: () => calls++);

    expect(lanes.succeed(MediaLane.camera), isFalse, reason: '没开始就成功 = 凭空出现画面');
    expect(lanes.fail(MediaLane.camera, 'x'), isFalse, reason: '没开始就失败 = 凭空出现原因');
    expect(lanes.statusOf(MediaLane.camera), MediaLaneStatus.off);
    expect(calls, 0);
  });

  test('starting 期间不能再次 begin（防重复下发 camera_start）', () {
    final MediaLanes lanes = MediaLanes();
    expect(lanes.begin(MediaLane.camera), isTrue);
    expect(lanes.begin(MediaLane.camera), isFalse);
    expect(lanes.statusOf(MediaLane.camera).isStarting, isTrue);
  });

  test('on 不能直接回 starting：要先 off', () {
    final MediaLanes lanes = MediaLanes();
    lanes.begin(MediaLane.audio);
    lanes.succeed(MediaLane.audio);

    expect(lanes.begin(MediaLane.audio), isFalse, reason: '开着再开就是第二条流');
    expect(lanes.turnOff(MediaLane.audio), isTrue);
    expect(lanes.begin(MediaLane.audio), isTrue);
  });

  test('失败带原因；重试从 failed 出发也是合法的', () {
    final MediaLanes lanes = MediaLanes();
    lanes.begin(MediaLane.mute);
    expect(lanes.fail(MediaLane.mute, '本版暂未实现，见 COL-255'), isTrue);

    final MediaLaneStatus failed = lanes.statusOf(MediaLane.mute);
    expect(failed.phase, MediaLanePhase.failed);
    expect(failed.reason, '本版暂未实现，见 COL-255');

    expect(lanes.begin(MediaLane.mute), isTrue, reason: 'failed 之后允许用户再点一次');
    expect(lanes.statusOf(MediaLane.mute).reason, isNull, reason: '重新开始后旧原因必须清掉');
  });

  test('迟到结果：用户取消后 start 才回来，succeed 被丢弃', () {
    final MediaLanes lanes = MediaLanes();
    lanes.begin(MediaLane.camera);
    lanes.turnOff(MediaLane.camera);

    expect(lanes.succeed(MediaLane.camera), isFalse);
    expect(lanes.statusOf(MediaLane.camera).isOff, isTrue);
  });

  test('resetAll 把混合状态一次收回 off，且只回调一次', () {
    int resetCalls = 0;
    final MediaLanes lanes = MediaLanes(onChanged: () => resetCalls++);
    lanes.begin(MediaLane.camera);
    lanes.succeed(MediaLane.camera);
    lanes.begin(MediaLane.desktop);
    lanes.succeed(MediaLane.desktop);
    lanes.begin(MediaLane.audio);
    resetCalls = 0;

    lanes.resetAll();
    expect(lanes.anyOn, isFalse);
    for (final MediaLane lane in MediaLane.values) {
      expect(lanes.statusOf(lane).isOff, isTrue);
    }
    expect(resetCalls, 1, reason: '一次断线只该重建一次界面');

    lanes.resetAll();
    expect(resetCalls, 1, reason: '已经是 off 时不能反复通知');
  });

  test('resetAll 换代：旧代的异步结论可以据此整个丢弃', () {
    final MediaLanes lanes = MediaLanes();
    final int before = lanes.generation;
    expect(lanes.isCurrent(before), isTrue);

    lanes.resetAll();
    expect(lanes.generation, before + 1);
    expect(lanes.isCurrent(before), isFalse, reason: '断开之后旧会话的结论必须作废');
    expect(lanes.isCurrent(lanes.generation), isTrue);
  });

  test('四路本来都是 off 时，resetAll 也要换代（否则旧回调无法识别）', () {
    final MediaLanes lanes = MediaLanes();
    final int before = lanes.generation;
    lanes.resetAll();
    expect(lanes.generation, before + 1);
    expect(lanes.anyOn, isFalse);
  });

  test('mediaErrorText 取 errors.toml 的原文，只去掉变更标记', () {
    expect(mediaErrorText(ProtocolErrorCode.cameraDenied), startsWith('被控端未授权摄像头'));
    expect(mediaErrorText(ProtocolErrorCode.cameraDenied), isNot(contains('新增：')));
    expect(
      mediaErrorText(ProtocolErrorCode.authFailed),
      '认证失败：密码/PAKE 校验不通过，禁止重试同一凭据',
      reason: '老错误码没有变更标记，必须原样返回',
    );
  });
}
