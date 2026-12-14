// 本机侧动作直接落在磁盘上（dart:io），所以这条用例用**真**临时目录跑：
// 这里要验证的正是「真的建出来了 / 真的删掉了 / 重名真的被拒绝」，用假文件系统测不到。
//
// 临时目录带 `nycdesk-fm-test-` 前缀并在 tearDown 里删掉：测试不在用户机器上留状态，
// 失败路径也要删（tearDown 无条件执行）。

import 'dart:io';

import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/file_manager/file_ops.dart';
import 'package:nycdesk_desktop_ui/src/file_manager/local_file_ops.dart';

void main() {
  late Directory root;
  const LocalFileSideOps ops = LocalFileSideOps();

  setUp(() {
    root = Directory.systemTemp.createTempSync('nycdesk-fm-test-');
  });

  tearDown(() {
    if (root.existsSync()) {
      root.deleteSync(recursive: true);
    }
  });

  test('新建文件夹：建出来在磁盘上；重名给一句人话', () async {
    await ops.makeDirectory(directory: root.path, name: 'docs');
    expect(Directory('${root.path}${Platform.pathSeparator}docs').existsSync(), isTrue);

    await expectLater(
      ops.makeDirectory(directory: root.path, name: 'docs'),
      throwsA(isA<FileOpError>()
          .having((FileOpError e) => e.message, 'message', '这个名字已经存在')),
    );
    await expectLater(
      ops.makeDirectory(directory: root.path, name: '   '),
      throwsA(isA<FileOpError>()),
    );
  });

  test('重命名文件与目录；带路径分隔符的名字被拒（那是搬家的语法）', () async {
    final File file = File('${root.path}${Platform.pathSeparator}a.txt')
      ..writeAsStringSync('x');
    final Directory directory = Directory('${root.path}${Platform.pathSeparator}old_dir')
      ..createSync();

    await ops.rename(path: file.path, newName: 'b.txt');
    expect(file.existsSync(), isFalse);
    expect(File('${root.path}${Platform.pathSeparator}b.txt').existsSync(), isTrue);

    await ops.rename(path: directory.path, newName: 'new_dir');
    expect(Directory('${root.path}${Platform.pathSeparator}new_dir').existsSync(), isTrue);

    await expectLater(
      ops.rename(path: '${root.path}${Platform.pathSeparator}b.txt', newName: 'sub/b.txt'),
      throwsA(isA<FileOpError>()),
    );
  });

  test('删除：文件直接删；目录整棵删（界面已经在确认框里说清了这一点）', () async {
    final File file = File('${root.path}${Platform.pathSeparator}a.txt')
      ..writeAsStringSync('x');
    final Directory directory = Directory(
      '${root.path}${Platform.pathSeparator}tree${Platform.pathSeparator}inner',
    )..createSync(recursive: true);
    File('${directory.path}${Platform.pathSeparator}c.txt').writeAsStringSync('deep');

    await ops.remove(path: file.path, isDirectory: false);
    expect(file.existsSync(), isFalse);

    await ops.remove(path: '${root.path}${Platform.pathSeparator}tree', isDirectory: true);
    expect(Directory('${root.path}${Platform.pathSeparator}tree').existsSync(), isFalse);

    await expectLater(
      ops.remove(path: file.path, isDirectory: false),
      throwsA(isA<FileOpError>()
          .having((FileOpError e) => e.message, 'message', contains('已不存在'))),
    );
  });

  test('exists 区分「文件 / 目录 / 没有」三种情况', () async {
    File('${root.path}${Platform.pathSeparator}f.txt').writeAsStringSync('x');
    Directory('${root.path}${Platform.pathSeparator}d').createSync();

    expect(await ops.exists(root.path, 'f.txt'), isTrue);
    expect(await ops.exists(root.path, 'd'), isTrue);
    expect(await ops.exists(root.path, 'nope'), isFalse);
  });

  test('本机侧不承担跨机复制：真被调用到就是接线错了', () {
    expect(
      () => ops.receive(
        localPath: 'a',
        isDirectory: false,
        directory: 'b',
        name: 'a',
        policy: ConflictPolicy.skip,
        onBytes: (int done, int total) {},
        cancelled: () => false,
      ),
      throwsA(isA<UnsupportedError>()),
    );
  });
}
