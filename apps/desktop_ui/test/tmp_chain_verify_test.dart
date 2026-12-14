// 临时真链路验收（不提交）：真宿主 + 真 DLL + 真磁盘。
import 'dart:async';
import 'dart:io';

import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/native/desktop_native.dart';
import 'package:nycdesk_desktop_ui/src/file_manager/file_ops.dart';
import 'package:nycdesk_desktop_ui/src/file_manager/remote_files_ffi.dart';

const String root = 'C:/Users/DHL/.capy/work/fm-chain/root';
const String dll = 'C:/Users/DHL/.capy/worktrees/jam_01M9S1JVZ0ESS7XACS83N19QYA/nycdesk/build/win_media/nycdesk_ffi.dll';

void main() {
  test('真宿主：列目录 / 新建 / 改名 / 删除 / 远端内复制都真的落盘', () async {
    final FfiDesktopNative native = FfiDesktopNative.open(dll);
    final Completer<bool> connected = Completer<bool>();
    final StreamSubscription<DesktopSessionEvent> sub =
        native.sessionEvents.listen((DesktopSessionEvent event) {
      if (event.running && !connected.isCompleted) {
        connected.complete(true);
      }
    });
    final int rc = native.connectPersistentTls(
      host: '127.0.0.1',
      port: 7861,
      code: '123456',
    );
    expect(rc, 0, reason: 'connectPersistentTls 入队失败：$rc');
    await connected.future.timeout(const Duration(seconds: 20));

    final channel = native.fileManagerChannel!;
    expect(channel.supported, isTrue);
    expect(channel.available, isTrue, reason: '会话挂上之后文件通道应当可用');

    final FfiRemoteFiles files = FfiRemoteFiles(channel);
    final listing = await files.list('.');
    // ignore: avoid_print
    print('CHAIN list root=${listing.rootLabel} items=${listing.items.map((i) => "${i.name}${i.isDirectory ? "/" : ""}").join(",")}');
    expect(listing.items.map((i) => i.name), containsAll(<String>['a.txt', 'docs']));

    await files.ops.makeDirectory(directory: '.', name: 'newdir');
    // ignore: avoid_print
    print('CHAIN mkdir exists=${Directory("$root/newdir").existsSync()}');

    await files.ops.rename(path: 'a.txt', newName: 'b.txt');
    // ignore: avoid_print
    print('CHAIN rename b.txt=${File("$root/b.txt").existsSync()} a.txt=${File("$root/a.txt").existsSync()}');

    final bool exists = await files.ops.exists('.', 'b.txt');
    // ignore: avoid_print
    print('CHAIN stat b.txt exists=$exists');
    expect(exists, isTrue);

    final sub2 = channel.events.listen((e) {
      // ignore: avoid_print
      print('CHAIN evt kind=${e.kind.name} msg=${e.message}');
    });
    await files.copyWithin(<String>['b.txt'], 'newdir', recursive: false);
    await sub2.cancel();
    // ignore: avoid_print
    print('CHAIN copy newdir/b.txt=${File("$root/newdir/b.txt").existsSync()}');

    await files.remove('docs', recursive: true);
    // ignore: avoid_print
    print('CHAIN delete docs exists=${Directory("$root/docs").existsSync()}');
    expect(Directory('$root/docs').existsSync(), isFalse);

    files.dispose();
    // ignore: avoid_print
    print('CHAIN disposed');
    native.disconnect();
    // ignore: avoid_print
    print('CHAIN disconnected');
    await sub.cancel();
    // ignore: avoid_print
    print('CHAIN sub cancelled');
  }, timeout: const Timeout(Duration(minutes: 2)));
}
