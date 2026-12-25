// 文件互传的桌面侧状态机（主控端）。
//
// 这一层只做三件事：把"一个文件正在传"变成可渲染的状态、把**真实字节进度**搬上来、
// 把失败原因翻成用户能照着做的一句话。真正的传输由 [FileTransferGateway] 实现
// （native/protocol 侧由 NYCD-74 落地，桌面只接线）。
//
// 为什么进度必须是后端回调的字节数而不是动画：用户拿它判断"要不要等"和"链路是不是断了"。
// 一个匀速爬到 100% 的假进度条会在真正卡住时告诉他一切正常——那比没有进度条更坏。

import 'dart:async';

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
    this.rateBps = 0,
    this.paused = false,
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

  /// 当前速率（字节/秒；0 = 未知或暂停）。只有独立文件通道会填它 ——
  /// 会话内文件族的进度回调只给字节数，界面按"没有速率"显示，不编一个出来。
  final int rateBps;

  /// 这条任务当前是不是暂停态（界面据此把"暂停"换成"继续"）。
  final bool paused;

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

  /// 速率文案。0 = 还不知道或已暂停：显示"速率未知"而不是"0 B/s"——
  /// 后者会让用户以为链路断了，而暂停是用户自己按的。
  String? get rateLabel {
    if (rateBps <= 0) {
      return null;
    }
    return '${formatBytes(rateBps)}/s';
  }

  /// 一行状态文案。失败时把原因和补充说明都摆出来，不做"传输失败"这种糊弄。
  String get statusLabel {
    switch (state) {
      case TransferState.queued:
        return direction == TransferDirection.receive ? '等待你确认' : '排队中';
      case TransferState.running:
        if (paused) {
          return '已暂停 $progressLabel';
        }
        final String? rate = rateLabel;
        return rate == null ? '传输中 $progressLabel' : '传输中 $progressLabel · $rate';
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
    int? rateBps,
    bool? paused,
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
        rateBps: rateBps ?? this.rateBps,
        paused: paused ?? this.paused,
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

/// 网关递上来的一次传输事实（进度或结局）。
///
/// 为什么进度不在 `startSend` 的回调里：真实链路是按 **id** 推事件的（原生会话线程
/// 不知道 UI 手里的对象），而且接收方向的进度与发送方向走的是同一条路径。把它做成
/// 单一事件流之后，"谁在发"不再是特例。
@immutable
class TransferProgress {
  const TransferProgress({
    required this.id,
    required this.outgoing,
    required this.total,
    required this.transferred,
    this.outcome = TransferOutcomeKind.none,
    this.name = '',
    this.peer = '',
    this.path = '',
    this.detail = '',
    this.rateBps = 0,
    this.paused = false,
  });

  final String id;
  final bool outgoing;
  final int total;
  final int transferred;

  /// 当前速率（字节/秒；0 = 未知或暂停）。见 [FileTransferEntry.rateBps]。
  final int rateBps;

  /// 暂停态（独立文件通道才有）。
  final bool paused;

  /// [TransferOutcomeKind.none] = 这是一条进度；否则是结局（成功/失败/被拒/取消）。
  final TransferOutcomeKind outcome;

  final String name;
  final String peer;
  final String path;
  final String detail;

  bool get finished => outcome != TransferOutcomeKind.none;
}

/// 结局（与原生 `NYCDESK_TRANSFER_*` 一一对应）。
enum TransferOutcomeKind { none, sent, received, failed, declined, cancelled }

/// 后端接线点。桌面层只依赖这个接口：
///
/// * 选文件（Windows 用系统对话框，由 `file_selector` 提供实现）；
/// * 开始发送 / 取消；
/// * 接受 / 拒绝接收；
/// * 把对端的接收请求与字节进度推上来。
///
/// 真实现要等 NYCD-74 的协议与 native 侧落地；在那之前桌面层用 [UnavailableFileTransferGateway]。
abstract class FileTransferGateway {
  /// 后端是否真的接上了。false 时界面隐藏入口并说明原因，
  /// 而不是给一个按下去永远失败的按钮。
  bool get available;

  /// 对端的接收请求（还没接受，默认拒绝）。
  Stream<IncomingFileRequest> get incomingRequests;

  /// 真实字节进度与结局。
  Stream<TransferProgress> get progress;

  /// 发起发送，返回本次传输的 id（后续事件都按它对应）；null = 当场失败。
  Future<String?> startSend(String path);

  /// 接受：必须带落盘**目录**（重名由后端加序号）。
  Future<void> accept(String id, {required String directory});

  Future<void> reject(String id);

  Future<void> cancel(String id);

  /// 暂停/继续（只有独立文件通道上的任务支持）。默认实现什么都不做：
  /// 没有这条能力的后端不该被强制实现一个空壳，界面按 [supportsPause] 决定显不显示按钮。
  bool get supportsPause => false;
  Future<void> pause(String id) async {}
  Future<void> resume(String id) async {}
}

@immutable
class PickedFile {
  const PickedFile({required this.path, required this.name, required this.sizeBytes});

  final String path;
  final String name;
  final int sizeBytes;
}

/// 没有后端时的实现：不可用、流是空的、任何动作都失败得明明白白。
class UnavailableFileTransferGateway implements FileTransferGateway {
  const UnavailableFileTransferGateway();

  @override
  bool get available => false;

  @override
  Stream<IncomingFileRequest> get incomingRequests => const Stream<IncomingFileRequest>.empty();

  @override
  Stream<TransferProgress> get progress => const Stream<TransferProgress>.empty();

  @override
  Future<String?> startSend(String path) async => null;

  @override
  Future<void> accept(String id, {required String directory}) async =>
      throw UnsupportedError('文件传输后端未接入');

  @override
  Future<void> reject(String id) async {}

  @override
  Future<void> cancel(String id) async {}

  @override
  bool get supportsPause => false;

  @override
  Future<void> pause(String id) async {}

  @override
  Future<void> resume(String id) async {}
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
  }) : _picker = picker {
    _progress = gateway.progress.listen(_onProgress);
  }

  final FileTransferGateway gateway;
  final int maxEntries;

  /// 弹系统对话框的那一步（`file_selector`）。null = 真机入口没注入，按下去什么都不发生。
  final Future<PickedFile?> Function()? _picker;

  final List<FileTransferEntry> _entries = <FileTransferEntry>[];
  StreamSubscription<TransferProgress>? _progress;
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
    // 先挂一条"排队中"：用户点了按钮到原生回第一个事件之间可能几百毫秒，
    // 这段空白如果什么都不显示，用户会以为没点上。
    final FileTransferEntry queued = FileTransferEntry(
      id: 'pending-${picked.path.hashCode}',
      fileName: picked.name,
      totalBytes: picked.sizeBytes,
      direction: TransferDirection.send,
      state: TransferState.queued,
    );
    _add(queued);
    final String? id = await gateway.startSend(picked.path);
    if (_disposed) {
      return;
    }
    if (id == null) {
      _update(
        queued.id,
        (FileTransferEntry e) => e.copyWith(
          state: TransferState.failed,
          failure: TransferFailure.unknown,
          detail: '文件通道不可用',
        ),
      );
      return;
    }
    // 原生 id 才是后续事件的主键：把排队那条换成它。
    _rekey(queued.id, id);
  }

  /// 对端发来一个接收请求：挂成"等待你确认"，UI 弹确认框。
  void handleIncoming(IncomingFileRequest request) {
    if (_disposed || _find(request.id) != null) {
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

  /// 把外部（文件管理器）发起的传输挂进这条队列：控制面板能看到同一条进度与结局。
  ///
  /// 只挂一条「进行中」的壳：真实字节由网关的 progress 流按同一个 id 推上来，
  /// 这里不编进度，也不替它决定结局。
  void trackExternal({
    required String id,
    required String fileName,
    required int totalBytes,
    required TransferDirection direction,
  }) {
    if (_disposed || _find(id) != null) {
      return;
    }
    _add(FileTransferEntry(
      id: id,
      fileName: fileName,
      totalBytes: totalBytes,
      direction: direction,
      state: TransferState.running,
    ));
  }

  Future<void> accept(String id, {required String directory}) async {
    await gateway.accept(id, directory: directory);
    if (_disposed) {
      return;
    }
    _update(id, (FileTransferEntry e) => e.copyWith(state: TransferState.running));
  }

  Future<void> decline(String id) async {
    await gateway.reject(id);
    if (_disposed) {
      return;
    }
    _update(id, (FileTransferEntry e) => e.copyWith(state: TransferState.declined));
  }

  Future<void> cancel(String id) async {
    final FileTransferEntry? entry = _find(id);
    if (entry == null || !entry.isActive) {
      return;
    }
    await gateway.cancel(id);
    if (_disposed) {
      return;
    }
    _update(id, (FileTransferEntry e) => e.copyWith(state: TransferState.cancelled));
  }

  /// 暂停/继续。状态**不**在这里乐观翻转：真正的状态由对端/本端状态机推回来
  /// （file_task_status），乐观翻转会在暂停失败时显示一个假的"已暂停"。
  Future<void> pause(String id) async {
    if (!gateway.supportsPause) {
      return;
    }
    await gateway.pause(id);
  }

  Future<void> resume(String id) async {
    if (!gateway.supportsPause) {
      return;
    }
    await gateway.resume(id);
  }

  /// 事件入口。三条纪律：
  /// 1. 进度**单调不回退**（乱序/重传的旧值不许把进度条拖回去）；
  /// 2. 结局只有一次，重复事件不改已结束的条目；
  /// 3. 不认识 id 的进度事件直接丢弃 —— 不猜它属于谁。
  void _onProgress(TransferProgress event) {
    if (_disposed) {
      return;
    }
    final FileTransferEntry? entry = _find(event.id);
    if (entry == null) {
      // 接收方向：corner case 是 native 事件先到、UI 的 incoming 事件后到。
      if (!event.outgoing && event.name.isNotEmpty) {
        _add(FileTransferEntry(
          id: event.id,
          fileName: event.name,
          totalBytes: event.total,
          direction: TransferDirection.receive,
          peerName: event.peer,
          state: TransferState.running,
        ));
        return;
      }
      return;
    }
    if (!entry.isActive) {
      return;
    }
    if (!event.finished) {
      final int transferred =
          event.transferred < entry.transferredBytes ? entry.transferredBytes : event.transferred;
      _update(
        event.id,
        (FileTransferEntry e) => e.copyWith(
          transferredBytes: transferred,
          totalBytes: event.total > 0 ? event.total : e.totalBytes,
          state: e.state == TransferState.queued ? TransferState.running : e.state,
          rateBps: event.rateBps,
          paused: event.paused,
        ),
      );
      return;
    }
    switch (event.outcome) {
      case TransferOutcomeKind.sent:
      case TransferOutcomeKind.received:
        _update(
          event.id,
          (FileTransferEntry e) => e.copyWith(
            state: TransferState.done,
            transferredBytes: e.totalBytes,
            localPath: event.path.isEmpty ? null : event.path,
          ),
        );
      case TransferOutcomeKind.failed:
        _update(
          event.id,
          (FileTransferEntry e) => e.copyWith(
            state: TransferState.failed,
            failure: classifyTransferFailure(event.detail),
            detail: event.detail.isEmpty ? null : event.detail,
          ),
        );
      case TransferOutcomeKind.declined:
        _update(event.id, (FileTransferEntry e) => e.copyWith(state: TransferState.declined));
      case TransferOutcomeKind.cancelled:
        _update(event.id, (FileTransferEntry e) => e.copyWith(state: TransferState.cancelled));
      case TransferOutcomeKind.none:
        return;
    }
  }

  FileTransferEntry? _find(String id) {
    for (final FileTransferEntry entry in _entries) {
      if (entry.id == id) {
        return entry;
      }
    }
    return null;
  }

  /// 排队条目换主键：界面不必知道"原生 id 与本地 id"这层区别。
  void _rekey(String from, String to) {
    if (_disposed) {
      return;
    }
    final int index = _entries.indexWhere((FileTransferEntry e) => e.id == from);
    if (index < 0) {
      return;
    }
    final FileTransferEntry old = _entries[index];
    _entries[index] = FileTransferEntry(
      id: to,
      fileName: old.fileName,
      totalBytes: old.totalBytes,
      transferredBytes: old.transferredBytes,
      direction: old.direction,
      state: TransferState.running,
      peerName: old.peerName,
      localPath: old.localPath,
    );
    notifyListeners();
  }

  void _add(FileTransferEntry entry) {
    if (_disposed) {
      return;
    }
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
    if (_disposed) {
      return;
    }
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
    unawaited(_progress?.cancel());
    super.dispose();
  }
}

/// 把后端异常翻成可行动的原因。
///
/// 白名单式分类：认得的才归到具体原因，其余一律 [TransferFailure.unknown] ——
/// 反过来（除了 X 都算磁盘满）会让新出现的错误码静默地骗人。
TransferFailure classifyTransferFailure(Object error) {
  final String text = error.toString().toLowerCase();
  if (text.contains('enospc') ||
      text.contains('disk full') ||
      text.contains('no space') ||
      text.contains('磁盘')) {
    return TransferFailure.diskFull;
  }
  if (text.contains('reject') || text.contains('decline')) {
    return TransferFailure.rejectedByPeer;
  }
  if (text.contains('checksum') ||
      text.contains('crc') ||
      text.contains('sha') ||
      text.contains('hash') ||
      text.contains('校验')) {
    return TransferFailure.checksumMismatch;
  }
  if (text.contains('enoent') ||
      text.contains('no such file') ||
      text.contains('not found') ||
      text.contains('open')) {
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
