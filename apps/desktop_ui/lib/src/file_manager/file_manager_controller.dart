// 文件管理器的状态机：两栏 + 排序 + 选区 + 批量动作（进度、取消、冲突、汇总）。
//
// 为什么把 FFI/磁盘全部挡在接口后面：这一层要能在 widget 测试里被完整驱动
// （120 个文件的进度、取消、冲突三选一），而真实的被控端通道要起会话、要 DLL。
// widget 只依赖这个 controller，controller 只依赖 [FileSource] / [FileSideOps]。
//
// 跨机复制的唯一执行者是**被控端那一侧**（[remoteOps]）：本机 → 被控端、被控端 → 本机
// 都要经过会话。所以两个方向都先检查它是否可用 —— 不做出「按钮亮着、点下去弹异常」的面板。

import 'package:flutter/foundation.dart';

import 'file_entry.dart';
import 'file_job.dart';
import 'file_manager_binding.dart';
import 'file_ops.dart';
import 'file_pane.dart';
import 'file_selection.dart';
import 'file_sort.dart';
import 'file_source.dart';
import 'local_file_ops.dart';
import 'local_file_source.dart';

/// 弹冲突对话框的那一步。返回 null = 用户取消了这次询问（按跳过处理，不覆盖）。
typedef ConflictResolver = Future<ConflictDecision?> Function(ConflictPrompt prompt);

@immutable
class ConflictPrompt {
  const ConflictPrompt({
    required this.name,
    required this.targetSide,
    required this.directory,
  });

  final String name;
  final FileSide targetSide;
  final String directory;
}

@immutable
class ConflictDecision {
  const ConflictDecision(this.policy, {this.applyToAll = false});

  final ConflictPolicy policy;

  /// 勾了「对本次全部应用」：本批剩下的同名冲突不再问。
  final bool applyToAll;
}

class FileManagerController extends ChangeNotifier {
  FileManagerController({
    required this.localSource,
    this.localOps = const LocalFileSideOps(),
    required this.remoteSource,
    required this.remoteOps,
    this.conflictResolver,
  })  : _local = FilePane(side: FileSide.local, source: localSource, ops: localOps),
        _remote = FilePane(side: FileSide.remote, source: remoteSource, ops: remoteOps);

  /// 用它开一扇窗口：本机侧走磁盘，被控端侧由能力层注入（没注入就是「未接入」）。
  factory FileManagerController.forDesktop({RemoteFilesBinding? remote}) {
    final FileSource source = remote?.source ??
        const UnavailableRemoteFileSource(reason: kRemoteFilesUnavailableReason);
    final FileSideOps ops = remote?.ops ??
        const UnavailableFileSideOps(
          side: FileSide.remote,
          reason: kRemoteFilesUnavailableActionReason,
        );
    return FileManagerController(
      localSource: LocalFileSource(),
      remoteSource: source,
      remoteOps: ops,
    );
  }

  final FileSource localSource;
  final FileSideOps localOps;
  final FileSource remoteSource;
  final FileSideOps remoteOps;

  /// 界面注入的冲突询问；null = 没有界面可问，按「跳过」处理（覆盖是不可逆的，不能默认）。
  ConflictResolver? conflictResolver;

  final FilePane _local;
  final FilePane _remote;

  FileSide _activeSide = FileSide.local;
  JobProgress? _job;
  bool _cancelRequested = false;
  bool _disposed = false;
  ConflictPolicy? _applyAll;

  /// 每侧最近一次 `open` 的代次：旧请求晚到时不许覆盖新目录（D-19）。
  final Map<FileSide, int> _openEpoch = <FileSide, int>{
    FileSide.local: 0,
    FileSide.remote: 0,
  };

  FilePane paneOf(FileSide side) => side == FileSide.local ? _local : _remote;

  FileSide get activeSide => _activeSide;

  FilePane get activePane => paneOf(_activeSide);

  FilePane get targetPane => paneOf(otherFileSide(_activeSide));

  JobProgress? get job => _job;

  bool get busy => _job?.running ?? false;

  /// 两栏一起打开。被控端不可用时只记原因，不抛 —— 本机栏照常可用。
  Future<void> init() async {
    await Future.wait<void>(<Future<void>>[
      open(FileSide.local, localSource.defaultPath),
      open(FileSide.remote, remoteSource.defaultPath),
    ]);
  }

  Future<void> open(FileSide side, String path) async {
    final int epoch = (_openEpoch[side] ?? 0) + 1;
    _openEpoch[side] = epoch;
    final FilePane pane = paneOf(side);
    if (!pane.available) {
      pane
        ..path = path
        ..items = const <FileItem>[]
        ..loading = false
        ..loadingMore = false
        ..error = pane.source.unavailableReason ?? '这一侧不可用';
      _notify();
      return;
    }
    pane
      ..loading = true
      ..loadingMore = false
      ..error = null;
    _notify();
    try {
      final FileListing listing = await pane.source.list(path);
      if (_disposed || epoch != _openEpoch[side]) {
        return;
      }
      pane
        ..path = listing.path.isEmpty ? path : listing.path
        ..rootLabel = listing.rootLabel
        ..items = listing.items
        ..nextPageToken = listing.nextPageToken
        ..loading = false
        ..error = null
        ..selection = pane.selection
            .retained(listing.items.map((FileItem item) => item.name));
    } on Object catch (error) {
      if (_disposed || epoch != _openEpoch[side]) {
        return;
      }
      pane
        ..loading = false
        ..items = const <FileItem>[]
        ..error = describeFileError(error);
    }
    _notify();
  }

  Future<void> refresh(FileSide side) => open(side, paneOf(side).path);

  Future<void> enter(FileSide side, String name) async {
    final FilePane pane = paneOf(side);
    final FileItem? item = pane.itemNamed(name);
    if (item == null || !item.isDirectory) {
      return;
    }
    await open(side, pane.source.childPath(pane.path, name));
  }

  Future<void> up(FileSide side) async {
    final FilePane pane = paneOf(side);
    if (pane.path.isEmpty || pane.source.atRoot(pane.path)) {
      return;
    }
    await open(side, pane.source.parentPath(pane.path));
  }

  Future<void> goTo(FileSide side, String path) async {
    final String trimmed = path.trim();
    if (trimmed.isEmpty) {
      return;
    }
    await open(side, trimmed);
  }

  Future<void> loadMore(FileSide side) async {
    final FilePane pane = paneOf(side);
    if (!pane.available || pane.loading || !pane.hasMore) {
      return;
    }
    final String token = pane.nextPageToken;
    final int epoch = _openEpoch[side] ?? 0;
    pane
      ..loading = true
      ..loadingMore = true
      ..error = null;
    _notify();
    try {
      final FileListing listing = await pane.source.listMore(pane.path, token);
      if (_disposed || epoch != _openEpoch[side]) {
        return;
      }
      pane
        ..items = <FileItem>[...pane.items, ...listing.items]
        ..nextPageToken = listing.nextPageToken
        ..loading = false
        ..loadingMore = false;
    } on Object catch (error) {
      if (_disposed || epoch != _openEpoch[side]) {
        return;
      }
      pane
        ..loading = false
        ..loadingMore = false
        ..error = describeFileError(error);
    }
    _notify();
  }

  void sortBy(FileSide side, FileSortKey key) {
    final FilePane pane = paneOf(side);
    pane.sort = pane.sort.toggled(key);
    _notify();
  }

  void tapItem(FileSide side, String name, {bool ctrl = false, bool shift = false}) {
    final FilePane pane = paneOf(side);
    _activeSide = side;
    pane.selection = pane.selection.tap(
      name: name,
      order: pane.viewNames,
      ctrl: ctrl,
      shift: shift,
    );
    _notify();
  }

  void selectAll(FileSide side) {
    final FilePane pane = paneOf(side);
    _activeSide = side;
    pane.selection = pane.selection.selectAll(pane.viewNames);
    _notify();
  }

  /// 表头全选框：已经全选时再点一次 = 取消全选（与资源管理器一致）。
  void toggleSelectAll(FileSide side) {
    final FilePane pane = paneOf(side);
    _activeSide = side;
    pane.selection = pane.allSelected
        ? pane.selection.cleared()
        : pane.selection.selectAll(pane.viewNames);
    _notify();
  }

  void clearSelection(FileSide side) {
    paneOf(side).selection = const FileSelection();
    _notify();
  }

  void setActiveSide(FileSide side) {
    if (_activeSide == side) {
      return;
    }
    _activeSide = side;
    _notify();
  }

  void clearError(FileSide side) {
    paneOf(side).error = null;
    _notify();
  }

  void clearJob() {
    _job = null;
    _notify();
  }

  /// 复制 / 移动到对侧。返回 null = 没有可做的（没选中、或这一侧不可用）。
  Future<JobSummary?> copySelectionToOtherSide({required bool move}) async {
    final FilePane source = activePane;
    final FilePane target = targetPane;
    final List<FileItem> items = source.selectedItems;
    if (items.isEmpty || busy) {
      return null;
    }
    final String? blocked = _transferBlockedReason(source, target);
    if (blocked != null) {
      source.error = blocked;
      _notify();
      return null;
    }
    return _runTransfer(
      kind: move ? FileOpKind.move : FileOpKind.copy,
      source: source,
      target: target,
      items: items,
    );
  }

  /// 删除当前栏选中的项（目录整棵删除，由用户点击确认后才会到这里）。
  Future<JobSummary?> deleteSelection() async {
    final FilePane pane = activePane;
    final List<FileItem> items = pane.selectedItems;
    if (items.isEmpty || busy) {
      return null;
    }
    if (!pane.ops.available) {
      pane.error = pane.ops.unavailableReason ?? '这一侧不支持文件操作';
      _notify();
      return null;
    }
    _cancelRequested = false;
    int succeeded = 0;
    final List<FileOpFailure> failures = <FileOpFailure>[];
    bool cancelled = false;
    _setJob(JobProgress(kind: FileOpKind.delete, total: items.length));
    for (int i = 0; i < items.length; i++) {
      if (_cancelRequested) {
        cancelled = true;
        break;
      }
      final FileItem item = items[i];
      _setJob(_job!.copyWith(completed: i, currentName: item.name));
      try {
        await pane.ops.remove(
          path: pane.source.childPath(pane.path, item.name),
          isDirectory: item.isDirectory,
        );
        succeeded++;
      } on FileOpCancelled {
        cancelled = true;
        break;
      } on Object catch (error) {
        failures.add(_failureOf(item.name, error));
      }
    }
    final JobSummary summary = JobSummary(
      kind: FileOpKind.delete,
      total: items.length,
      succeeded: succeeded,
      failures: failures,
      cancelled: cancelled,
    );
    _setJob(_job!.copyWith(
      completed: succeeded + failures.length,
      currentName: '',
      summary: summary,
    ));
    await refresh(pane.side);
    return summary;
  }

  /// 新建文件夹。返回 null = 成功，否则是给用户看的原因。
  Future<String?> createDirectory(String name) async {
    final FilePane pane = activePane;
    if (!pane.ops.available) {
      return pane.ops.unavailableReason ?? '这一侧不支持文件操作';
    }
    try {
      await pane.ops.makeDirectory(directory: pane.path, name: name.trim());
    } on Object catch (error) {
      return describeFileError(error);
    }
    await refresh(pane.side);
    return null;
  }

  /// 重命名当前单选的那一项。返回 null = 成功。
  Future<String?> renameSelection(String newName) async {
    final FilePane pane = activePane;
    final List<FileItem> items = pane.selectedItems;
    if (items.length != 1) {
      return '重命名只能对一项操作';
    }
    if (!pane.ops.available) {
      return pane.ops.unavailableReason ?? '这一侧不支持文件操作';
    }
    try {
      await pane.ops.rename(
        path: pane.source.childPath(pane.path, items.single.name),
        newName: newName.trim(),
      );
    } on Object catch (error) {
      return describeFileError(error);
    }
    await refresh(pane.side);
    return null;
  }

  /// 取消：置位即可，执行侧在每个块/每一项之间检查它。
  void cancelJob() {
    if (!busy) {
      return;
    }
    _cancelRequested = true;
    _notify();
  }

  String? _transferBlockedReason(FilePane source, FilePane target) {
    if (!source.available) {
      return '${source.source.displayName}这一侧还不可用：'
          '${source.source.unavailableReason ?? '没有接入'}';
    }
    if (!target.available) {
      return '${target.source.displayName}这一侧还不可用：'
          '${target.source.unavailableReason ?? '没有接入'}';
    }
    if (!remoteOps.transferAvailable) {
      // 跨机复制的字节由**被控端那一侧**执行（本机侧只提供源/落点），所以判据在 remoteOps：
      // 能力层这一版只有被控端内部的操作，这里说的是「还缺哪一段」，而不是「被控端未接入」
      // ——那两句会让用户去查错地方。
      return remoteOps.transferUnavailableReason ??
          remoteOps.unavailableReason ??
          '跨机复制还没有通路';
    }
    return null;
  }

  Future<JobSummary> _runTransfer({
    required FileOpKind kind,
    required FilePane source,
    required FilePane target,
    required List<FileItem> items,
  }) async {
    _cancelRequested = false;
    _applyAll = null;
    int succeeded = 0;
    int skipped = 0;
    final List<FileOpFailure> failures = <FileOpFailure>[];
    bool cancelled = false;
    _setJob(JobProgress(kind: kind, total: items.length));
    for (int i = 0; i < items.length; i++) {
      if (_cancelRequested) {
        cancelled = true;
        break;
      }
      final FileItem item = items[i];
      _setJob(_job!.copyWith(
        completed: i,
        currentName: item.name,
        currentDone: 0,
        currentTotal: item.sizeBytes,
      ));
      try {
        String name = item.name;
        // 冲突已经在下面问过用户了，这里带下去的只能是**已经定下的**处置：
        // ask 永远不该到达执行层，否则执行层要么再问一次、要么自己猜。
        ConflictPolicy policy = ConflictPolicy.skip;
        if (await target.ops.exists(target.path, name)) {
          policy = await _policyFor(name, target);
          if (policy == ConflictPolicy.skip) {
            skipped++;
            continue;
          }
          if (policy == ConflictPolicy.rename) {
            name = await _uniqueName(target, name);
            policy = ConflictPolicy.skip;
          }
        }
        await _transferOne(
          source: source,
          target: target,
          item: item,
          name: name,
          policy: policy,
        );
        if (kind == FileOpKind.move) {
          await source.ops.remove(
            path: source.source.childPath(source.path, item.name),
            isDirectory: item.isDirectory,
          );
        }
        succeeded++;
      } on FileOpCancelled {
        cancelled = true;
        break;
      } on Object catch (error) {
        failures.add(_failureOf(item.name, error));
      }
    }
    final JobSummary summary = JobSummary(
      kind: kind,
      total: items.length,
      succeeded: succeeded,
      skipped: skipped,
      failures: failures,
      cancelled: cancelled,
    );
    _setJob(_job!.copyWith(
      completed: succeeded + skipped + failures.length,
      currentName: '',
      summary: summary,
    ));
    await Future.wait<void>(<Future<void>>[
      refresh(source.side),
      refresh(target.side),
    ]);
    return summary;
  }

  Future<void> _transferOne({
    required FilePane source,
    required FilePane target,
    required FileItem item,
    required String name,
    required ConflictPolicy policy,
  }) {
    final String sourcePath = source.source.childPath(source.path, item.name);
    void onBytes(int done, int total) {
      if (_disposed || _job == null) {
        return;
      }
      _setJob(_job!.copyWith(
        currentName: name,
        currentDone: done,
        currentTotal: total,
      ));
    }

    bool cancelled() => _cancelRequested;
    if (source.side == FileSide.local) {
      return remoteOps.receive(
        localPath: sourcePath,
        isDirectory: item.isDirectory,
        directory: target.path,
        name: name,
        policy: policy,
        onBytes: onBytes,
        cancelled: cancelled,
      );
    }
    return remoteOps.send(
      path: sourcePath,
      isDirectory: item.isDirectory,
      localDirectory: target.path,
      name: name,
      policy: policy,
      onBytes: onBytes,
      cancelled: cancelled,
    );
  }

  Future<ConflictPolicy> _policyFor(String name, FilePane target) async {
    final ConflictPolicy? decided = _applyAll;
    if (decided != null) {
      return decided;
    }
    final ConflictResolver? resolver = conflictResolver;
    if (resolver == null) {
      return ConflictPolicy.skip;
    }
    final ConflictDecision? decision = await resolver(ConflictPrompt(
      name: name,
      targetSide: target.side,
      directory: target.path,
    ));
    if (decision == null) {
      return ConflictPolicy.skip;
    }
    if (decision.applyToAll) {
      _applyAll = decision.policy;
    }
    return decision.policy;
  }

  Future<String> _uniqueName(FilePane target, String name) async {
    final (String base, String extension) = splitFileName(name);
    for (int index = 1; index < 1000; index++) {
      final String candidate = '$base ($index)$extension';
      if (!await target.ops.exists(target.path, candidate)) {
        return candidate;
      }
    }
    throw const FileOpError('同名文件太多，自动重命名失败');
  }

  FileOpFailure _failureOf(String name, Object error) => FileOpFailure(
        name: name,
        reason: describeFileError(error),
        code: error is FileOpError ? error.code : null,
      );

  void _setJob(JobProgress next) {
    _job = next;
    _notify();
  }

  void _notify() {
    if (!_disposed) {
      notifyListeners();
    }
  }

  @override
  void dispose() {
    _disposed = true;
    _cancelRequested = true;
    super.dispose();
  }
}

/// 拆出扩展名：`a.tar.gz` → (`a.tar`, `.gz`)；没有扩展名时后缀为空。
(String, String) splitFileName(String name) {
  final int dot = name.lastIndexOf('.');
  if (dot <= 0 || dot == name.length - 1) {
    return (name, '');
  }
  return (name.substring(0, dot), name.substring(dot));
}
