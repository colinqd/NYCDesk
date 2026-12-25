// 原生文件互传事件在 Dart 侧的类型。
//
// 这里**只**做类型与翻译：真正的传输在原生会话线程，桌面 UI 只消费事件。
// 之所以单独成文件而不是塞进 desktop_native.dart：那个文件已经承载了两个会话实现，
// 事件类型是「协议事实」，与"谁在发"无关。
//
// 进度必须是原生回调的**真实字节**：用户拿它判断"要不要等"和"是不是断了"，
// 一个匀速爬的假进度会在真正卡住时告诉他一切正常。

import 'dart:async';

import 'package:flutter/foundation.dart';

import 'file_transfer.dart';

/// 一次传输事件（原生侧的真实事实，未加工）。
@immutable
class FfiTransferEvent {
  const FfiTransferEvent({
    required this.id,
    required this.incoming,
    required this.outgoing,
    required this.total,
    required this.transferred,
    required this.outcome,
    this.name = '',
    this.peer = '',
    this.path = '',
    this.detail = '',
    this.rateBps = 0,
    this.paused = false,
  });

  /// 原生分配的事件 id；发送方向由 `transferSend` 当场返回同一个值。
  final int id;

  /// 对端要发文件（还没接受，默认拒绝）。
  final bool incoming;

  /// 本端在发。
  final bool outgoing;

  final int total;
  final int transferred;

  /// [TransferOutcome] 的序列化值；进度事件为 [TransferOutcome.none]。
  final int outcome;

  final String name;
  final String peer;

  /// 接收方向的最终落盘路径（校验通过、原子改名之后才有值）。
  final String path;

  /// 失败原文（原生给的，不翻译）。
  final String detail;

  /// 当前速率（字节/秒；0 = 未知或暂停）。
  final int rateBps;

  /// 暂停态（只有独立文件通道会填）。
  final bool paused;

  TransferOutcome get outcomeKind => transferOutcomeOf(outcome);
}

/// 原生事件里的结局值（与 `nycdesk_ffi.h` 的 `NYCDESK_TRANSFER_*` 一一对应）。
enum TransferOutcome { none, sent, received, failed, declined, cancelled }

TransferOutcome transferOutcomeOf(int value) {
  if (value < 0 || value >= TransferOutcome.values.length) {
    return TransferOutcome.none;
  }
  return TransferOutcome.values[value];
}

/// 原生侧提供文件通道的最小面（真实现是 `FfiDesktopNative`）。
///
/// 抽成接口而不是直接吃 `FfiDesktopNative`：翻译层要能用假通道单测，
/// 而真实现背后是 DLL + 会话线程，widget 测试里起不来。
abstract interface class TransferChannel {
  bool get transferAvailable;
  Stream<FfiTransferEvent> get transferEvents;
  int transferSend(String path);
  int transferAccept(int id, String directory);
  int transferReject(int id);
  int transferCancel(int id);

  /// 暂停/继续（v1.26）。老 DLL 没有这两个导出时返回 false —— 界面据此隐藏按钮，
  /// 而不是给一个按下去永远失败的控件。
  bool get transferSupportsPause;
  bool transferPause(int id);
  bool transferResume(int id);
}

/// 跨机复制双向补齐（v1.28）需要的原生面：上传到指定目录 + 请求远端文件。
///
/// 单独抽出来而不是往 [TransferChannel] 加方法：老 DLL 没有这两个导出，而
/// [TransferChannel] 的现有实现（含测试替身）不该被迫实现一对永远用不上的方法。
/// 文件管理器只依赖这一面，控制面板仍只依赖 [TransferChannel]。
abstract interface class RemoteTransferChannel {
  bool get transferAvailable;
  Stream<FfiTransferEvent> get transferEvents;

  /// 上传到被控端 [targetDir]（相对被控端允许的根；空串 = 默认接收目录），
  /// [name] 是落盘文件名（空串 = 源文件基名）。返回原生事件 id；0 = 没接单。
  int transferSendTo(String path, String targetDir, String name);

  /// 请求被控端把 [path] 推给本端；[offset] 是接收端已有的字节数（0 = 从头）。
  /// 返回 0 = 已排队；非 0 = 入队失败（错误码）。
  int fileGet(String path, int offset);

  int transferAccept(int id, String directory);
  int transferReject(int id);
  int transferCancel(int id);

  bool get transferSupportsSendTo;
  bool get fileGetSupported;
}

/// 把原生事件翻成界面层认得的事实（[FileTransferGateway]）。
///
/// id 在原生是 `int`、在界面层是 `String`：转换只在这一个地方做，
/// 否则"某处把 id 拼成字符串、某处又当数字比"迟早配不上对。
class FfiFileTransferGateway implements FileTransferGateway {
  FfiFileTransferGateway(this._channel) {
    _events = _channel.transferEvents.listen(_onEvent);
  }

  final TransferChannel _channel;
  late final StreamSubscription<FfiTransferEvent> _events;

  final StreamController<IncomingFileRequest> _incoming =
      StreamController<IncomingFileRequest>.broadcast();
  final StreamController<TransferProgress> _progress =
      StreamController<TransferProgress>.broadcast();

  @override
  bool get available => _channel.transferAvailable;

  @override
  Stream<IncomingFileRequest> get incomingRequests => _incoming.stream;

  @override
  Stream<TransferProgress> get progress => _progress.stream;

  @override
  Future<String?> startSend(String path) async {
    final int id = _channel.transferSend(path);
    // 0 = 原生没接单（通道没起来 / 路径读不了）。不编一个假 id：
    // 上层据此显示"文件通道不可用"，而不是挂一条永远不会有进度的条目。
    return id == 0 ? null : '$id';
  }

  @override
  Future<void> accept(String id, {required String directory}) async {
    final int? raw = int.tryParse(id);
    if (raw != null) {
      _channel.transferAccept(raw, directory);
    }
  }

  @override
  Future<void> reject(String id) async {
    final int? raw = int.tryParse(id);
    if (raw != null) {
      _channel.transferReject(raw);
    }
  }

  @override
  Future<void> cancel(String id) async {
    final int? raw = int.tryParse(id);
    if (raw != null) {
      _channel.transferCancel(raw);
    }
  }

  @override
  bool get supportsPause => _channel.transferSupportsPause;

  @override
  Future<void> pause(String id) async {
    final int? raw = int.tryParse(id);
    if (raw != null) {
      _channel.transferPause(raw);
    }
  }

  @override
  Future<void> resume(String id) async {
    final int? raw = int.tryParse(id);
    if (raw != null) {
      _channel.transferResume(raw);
    }
  }

  /// 会话结束/页面销毁时调用：不关订阅会让已死的原生事件继续推给新页面。
  void dispose() {
    unawaited(_events.cancel());
    unawaited(_incoming.close());
    unawaited(_progress.close());
  }

  void _onEvent(FfiTransferEvent event) {
    // 接受之前没有"传输"这回事：offer 只作为请求上报，界面问过用户之后才有进度。
    if (event.incoming) {
      _incoming.add(IncomingFileRequest(
        id: '${event.id}',
        fileName: event.name,
        totalBytes: event.total,
        peerName: event.peer,
        savePath: event.path.isEmpty ? null : event.path,
      ));
      return;
    }
    _progress.add(TransferProgress(
      id: '${event.id}',
      outgoing: event.outgoing,
      total: event.total,
      transferred: event.transferred,
      outcome: _outcomeOf(event.outcomeKind),
      name: event.name,
      peer: event.peer,
      path: event.path,
      detail: event.detail,
      rateBps: event.rateBps,
      paused: event.paused,
    ));
  }
}

TransferOutcomeKind _outcomeOf(TransferOutcome outcome) => switch (outcome) {
      TransferOutcome.none => TransferOutcomeKind.none,
      TransferOutcome.sent => TransferOutcomeKind.sent,
      TransferOutcome.received => TransferOutcomeKind.received,
      TransferOutcome.failed => TransferOutcomeKind.failed,
      TransferOutcome.declined => TransferOutcomeKind.declined,
      TransferOutcome.cancelled => TransferOutcomeKind.cancelled,
    };
