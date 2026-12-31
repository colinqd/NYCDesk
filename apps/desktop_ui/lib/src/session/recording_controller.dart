// 桌面端录像主控端控制器（v1.37，NYCD-498 / NYCD-500）。
//
// 语义与 Android RecorderHost 的 UI 那一半对齐：
//   * 两路独立：远程桌面（kind=desktop，stream 0）与摄像头画面（kind=camera，stream 1）；
//   * 单一状态源 = native 快照 + 事件（不乐观置位）：点开始/停止只入队，图标与 tooltip
//     一律按 native 回来的状态画；
//   * 录制中图标变红色停止方块，再点停止；封装中图标恢复原样并暂时禁用；
//   * 保存成功 / 失败 / 分辨率变化提示经 [notices] 交给页面弹 SnackBar；
//   * 老 DLL 没有这组导出（recordingSupported=false）时不显示入口。

import 'dart:async';
import 'dart:io' show Directory, Platform;

import 'package:flutter/foundation.dart';

import '../../native/desktop_native.dart';
import '../../native/ffi.dart'
    show
        RecordingStatusSnapshot,
        nycdeskErrBusy,
        nycdeskErrInvalidArgument,
        nycdeskErrIo,
        nycdeskErrUnsupported,
        nycdeskOk,
        nycdeskRecordStateFailed,
        nycdeskRecordStateFinalizing,
        nycdeskRecordStateIdle,
        nycdeskRecordStateRecording,
        nycdeskRecordStateWaitingKeyframe;
import '../platform/user_directories.dart' show userHomeDirectory;

/// 一路录制在界面上的状态（快照后的值，不是乐观置位）。
class RecordingView {
  const RecordingView({
    this.state = nycdeskRecordStateIdle,
    this.frames = 0,
    this.bytes = 0,
    this.durationMs = 0,
    this.message = '',
    this.path = '',
  });

  /// 见 nycdeskRecordState*。
  final int state;
  final int frames;
  final int bytes;
  final int durationMs;

  /// 最近一次失败/提示文案（成功时为空）。
  final String message;

  /// 最近一次保存的文件路径；空 = 还没有保存过。
  final String path;

  bool get isIdle => state == nycdeskRecordStateIdle;
  bool get isWaiting => state == nycdeskRecordStateWaitingKeyframe;
  bool get isRecording => state == nycdeskRecordStateRecording;
  bool get isFinalizing => state == nycdeskRecordStateFinalizing;
  bool get isFailed => state == nycdeskRecordStateFailed;

  /// 正在录或等关键帧：再点一下是停止（图标 = 红色停止方块）。
  bool get isActive => isWaiting || isRecording;
}

/// 一次用户可见的录制结局（成功保存 / 失败 / 提示），由页面翻成 SnackBar。
class RecordingNotice {
  const RecordingNotice({
    required this.kind,
    required this.saved,
    required this.text,
    this.path = '',
  });

  final RecordingKind kind;

  /// true = 文件已保存（[path] 为最终 .mp4 路径）。
  final bool saved;
  final String text;
  final String path;
}

/// 默认落盘目录：`~/Videos/NYCDesk`（Win/Linux 同规则，对应 Android `Movies/NYCDesk`）。
String defaultRecordingDirectory() {
  final String? home = userHomeDirectory();
  final String sep = Platform.pathSeparator;
  final String base = (home == null || home.isEmpty) ? Directory.current.path : home;
  return '$base${sep}Videos${sep}NYCDesk';
}

/// 开始录制失败（FFI 直接拒绝，尚未进入 native 状态机）的文案。
String recordingStartErrorText(int rc) {
  return switch (rc) {
    nycdeskErrBusy => '上一段录制还在处理，请稍后再试',
    nycdeskErrIo => '保存失败：无法创建或写入录像目录',
    nycdeskErrInvalidArgument => '录像目录无效，无法开始录制',
    nycdeskErrUnsupported => '当前桌面组件不支持录制（需要更新版本）',
    _ => '无法开始录制（FFI 错误码 $rc）',
  };
}

class RecordingController extends ChangeNotifier {
  RecordingController({
    required this.channel,
    String Function()? directoryResolver,
  }) : _directoryResolver = directoryResolver ?? defaultRecordingDirectory {
    // 先读留存快照再订阅：状态可能早于控制器创建（广播流不重放）。
    for (final RecordingKind kind in RecordingKind.values) {
      _applySnapshot(kind, channel.recordStatus(kind));
    }
    _subscription = channel.recordingStateEvents.listen(_onEvent);
  }

  final RecordingChannel channel;

  /// 落盘目录来源；默认 [defaultRecordingDirectory]，测试可注入固定目录。
  final String Function() _directoryResolver;

  StreamSubscription<RecordingStateEvent>? _subscription;
  final StreamController<RecordingNotice> _notices =
      StreamController<RecordingNotice>.broadcast();
  final Map<RecordingKind, RecordingView> _views = <RecordingKind, RecordingView>{
    for (final RecordingKind kind in RecordingKind.values) kind: const RecordingView(),
  };
  bool _disposed = false;

  /// 保存成功 / 失败 / 提示流（广播）。页面订阅后弹 SnackBar。
  Stream<RecordingNotice> get notices => _notices.stream;

  /// 本 DLL 是否有录像导出（v1.37）。
  bool get supported => channel.recordingSupported;

  /// 会话在跑且原生侧挂了录制控制。
  bool get available => supported && channel.recordingAvailable;

  RecordingView viewOf(RecordingKind kind) => _views[kind]!;

  /// 这一路的按钮现在能不能点：能力在、会话在、且不在封装中。
  bool canToggle(RecordingKind kind) {
    if (!supported || !available) {
      return false;
    }
    return !viewOf(kind).isFinalizing;
  }

  /// 工具条 / 小窗按钮的 tooltip（读屏与视觉同步）：
  /// 空闲「录制远程桌面画面」/ 录制中「停止录制远程桌面画面」/ 封装中「正在保存…」。
  String actionLabel(RecordingKind kind) {
    final String target = kind == RecordingKind.desktop ? '远程桌面画面' : '摄像头画面';
    if (!supported) {
      return '本版本不支持录制';
    }
    final RecordingView view = viewOf(kind);
    if (view.isFinalizing) {
      return '正在保存…';
    }
    if (view.isActive) {
      return '停止录制$target';
    }
    return '录制$target';
  }

  /// 点一下按钮：空闲/失败 → 开始；录制中/等关键帧 → 停止；封装中 → 忽略。
  Future<void> toggle(RecordingKind kind) async {
    if (!canToggle(kind)) {
      return;
    }
    if (viewOf(kind).isActive) {
      stop(kind);
      return;
    }
    start(kind);
  }

  /// 开始录制（只入队；状态以 native 快照/事件为准）。
  int start(RecordingKind kind) {
    if (!supported) {
      return nycdeskErrUnsupported;
    }
    if (!available) {
      _addNotice(kind, saved: false, text: '会话未建立，无法开始录制');
      return nycdeskErrUnsupported;
    }
    final RecordingView view = viewOf(kind);
    if (view.isActive || view.isFinalizing) {
      return nycdeskOk; // 已在录 / 正在封装：不重复发
    }
    final int rc = channel.recordStart(kind: kind, directory: _directoryResolver());
    if (rc != nycdeskOk) {
      _addNotice(kind, saved: false, text: recordingStartErrorText(rc));
      return rc;
    }
    return rc;
  }

  /// 停止录制（只入队；封装结果经事件回来）。空闲/失败/封装中不重复发：
  /// 页面的关画面/关窗路径会无条件调它，重复 stop 不该弹失败提示。
  int stop(RecordingKind kind) {
    if (!supported) {
      return nycdeskErrUnsupported;
    }
    final RecordingView view = viewOf(kind);
    if (!view.isActive) {
      return nycdeskOk;
    }
    final int rc = channel.recordStop(kind);
    if (rc != nycdeskOk) {
      _addNotice(kind, saved: false, text: '停止录制失败（FFI 错误码 $rc）');
    }
    return rc;
  }

  /// 会话结束/断开：两路回 idle（native 同时会发重置事件；这里兜底清掉界面）。
  void onSessionEnded() {
    if (_disposed) {
      return;
    }
    bool changed = false;
    for (final RecordingKind kind in RecordingKind.values) {
      if (!_views[kind]!.isIdle) {
        _views[kind] = const RecordingView();
        changed = true;
      }
    }
    if (changed) {
      notifyListeners();
    }
  }

  void _applySnapshot(RecordingKind kind, RecordingStatusSnapshot? snapshot) {
    if (snapshot == null) {
      return;
    }
    _views[kind] = RecordingView(
      state: snapshot.state,
      frames: snapshot.frames,
      bytes: snapshot.bytes,
      durationMs: snapshot.durationMs,
      message: channel.recordMessage(kind),
      path: channel.recordPath(kind),
    );
  }

  void _onEvent(RecordingStateEvent event) {
    if (_disposed) {
      return;
    }
    final RecordingKind kind = event.kind;
    final RecordingView previous = _views[kind]!;
    final RecordingView next = RecordingView(
      state: event.snapshot.state,
      frames: event.snapshot.frames,
      bytes: event.snapshot.bytes,
      durationMs: event.snapshot.durationMs,
      message: event.message,
      path: event.path,
    );
    _views[kind] = next;
    notifyListeners();
    _emitNoticeFor(kind, previous, next);
  }

  void _emitNoticeFor(RecordingKind kind, RecordingView previous, RecordingView next) {
    if (next.isFailed) {
      if (previous.isFailed && previous.message == next.message) {
        return;
      }
      _addNotice(
        kind,
        saved: false,
        text: next.message.isEmpty ? '录制失败' : next.message,
        path: next.path,
      );
      return;
    }
    if (next.isIdle && !previous.isIdle) {
      if (next.path.isNotEmpty) {
        // 封装成功（message 空）=「已保存：路径」；分辨率变化等提示带原因一起说。
        final String text = next.message.isEmpty
            ? '已保存：${next.path}'
            : '${next.message}（已保存：${next.path}）';
        _addNotice(kind, saved: true, text: text, path: next.path);
        return;
      }
      if (next.message.isNotEmpty) {
        _addNotice(kind, saved: false, text: next.message);
      }
    }
  }

  void _addNotice(
    RecordingKind kind, {
    required bool saved,
    required String text,
    String path = '',
  }) {
    if (_disposed || _notices.isClosed) {
      return;
    }
    _notices.add(RecordingNotice(kind: kind, saved: saved, text: text, path: path));
  }

  @override
  void dispose() {
    _disposed = true;
    // 销毁即停：还在录/等关键帧的两路先发停止（native 侧同时会 finalize；
    // 不依赖页面有没有先走 onSessionEnded）。
    if (supported) {
      for (final RecordingKind kind in RecordingKind.values) {
        if (_views[kind]!.isActive) {
          channel.recordStop(kind);
        }
      }
    }
    unawaited(_subscription?.cancel());
    unawaited(_notices.close());
    super.dispose();
  }
}
