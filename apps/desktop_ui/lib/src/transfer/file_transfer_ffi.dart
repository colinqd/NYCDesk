// 原生文件互传事件在 Dart 侧的类型。
//
// 这里**只**做类型与翻译：真正的传输在原生会话线程，桌面 UI 只消费事件。
// 之所以单独成文件而不是塞进 desktop_native.dart：那个文件已经承载了两个会话实现，
// 事件类型是「协议事实」，与"谁在发"无关。
//
// 进度必须是原生回调的**真实字节**：用户拿它判断"要不要等"和"是不是断了"，
// 一个匀速爬的假进度会在真正卡住时告诉他一切正常。

import 'package:flutter/foundation.dart';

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
