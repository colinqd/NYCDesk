// 文件管理窗口的交互契约（每个交互一条 widget 用例）：
// 目录在前/大小显示 —、表头排序切换、Ctrl/Shift 多选与计数、冲突三选一、
// 进度与取消、以及「被控端没接入」时不给出一个按下去必然失败的按钮。
//
// 装配（FakeFileSource / FakeSideOps / controller / 挂窗口）在 support/file_manager_harness.dart：
// 四个测试文件共用一份，不再各贴一遍（dup 门禁的口径）。

import 'dart:async';

import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/file_manager/file_entry.dart';
import 'package:nycdesk_desktop_ui/src/file_manager/file_pane.dart';
import 'package:nycdesk_desktop_ui/src/file_manager/file_source.dart';

import 'support/file_manager_fakes.dart';
import 'support/file_manager_harness.dart';
import 'support/session_page.dart';

void main() {
  testWidgets('目录排在最前面，目录大小显示 —，文件显示真实大小', (WidgetTester tester) async {
    final FileManagerHarness harness = FileManagerHarness(
      localTree: <FileItem>[
        fileItem('b.txt', size: 2048),
        dirItem('folder'),
        fileItem('a.txt', size: 10),
      ],
    );
    await harness.pumpWindow(tester);

    expect(rowTop(tester, 'local', 'folder'), lessThan(rowTop(tester, 'local', 'a.txt')));
    expect(rowTop(tester, 'local', 'a.txt'), lessThan(rowTop(tester, 'local', 'b.txt')),
        reason: '同是文件时按名字升序');
    expect(
      textOfKey(tester, 'fmSize-local-folder'),
      '—',
      reason: '目录没有「大小」这个事实，画 0 B 会让人以为它是空文件',
    );
    expect(
      textOfKey(tester, 'fmSize-local-b.txt'),
      '2.0 KB',
    );
  });

  testWidgets('点表头排序：第一次升序，再点一次降序（目录仍在前）', (WidgetTester tester) async {
    final FileManagerHarness harness = FileManagerHarness(
      localTree: <FileItem>[
        fileItem('a.txt', size: 10),
        fileItem('b.txt', size: 3000),
        fileItem('c.txt', size: 500),
        dirItem('folder'),
      ],
    );
    await harness.pumpWindow(tester);

    await tapKey(tester, 'fmSort-size-local');
    expect(rowTop(tester, 'local', 'folder'), lessThan(rowTop(tester, 'local', 'a.txt')));
    expect(rowTop(tester, 'local', 'a.txt'), lessThan(rowTop(tester, 'local', 'c.txt')));
    expect(rowTop(tester, 'local', 'c.txt'), lessThan(rowTop(tester, 'local', 'b.txt')));

    await tapKey(tester, 'fmSort-size-local');
    expect(rowTop(tester, 'local', 'b.txt'), lessThan(rowTop(tester, 'local', 'c.txt')));
    expect(rowTop(tester, 'local', 'c.txt'), lessThan(rowTop(tester, 'local', 'a.txt')));
    expect(rowTop(tester, 'local', 'folder'), lessThan(rowTop(tester, 'local', 'b.txt')),
        reason: '降序不许把目录沉下去');
  });

  testWidgets('Ctrl 追加、Shift 连选、表头全选，计数跟着走', (WidgetTester tester) async {
    final FileManagerHarness harness = FileManagerHarness(
      localTree: <FileItem>[
        fileItem('a.txt'),
        fileItem('b.txt'),
        fileItem('c.txt'),
        fileItem('d.txt'),
        fileItem('e.txt'),
      ],
    );
    await harness.pumpWindow(tester);
    expect(find.text('已选 0 项'), findsOneWidget);

    await tapRow(tester, 'local', 'a.txt');
    expect(find.text('已选 1 项'), findsOneWidget);

    await tapRow(tester, 'local', 'c.txt', ctrl: true);
    expect(find.text('已选 2 项'), findsOneWidget);

    await tapRow(tester, 'local', 'e.txt', shift: true);
    expect(find.text('已选 3 项'), findsOneWidget,
        reason: 'Shift 连选 = 从锚点 c 到 e 这一段');

    await tapKeyAndPump(tester, 'fmSelectAll-local');
    expect(find.text('已选 5 项'), findsOneWidget);

    await tapKeyAndPump(tester, 'fmSelectAll-local');
    expect(find.text('已选 0 项'), findsOneWidget);
  });

  testWidgets('同名冲突：默认跳过，选「重命名」+「对本次全部应用」后放进去', (WidgetTester tester) async {
    final FileManagerHarness harness = conflictHarness();
    await harness.pumpWindow(tester);
    await tapRow(tester, 'local', 'a.txt');

    await tapKey(tester, 'fmCopyToOpposite');
    expect(find.byKey(const Key('fmConflictDialog')), findsOneWidget);

    await tapKeyAndPump(tester, 'fmConflictRename');
    await tapKeyAndPump(tester, 'fmConflictApplyAll');
    await tapKey(tester, 'fmConflictConfirm');

    expect(harness.remoteOps.received.single.name, 'a (1).txt');
  });

  testWidgets('冲突对话框不选就确定 = 跳过（不可逆的那一项不是默认值）', (WidgetTester tester) async {
    final FileManagerHarness harness = conflictHarness();
    await harness.pumpWindow(tester);
    await tapRow(tester, 'local', 'a.txt');

    await tapKey(tester, 'fmCopyToOpposite');
    await tapKey(tester, 'fmConflictConfirm');

    expect(harness.remoteOps.received, isEmpty);
    expect(
      textOfKey(tester, 'fmJobSummary'),
      '完成 0/1 · 跳过 1',
    );
  });

  testWidgets('批量进度显示「N/M 完成 + 当前文件名」，点取消会停在下一项', (WidgetTester tester) async {
    final FileManagerHarness harness = FileManagerHarness(
      localTree: <FileItem>[
        fileItem('a.txt'),
        fileItem('b.txt'),
        fileItem('c.txt'),
        fileItem('d.txt'),
      ],
    );
    final Completer<void> hold = Completer<void>();
    harness.remoteOps
      ..holdAt = 1
      ..hold = hold;
    await harness.pumpWindow(tester);
    await tapKeyAndPump(tester, 'fmSelectAll-local');

    await tapKeyAndPump(tester, 'fmCopyToOpposite');
    expect(find.byKey(const Key('fmJobPanel')), findsOneWidget);
    expect(
      textOfKey(tester, 'fmJobProgressText'),
      '0/4 完成 · 正在复制 a.txt',
    );

    await tapKeyAndPump(tester, 'fmJobCancel');
    hold.complete();
    await tester.pumpAndSettle();

    expect(
      textOfKey(tester, 'fmJobSummary'),
      '已取消（完成 0/4）',
    );
    expect(harness.remoteOps.received, isEmpty);
  });

  testWidgets('被控端没接入：入口说明原因，复制按钮不可点', (WidgetTester tester) async {
    final FileManagerHarness harness = FileManagerHarness(
      localTree: <FileItem>[fileItem('a.txt')],
      remoteUnavailable: '本版本还没有接入被控端文件浏览（等待能力层）',
    );
    await harness.pumpWindow(tester);

    expect(find.byKey(const Key('fmPaneUnavailable-remote')), findsOneWidget);
    expect(find.text('本版本还没有接入被控端文件浏览（等待能力层）'), findsOneWidget);

    await tapRow(tester, 'local', 'a.txt');
    expect(
      tester.widget<FilledButton>(find.byKey(const Key('fmCopyToOpposite'))).onPressed,
      isNull,
      reason: '跨机复制要走被控端那一侧；没接入就不给一个按下去必然失败的按钮',
    );
    expect(
      tester.widget<OutlinedButton>(find.byKey(const Key('fmDelete'))).onPressed,
      isNotNull,
      reason: '本机侧的动作与远端是否接入无关',
    );
  });

  testWidgets('双击目录进入下一级，面包屑跟着走，上一级可点', (WidgetTester tester) async {
    final FileManagerHarness harness = FileManagerHarness(
      localTree: <FileItem>[dirItem('docs')],
    );
    harness.local.tree[r'C:\home\docs'] = <FileItem>[fileItem('inside.txt')];
    await harness.pumpWindow(tester);

    await tester.tap(find.byKey(const Key('fmRow-local-docs')));
    await tester.pump(const Duration(milliseconds: 50));
    await tapKey(tester, 'fmRow-local-docs');

    expect(find.text('inside.txt'), findsOneWidget);
    expect(
      tester
          .widget<TextField>(find.byKey(const Key('fmPathInput-local')))
          .controller
          ?.text,
      r'C:\home\docs',
      reason: '路径栏跟着进目录',
    );
    expect(find.byKey(const Key('fmUp-local')), findsOneWidget);
  });

  testWidgets('会话工具栏的「文件」开的是真窗口：走窗口通道，不往本页面 push 面板',
      (WidgetTester tester) async {
    // 用户 2026-12-15 的原话是「点文件不是独立窗口」。上一版把两栏塞进一层 push
    // 出来的面板（自绘标题栏 + 遮罩）——在画面里像窗口，但任务栏没有它的一格、
    // 拖不到另一块屏、也不能被 Alt+Tab 单独切到。这条用例盯的就是那个区别：
    // 点「文件」必须把「开一扇窗口」这件事交给窗口层，并且**不许**在会话页里出现面板。
    final FakeFileManagerLauncher launcher = FakeFileManagerLauncher();
    await pumpSessionShellPage(
      tester,
      session: sessionSummaryForTests(),
      enterCapture: false,
      fileManagerLauncher: launcher,
    );

    expect(find.byKey(const Key('sessionFileManager')), findsOneWidget);
    await tapKey(tester, 'sessionFileManager');

    expect(launcher.opened, hasLength(1), reason: '点一次「文件」开一扇窗口');
    expect(
      find.byKey(const Key('fileManagerWindow')),
      findsNothing,
      reason: '面板不许塞进会话页（那就是上一版被用户退回来的样子）',
    );
    expect(find.byKey(const Key('sessionFileManager')), findsOneWidget,
        reason: '会话页原地不动：用户一边搬文件一边还要看远端画面');
  });

  testWidgets('会话没连上时「文件」是灰的：没有远端可搬文件', (WidgetTester tester) async {
    await pumpSessionShellPage(
      tester,
      session: sessionSummaryForTests(running: false),
      enterCapture: false,
    );

    expect(
      tester.widget<IconButton>(find.byKey(const Key('sessionFileManager'))).onPressed,
      isNull,
    );
  });

  testWidgets('打开文件窗口失败：界面给出提示，不是点了没反应', (WidgetTester tester) async {
    final FakeFileManagerLauncher launcher = FakeFileManagerLauncher()
      ..failWith = StateError('createWindow 失败');
    await pumpSessionShellPage(
      tester,
      session: sessionSummaryForTests(),
      enterCapture: false,
      fileManagerLauncher: launcher,
    );

    await tapKey(tester, 'sessionFileManager');
    expect(find.byKey(const Key('sessionFileManagerFailed')), findsOneWidget);
    expect(find.textContaining('createWindow 失败'), findsOneWidget);
    expect(launcher.opened, isEmpty);

    // 让 SnackBar 的自动消失定时器走完，避免测试结束时报 pending timer。
    await tester.pump(const Duration(seconds: 5));
    await tester.pumpAndSettle();
  });

  testWidgets('远端分页：第一页 200 项 + hasMore 显示底部状态，点「加载更多」追加第二页',
      (WidgetTester tester) async {
    final FileManagerHarness harness = FileManagerHarness()..useRemotePages();
    await harness.pumpWindow(tester);

    expect(harness.controller.paneOf(FileSide.remote).items, hasLength(200));
    expect(find.byKey(const Key('fmLoadMoreBar-remote')), findsOneWidget);
    expect(textOfKey(tester, 'fmLoadMoreStatus-remote'), '已加载 200 项，还有更多');
    expect(find.byKey(const Key('fmLoadMoreBar-local')), findsNothing,
        reason: '本机侧没有分页');

    await tapKey(tester, 'fmLoadMore-remote');

    final FilePane remote = harness.controller.paneOf(FileSide.remote);
    expect(remote.items, hasLength(250));
    expect(remote.hasMore, isFalse);
    expect(harness.remote.listMoreTokens, <String>['p2']);
    expect(find.byKey(const Key('fmLoadMoreBar-remote')), findsNothing);
  });

  testWidgets('远端分页：滚动到底自动加载下一页', (WidgetTester tester) async {
    final FileManagerHarness harness = FileManagerHarness()..useRemotePages();
    await harness.pumpWindow(tester);
    expect(harness.remote.listMoreTokens, isEmpty);

    await tester.drag(find.byKey(const Key('fmList-remote')), const Offset(0, -20000));
    await tester.pumpAndSettle();

    expect(harness.remote.listMoreTokens, <String>['p2']);
    expect(harness.controller.paneOf(FileSide.remote).items, hasLength(250));
    expect(find.byKey(const Key('fmLoadMoreBar-remote')), findsNothing);
  });

  testWidgets('远端分页：加载下一页期间显示加载中，按钮不可重复点', (WidgetTester tester) async {
    final FileManagerHarness harness = FileManagerHarness()..useRemotePages();
    final Completer<void> gate = Completer<void>();
    harness.remote.listMoreGate = gate;
    await harness.pumpWindow(tester);

    await tester.tap(find.byKey(const Key('fmLoadMore-remote')));
    await tester.pump();

    expect(textOfKey(tester, 'fmLoadMoreStatus-remote'), '正在加载更多…');
    expect(
      tester.widget<TextButton>(find.byKey(const Key('fmLoadMore-remote'))).onPressed,
      isNull,
    );
    expect(harness.remote.listMoreTokens, <String>['p2']);

    gate.complete();
    await tester.pumpAndSettle();
    expect(harness.controller.paneOf(FileSide.remote).items, hasLength(250));
  });
}
