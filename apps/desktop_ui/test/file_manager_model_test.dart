// 文件管理器的三个纯逻辑：排序、多选、面包屑。
//
// 这三条都是「看起来对了但会错一格」的地方：目录混排进文件里、Shift 连选按模型下标
// 而不是屏幕顺序、Windows 盘根多切一段。widget 里测它们要摆一整个窗口，
// 放在纯函数上每条都能直接钉住。

import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/file_manager/file_breadcrumb.dart';
import 'package:nycdesk_desktop_ui/src/file_manager/file_entry.dart';
import 'package:nycdesk_desktop_ui/src/file_manager/file_selection.dart';
import 'package:nycdesk_desktop_ui/src/file_manager/file_sort.dart';
import 'package:nycdesk_desktop_ui/src/file_manager/file_source.dart';

import 'support/file_manager_fakes.dart';

List<String> namesOf(List<FileItem> items) =>
    items.map((FileItem item) => item.name).toList();

void main() {
  group('排序', () {
    final List<FileItem> items = <FileItem>[
      fileItem('b.txt', size: 300),
      dirItem('z_dir'),
      fileItem('a.txt', size: 100),
      dirItem('a_dir'),
      fileItem('c.txt', size: 200),
    ];

    test('目录恒在前，文件内部按名字升序', () {
      expect(
        namesOf(sortFileItems(items, const FileSort())),
        <String>['a_dir', 'z_dir', 'a.txt', 'b.txt', 'c.txt'],
      );
    });

    test('点同一列表头切升降，换一列从升序开始', () {
      const FileSort bySize = FileSort(key: FileSortKey.size);
      expect(bySize.toggled(FileSortKey.size).order, SortOrder.descending);
      expect(bySize.toggled(FileSortKey.size).toggled(FileSortKey.size).order,
          SortOrder.ascending);
      expect(bySize.toggled(FileSortKey.name).key, FileSortKey.name);
      expect(bySize.toggled(FileSortKey.name).order, SortOrder.ascending);
    });

    test('大小降序：目录仍在最上面，文件按字节倒排', () {
      final List<FileItem> sorted = sortFileItems(
        items,
        const FileSort(key: FileSortKey.size, order: SortOrder.descending),
      );
      expect(
        namesOf(sorted),
        <String>['a_dir', 'z_dir', 'b.txt', 'c.txt', 'a.txt'],
      );
    });

    test('名字降序只影响文件组内的顺序，目录组仍排在前面', () {
      final List<FileItem> sorted = sortFileItems(
        items,
        const FileSort(order: SortOrder.descending),
      );
      expect(sorted.first.isDirectory, isTrue);
      expect(namesOf(sorted).sublist(2), <String>['c.txt', 'b.txt', 'a.txt']);
    });

    test('目录大小显示 —（不是 0 B）', () {
      expect(dirItem('d').sizeLabel, '—');
      expect(fileItem('f', size: 0).sizeLabel, '0 B');
    });
  });

  group('多选', () {
    const List<String> order = <String>['a', 'b', 'c', 'd', 'e'];

    test('单击只选一个，锚点跟着走', () {
      final FileSelection selection =
          const FileSelection().tap(name: 'c', order: order);
      expect(selection.names, <String>{'c'});
      expect(selection.anchor, 'c');
      expect(selection.count, 1);
    });

    test('Ctrl 点第二个是追加，再点一次是取消', () {
      FileSelection selection = const FileSelection().tap(name: 'b', order: order);
      selection = selection.tap(name: 'd', order: order, ctrl: true);
      expect(selection.names, <String>{'b', 'd'});
      expect(selection.count, 2);
      selection = selection.tap(name: 'b', order: order, ctrl: true);
      expect(selection.names, <String>{'d'});
    });

    test('Shift 连选按屏幕顺序取区间（正反两个方向）', () {
      FileSelection selection = const FileSelection().tap(name: 'b', order: order);
      selection = selection.tap(name: 'd', order: order, shift: true);
      expect(selection.names, <String>{'b', 'c', 'd'});

      selection = const FileSelection().tap(name: 'e', order: order);
      selection = selection.tap(name: 'c', order: order, shift: true);
      expect(selection.names, <String>{'c', 'd', 'e'});
    });

    test('锚点已经不在当前页时，Shift 退回单选而不是猜一段区间', () {
      FileSelection selection = const FileSelection().tap(name: 'b', order: order);
      selection = selection.tap(
        name: 'd',
        order: const <String>['x', 'y', 'd'],
        shift: true,
      );
      expect(selection.names, <String>{'d'});
    });

    test('表头全选 / 刷新后剔除已经消失的名字', () {
      final FileSelection selection = const FileSelection().selectAll(order);
      expect(selection.count, 5);
      final FileSelection retained =
          selection.retained(const <String>['a', 'c', 'zzz']);
      expect(retained.names, <String>{'a', 'c'});
    });
  });

  group('面包屑', () {
    test('被控端：根 + 逐段相对路径，绝不出现 ..', () {
      final List<BreadcrumbSegment> root =
          breadcrumbSegments(FileSide.remote, '.');
      expect(root.map((BreadcrumbSegment s) => s.label), <String>['根']);

      final List<BreadcrumbSegment> segments =
          breadcrumbSegments(FileSide.remote, 'docs/2026');
      expect(
        segments.map((BreadcrumbSegment s) => s.label),
        <String>['根', 'docs', '2026'],
      );
      expect(
        segments.map((BreadcrumbSegment s) => s.path),
        <String>['.', 'docs', 'docs/2026'],
      );
      expect(segments.any((BreadcrumbSegment s) => s.label == '..'), isFalse);
    });

    test('本机 Windows：盘符一段，每一段点回去是它的前缀', () {
      final List<BreadcrumbSegment> segments =
          breadcrumbSegments(FileSide.local, r'C:\Users\me\Docs');
      expect(
        segments.map((BreadcrumbSegment s) => s.label),
        <String>['C:', 'Users', 'me', 'Docs'],
      );
      expect(segments.first.path, r'C:\');
      expect(segments.last.path, r'C:\Users\me\Docs');
    });

    test('本机 POSIX：从 / 开始逐段', () {
      final List<BreadcrumbSegment> segments =
          breadcrumbSegments(FileSide.local, '/home/me');
      expect(
        segments.map((BreadcrumbSegment s) => s.label),
        <String>['/', 'home', 'me'],
      );
      expect(segments.first.path, '/');
    });
  });
}
