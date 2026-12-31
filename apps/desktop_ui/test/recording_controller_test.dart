import 'dart:io' show Platform;

import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/native/desktop_native.dart';
import 'package:nycdesk_desktop_ui/native/ffi.dart';
import 'package:nycdesk_desktop_ui/src/session/recording_controller.dart';

import 'support/recording_fakes.dart';

const String _dir = 'D:/tmp/NYCD-500/Videos/NYCDesk';

RecordingController _controller(
  FakeRecordingChannel channel, {
  String Function()? directoryResolver,
}) =>
    RecordingController(
      channel: channel,
      directoryResolver: directoryResolver ?? () => _dir,
    );

void main() {
  test('默认落盘目录是 ~/Videos/NYCDesk（Win/Linux 同规则）', () {
    final String dir = defaultRecordingDirectory();
    expect(
      dir,
      endsWith('${Platform.pathSeparator}Videos${Platform.pathSeparator}NYCDesk'),
      reason: '与 Android Movies/NYCDesk 对应，Win/Linux 同一规则',
    );
  });

  test('构造先读留存快照：已在录的 native 状态不会被画成空闲', () {
    final FakeRecordingChannel channel = FakeRecordingChannel(
      retained: <RecordingKind, RecordingStatusSnapshot>{
        RecordingKind.desktop: const RecordingStatusSnapshot(
          state: nycdeskRecordStateRecording,
          frames: 12,
          bytes: 4096,
          durationMs: 800,
        ),
      },
      retainedPaths: <RecordingKind, String>{RecordingKind.desktop: 'C:/v/a.mp4'},
    );
    final RecordingController controller = _controller(channel);
    addTearDown(controller.dispose);
    addTearDown(channel.close);

    final RecordingView view = controller.viewOf(RecordingKind.desktop);
    expect(view.isRecording, isTrue);
    expect(view.frames, 12);
    expect(view.bytes, 4096);
    expect(view.durationMs, 800);
    expect(view.path, 'C:/v/a.mp4');
    expect(controller.actionLabel(RecordingKind.desktop), '停止录制远程桌面画面');
    expect(controller.viewOf(RecordingKind.camera).isIdle, isTrue,
        reason: '两路独立：桌面在录不代表摄像头在录');
  });

  test('开始/停止只入队：状态以事件为准，不乐观置位；封装完成提示已保存', () async {
    final FakeRecordingChannel channel = FakeRecordingChannel();
    final RecordingController controller = _controller(channel);
    addTearDown(controller.dispose);
    addTearDown(channel.close);
    final List<RecordingNotice> notices = <RecordingNotice>[];
    final sub = controller.notices.listen(notices.add);
    addTearDown(sub.cancel);

    expect(controller.actionLabel(RecordingKind.desktop), '录制远程桌面画面');
    await controller.toggle(RecordingKind.desktop);
    expect(channel.startKinds, <RecordingKind>[RecordingKind.desktop]);
    expect(channel.startDirectories, <String>[_dir]);
    expect(controller.viewOf(RecordingKind.desktop).isIdle, isTrue,
        reason: '点开始只入队：native 回事件之前不许乐观画成录制中');

    channel.emitState(RecordingKind.desktop,
        state: nycdeskRecordStateWaitingKeyframe);
    await Future<void>.delayed(Duration.zero);
    expect(controller.viewOf(RecordingKind.desktop).isWaiting, isTrue);
    expect(controller.actionLabel(RecordingKind.desktop), '停止录制远程桌面画面');

    channel.emitState(RecordingKind.desktop,
        state: nycdeskRecordStateRecording, frames: 3, bytes: 900, durationMs: 120);
    await Future<void>.delayed(Duration.zero);
    expect(controller.viewOf(RecordingKind.desktop).isRecording, isTrue);
    expect(controller.viewOf(RecordingKind.desktop).frames, 3);

    await controller.toggle(RecordingKind.desktop);
    expect(channel.stopKinds, <RecordingKind>[RecordingKind.desktop]);
    expect(controller.viewOf(RecordingKind.desktop).isRecording, isTrue,
        reason: '点停止也只入队：等 native 回 finalizing');

    channel.emitState(RecordingKind.desktop,
        state: nycdeskRecordStateFinalizing);
    await Future<void>.delayed(Duration.zero);
    expect(controller.viewOf(RecordingKind.desktop).isFinalizing, isTrue);
    expect(controller.actionLabel(RecordingKind.desktop), '正在保存…');
    expect(controller.canToggle(RecordingKind.desktop), isFalse,
        reason: '封装中按钮禁用，不可再点');

    channel.emitState(RecordingKind.desktop,
        state: nycdeskRecordStateIdle, path: 'C:/v/NYCDesk-screen-1.mp4');
    await Future<void>.delayed(Duration.zero);
    expect(controller.viewOf(RecordingKind.desktop).isIdle, isTrue);
    expect(controller.actionLabel(RecordingKind.desktop), '录制远程桌面画面');
    expect(notices, hasLength(1));
    expect(notices.single.saved, isTrue);
    expect(notices.single.text, '已保存：C:/v/NYCDesk-screen-1.mp4');
    expect(notices.single.path, 'C:/v/NYCDesk-screen-1.mp4');
  });

  test('开始被 native 拒绝：给出原因文案，状态保持空闲', () async {
    final FakeRecordingChannel channel = FakeRecordingChannel()
      ..startResult = nycdeskErrIo;
    final RecordingController controller = _controller(channel);
    addTearDown(controller.dispose);
    addTearDown(channel.close);
    final List<RecordingNotice> notices = <RecordingNotice>[];
    final sub = controller.notices.listen(notices.add);
    addTearDown(sub.cancel);

    final int rc = controller.start(RecordingKind.camera);
    await Future<void>.delayed(Duration.zero);
    expect(rc, nycdeskErrIo);
    expect(controller.viewOf(RecordingKind.camera).isIdle, isTrue);
    expect(notices, hasLength(1));
    expect(notices.single.saved, isFalse);
    expect(notices.single.text, contains('保存失败'));
  });

  test('等关键帧超时失败：错误文案可见，按钮恢复可再录', () async {
    final FakeRecordingChannel channel = FakeRecordingChannel();
    final RecordingController controller = _controller(channel);
    addTearDown(controller.dispose);
    addTearDown(channel.close);
    final List<RecordingNotice> notices = <RecordingNotice>[];
    final sub = controller.notices.listen(notices.add);
    addTearDown(sub.cancel);

    controller.start(RecordingKind.desktop);
    channel.emitState(RecordingKind.desktop,
        state: nycdeskRecordStateWaitingKeyframe);
    await Future<void>.delayed(Duration.zero);
    channel.emitState(RecordingKind.desktop,
        state: nycdeskRecordStateFailed, message: '未等到关键帧：请确认画面正在推流');
    await Future<void>.delayed(Duration.zero);

    expect(controller.viewOf(RecordingKind.desktop).isFailed, isTrue);
    expect(controller.actionLabel(RecordingKind.desktop), '录制远程桌面画面');
    expect(controller.canToggle(RecordingKind.desktop), isTrue,
        reason: '失败后允许再点一次重试');
    expect(notices.last.text, '未等到关键帧：请确认画面正在推流');
    expect(notices.last.saved, isFalse);
  });

  test('分辨率变化：保留已录部分并停，提示原因与保存路径', () async {
    final FakeRecordingChannel channel = FakeRecordingChannel();
    final RecordingController controller = _controller(channel);
    addTearDown(controller.dispose);
    addTearDown(channel.close);
    final List<RecordingNotice> notices = <RecordingNotice>[];
    final sub = controller.notices.listen(notices.add);
    addTearDown(sub.cancel);

    channel.emitState(RecordingKind.desktop,
        state: nycdeskRecordStateRecording);
    await Future<void>.delayed(Duration.zero);
    channel.emitState(RecordingKind.desktop,
        state: nycdeskRecordStateFinalizing);
    await Future<void>.delayed(Duration.zero);
    channel.emitState(RecordingKind.desktop,
        state: nycdeskRecordStateIdle,
        message: '分辨率已变化，已停止录制；请重新开始',
        path: 'C:/v/NYCDesk-screen-2.mp4');
    await Future<void>.delayed(Duration.zero);

    expect(notices, hasLength(1));
    expect(notices.single.saved, isTrue);
    expect(notices.single.text, contains('分辨率已变化'));
    expect(notices.single.text, contains('C:/v/NYCDesk-screen-2.mp4'));
  });

  test('取消等待关键帧：回空闲并提示未收到关键帧，不产生保存提示', () async {
    final FakeRecordingChannel channel = FakeRecordingChannel();
    final RecordingController controller = _controller(channel);
    addTearDown(controller.dispose);
    addTearDown(channel.close);
    final List<RecordingNotice> notices = <RecordingNotice>[];
    final sub = controller.notices.listen(notices.add);
    addTearDown(sub.cancel);

    channel.emitState(RecordingKind.camera,
        state: nycdeskRecordStateWaitingKeyframe);
    await Future<void>.delayed(Duration.zero);
    controller.stop(RecordingKind.camera);
    channel.emitState(RecordingKind.camera,
        state: nycdeskRecordStateIdle, message: '未收到关键帧，已取消录制');
    await Future<void>.delayed(Duration.zero);

    expect(controller.viewOf(RecordingKind.camera).isIdle, isTrue);
    expect(notices.single.saved, isFalse);
    expect(notices.single.text, '未收到关键帧，已取消录制');
  });

  test('老 DLL 没有录像导出：不显示入口、不调通道', () async {
    final FakeRecordingChannel channel =
        FakeRecordingChannel(recordingSupported: false);
    final RecordingController controller = _controller(channel);
    addTearDown(controller.dispose);
    addTearDown(channel.close);

    expect(controller.supported, isFalse);
    expect(controller.available, isFalse);
    expect(controller.actionLabel(RecordingKind.desktop), '本版本不支持录制');
    await controller.toggle(RecordingKind.desktop);
    expect(controller.start(RecordingKind.desktop), nycdeskErrUnsupported);
    expect(controller.stop(RecordingKind.desktop), nycdeskErrUnsupported);
    expect(channel.startKinds, isEmpty);
    expect(channel.stopKinds, isEmpty);
  });

  test('会话未建立：开始给出「会话未建立」提示且不调通道', () async {
    final FakeRecordingChannel channel =
        FakeRecordingChannel(recordingAvailable: false);
    final RecordingController controller = _controller(channel);
    addTearDown(controller.dispose);
    addTearDown(channel.close);
    final List<RecordingNotice> notices = <RecordingNotice>[];
    final sub = controller.notices.listen(notices.add);
    addTearDown(sub.cancel);

    expect(controller.canToggle(RecordingKind.desktop), isFalse);
    controller.start(RecordingKind.desktop);
    await Future<void>.delayed(Duration.zero);
    expect(channel.startKinds, isEmpty);
    expect(notices.single.text, contains('会话未建立'));
  });

  test('封装中再点开始/停止：忽略，不重复入队', () async {
    final FakeRecordingChannel channel = FakeRecordingChannel();
    final RecordingController controller = _controller(channel);
    addTearDown(controller.dispose);
    addTearDown(channel.close);

    channel.emitState(RecordingKind.desktop,
        state: nycdeskRecordStateFinalizing);
    await Future<void>.delayed(Duration.zero);
    await controller.toggle(RecordingKind.desktop);
    controller.start(RecordingKind.desktop);
    expect(controller.stop(RecordingKind.desktop), nycdeskOk);
    expect(channel.startKinds, isEmpty);
    expect(channel.stopKinds, isEmpty, reason: '封装中不重复发 stop（避免 BUSY 误报）');
  });

  test('空闲/失败时 stop 是幂等空操作，不调通道', () async {
    final FakeRecordingChannel channel = FakeRecordingChannel();
    final RecordingController controller = _controller(channel);
    addTearDown(controller.dispose);
    addTearDown(channel.close);

    expect(controller.stop(RecordingKind.desktop), nycdeskOk);
    channel.emitState(RecordingKind.camera,
        state: nycdeskRecordStateFailed, message: '未等到关键帧：请确认画面正在推流');
    await Future<void>.delayed(Duration.zero);
    expect(controller.stop(RecordingKind.camera), nycdeskOk);
    expect(channel.stopKinds, isEmpty);
  });

  test('会话结束：两路回空闲，不弹保存/失败提示', () async {
    final FakeRecordingChannel channel = FakeRecordingChannel();
    final RecordingController controller = _controller(channel);
    addTearDown(controller.dispose);
    addTearDown(channel.close);
    final List<RecordingNotice> notices = <RecordingNotice>[];
    final sub = controller.notices.listen(notices.add);
    addTearDown(sub.cancel);

    channel.emitState(RecordingKind.desktop,
        state: nycdeskRecordStateRecording);
    channel.emitState(RecordingKind.camera,
        state: nycdeskRecordStateRecording);
    await Future<void>.delayed(Duration.zero);
    controller.onSessionEnded();
    await Future<void>.delayed(Duration.zero);

    expect(controller.viewOf(RecordingKind.desktop).isIdle, isTrue);
    expect(controller.viewOf(RecordingKind.camera).isIdle, isTrue);
    expect(notices, isEmpty);
  });

  test('dispose：正在录的一路先发停止，之后迟到的事件不崩也不通知', () async {
    final FakeRecordingChannel channel = FakeRecordingChannel();
    final RecordingController controller = _controller(channel);
    addTearDown(channel.close);
    channel.emitState(RecordingKind.desktop,
        state: nycdeskRecordStateRecording);
    await Future<void>.delayed(Duration.zero);
    int notified = 0;
    controller.addListener(() => notified++);
    controller.dispose();
    expect(channel.stopKinds, <RecordingKind>[RecordingKind.desktop],
        reason: '销毁即停：不把录制器留在原地');
    channel.emitState(RecordingKind.desktop,
        state: nycdeskRecordStateFinalizing);
    await Future<void>.delayed(Duration.zero);
    expect(notified, 0);
  });
}
