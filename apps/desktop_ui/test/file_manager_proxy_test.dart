// 主窗口 ⇄ 文件管理窗口那条代理通道的链路用例。
//
// 为什么必须有：窗口换成第二个 Flutter 引擎之后，被控端的每一次列目录/改名/删除
// 都要跨一次引擎边界。跨引擎**不抛异常**、只回一个信封 —— 所以「链路通不通」和
// 「错误消息对不对」是两件事，必须分别断言。夹具全在内存里（fake FFI 的替身：
// FakeFileSource / FakeSideOps），不连真宿主、不需要会话。
//
// 传输层在这里模拟成 jsonEncode/jsonDecode 一圈：真通道也是先把信封编码成
// StandardMessageCodec 的数据再过引擎，**只测 Dart 对象直传会漏掉字段名与类型**
// （例如把 int 写成 double，或者少写一个键），而那正是跨引擎丢数据的常见形态。

import 'dart:async';
import 'dart:convert';

import 'package:flutter/services.dart' show MethodCall, MethodChannel;
import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/file_manager_main.dart';
import 'package:nycdesk_desktop_ui/src/file_manager/file_entry.dart';
import 'package:nycdesk_desktop_ui/src/file_manager/file_manager_binding.dart';
import 'package:nycdesk_desktop_ui/src/file_manager/file_ops.dart';
import 'package:nycdesk_desktop_ui/src/file_manager/file_proxy.dart';
import 'package:nycdesk_desktop_ui/src/file_manager/file_source.dart';

import 'support/file_manager_fakes.dart';

/// 一份被控端通道的最小实现（读面 + 动作面）。
class _Binding implements RemoteFilesBinding {
  _Binding(this.source, this.ops);

  @override
  final FileSource source;

  @override
  final FileSideOps ops;
}

class _DeniedRenameOps extends FakeSideOps {
  _DeniedRenameOps() : super(side: FileSide.remote);

  @override
  Future<void> rename({required String path, required String newName}) async =>
      throw const FileOpError(
        '被控端只允许访问它自己的用户目录，当前路径在外面 —— 用「上一级」回到根目录再试',
        code: 'FILE_ACCESS_DENIED',
      );
}

/// 主窗口、子窗口两端接在一起，中间过一圈 JSON。
///
/// 返回的 [ProxiedRemoteFiles] 就是**子窗口里真正会用的那个对象**；唯一的区别是
/// 真实的 `invoke` 走 `WindowMethodChannel`，这里走一个函数。
class _ProxyPair {
  _ProxyPair(RemoteFilesBinding? binding) {
    _host = FileProxyHost(
      binding: () => binding,
      sendProgress: (int windowId, String method, Object? arguments) {
        if (method == kFileProxyTransferProgress) {
          client.handleTransferProgress(arguments);
        }
      },
    );
    client = ProxiedRemoteFiles(
      (String method, Object? arguments) async {
        final Object? envelope = await _host.handle(MethodCall(method, arguments));
        return envelope == null ? null : jsonDecode(jsonEncode(envelope));
      },
      listTimeout: const Duration(milliseconds: 200),
      actionTimeout: const Duration(milliseconds: 200),
    );
  }

  late final FileProxyHost _host;
  late final ProxiedRemoteFiles client;
}

void main() {
  test('可用性：主窗口这一侧通道在，子窗口看到 available=true', () async {
    final _ProxyPair pair = _ProxyPair(_Binding(
      FakeFileSource(side: FileSide.remote, displayName: '被控端'),
      FakeSideOps(side: FileSide.remote),
    ));
    await pair.client.refresh();
    expect(pair.client.available, isTrue);
    expect(pair.client.source.available, isTrue);
    expect(pair.client.source.unavailableReason, isNull);
  });

  test('没有会话：列目录给一句能指导下一步的话，按钮面同时变灰', () async {
    final _ProxyPair pair = _ProxyPair(null);
    await pair.client.refresh();
    expect(pair.client.available, isFalse);
    expect(pair.client.source.available, isFalse);
    await expectLater(
      pair.client.source.list('.'),
      throwsA(isA<FileOpError>().having(
        (FileOpError error) => error.message,
        'message',
        contains('没有可用的被控端会话'),
      )),
    );
  });

  test('列目录：路径/根标签/翻页令牌/每一行都跨过引擎边界还是原样', () async {
    final _ProxyPair pair = _ProxyPair(_Binding(
      FakeFileSource(
        side: FileSide.remote,
        displayName: '被控端',
        rootPathValue: r'C:\Users\colin',
        tree: <String, List<FileItem>>{
          '.': <FileItem>[
            dirItem('docs'),
            fileItem('report.txt', size: 2048),
          ],
        },
      ),
      FakeSideOps(side: FileSide.remote),
    ));
    final FileListing listing = await pair.client.source.list('.');
    expect(listing.path, '.');
    expect(listing.rootLabel, r'C:\Users\colin');
    expect(listing.items.map((FileItem item) => item.name).toList(), <String>['docs', 'report.txt']);
    expect(listing.items.first.isDirectory, isTrue);
    expect(listing.items.last.isDirectory, isFalse);
    expect(listing.items.last.sizeBytes, 2048, reason: 'int 不许在编码里退化成 double');
  });

  test('动作：改名/删除/新建都落在主窗口那一侧的同一份通道上', () async {
    final FakeSideOps ops = FakeSideOps(side: FileSide.remote);
    final _ProxyPair pair = _ProxyPair(_Binding(
      FakeFileSource(side: FileSide.remote, displayName: '被控端'),
      ops,
    ));
    await pair.client.ops.rename(path: 'a.txt', newName: 'b.txt');
    await pair.client.ops.remove(path: 'b.txt', isDirectory: false);
    await pair.client.ops.makeDirectory(directory: '.', name: '新目录');
    expect(ops.renames.single, (path: 'a.txt', newName: 'b.txt'));
    expect(ops.removed.single, 'b.txt');
    expect(ops.madeDirectories.single, '新目录');
  });

  test('exists：冲突询问读的是被控端此刻的事实，不是界面缓存', () async {
    final FakeSideOps ops = FakeSideOps(side: FileSide.remote);
    ops.existing.add('report.txt');
    final _ProxyPair pair = _ProxyPair(_Binding(
      FakeFileSource(side: FileSide.remote, displayName: '被控端'),
      ops,
    ));
    expect(await pair.client.ops.exists('.', 'report.txt'), isTrue);
    expect(await pair.client.ops.exists('.', 'other.txt'), isFalse);
  });

  test('被控端拒绝：协议码与那句人话一起回来（用户要知道下一步做什么）', () async {
    final _ProxyPair pair = _ProxyPair(_Binding(
      FakeFileSource(side: FileSide.remote, displayName: '被控端'),
      _DeniedRenameOps(),
    ));
    await pair.client.refresh();
    await expectLater(
      pair.client.ops.rename(path: 'x.txt', newName: 'y.txt'),
      throwsA(isA<FileOpError>()
          .having((FileOpError error) => error.code, 'code', 'FILE_ACCESS_DENIED')
          .having((FileOpError error) => error.message, 'message', contains('回到根目录'))),
    );
    expect(pair.client.available, isTrue, reason: '普通权限拒绝不代表窗口 IPC 或会话断开');
  });

  test('列目录失败：原因原样过桥，不许变成「意外的应答」', () async {
    final _ProxyPair pair = _ProxyPair(_Binding(
      FakeFileSource(
        side: FileSide.remote,
        displayName: '被控端',
        unavailableReasonValue: '被控端没有开启文件通道：去被控端页确认「允许文件传输」',
      ),
      FakeSideOps(side: FileSide.remote),
    ));
    await pair.client.refresh();
    expect(pair.client.available, isFalse, reason: '通道没开就是不可用，界面上按钮该灰');
    await expectLater(
      pair.client.source.list('.'),
      throwsA(isA<FileOpError>().having(
        (FileOpError error) => error.message,
        'message',
        contains('允许文件传输'),
      )),
    );
  });

  test('探活失败不许把开窗流程带崩：通道没热起来时按「不可用」处理', () async {
    // 真机现场（2026-12-15）：子窗口开窗第一跳就是探活，主窗口还没注册处理体时
    // 这一下会扔 MissingPluginException —— 扔出去就没人 runApp，窗口是一片白。
    final ProxiedRemoteFiles client = ProxiedRemoteFiles(
      (String method, Object? arguments) async => throw StateError('channel not ready'),
    );
    await client.refresh();
    expect(client.available, isFalse);
    expect(client.source.available, isFalse);
  });

  test('主窗口不应答：子窗口按超时报一句人话，而不是永远转圈', () async {
    final ProxiedRemoteFiles client = ProxiedRemoteFiles(
      (String method, Object? arguments) => Completer<Object?>().future,
      listTimeout: const Duration(milliseconds: 30),
    );
    await expectLater(
      client.source.list('.'),
      throwsA(isA<FileOpError>().having(
        (FileOpError error) => error.message,
        'message',
        contains('超时'),
      )),
    );
  });

  test('跨机复制不可用：主窗口说缺 v1.28 导出时，子窗口给同一句原因', () async {
    final FakeSideOps ops = FakeSideOps(side: FileSide.remote)..transferAvailable = false;
    final _ProxyPair pair = _ProxyPair(_Binding(
      FakeFileSource(side: FileSide.remote, displayName: '被控端'),
      ops,
    ));
    await pair.client.refresh();
    expect(pair.client.ops.transferAvailable, isFalse);
    expect(pair.client.ops.transferUnavailableReason, kRemoteTransferUnavailableReason);
    await expectLater(
      receiveToRemote(pair.client.ops, localPath: 'C:/tmp/a.txt', name: 'a.txt'),
      throwsFileOpError(kRemoteTransferUnavailableReason),
    );
  });

  test('跨机复制可用：主窗口执行 receive，真实字节进度按 transferId 推回子窗口', () async {
    final FakeSideOps ops = FakeSideOps(side: FileSide.remote);
    final _ProxyPair pair = _ProxyPair(_Binding(
      FakeFileSource(side: FileSide.remote, displayName: '被控端'),
      ops,
    ));
    await pair.client.refresh();
    expect(pair.client.ops.transferAvailable, isTrue);
    final List<String> progress = <String>[];
    await receiveToRemote(
      pair.client.ops,
      localPath: 'C:/tmp/report.txt',
      directory: 'docs',
      name: 'report.txt',
      policy: ConflictPolicy.overwrite,
      onBytes: (int done, int total) => progress.add('$done/$total'),
    );
    expect(ops.received.single, (from: 'C:/tmp/report.txt', name: 'report.txt'));
    expect(progress, <String>['0/100', '100/100']);
  });

  test('跨机复制取消：子窗口发 transferCancel，主窗口执行侧停手并回 CANCELLED', () async {
    final FakeSideOps ops = FakeSideOps(side: FileSide.remote)
      ..holdAt = 1
      ..hold = Completer<void>();
    final _ProxyPair pair = _ProxyPair(_Binding(
      FakeFileSource(side: FileSide.remote, displayName: '被控端'),
      ops,
    ));
    await pair.client.refresh();
    bool cancelled = false;
    final Future<void> transfer = receiveToRemote(
      pair.client.ops,
      localPath: 'C:/tmp/big.bin',
      name: 'big.bin',
      cancelled: () => cancelled,
    );
    await Future<void>.delayed(const Duration(milliseconds: 40));
    cancelled = true;
    await Future<void>.delayed(const Duration(milliseconds: 60));
    ops.hold!.complete();
    await expectLater(transfer, throwsA(isA<FileOpCancelled>()));
    expect(ops.transferCalls, 1);
    expect(ops.received, isEmpty);
  });

  test('方法名是两边的契约：少一个分支的表现是「点下去没反应」，不是编译报错', () {
    expect(<String>{
      kFileProxyAvailable,
      kFileProxyList,
      kFileProxyExists,
      kFileProxyRemove,
      kFileProxyMakeDirectory,
      kFileProxyRename,
      kFileProxyTransferAvailable,
      kFileProxyTransfer,
      kFileProxyTransferCancel,
      kFileProxyTransferProgress,
      kFileProxyGeometry,
      kFileProxyClosed,
      kFileProxyFocus,
      kFileProxyCloseRequest,
    }, hasLength(14));
  });

  // 关文件管理窗口不能走 windowManager.destroy()：它调 PostQuitMessage(0)，而子引擎与
  // 主窗口共用主线程的消息循环 —— 实测关窗会把整个应用一起带走（0xc0000005）。
  // 判据是发到 window_manager 通道上的方法序列：先放开 preventClose，再 close。
  test('关文件管理窗口走 setPreventClose(false) + close，不发 destroy', () async {
    TestWidgetsFlutterBinding.ensureInitialized();
    final List<MethodCall> calls = <MethodCall>[];
    final TestDefaultBinaryMessenger messenger =
        TestDefaultBinaryMessengerBinding.instance.defaultBinaryMessenger;
    messenger.setMockMethodCallHandler(const MethodChannel('window_manager'),
        (MethodCall call) async {
      calls.add(call);
      return true;
    });
    addTearDown(() => messenger.setMockMethodCallHandler(const MethodChannel('window_manager'), null));

    await closeFileManagerWindow();

    expect(
      calls.map((MethodCall call) => call.method).toList(),
      <String>['setPreventClose', 'close'],
    );
    expect(calls.first.arguments, <String, Object?>{'isPreventClose': false});
    expect(calls.any((MethodCall call) => call.method == 'destroy'), isFalse);
  });
}
