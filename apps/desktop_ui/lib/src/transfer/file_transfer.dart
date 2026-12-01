// 文件互传的桌面侧状态机（主控端）。
//
// 这一层只做三件事：把"一个文件正在传"变成可渲染的状态、把**真实字节进度**搬上来、
// 把失败原因翻成用户能照着做的一句话。真正的传输由 [FileTransferGateway] 实现
// （native/protocol 侧由 NYCD-74 落地，桌面只接线）。
//
// 为什么进度必须是后端回调的字节数而不是动画：用户拿它判断"要不要等"和"链路是不是断了"。
// 一个匀速爬到 100% 的假进度条会在真正卡住时告诉他一切正常——那比没有进度条更坏。

import 'package:flutter/foundation.dart';

/// 一条传输的方向。接收方向的名字/大小来自对端，发送方向来自本地选择的文件。
enum TransferDirection { send, receive }

enum TransferState {
  /// 已选择、还没开始（等后端接受，或等本机用户点接受）。
  queued,
  running,

  /// 传完且校验通过。
  done,

  /// 传输失败，原因在 [FileTransferEntry.failure]。
  failed,

  /// 本机用户拒绝接收。
  declined,

  /// 本机用户取消发送。
  cancelled,
}

/// 失败原因分类。**必须分类**：一句"传输失败"没法让人决定下一步做什么。
enum TransferFailure {
  diskFull('对方磁盘空间不足'),
  rejectedByPeer('对方拒绝接收'),
  checksumMismatch('校验不一致（文件可能被截断）'),
  sourceMissing('源文件已被移动或删除'),
  network('连接中断'),
  unknown('未知原因');

  const TransferFailure(this.label);

  final String label;
}

/// 一条传输的可见状态。不可变：进度更新一律换一个新对象，避免 UI 读到半个状态。
@immutable
class FileTransferEntry {
  const FileTransferEntry({
    required this.id,
    required this.fileName,
    required this.totalBytes,
    this.transferredBytes = 0,
    required this.direction,
    this.state = TransferState.queued,
    this.failure,
    this.detail,
    this.peerName,
    this.localPath,
  });

  final String id;
  final String fileName;
  final int totalBytes;
  final int transferredBytes;
  final TransferDirection direction;
  final TransferState state;
  final TransferFailure? failure;

  /// 给用户的补充说明（例如后端报的具体路径或错误码）；null = 没有额外信息。
  final String? detail;

  /// 接收方向的来源设备名；发送方向为 null。
  final String? peerName;

  /// 接收方向的落盘路径；未定或发送方向为 null。
  final String? localPath;

  bool get isActive => state == TransferState.queued || state == TransferState.running;

  /// 0..1；总字节未知（0）时返回 null —— 宁可显示不确定，也不显示一个编出来的比例。
  double? get fraction {
    if (totalBytes <= 0) {
      return null;
    }
    return (transferredBytes / totalBytes).clamp(0.0, 1.0);
  }

  String get sizeLabel => formatBytes(totalBytes);

  String get progressLabel => '${formatBytes(transferredBytes)} / ${formatBytes(totalBytes)}';

  /// 一行状态文案。失败时把原因和补充说明都摆出来，不做"传输失败"这种糊弄。
  String get statusLabel {
    switch (state) {
      case TransferState.queued:
        return direction == TransferDirection.receive ? '等待你确认' : '排队中';
      case TransferState.running:
        return '传输中 $progressLabel';
      case TransferState.done:
        return '已完成 $sizeLabel';
      case TransferState.declined:
        return '已拒绝';
      case TransferState.cancelled:
        return '已取消';
      case TransferState.failed:
        final String reason = (failure ?? TransferFailure.unknown).label;
        return detail == null ? '失败：$reason' : '失败：$reason（$detail）';
    }
  }

  FileTransferEntry copyWith({
    int? totalBytes,
    int? transferredBytes,
    TransferState? state,
    TransferFailure? failure,
    String? detail,
    String? localPath,
  }) =>
      FileTransferEntry(
        id: id,
        fileName: fileName,
        totalBytes: totalBytes ?? this.totalBytes,
        transferredBytes: transferredBytes ?? this.transferredBytes,
        direction: direction,
        state: state ?? this.state,
        failure: failure ?? this.failure,
        detail: detail ?? this.detail,
        peerName: peerName,
        localPath: localPath ?? this.localPath,
      );
}

/// 人类可读的字节数。整数千进制：这里只用来让人判断"大不大"，
/// 不需要与任何协议里的精确计数对齐（精确值在 [FileTransferEntry.progressLabel] 里）。
String formatBytes(int bytes) {
  if (bytes < 1024) {
    return '$bytes B';
  }
  if (bytes < 1024 * 1024) {
    return '${(bytes / 1024).toStringAsFixed(1)} KB';
  }
  if (bytes < 1024 * 1024 * 1024) {
    return '${(bytes / (1024 * 1024)).toStringAsFixed(1)} MB';
  }
  return '${(bytes / (1024 * 1024 * 1024)).toStringAsFixed(2)} GB';
}

/// 对端发来的接收请求。UI 拿它弹确认框：文件名、大小、来源设备、落盘路径。
@immutable
class IncomingFileRequest {
  const IncomingFileRequest({
    required this.id,
    required this.fileName,
    required this.totalBytes,
    required this.peerName,
    this.savePath,
  });

  final String id;
  final String fileName;
  final int totalBytes;
  final String peerName;

  /// 后端给出的落盘路径；null = 还没定（后端会挑一个，UI 如实说"由对面侧决定"）。
  final String? savePath;
}

/// 后端接线点。桌面层只依赖这个接口：
///
/// * 选文件（Windows 用系统对话框，由 `file_selector` 提供实现）；
/// * 开始发送 / 取消；
/// * 接受 / 拒绝接收；
/// * 把对端的接收请求与字节进度推上来。
///
/// 真实现要等 NYCD-74 的协议与 native 侧落地；在那之前桌面层用 [UnavailableFileTransferGateway]。
abstract class FileTransferGateway {
  /// 开始发送，进度通过 [onProgress] 回调。后端不实现进度回调就不该被界面接受
  /// （假进度比没有更糟），所以这个参数是必填的。
  Future<void> startSend(
    String id, {
    required String path,
    required void Function(int sent, int total) onProgress,
  });

  Future<void> cancel(String id);

  Future<void> acceptIncoming(String id);

  Future<void> rejectIncoming(String id);

  /// 对端的接收请求。没有后端时是一个永不发事件的流。
  Stream<IncomingFileRequest> get incomingRequests;

  /// 后端是否真的接上了。false 时界面隐藏入口并说明原因，
  /// 而不是给一个按下去永远失败的按钮。
  bool get available;
}

@immutable
class PickedFile {
  const PickedFile({required this.path, required this.name, required this.sizeBytes});

  final String path;
  final String name;
  final int sizeBytes;
}

/// 没有后端时的实现：不可用、选择器返回 null、流是空的。
class UnavailableFileTransferGateway implements FileTransferGateway {
  const UnavailableFileTransferGateway();

  @override
  bool get available => false;

  @override
  Stream<IncomingFileRequest> get incomingRequests => const Stream<IncomingFileRequest>.empty();

  @override
  Future<void> startSend(
    String id, {
    required String path,
    required void Function(int sent, int total) onProgress,
  }) async {
    throw UnsupportedError('文件传输后端未接入');
  }

  @override
  Future<void> cancel(String id) async {}

  @override
  Future<void> acceptIncoming(String id) async {}

  @override
  Future<void> rejectIncoming(String id) async {}
}

/// 传输队列（主控端）。
///
/// 只保留最近 [maxEntries] 条：传输是"用完就走"的操作，留一屏历史足够回答
/// "刚才那个大文件传完没有"，留几十条只会把控制面板撑爆。
class FileTransferController extends ChangeNotifier {
  FileTransferController({
    required this.gateway,
    this.maxEntries = 6,
    Future<PickedFile?> Function()? picker,
  }) : _picker = picker;

  final FileTransferGateway gateway;
  final int maxEntries;

  /// 弹系统对话框的那一步（`file_selector`）。null = 由调用方在真机上注入；
  /// 没注入时"发送文件…"按下去什么都不会发生，所以真机入口必须给。
  final Future<PickedFile?> Function()? _picker;

  final List<FileTransferEntry> _entries = <FileTransferEntry>[];
  int _nextId = 1;
  bool _disposed = false;

  List<FileTransferEntry> get entries => List<FileTransferEntry>.unmodifiable(_entries);

  bool get available => gateway.available;

  /// 正在传或排队的条数：控制面板用它决定要不要提示"还有 N 个在传"。
  int get activeCount => _entries.where((FileTransferEntry e) => e.isActive).length;

  Future<void> sendFile() async {
    if (!gateway.available) {
      return;
    }
    final Future<PickedFile?> Function()? pick = _picker;
    if (pick == null) {
      return;
    }
    final PickedFile? picked = await pick();
    if (picked == null || _disposed) {
      return;
    }
    final String id = 'send-${_nextId++}';
    _add(FileTransferEntry(
      id: id,
      fileName: picked.name,
      totalBytes: picked.sizeBytes,
      direction: TransferDirection.send,
    ));
    // 不 await：传输可能几十秒，UI 不能等它。进度靠回调推进。
    _runSend(id, picked);
  }

  Future<void> _runSend(String id, PickedFile picked) async {
    _update(id, (FileTransferEntry e) => e.copyWith(state: TransferState.running));
    try {
      await gateway.startSend(
        id,
        path: picked.path,
        onProgress: (int sent, int total) {
          if (_disposed) {
            return;
          }
          _update(
            id,
            (FileTransferEntry e) => e.copyWith(
              transferredBytes: sent,
              totalBytes: total > 0 ? total : e.totalBytes,
            ),
          );
        },
      );
      _update(id, (FileTransferEntry e) => e.copyWith(state: TransferState.done));
    } on Object catch (error) {
      _update(
        id,
        (FileTransferEntry e) => e.copyWith(
          state: TransferState.failed,
          failure: classifyTransferFailure(error),
          detail: transferErrorDetail(error),
        ),
      );
    }
  }

  Future<void> cancel(String id) async {
    final FileTransferEntry? entry = _find(id);
    if (entry == null || !entry.isActive) {
      return;
    }
    await gateway.cancel(id);
    _update(id, (FileTransferEntry e) => e.copyWith(state: TransferState.cancelled));
  }

  /// 对端发来一个接收请求：先挂成"等待你确认"，UI 弹确认框。
  void handleIncoming(IncomingFileRequest request) {
    if (_disposed) {
      return;
    }
    _add(FileTransferEntry(
      id: request.id,
      fileName: request.fileName,
      totalBytes: request.totalBytes,
      direction: TransferDirection.receive,
      peerName: request.peerName,
      localPath: request.savePath,
    ));
  }

  Future<void> accept(String id) async {
    await gateway.acceptIncoming(id);
    _update(id, (FileTransferEntry e) => e.copyWith(state: TransferState.running));
  }

  Future<void> decline(String id) async {
    await gateway.rejectIncoming(id);
    _update(id, (FileTransferEntry e) => e.copyWith(state: TransferState.declined));
  }

  /// 接收方向的进度也走后端回调（同一个入口，免得两条路各写一份）。
  void reportProgress(String id, int sent, int total) {
    _update(
      id,
      (FileTransferEntry e) => e.copyWith(
        transferredBytes: sent,
        totalBytes: total > 0 ? total : e.totalBytes,
        state: e.state == TransferState.queued ? TransferState.running : e.state,
      ),
    );
  }

  void fail(String id, TransferFailure reason, {String? detail}) {
    _update(
      id,
      (FileTransferEntry e) => e.copyWith(state: TransferState.failed, failure: reason, detail: detail),
    );
  }

  FileTransferEntry? _find(String id) {
    for (final FileTransferEntry entry in _entries) {
      if (entry.id == id) {
        return entry;
      }
    }
    return null;
  }

  void _add(FileTransferEntry entry) {
    _entries.add(entry);
    while (_entries.length > maxEntries) {
      final FileTransferEntry oldest = _entries.first;
      // 只丢已结束的：把正在传的那条丢掉，进度就再也找不到归属了。
      if (oldest.isActive) {
        break;
      }
      _entries.removeAt(0);
    }
    notifyListeners();
  }

  void _update(String id, FileTransferEntry Function(FileTransferEntry) change) {
    final int index = _entries.indexWhere((FileTransferEntry e) => e.id == id);
    if (index < 0) {
      return;
    }
    _entries[index] = change(_entries[index]);
    notifyListeners();
  }

  @override
  void dispose() {
    _disposed = true;
    super.dispose();
  }
}

/// 把后端异常翻成可行动的原因。
///
/// 白名单式分类：认得的才归到具体原因，其余一律 [TransferFailure.unknown] ——
/// 反过来（除了 X 都算磁盘满）会让新出现的错误码静默地骗人。
TransferFailure classifyTransferFailure(Object error) {
  final String text = error.toString().toLowerCase();
  if (text.contains('enospc') || text.contains('disk full') || text.contains('磁盘')) {
    return TransferFailure.diskFull;
  }
  if (text.contains('reject') || text.contains('decline')) {
    return TransferFailure.rejectedByPeer;
  }
  if (text.contains('checksum') || text.contains('hash') || text.contains('校验')) {
    return TransferFailure.checksumMismatch;
  }
  if (text.contains('enoent') || text.contains('no such file') || text.contains('not found')) {
    return TransferFailure.sourceMissing;
  }
  if (text.contains('reset') || text.contains('closed') || text.contains('timeout')) {
    return TransferFailure.network;
  }
  return TransferFailure.unknown;
}

/// 失败详情：给用户看具体是什么，而不是把异常类型丢掉。
String? transferErrorDetail(Object error) {
  final String text = error.toString();
  return text.isEmpty ? null : text;
}
