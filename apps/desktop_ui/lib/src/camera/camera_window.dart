// 远端摄像头：会话里的一个小窗（主窗口内浮动），以及它的状态机。
//
// 为什么先做浮动小窗而不是真·独立窗口：独立窗口要另开一个 Flutter view（每平台一套），
// 而这里要解决的核心问题是"让对方看见我"——浮动小窗能立刻用，且不抢会话画面的焦点。
// 真要拆成独立窗口时，[CameraController] 与 [CameraWindow] 不必改，只换承载它的容器。
//
// 关闭窗口＝`camera_stop`：摄像头是"被看"的场景，关掉窗口却还开着摄像头，
// 等于用户以为自己已经关了。

import 'dart:async' show unawaited;

import 'package:flutter/foundation.dart' show ValueListenable;
import 'package:flutter/material.dart';

import '../../native/desktop_native.dart' show RecordingKind;
import '../session/media_lanes.dart' show CameraStreamParams;
import '../session/recording_controller.dart';
import '../theme/desktop_theme.dart' show kDanger;

/// 摄像头会话的状态。`denied` 与 `failed` 必须分开：前者是对面点了拒绝（不用重试），
/// 后者是本机/链路出错（值得重试一次）。
enum CameraState { off, starting, on, denied, failed }

abstract class CameraGateway {
  /// 起流。[params] 由会话页从会话上下文给出（默认 640×480 / 15 fps）。
  Future<void> start({CameraStreamParams params = const CameraStreamParams()});

  Future<void> stop();

  /// 后端是否接上了。false 时界面不显示开关，而不是显示一个永远失败的按钮。
  bool get available;
}

/// 能给出**画面**的摄像头网关（FFI v1.20 的共享纹理）。
///
/// 为什么单列一条接口而不是塞进 [CameraGateway]：`implements` 不会继承默认实现，
/// 把纹理塞进主接口会让每个只关心状态的假网关/未来网关都要补一行空实现；
/// 而小窗自己判断「这个网关有没有画面」也更诚实——没有画面的网关显示占位说明，
/// 与「本平台没有共享纹理」是同一种界面。
abstract class CameraTextureSource {
  /// 远端画面的引擎纹理 id；null = 还没有画面。
  ValueListenable<int?> get textureId;
}

/// 能报告「对端画面被遮挡」的网关（FFI v1.31 的 occluded 状态）。
///
/// 为什么单列一条接口而不是塞进 [CameraGateway]：与 [CameraTextureSource] 同一条理由——
/// 只关心状态的假网关不必补一行空实现；小窗自己判断网关有没有这条能力，没有就不画覆盖层。
abstract class CameraOcclusionSource {
  /// 对端画面是否被遮挡（硬件隐私开关/挡板/合盖）；遮挡解除后自动变 false。
  ValueListenable<bool> get occluded;
}



class UnavailableCameraGateway implements CameraGateway {
  const UnavailableCameraGateway();

  @override
  bool get available => false;

  @override
  Future<void> start({CameraStreamParams params = const CameraStreamParams()}) async =>
      throw UnsupportedError('摄像头后端未接入');

  @override
  Future<void> stop() async {}
}

/// 摄像头状态机。错误一律翻成界面上的明确一句话，不吞。
class CameraController extends ChangeNotifier {
  CameraController({required this.gateway});

  final CameraGateway gateway;

  CameraState _state = CameraState.off;
  String? _message;
  String? _peerName;

  /// 每一次 start/stop 的代次：晚到的起流结果只认自己那一代。
  ///
  /// 真实时序：网关的 start 可能悬 12 秒（FfiCameraGateway 的起流超时），期间用户可能
  /// 关窗、断开、甚至换了会话。旧 start 的结论回来时，不能把已经关掉/已销毁的状态改回去。
  int _epoch = 0;
  bool _disposed = false;

  bool _isCurrent(int epoch) => !_disposed && epoch == _epoch;

  /// 已销毁就不再通知：调试态下 `notifyListeners` 会直接断言，而迟到的摄像头回调
  /// 恰好会走到这里（PR #5 review 的现场）。
  void _notify() {
    if (!_disposed) {
      notifyListeners();
    }
  }

  CameraState get state => _state;
  String? get message => _message;
  String? get peerName => _peerName;

  bool get available => gateway.available;
  bool get visible => _state != CameraState.off;

  /// 小窗标题：必须写清是谁的摄像头 —— 屏幕上同时有会话画面和小窗时，
  /// 用户不该靠猜哪一个是哪一边的。
  String get title => _peerName == null || _peerName!.isEmpty
      ? '远端摄像头'
      : '$_peerName 的摄像头';

  Future<void> toggle() async {
    if (_disposed || !gateway.available) {
      return;
    }
    if (_state == CameraState.off || _state == CameraState.denied || _state == CameraState.failed) {
      await start();
    } else {
      await stop();
    }
  }

  Future<void> start({CameraStreamParams params = const CameraStreamParams()}) async {
    if (_disposed || !gateway.available) {
      return;
    }
    final int epoch = ++_epoch;
    _state = CameraState.starting;
    _message = null;
    _notify();
    try {
      await gateway.start(params: params);
      if (!_isCurrent(epoch)) {
        return;
      }
      _state = CameraState.on;
    } on CameraDeniedException catch (error) {
      if (!_isCurrent(epoch)) {
        return;
      }
      _state = CameraState.denied;
      _message = error.message;
    } on Object catch (error) {
      if (!_isCurrent(epoch)) {
        return;
      }
      _state = CameraState.failed;
      _message = '摄像头打不开：${error.toString()}';
    }
    _notify();
  }

  Future<void> stop() async {
    // 先换代：在途的 start 从此不是"当前"，它的结论回来时会被丢弃。
    final int epoch = ++_epoch;
    if (_state == CameraState.off) {
      return;
    }
    try {
      await gateway.stop();
    } on Object catch (error) {
      // 关不掉也要回到 off：界面停在"正在关"会让用户以为还在被看。
      if (_isCurrent(epoch)) {
        _message = '关闭摄像头时出错：${error.toString()}';
      }
    }
    if (!_isCurrent(epoch)) {
      return;
    }
    _state = CameraState.off;
    _notify();
  }

  /// 会话建立时记下对端名字，小窗标题用它。
  void bindPeer(String? name) {
    if (_disposed || _peerName == name) {
      return;
    }
    _peerName = name;
    _notify();
  }

  @override
  void dispose() {
    // 销毁即换代：任何还悬着的起流/停流结果都必须在 `_isCurrent` 上被挡掉。
    _disposed = true;
    _epoch++;
    super.dispose();
  }
}

/// 对端拒绝打开摄像头。单独一个类型：它不是"失败"，重试没有意义，
/// 文案必须说清"对方没允许"，而不是"打开失败，请重试"。
class CameraDeniedException implements Exception {
  // 缺省文案不许断言成因（F3）：协议里「被控端没允许」与「它的系统挡住了」是同一个
  // CAMERA_DENIED，只有被控端自己知道是哪一种，它给的原话由 [message] 带上来。
  const CameraDeniedException([this.message = '摄像头被拒绝']);

  final String message;

  @override
  String toString() => message;
}

/// 会话里的摄像头小窗。可拖动、可关闭；关闭即 `camera_stop`。
class CameraWindow extends StatefulWidget {
  const CameraWindow({
    super.key,
    required this.controller,
    this.recording,
    this.size = const Size(320, 200),
    this.initialOffset = const Offset(24, 120),
    this.onClose,
  });

  final CameraController controller;

  /// 录像控制器（v1.37，NYCD-500）。null = 本版本没有录像通道，标题行不出现录制按钮。
  /// 按钮只在「摄像头在推流 + 真的有画面（纹理 id>0）」时出现；Linux 主控端没有摄像头
  /// 画面通道（网关不是 [CameraTextureSource]），按钮自然隐藏。
  final RecordingController? recording;

  final Size size;

  /// 关窗动作。null = 直接停流（独立使用小窗时的默认）。
  ///
  /// 会话页传它，因为「关窗」不只停流：camera lane 必须一起回 off，
  /// 否则工具栏上那盏灯还亮着，用户以为自己还在看对端。
  final Future<void> Function()? onClose;

  /// 第一次出现的位置。默认让开会话页左上角的控制面板。
  final Offset initialOffset;

  @override
  State<CameraWindow> createState() => _CameraWindowState();
}

class _CameraWindowState extends State<CameraWindow> {
  late Offset _offset = widget.initialOffset;

  Future<void> _close() async {
    final Future<void> Function()? onClose = widget.onClose;
    if (onClose != null) {
      await onClose();
      return;
    }
    await widget.controller.stop();
  }

  @override
  Widget build(BuildContext context) {
    final ThemeData theme = Theme.of(context);
    return ListenableBuilder(
      listenable: widget.recording == null
          ? widget.controller
          : Listenable.merge(<Listenable>[widget.controller, widget.recording!]),
      builder: (BuildContext context, Widget? _) {
        final CameraController controller = widget.controller;
        if (!controller.visible) {
          // 必须是 Positioned：Stack 的尺寸由**非定位**子项决定，
          // 塞一个裸的 SizedBox.shrink 进去会让所在 Stack 塌成 0 宽，
          // 同层的控制面板随即在 `clamp(200, 0)` 上抛 ArgumentError。
          return const Positioned(left: 0, top: 0, width: 0, height: 0, child: SizedBox.shrink());
        }
        return Positioned(
          left: _offset.dx,
          top: _offset.dy,
          child: GestureDetector(
            onPanUpdate: (DragUpdateDetails details) =>
                setState(() => _offset += details.delta),
            child: Material(
              key: const Key('cameraWindow'),
              elevation: 8,
              borderRadius: BorderRadius.circular(10),
              color: theme.colorScheme.surface,
              child: SizedBox(
                width: widget.size.width,
                height: widget.size.height,
                child: Column(
                  crossAxisAlignment: CrossAxisAlignment.stretch,
                  children: <Widget>[
                    Padding(
                      padding: const EdgeInsets.fromLTRB(10, 4, 0, 4),
                      child: Row(
                        children: <Widget>[
                          Icon(Icons.videocam, size: 16, color: theme.colorScheme.primary),
                          const SizedBox(width: 6),
                          Expanded(
                            child: Text(
                              controller.title,
                              key: const Key('cameraWindowTitle'),
                              style: theme.textTheme.labelLarge,
                              overflow: TextOverflow.ellipsis,
                            ),
                          ),
                          if (widget.recording != null &&
                              controller.state == CameraState.on)
                            _buildRecordButton(theme, controller, widget.recording!),
                          IconButton(
                            key: const Key('cameraWindowClose'),
                            icon: const Icon(Icons.close, size: 18),
                            tooltip: '关闭摄像头',
                            onPressed: () => _close(),
                          ),
                        ],
                      ),
                    ),
                    Expanded(child: _buildBody(theme, controller)),
                  ],
                ),
              ),
            ),
          ),
        );
      },
    );
  }

  /// 录制按钮：只有「state=on + 真有画面（纹理 id>0）+ 通道支持」才出现。
  /// 录制中 = 红色停止方块，再点停止；封装中图标恢复原样并禁用。
  Widget _buildRecordButton(
    ThemeData theme,
    CameraController controller,
    RecordingController recording,
  ) {
    final CameraGateway gateway = controller.gateway;
    if (gateway is! CameraTextureSource || !recording.supported) {
      return const SizedBox.shrink();
    }
    return ValueListenableBuilder<int?>(
      valueListenable: (gateway as CameraTextureSource).textureId,
      builder: (BuildContext context, int? textureId, Widget? _) {
        if (textureId == null || textureId <= 0) {
          return const SizedBox.shrink();
        }
        final RecordingView view = recording.viewOf(RecordingKind.camera);
        final bool active = view.isActive;
        final bool canPress = recording.canToggle(RecordingKind.camera);
        return IconButton(
          key: const Key('cameraWindowRecord'),
          icon: Icon(
            active ? Icons.stop : Icons.fiber_manual_record,
            size: 18,
            color: active
                ? kDanger
                : canPress
                    ? theme.colorScheme.onSurfaceVariant
                    : theme.colorScheme.onSurface.withValues(alpha: 0.38),
          ),
          tooltip: recording.actionLabel(RecordingKind.camera),
          onPressed:
              canPress ? () => unawaited(recording.toggle(RecordingKind.camera)) : null,
        );
      },
    );
  }

  Widget _buildBody(ThemeData theme, CameraController controller) {
    switch (controller.state) {
      case CameraState.starting:
        return const Center(child: CircularProgressIndicator(strokeWidth: 2));
      case CameraState.denied:
        return _banner(theme, controller.message ?? '摄像头被拒绝', isError: true);
      case CameraState.failed:
        return _banner(theme, controller.message ?? '摄像头打不开', isError: true);
      case CameraState.on:
        // 有纹理就画真画面（FFI v1.20 的共享纹理）；没有就如实说"还没有画面"，
        // 绝不摆一个假的预览图 —— 那会让人以为摄像头在别人那边已经开了。
        final CameraGateway gateway = controller.gateway;
        final Widget placeholder = Center(
          child: Text(
            '画面由对端推送',
            key: const Key('cameraWindowPlaceholder'),
            style: theme.textTheme.bodySmall,
          ),
        );
        Widget body = placeholder;
        if (gateway is CameraTextureSource) {
          body = ValueListenableBuilder<int?>(
            valueListenable: (gateway as CameraTextureSource).textureId,
            builder: (BuildContext context, int? textureId, Widget? _) {
              if (textureId == null || textureId <= 0) {
                return placeholder;
              }
              return ClipRRect(
                key: const Key('cameraWindowTexture'),
                borderRadius: BorderRadius.circular(4),
                child: Texture(textureId: textureId),
              );
            },
          );
        }
        return _withOcclusion(theme, gateway, body);
      case CameraState.off:
        return const SizedBox.shrink();
    }
  }

  /// 遮挡覆盖层：只在网关报告 occluded=true 时出现，解除后自动消失。
  /// 文案必须给出用户能做的动作（打开被控端机身的隐私开关/挡板），而不是只说"黑屏"。
  Widget _withOcclusion(ThemeData theme, CameraGateway gateway, Widget child) {
    if (gateway is! CameraOcclusionSource) {
      return child;
    }
    return ValueListenableBuilder<bool>(
      valueListenable: (gateway as CameraOcclusionSource).occluded,
      builder: (BuildContext context, bool occluded, Widget? _) {
        if (!occluded) {
          return child;
        }
        return Stack(
          fit: StackFit.expand,
          children: <Widget>[
            child,
            Container(
              key: const Key('cameraOcclusionOverlay'),
              color: Colors.black.withValues(alpha: 0.72),
              alignment: Alignment.center,
              padding: const EdgeInsets.all(12),
              child: Text(
                '摄像头画面被遮挡：请打开被控端机身的摄像头隐私开关/挡板',
                key: const Key('cameraOcclusionText'),
                textAlign: TextAlign.center,
                style: theme.textTheme.bodySmall?.copyWith(color: Colors.white),
              ),
            ),
          ],
        );
      },
    );
  }

  Widget _banner(ThemeData theme, String text, {required bool isError}) {
    return Container(
      key: const Key('cameraWindowBanner'),
      padding: const EdgeInsets.all(12),
      alignment: Alignment.center,
      color: isError ? theme.colorScheme.errorContainer : null,
      child: Text(
        text,
        textAlign: TextAlign.center,
        style: theme.textTheme.bodySmall?.copyWith(
          color: isError ? theme.colorScheme.onErrorContainer : null,
        ),
      ),
    );
  }
}
