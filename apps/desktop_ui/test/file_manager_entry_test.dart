// 「文件」入口的接线：会话工具栏上的一个按钮，点下去真的出现**独立窗口**，
// 关窗回到会话页；没连上时它是灰的（没有远端可浏览，也没有远端可搬文件）。
//
// 测接线而不是测窗口本身：窗口的交互在 file_manager_window_test.dart，
// 这里只回答「按钮在不在、点了有没有反应、窗口是不是浮在会话页之上」。

import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/file_manager/file_entry.dart';
import 'package:nycdesk_desktop_ui/src/file_manager/file_manager_binding.dart';
import 'package:nycdesk_desktop_ui/src/file_manager/file_manager_controller.dart';
import 'package:nycdesk_desktop_ui/src/file_manager/file_ops.dart';
import 'package:nycdesk_desktop_ui/src/file_manager/file_source.dart';

import 'support/file_manager_fakes.dart';
import 'support/session_page.dart';

FileManagerController fakeFileManagerController() => FileManagerController(
      localSource: FakeFileSource(
        side: FileSide.local,
        displayName: '本机',
        defaultPathValue: r'C:\home',
        rootPathValue: r'C:\home',
        tree: <String, List<FileItem>>{
          r'C:\home': <FileItem>[fileItem('report.txt')],
        },
      ),
      localOps: FakeSideOps(side: FileSide.local),
      remoteSource: const UnavailableRemoteFileSource(
        reason: kRemoteFilesUnavailableReason,
      ),
      remoteOps: const UnavailableFileSideOps(
        side: FileSide.remote,
        reason: kRemoteFilesUnavailableActionReason,
      ),
    );

void main() {
  testWidgets('会话工具栏的「文件」打开独立窗口，关窗回到会话页', (WidgetTester tester) async {
    await pumpSessionShellPage(
      tester,
      session: sessionSummaryForTests(),
      enterCapture: false,
      fileManagerFactory: fakeFileManagerController,
    );

    expect(find.byKey(const Key('sessionFileManager')), findsOneWidget);
    await tester.tap(find.byKey(const Key('sessionFileManager')));
    await tester.pumpAndSettle();

    expect(find.byKey(const Key('fileManagerWindow')), findsOneWidget);
    expect(find.text('文件管理'), findsOneWidget);
    expect(find.text('report.txt'), findsOneWidget, reason: '本机栏一打开就有内容');
    expect(find.byKey(const Key('fmPaneUnavailable-remote')), findsOneWidget,
        reason: '被控端没接入时，那一栏说明原因而不是空转');

    await tester.tap(find.byKey(const Key('fileManagerClose')));
    await tester.pumpAndSettle();
    expect(find.byKey(const Key('fileManagerWindow')), findsNothing);
    expect(find.byKey(const Key('sessionFileManager')), findsOneWidget);
  });

  testWidgets('会话没连上时「文件」是灰的：没有远端可搬文件', (WidgetTester tester) async {
    await pumpSessionShellPage(
      tester,
      session: sessionSummaryForTests(running: false),
      enterCapture: false,
      fileManagerFactory: fakeFileManagerController,
    );

    expect(
      tester.widget<IconButton>(find.byKey(const Key('sessionFileManager'))).onPressed,
      isNull,
    );
  });
}
