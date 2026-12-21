// 剪贴板网关的共享假实现（widget 测试用）。
//
// 抽到 support 里而不是每个测试文件各贴一份：这些用例的 setup 本来就一样，
// 复制三次之后 dup 门禁的余量会被逐批吃掉（CREW.md 的 2026-12-01 条）。
//
// 形状与真实链路一致：状态从一条流上来（`Stream<RemoteClipboard>`），
// fetch/apply/push 是同步的 bool（原生侧只入队，真正的网络动作在会话线程）。

import 'dart:async';

import 'package:nycdesk_desktop_ui/src/clipboard/clipboard.dart';

class FakeClipboardGateway implements ClipboardGateway {
  FakeClipboardGateway({
    this.available = true,
    this.localAvailable = true,
    RemoteClipboard initial = const RemoteClipboard(),
  }) : _remote = initial;

  @override
  bool available;

  @override
  bool localAvailable;

  final StreamController<RemoteClipboard> remoteCtl =
      StreamController<RemoteClipboard>.broadcast();

  /// 记下用户点了什么，才能断言"点了真的交给了网关"。
  final List<ClipboardFormat> fetched = <ClipboardFormat>[];
  int applied = 0;
  int pushed = 0;

  /// 下一次 fetch/apply/push 的返回值；false = 原生没接单。
  bool fetchResult = true;
  bool applyResult = true;
  bool pushResult = true;

  RemoteClipboard _remote;

  @override
  RemoteClipboard get remote => _remote;

  @override
  Stream<RemoteClipboard> get remoteChanges => remoteCtl.stream;

  @override
  bool fetch(ClipboardFormat format) {
    fetched.add(format);
    return fetchResult;
  }

  @override
  bool apply() {
    applied += 1;
    return applyResult;
  }

  @override
  bool push() {
    pushed += 1;
    return pushResult;
  }

  /// 模拟原生推来一份新状态。
  void emit(RemoteClipboard snapshot) {
    _remote = snapshot;
    remoteCtl.add(snapshot);
  }

  Future<void> dispose() async {
    await remoteCtl.close();
  }
}
