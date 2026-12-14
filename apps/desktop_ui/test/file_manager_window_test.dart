// 文件管理窗口的交互契约（每个交互一条 widget 用例）：
// 目录在前/大小显示 —、表头排序切换、Ctrl/Shift 多选与计数、冲突三选一、
// 进度与取消、以及「被控端没接入」时不给出一个按下去必然失败的按钮。

import 'dart:async';

import 'package:flutter/material.dart';
import 'package:flutter/services.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/file_manager/file_entry.dart';
import 'package:nycdesk_desktop_ui/src/file_manager/file_manager_controller.dart';
import 'package:nycdesk_desktop_ui/src/file_manager/file_manager_window.dart';
import 'package:nycdesk_desktop_ui/src/file_manager/file_source.dart';

import 'support/file_manager_fakes.dart';

const String kLocalHome = r'C:\home';

class WindowHarness {
  WindowHarness({List<FileItem>? localTree, List<FileItem>? remoteTree, String? remoteUnavailable}) {
    local = FakeFileSource(
      side: FileSide.local,
      displayName: '本机',
      defaultPathValue: kLocalHome,
      rootPathValue: kLocalHome,
      tree: <String, List<FileItem>>{kLocalHome: localTree ?? <FileItem>[]},
    );
    remote = FakeFileSource(
      side: FileSide.remote,
      displayName: '被控端',
      tree: <String, List<FileItem>>{'.': remoteTree ?? <FileItem>[]},
      unavailableReasonValue: remoteUnavailable,
    );
    localOps = FakeSideOps(side: FileSide.local);
    remoteOps = FakeSideOps(side: FileSide.remote);
    controller = FileManagerController(
      localSource: local,
      localOps: localOps,
      remoteSource: remote,
      remoteOps: remoteOps,
    );
  }

  late final FakeFileSource local;
  late final FakeFileSource remote;
  late final FakeSideOps localOps;
  late final FakeSideOps remoteOps;
  late final FileManagerController controller;

  Future<void> pump(WidgetTester tester) async {
    await tester.binding.setSurfaceSize(const Size(1320, 860));
    addTearDown(() => tester.binding.setSurfaceSize(null));
    await controller.init();
    await tester.pumpWidget(MaterialApp(
      theme: ThemeData(useMaterial3: true),
      home: FileManagerWindow(controller: controller),
    ));
    await tester.pumpAndSettle();
  }
}

double rowTop(WidgetTester tester, String side, String name) =>
    tester.getTopLeft(find.byKey(Key('fmRow-$side-$name'))).dy;

Future<void> tapRow(WidgetTester tester, String side, String name, {bool ctrl = false, bool shift = false}) async {
  if (ctrl) {
    await tester.sendKeyDownEvent(LogicalKeyboardKey.controlLeft);
  }
  if (shift) {
    await tester.sendKeyDownEvent(LogicalKeyboardKey.shiftLeft);
  }
  await tester.tap(find.byKey(Key('fmRow-$side-$name')));
  await tester.pump();
  if (shift) {
    await tester.sendKeyUpEvent(LogicalKeyboardKey.shiftLeft);
  }
  if (ctrl) {
    await tester.sendKeyUpEvent(LogicalKeyboardKey.controlLeft);
  }
}

void main() {
  testWidgets('目录排在最前面，目录大小显示 —，文件显示真实大小', (WidgetTester tester) async {
    final WindowHarness harness = WindowHarness(
      localTree: <FileItem>[
        fileItem('b.txt', size: 2048),
        dirItem('folder'),
        fileItem('a.txt', size: 10),
      ],
    );
    await harness.pump(tester);

    expect(rowTop(tester, 'local', 'folder'), lessThan(rowTop(tester, 'local', 'a.txt')));
    expect(rowTop(tester, 'local', 'a.txt'), lessThan(rowTop(tester, 'local', 'b.txt')),
        reason: '同是文件时按名字升序');
    expect(
      tester.widget<Text>(find.byKey(const Key('fmSize-local-folder'))).data,
      '—',
      reason: '目录没有「大小」这个事实，画 0 B 会让人以为它是空文件',
    );
    expect(
      tester.widget<Text>(find.byKey(const Key('fmSize-local-b.txt'))).data,
      '2.0 KB',
    );
  });

  testWidgets('点表头排序：第一次升序，再点一次降序（目录仍在前）', (WidgetTester tester) async {
    final WindowHarness harness = WindowHarness(
      localTree: <FileItem>[
        fileItem('a.txt', size: 10),
        fileItem('b.txt', size: 3000),
        fileItem('c.txt', size: 500),
        dirItem('folder'),
      ],
    );
    await harness.pump(tester);

    await tester.tap(find.byKey(const Key('fmSort-size-local')));
    await tester.pumpAndSettle();
    expect(rowTop(tester, 'local', 'folder'), lessThan(rowTop(tester, 'local', 'a.txt')));
    expect(rowTop(tester, 'local', 'a.txt'), lessThan(rowTop(tester, 'local', 'c.txt')));
    expect(rowTop(tester, 'local', 'c.txt'), lessThan(rowTop(tester, 'local', 'b.txt')));

    await tester.tap(find.byKey(const Key('fmSort-size-local')));
    await tester.pumpAndSettle();
    expect(rowTop(tester, 'local', 'b.txt'), lessThan(rowTop(tester, 'local', 'c.txt')));
    expect(rowTop(tester, 'local', 'c.txt'), lessThan(rowTop(tester, 'local', 'a.txt')));
    expect(rowTop(tester, 'local', 'folder'), lessThan(rowTop(tester, 'local', 'b.txt')),
        reason: '降序不许把目录沉下去');
  });

  testWidgets('Ctrl 追加、Shift 连选、表头全选，计数跟着走', (WidgetTester tester) async {
    final WindowHarness harness = WindowHarness(
      localTree: <FileItem>[
        fileItem('a.txt'),
        fileItem('b.txt'),
        fileItem('c.txt'),
        fileItem('d.txt'),
        fileItem('e.txt'),
      ],
    );
    await harness.pump(tester);
    expect(find.text('已选 0 项'), findsOneWidget);

    await tapRow(tester, 'local', 'a.txt');
    expect(find.text('已选 1 项'), findsOneWidget);

    await tapRow(tester, 'local', 'c.txt', ctrl: true);
    expect(find.text('已选 2 项'), findsOneWidget);

    await tapRow(tester, 'local', 'e.txt', shift: true);
    expect(find.text('已选 3 项'), findsOneWidget,
        reason: 'Shift 连选 = 从锚点 c 到 e 这一段');

    await tester.tap(find.byKey(const Key('fmSelectAll-local')));
    await tester.pump();
    expect(find.text('已选 5 项'), findsOneWidget);

    await tester.tap(find.byKey(const Key('fmSelectAll-local')));
    await tester.pump();
    expect(find.text('已选 0 项'), findsOneWidget);
  });

  testWidgets('同名冲突：默认跳过，选「重命名」+「对本次全部应用」后放进去', (WidgetTester tester) async {
    final WindowHarness harness = WindowHarness(
      localTree: <FileItem>[fileItem('a.txt', size: 3)],
      remoteTree: <FileItem>[fileItem('a.txt', size: 9)],
    );
    harness.remoteOps.existing.add('a.txt');
    await harness.pump(tester);
    await tapRow(tester, 'local', 'a.txt');

    await tester.tap(find.byKey(const Key('fmCopyToOpposite')));
    await tester.pumpAndSettle();
    expect(find.byKey(const Key('fmConflictDialog')), findsOneWidget);

    await tester.tap(find.byKey(const Key('fmConflictRename')));
    await tester.pump();
    await tester.tap(find.byKey(const Key('fmConflictApplyAll')));
    await tester.pump();
    await tester.tap(find.byKey(const Key('fmConflictConfirm')));
    await tester.pumpAndSettle();

    expect(harness.remoteOps.received.single.name, 'a (1).txt');
  });

  testWidgets('冲突对话框不选就确定 = 跳过（不可逆的那一项不是默认值）', (WidgetTester tester) async {
    final WindowHarness harness = WindowHarness(
      localTree: <FileItem>[fileItem('a.txt', size: 3)],
      remoteTree: <FileItem>[fileItem('a.txt', size: 9)],
    );
    harness.remoteOps.existing.add('a.txt');
    await harness.pump(tester);
    await tapRow(tester, 'local', 'a.txt');

    await tester.tap(find.byKey(const Key('fmCopyToOpposite')));
    await tester.pumpAndSettle();
    await tester.tap(find.byKey(const Key('fmConflictConfirm')));
    await tester.pumpAndSettle();

    expect(harness.remoteOps.received, isEmpty);
    expect(
      tester.widget<Text>(find.byKey(const Key('fmJobSummary'))).data,
      '完成 0/1 · 跳过 1',
    );
  });

  testWidgets('批量进度显示「N/M 完成 + 当前文件名」，点取消会停在下一项', (WidgetTester tester) async {
    final WindowHarness harness = WindowHarness(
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
    await harness.pump(tester);
    await tester.tap(find.byKey(const Key('fmSelectAll-local')));
    await tester.pump();

    await tester.tap(find.byKey(const Key('fmCopyToOpposite')));
    await tester.pump();
    expect(find.byKey(const Key('fmJobPanel')), findsOneWidget);
    expect(
      tester.widget<Text>(find.byKey(const Key('fmJobProgressText'))).data,
      '0/4 完成 · 正在复制 a.txt',
    );

    await tester.tap(find.byKey(const Key('fmJobCancel')));
    await tester.pump();
    hold.complete();
    await tester.pumpAndSettle();

    expect(
      tester.widget<Text>(find.byKey(const Key('fmJobSummary'))).data,
      '已取消（完成 0/4）',
    );
    expect(harness.remoteOps.received, isEmpty);
  });

  testWidgets('被控端没接入：入口说明原因，复制按钮不可点', (WidgetTester tester) async {
    final WindowHarness harness = WindowHarness(
      localTree: <FileItem>[fileItem('a.txt')],
      remoteUnavailable: '本版本还没有接入被控端文件浏览（等待能力层）',
    );
    await harness.pump(tester);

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
    final WindowHarness harness = WindowHarness(
      localTree: <FileItem>[dirItem('docs')],
    );
    harness.local.tree[r'C:\home\docs'] = <FileItem>[fileItem('inside.txt')];
    await harness.pump(tester);

    await tester.tap(find.byKey(const Key('fmRow-local-docs')));
    await tester.pump(const Duration(milliseconds: 50));
    await tester.tap(find.byKey(const Key('fmRow-local-docs')));
    await tester.pumpAndSettle();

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
}
