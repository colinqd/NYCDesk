// FfiCameraGateway：把「对端回了什么」翻译成界面能用的三种结局。
//
// 每个用例都在守一条会让人做错决定的行为：
//   * 按下按钮真的发出了 camera_start（否则界面是装饰品）；
//   * denied 是**单独**一种结局，而且只发一次请求（自动重试会把"对面拒绝"变成"一直转圈"）；
//   * 关窗真的发出 camera_stop 并释放纹理（否则用户以为关了，其实还开着）。

import 'dart:async';

import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/native/ffi.dart';
import 'package:nycdesk_desktop_ui/native/texture_registrar.dart';
import 'package:nycdesk_desktop_ui/src/camera/camera_ffi_gateway.dart';
import 'package:nycdesk_desktop_ui/src/camera/camera_window.dart';

import 'support/camera_fakes.dart';

/// 注册可挂起的纹理注册器：复现「注册期间 dispose」（D-12）。
class _GatedRegistrar implements NativeTextureRegistrar {
  final Completer<int?> gate = Completer<int?>();
  int unregistrations = 0;

  @override
  Future<int?> register({
    required int token,
    required int sharedHandle,
    required int width,
    required int height,
  }) =>
      gate.future;

  @override
  Future<void> markFrame(int engineTextureId) async {}

  @override
  Future<void> unregister(int engineTextureId) async => unregistrations++;
}

void main() {
  late FakeCameraChannel channel;
  late RecordingTextureRegistrar registrar;
  late FfiCameraGateway gateway;

  setUp(() {
    channel = FakeCameraChannel();
    registrar = RecordingTextureRegistrar();
    gateway = FfiCameraGateway(
      channel: channel,
      registrar: registrar,
      startTimeout: const Duration(seconds: 2),
    );
  });

  tearDown(() async {
    gateway.dispose();
    await channel.close();
  });

  test('没有摄像头导出时 available=false：界面据此不显示入口', () {
    final FakeCameraChannel bare = FakeCameraChannel(supported: false);
    final FfiCameraGateway local = FfiCameraGateway(channel: bare, registrar: registrar);
    expect(local.available, isFalse);
    local.dispose();
  });

  test('start 发出 camera_start；对端回 streaming 后纹理注册成功', () async {
    final Future<void> started = gateway.start();
    expect(channel.starts, 1);
    expect(channel.lastCameraId, isEmpty, reason: '空 id = 让被控端选第一台，不猜');

    channel.emitState(nycdeskCameraStateStreaming, width: 640, height: 480, fps: 15);
    await started;
    await Future<void>.delayed(Duration.zero);

    expect(channel.texturesCreated, 1);
    expect(registrar.registrations, 1);
    expect(gateway.textureId.value, registrar.engineId);

    channel.emitFrame();
    await Future<void>.delayed(Duration.zero);
    expect(registrar.markFrames, 1, reason: '有帧就要让引擎重绘，否则纹理停在第一帧');
  });

  test('denied 抛出 CameraDeniedException，且不会自动重试', () async {
    final Future<void> started = gateway.start();
    channel.emitState(nycdeskCameraStateDenied, message: 'start with --allow-camera');

    await expectLater(started, throwsA(isA<CameraDeniedException>()));
    expect(channel.starts, 1, reason: '对面拒绝再点也还是拒绝：网关不许自己重试');
    expect(gateway.textureId.value, isNull, reason: '被拒绝时不该建一块空纹理');
  });

  test('denied 的文案不替被控端下结论：系统挡住与它没允许在协议里是同一个码', () async {
    // F3（2026-12-21）：Windows 机器级隐私策略把摄像头关了，被控端自己的授权是开的，
    // 但协议里两种成因都是 CAMERA_DENIED，桌面侧拿不到 camera_list.allowed。
    // 旧文案写死「对方未允许打开摄像头」—— 用户照着去电脑端开开关，那个开关本来就是开的。
    final Future<void> started = gateway.start();
    channel.emitState(nycdeskCameraStateDenied, message: 'camera access is blocked on this host');

    Object? failure;
    try {
      await started;
    } on Object catch (error) {
      failure = error;
    }
    expect(failure, isA<CameraDeniedException>());
    final String text = (failure! as CameraDeniedException).message;
    expect(text, contains('camera access is blocked on this host'),
        reason: '被控端给的原话必须原样带上：它是唯一知道成因的一方');
    expect(text, isNot(contains('对方未允许')), reason: '不许替被控端断言成因');
    expect(text, contains('Windows 隐私设置'), reason: '两种成因都成立的那一句动作要在');
  });

  test('error 与 denied 分开：前者是一般失败，界面可以再试一次', () async {
    final Future<void> started = gateway.start();
    channel.emitState(nycdeskCameraStateError, message: 'camera enumeration failed');

    await expectLater(started, throwsA(isA<StateError>()));
    expect(channel.starts, 1);
  });

  test('对端一直不回话：超时，而不是永远转圈', () async {
    final FfiCameraGateway tight = FfiCameraGateway(
      channel: channel,
      registrar: registrar,
      startTimeout: const Duration(milliseconds: 30),
    );
    await expectLater(tight.start(), throwsA(isA<Object>()));
    tight.dispose();
  });

  test('stop 结算悬着的 start：调用方不用等到 12 秒超时', () async {
    final Future<void> started = gateway.start();
    // 先挂断言再停：取消是同步结算的，晚一步挂就会把它当成未处理异常。
    final Future<void> expectation = expectLater(started, throwsA(isA<CameraStartCancelledException>()));
    await gateway.stop();
    await expectation;
  });

  test('dispose 结算悬着的 start', () async {
    final FfiCameraGateway local = FfiCameraGateway(
      channel: channel,
      registrar: registrar,
      startTimeout: const Duration(seconds: 30),
    );
    final Future<void> started = local.start();
    final Future<void> expectation = expectLater(started, throwsA(isA<CameraStartCancelledException>()));
    local.dispose();
    await expectation;
  });

  test('dispose 停流并释放纹理（D-12）', () async {
    final Future<void> started = gateway.start();
    channel.emitState(nycdeskCameraStateStreaming);
    await started;
    await Future<void>.delayed(Duration.zero);
    expect(registrar.registrations, 1);

    gateway.dispose();
    await Future<void>.delayed(Duration.zero);
    expect(channel.stops, 1, reason: 'dispose 必须发 camera_stop');
    expect(registrar.unregistrations, 1, reason: 'dispose 必须注销引擎纹理');
    expect(channel.texturesReleased, 1, reason: 'dispose 必须释放 native 纹理');
  });

  test('重复 streaming 事件只建一块纹理（D-12）', () async {
    final Future<void> started = gateway.start();
    channel.emitState(nycdeskCameraStateStreaming);
    channel.emitState(nycdeskCameraStateStreaming);
    await started;
    await Future<void>.delayed(Duration.zero);
    expect(channel.texturesCreated, 1);
    expect(registrar.registrations, 1);
  });

  test('注册期间 dispose：注销已注册的引擎纹理且 native 纹理只释放一次（D-12）', () async {
    final _GatedRegistrar gated = _GatedRegistrar();
    final FfiCameraGateway local = FfiCameraGateway(channel: channel, registrar: gated);
    final Future<void> started = local.start();
    channel.emitState(nycdeskCameraStateStreaming);
    await started;
    await Future<void>.delayed(Duration.zero);
    expect(channel.texturesCreated, 1);

    local.dispose();
    gated.gate.complete(88);
    await Future<void>.delayed(Duration.zero);
    await Future<void>.delayed(Duration.zero);
    expect(gated.unregistrations, 1, reason: 'dispose 后注册返回的引擎纹理必须注销');
    expect(channel.texturesReleased, 1, reason: 'native 纹理只释放一次（不重复释放）');
  });

  test('stop 发出 camera_stop 并注销/释放纹理', () async {
    final Future<void> started = gateway.start();
    channel.emitState(nycdeskCameraStateStreaming);
    await started;
    await Future<void>.delayed(Duration.zero);
    expect(registrar.registrations, 1);

    await gateway.stop();
    expect(channel.stops, 1, reason: '关窗就是 camera_stop');
    expect(registrar.unregistrations, 1);
    expect(channel.texturesReleased, 1);
    expect(gateway.textureId.value, isNull);
  });

  test('起流命令没发出去时立刻报错，不会挂在等状态上', () async {
    channel.startResult = nycdeskErrUnsupported;
    await expectLater(gateway.start(), throwsA(isA<StateError>()));
    expect(channel.starts, 1);
  });

  test('会话未建立时拒绝起流，而不是发一条没人收的请求', () async {
    channel.available = false;
    await expectLater(gateway.start(), throwsA(isA<StateError>()));
    expect(channel.starts, 0);
  });

  test('遮挡状态随 streaming 事件更新，解除后自动消失', () async {
    final Future<void> started = gateway.start();
    channel.emitState(nycdeskCameraStateStreaming, occluded: true);
    await started;
    await Future<void>.delayed(Duration.zero);
    expect(gateway.occluded.value, isTrue, reason: '对端报 occluded=true 时界面要显示遮挡提示');

    channel.emitState(nycdeskCameraStateStreaming, occluded: false);
    await Future<void>.delayed(Duration.zero);
    expect(gateway.occluded.value, isFalse, reason: '遮挡解除后提示必须自动消失');
  });

  test('非 streaming 状态清掉遮挡提示', () async {
    final Future<void> started = gateway.start();
    channel.emitState(nycdeskCameraStateStreaming, occluded: true);
    await started;
    await Future<void>.delayed(Duration.zero);
    expect(gateway.occluded.value, isTrue);

    channel.emitState(nycdeskCameraStateError, message: 'camera enumeration failed');
    await Future<void>.delayed(Duration.zero);
    expect(gateway.occluded.value, isFalse, reason: '停流/出错后旧提示不能留在窗口上');
  });

  test('stop 清掉遮挡状态', () async {
    final Future<void> started = gateway.start();
    channel.emitState(nycdeskCameraStateStreaming, occluded: true);
    await started;
    await Future<void>.delayed(Duration.zero);
    expect(gateway.occluded.value, isTrue);

    await gateway.stop();
    expect(gateway.occluded.value, isFalse);
  });
}
