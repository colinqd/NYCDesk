// 批量动作的状态机：进度文案、取消、冲突三选一、失败汇总、权限拒绝的文案。
//
// 这一层不画界面，所以每条用例都能直接驱动「120 个文件」「第 2 项挂住时取消」
// 这类真实场景 —— 而 widget 测试里为了不挂住整轮，只能摆两三项。

import 'dart:async';
import 'dart:io' show FileSystemException, OSError;

import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/file_manager/file_entry.dart';
import 'package:nycdesk_desktop_ui/src/file_manager/file_job.dart';
import 'package:nycdesk_desktop_ui/src/file_manager/file_manager_controller.dart';
import 'package:nycdesk_desktop_ui/src/file_manager/file_pane.dart';
import 'package:nycdesk_desktop_ui/src/file_manager/file_source.dart';
import 'package:nycdesk_desktop_ui/src/file_manager/file_ops.dart';

import 'support/file_manager_fakes.dart';
import 'support/file_manager_harness.dart';

/// 可控完成顺序的读面：list 挂起直到测试放行（复现并发 open 乱序返回）。
class _GatedFileSource extends FakeFileSource {
  _GatedFileSource({
    required super.side,
    required super.displayName,
    super.defaultPathValue,
    super.rootPathValue,
  });

  final Map<String, Completer<FileListing>> gates = <String, Completer<FileListing>>{};

  @override
  Future<FileListing> list(String path) {
    listCalls++;
    final Completer<FileListing> gate = Completer<FileListing>();
    gates[path] = gate;
    return gate.future;
  }

  void release(String path, List<FileItem> items) {
    gates.remove(path)!.complete(FileListing(
      path: path,
      rootLabel: rootPathValue,
      items: items,
    ));
  }
}

FileManagerController _gatedController(_GatedFileSource local) => FileManagerController(
      localSource: local,
      localOps: FakeSideOps(side: FileSide.local),
      remoteSource: FakeFileSource(side: FileSide.remote, displayName: '被控端'),
      remoteOps: FakeSideOps(side: FileSide.remote),
    );

void main() {
  test('120 项批量复制：进度逐项推进，文案带「N/120 完成 + 当前文件名」', () async {
    final FileManagerHarness harness = FileManagerHarness(localItems: 120);
    await harness.start();

    final List<String> runningLabels = <String>[];
    harness.controller.addListener(() {
      final JobProgress? job = harness.controller.job;
      if (job != null && job.running) {
        runningLabels.add(job.label);
      }
    });

    final JobSummary? summary =
        await harness.controller.copySelectionToOtherSide(move: false);

    expect(summary, isNotNull);
    expect(summary!.succeeded, 120);
    expect(summary.total, 120);
    expect(summary.label, '完成 120/120');
    expect(runningLabels, contains('0/120 完成 · 正在复制 file_000.txt'));
    expect(runningLabels, contains('3/120 完成 · 正在复制 file_003.txt'));
    expect(harness.remoteOps.received.length, 120);
    // 复制完刷新两栏：目标侧的新列表是从后端重新取的，不是本地拼的。
    expect(harness.local.listCalls, greaterThan(1));
    expect(harness.remote.listCalls, greaterThan(1));
  });

  test('批量中点取消：执行侧收到取消信号，汇总说清停在哪', () async {
    final FileManagerHarness harness = FileManagerHarness(localItems: 5);
    await harness.start();
    final Completer<void> hold = Completer<void>();
    harness.remoteOps
      ..holdAt = 2
      ..hold = hold;

    final Future<JobSummary?> running =
        harness.controller.copySelectionToOtherSide(move: false);
    await Future<void>.delayed(Duration.zero);
    expect(harness.controller.busy, isTrue);

    harness.controller.cancelJob();
    hold.complete();
    final JobSummary? summary = await running;

    expect(summary, isNotNull);
    expect(summary!.cancelled, isTrue);
    expect(summary.succeeded, 1, reason: '第一项已经完成，取消只能停在下一项');
    expect(summary.label, '已取消（完成 1/5）');
    expect(harness.remoteOps.received.length, 1);
  });

  test('同名冲突：跳过不覆盖，重命名加序号，覆盖才真的覆盖', () async {
    final FileManagerHarness harness = conflictHarness();
    await harness.start();
    harness.remoteOps.existing.add('a.txt');

    final List<ConflictPolicy> asked = <ConflictPolicy>[];
    Future<ConflictDecision?> resolver(ConflictPrompt prompt) async {
      asked.add(ConflictPolicy.rename);
      return const ConflictDecision(ConflictPolicy.skip);
    }

    harness.controller.conflictResolver = resolver;
    JobSummary? summary =
        await harness.controller.copySelectionToOtherSide(move: false);
    expect(summary!.skipped, 1);
    expect(harness.remoteOps.received, isEmpty, reason: '跳过 = 一个字节都不传');

    harness.controller.conflictResolver =
        (ConflictPrompt prompt) async => const ConflictDecision(ConflictPolicy.rename);
    summary = await harness.controller.copySelectionToOtherSide(move: false);
    expect(summary!.succeeded, 1);
    expect(harness.remoteOps.received.single.name, 'a (1).txt');

    harness.controller.conflictResolver =
        (ConflictPrompt prompt) async => const ConflictDecision(ConflictPolicy.overwrite);
    summary = await harness.controller.copySelectionToOtherSide(move: false);
    expect(summary!.succeeded, 1);
    expect(harness.remoteOps.received.last.name, 'a.txt');
    expect(asked.length, 1, reason: '每次都问一次，直到用户勾「对本次全部应用」');
  });

  test('勾了「对本次全部应用」：120 项里只问一次', () async {
    final FileManagerHarness harness = FileManagerHarness(
      localTree: <FileItem>[fileItem('x.txt'), fileItem('y.txt'), fileItem('z.txt')],
      remoteTree: <FileItem>[fileItem('x.txt'), fileItem('y.txt'), fileItem('z.txt')],
    );
    await harness.start();
    harness.remoteOps.existing.addAll(<String>['x.txt', 'y.txt', 'z.txt']);
    int asked = 0;
    harness.controller.conflictResolver = (ConflictPrompt prompt) async {
      asked++;
      return const ConflictDecision(ConflictPolicy.rename, applyToAll: true);
    };

    final JobSummary? summary =
        await harness.controller.copySelectionToOtherSide(move: false);
    expect(asked, 1);
    expect(summary!.succeeded, 3);
    expect(
      harness.remoteOps.received.map((({String from, String name}) r) => r.name),
      <String>['x (1).txt', 'y (1).txt', 'z (1).txt'],
    );
  });

  test('一项失败不拖垮整批：成功数与失败原因同时可得', () async {
    final FileManagerHarness harness = FileManagerHarness(
      localTree: <FileItem>[fileItem('ok.txt'), fileItem('bad.txt')],
    );
    await harness.start();
    harness.remoteOps.failName = 'bad.txt';

    final JobSummary? summary =
        await harness.controller.copySelectionToOtherSide(move: false);
    expect(summary!.succeeded, 1);
    expect(summary.failures.single.name, 'bad.txt');
    expect(summary.failures.single.reason, '磁盘空间不足');
    expect(summary.label, '完成 1/2 · 失败 1');
  });

  test('移动 = 复制成功后删源；复制失败时源必须留着', () async {
    final FileManagerHarness harness = FileManagerHarness(
      localTree: <FileItem>[fileItem('keep.txt'), fileItem('gone.txt')],
    );
    await harness.start();
    harness.remoteOps.failName = 'gone.txt';

    final JobSummary? summary =
        await harness.controller.copySelectionToOtherSide(move: true);
    expect(summary!.succeeded, 1);
    expect(harness.localOps.removed, <String>[r'C:\home\keep.txt']);
    expect(harness.localOps.removed, isNot(contains(r'C:\home\gone.txt')));
  });

  test('删除：逐项删，目录整棵删，结局汇总成条数', () async {
    final FileManagerHarness harness = FileManagerHarness(
      localTree: <FileItem>[dirItem('folder'), fileItem('a.txt')],
    );
    await harness.start();

    final JobSummary? summary = await harness.controller.deleteSelection();
    expect(summary!.succeeded, 2);
    expect(summary.label, '完成 2/2');
    expect(harness.localOps.removed, <String>[r'C:\home\folder', r'C:\home\a.txt']);
  });

  test('被控端没有接入时：复制按钮的下一步是一句人话，不是异常', () async {
    final FakeFileSource remote = FakeFileSource(
      side: FileSide.remote,
      displayName: '被控端',
      unavailableReasonValue: '本版本还没有接入被控端文件浏览（等待能力层）',
    );
    final FileManagerController controller = FileManagerController(
      localSource: FakeFileSource(
        side: FileSide.local,
        displayName: '本机',
        defaultPathValue: r'C:\home',
        tree: <String, List<FileItem>>{
          r'C:\home': <FileItem>[fileItem('a.txt')],
        },
      ),
      localOps: FakeSideOps(side: FileSide.local),
      remoteSource: remote,
      remoteOps: const UnavailableFileSideOps(
        side: FileSide.remote,
        reason: '本版本还没有接入被控端文件操作（等待能力层）',
      ),
    );
    await controller.init();
    controller.selectAll(FileSide.local);

    final JobSummary? summary =
        await controller.copySelectionToOtherSide(move: false);
    expect(summary, isNull);
    expect(controller.activePane.error, contains('还没有接入被控端文件'));
  });

  test('权限拒绝的文案是下一步动作，不是错误码', () {
    expect(
      describeRemoteFileError('FILE_ACCESS_DENIED'),
      contains('用「上一级」回到根目录'),
    );
    expect(describeRemoteFileError('FILE_DENIED'), contains('允许文件传输'));
    expect(
      describeFileError(FileSystemException('denied', '', const OSError('', 5))),
      contains('没有权限'),
    );
  });

  test('并发 open 乱序返回：旧目录晚到不覆盖新目录（D-19）', () async {
    final _GatedFileSource local = _GatedFileSource(
      side: FileSide.local,
      displayName: '本机',
      defaultPathValue: r'C:\home',
      rootPathValue: r'C:\home',
    );
    final FileManagerController controller = _gatedController(local);

    final Future<void> first = controller.open(FileSide.local, r'C:\home\A');
    final Future<void> second = controller.open(FileSide.local, r'C:\home\B');
    local.release(r'C:\home\B', <FileItem>[fileItem('b.txt')]);
    await second;
    local.release(r'C:\home\A', <FileItem>[fileItem('a.txt')]);
    await first;

    final FilePane pane = controller.paneOf(FileSide.local);
    expect(pane.path, r'C:\home\B');
    expect(pane.items.single.name, 'b.txt');
    expect(pane.loading, isFalse);
  });

  test('旧目录的失败晚到：不把已打开的新目录抹成错误（D-19）', () async {
    final _GatedFileSource local = _GatedFileSource(
      side: FileSide.local,
      displayName: '本机',
      defaultPathValue: r'C:\home',
      rootPathValue: r'C:\home',
    );
    final FileManagerController controller = _gatedController(local);

    final Future<void> first = controller.open(FileSide.local, r'C:\home\A');
    final Future<void> second = controller.open(FileSide.local, r'C:\home\B');
    local.release(r'C:\home\B', <FileItem>[fileItem('b.txt')]);
    await second;
    local.gates.remove(r'C:\home\A')!.completeError(const FileOpError('旧请求失败'));
    await first;

    final FilePane pane = controller.paneOf(FileSide.local);
    expect(pane.path, r'C:\home\B');
    expect(pane.items.single.name, 'b.txt');
    expect(pane.error, isNull);
  });

  test('远端分页：loadMore 追加下一页并清掉 hasMore，没有更多时不再请求', () async {
    final FileManagerHarness harness = FileManagerHarness()..useRemotePages();
    await harness.start();
    final FilePane pane = harness.controller.paneOf(FileSide.remote);
    expect(pane.items, hasLength(200));
    expect(pane.hasMore, isTrue);

    await harness.controller.loadMore(FileSide.remote);
    expect(pane.items, hasLength(250));
    expect(pane.items.last.name, 'remote_249.txt');
    expect(pane.hasMore, isFalse);
    expect(harness.remote.listMoreTokens, <String>['p2']);

    await harness.controller.loadMore(FileSide.remote);
    expect(harness.remote.listMoreTokens, <String>['p2'], reason: '没有下一页就不再请求');
  });

  test('远端分页失败：保留已加载项与 hasMore，错误可见，重试成功后错误清掉', () async {
    final FileManagerHarness harness = FileManagerHarness()..useRemotePages(second: 1);
    harness.remote.listMoreError = '被控端拒绝了这次列目录';
    await harness.start();
    final FilePane pane = harness.controller.paneOf(FileSide.remote);

    await harness.controller.loadMore(FileSide.remote);
    expect(pane.items, hasLength(200));
    expect(pane.hasMore, isTrue);
    expect(pane.error, '被控端拒绝了这次列目录');
    expect(pane.loading, isFalse);
    expect(pane.loadingMore, isFalse);

    harness.remote.listMoreError = null;
    await harness.controller.loadMore(FileSide.remote);
    expect(pane.items, hasLength(201));
    expect(pane.hasMore, isFalse);
    expect(pane.error, isNull);
  });

  test('远端分页晚到：期间换了目录，旧页不追加到新目录（D-19）', () async {
    final FileManagerHarness harness = FileManagerHarness()..useRemotePages(second: 1);
    harness.remote.tree['sub'] = <FileItem>[fileItem('fresh.txt')];
    final Completer<void> gate = Completer<void>();
    harness.remote.listMoreGate = gate;
    await harness.start();

    final Future<void> pending = harness.controller.loadMore(FileSide.remote);
    await harness.controller.open(FileSide.remote, 'sub');
    gate.complete();
    await pending;

    final FilePane pane = harness.controller.paneOf(FileSide.remote);
    expect(pane.path, 'sub');
    expect(pane.items.map((FileItem item) => item.name), <String>['fresh.txt']);
    expect(pane.loading, isFalse);
    expect(pane.loadingMore, isFalse);
  });
}
