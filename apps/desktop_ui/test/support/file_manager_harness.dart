// 文件管理器的测试夹具装配：两侧内存读写面 + controller + 窗口挂载。
//
// 四个测试文件以前各写一套「造 FakeFileSource / FakeSideOps / 装窗口」的骨架，
// 骨架一共几百 token，dup 门禁一量就报——这正是 CREW.md 里那条「新测试先找夹具，
// 没有再抽出来，不许再贴一遍」。所以装配只留这一份。

import 'package:flutter/material.dart';
import 'package:flutter/services.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/file_manager/file_entry.dart';
import 'package:nycdesk_desktop_ui/src/file_manager/file_manager_controller.dart';
import 'package:nycdesk_desktop_ui/src/file_manager/file_manager_binding.dart';
import 'package:nycdesk_desktop_ui/src/file_manager/file_manager_window.dart';
import 'package:nycdesk_desktop_ui/src/file_manager/file_source.dart';

import 'file_manager_fakes.dart';

const String kLocalHome = r'C:\home';

/// 一套完整的内存文件管理环境（两侧读面 + 两侧动作面 + controller）。
class FileManagerHarness {
  FileManagerHarness({
    List<FileItem>? localTree,
    List<FileItem>? remoteTree,
    List<FileItem>? remoteInbox,
    String? remoteUnavailable,
    int localItems = 0,
  }) {
    local = FakeFileSource(
      side: FileSide.local,
      displayName: '本机',
      defaultPathValue: kLocalHome,
      rootPathValue: kLocalHome,
      tree: <String, List<FileItem>>{
        kLocalHome: localTree ??
            List<FileItem>.generate(
              localItems,
              (int index) => fileItem(
                'file_${index.toString().padLeft(3, '0')}.txt',
                size: index + 1,
              ),
            ),
      },
    );
    remote = FakeFileSource(
      side: FileSide.remote,
      displayName: '被控端',
      tree: <String, List<FileItem>>{
        '.': remoteTree ?? <FileItem>[],
        'inbox': remoteInbox ?? <FileItem>[],
      },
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

  /// 打开两栏并把本机侧全选（批量用例的起点）。
  Future<void> start({bool selectAll = true}) async {
    await controller.init();
    if (selectAll) {
      controller.selectAll(FileSide.local);
    }
  }

  /// 挂出文件管理窗口。视口放大到 1320×860：默认 800×600 下窗口会压到最小尺寸，
  /// 表头与动作条会互相挤。
  Future<void> pumpWindow(WidgetTester tester) async {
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

/// 行在屏幕上的纵坐标（排序断言用它比较先后）。
double rowTop(WidgetTester tester, String side, String name) =>
    tester.getTopLeft(find.byKey(Key('fmRow-$side-$name'))).dy;

/// 点一行；[ctrl]/[shift] 按住对应修饰键（多选用）。
Future<void> tapRow(
  WidgetTester tester,
  String side,
  String name, {
  bool ctrl = false,
  bool shift = false,
}) async {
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

/// 「被控端未接入」的完整 controller（会话工具栏入口用）。
FileManagerController unavailableFileManagerController() => FileManagerHarness(
      localTree: <FileItem>[fileItem('report.txt')],
      remoteUnavailable: kRemoteFilesUnavailableReason,
    ).controller;

/// 点一个带 Key 的控件并等一轮 settle（两行样板在十几个用例里重复，收成一个词）。
Future<void> tapKey(WidgetTester tester, String key) async {
  await tester.tap(find.byKey(Key(key)));
  await tester.pumpAndSettle();
}

/// 点一个带 Key 的控件并只推进一帧（对话框/进度这类要在中间态断言）。
Future<void> tapKeyAndPump(WidgetTester tester, String key) async {
  await tester.tap(find.byKey(Key(key)));
  await tester.pump();
}

/// 读一个带 Key 的 Text 的内容。
String? textOfKey(WidgetTester tester, String key) =>
    tester.widget<Text>(find.byKey(Key(key))).data;

/// 两侧都有 `a.txt` 的冲突场景（controller 与窗口两批用例的同一个起点）。
FileManagerHarness conflictHarness() => FileManagerHarness(
      localTree: <FileItem>[fileItem('a.txt', size: 3)],
      remoteTree: <FileItem>[fileItem('a.txt', size: 9)],
    )..remoteOps.existing.add('a.txt');
