// 主窗口 ↔ 文件管理窗口的代理通道。
//
// 为什么需要它：文件管理是**另一个 Flutter 引擎**里的界面（desktop_multi_window 的
// 子窗口），而文件通道（`FfiFileManager` 的实例指针 + 事件流）活在主引擎里 —— 一个
// DLL 实例、一份会话，不能两边各持有一个。所以子窗口问、主窗口答：
//
//   主窗口：`FileProxyHost.handle` 拿到子窗口的请求，调**已经在手上的**
//           `RemoteFilesBinding`（生产实现是 `FfiRemoteFiles`），把结果压成 JSON；
//   子窗口：`ProxiedRemoteFiles` 实现同一套 `RemoteFilesBinding` 接口，只是每个方法
//           都过一扇窗口方法通道。
//
// 为什么代理放在 `RemoteFilesBinding` 这一层，而不是更底下的 `FileOpsChannel`：
// `FileOpsChannel` 的方法是**同步返回入队码**（`int`），跨引擎的调用必然异步，
// 代理它就得把整个接口改成 `Future` 并波及所有实现与测试夹具。放在这一层，
// 界面、`FileManagerController`、`FfiRemoteFiles` 的请求/应答关联、超时、错误翻译
// 全部原地不动 —— 这是这次改造唯一不需要重写语义的切法。
//
// 代价（如实记）：`FfiRemoteFiles` 的**跨机复制**与 copy 进度事件这一版没有消费者
// （`FileSideOps.receive/send` 明确不可用，`channel.copy` 无调用方），所以代理表里
// 没有 copyStart/copyCancel，也不转发 `NYCDESK_EVENT_FILE_OP`。能力层接上
// file_get/file_put 之后，补齐的方法是往这张表加两条，不需要改结构。

import 'dart:async';

import 'package:flutter/foundation.dart';
import 'package:flutter/services.dart' show MethodCall;

import 'file_entry.dart';
import 'file_manager_binding.dart';
import 'file_ops.dart';
import 'file_source.dart';

/// 通道本身由插件提供（`desktop_multi_window` 0.2.0 的
/// `mixin.one/flutter_multi_window_channel`：主窗口调
/// `DesktopMultiWindow.invokeMethod(id, method, args)`、按窗口 id 投递；每个引擎用
/// `setMethodHandler` 收自己那一份）。所以**契约不是通道名，而是下面这些方法名**：
/// 两边各注册各的接收端，谁少一个分支，表现就是「点下去没有反应」而不是编译报错。
///
/// 主窗口 → 子窗口：抬起、关闭。
const String kFileProxyFocus = 'focus';
const String kFileProxyCloseRequest = 'windowClose';

/// 子窗口 → 主窗口：窗口自己报告的几何（用户拖动/缩放之后，以及第一次开窗）。
const String kFileProxyGeometry = 'geometry';

/// 子窗口 → 主窗口：窗口已经关了（主窗口据此丢掉窗口句柄，下次点击重新开）。
const String kFileProxyClosed = 'closed';

/// 子窗口 → 主窗口：报一次「远端这一侧能不能用」（开窗时 ping，之后失败也跟着翻）。
const String kFileProxyAvailable = 'available';

const String kFileProxyList = 'list';
const String kFileProxyExists = 'exists';
const String kFileProxyRemove = 'remove';
const String kFileProxyMakeDirectory = 'makeDirectory';
const String kFileProxyRename = 'rename';

/// 主窗口这一侧的代理：把子窗口的请求转给手边那份 [RemoteFilesBinding]。
///
/// [binding] 是**取值函数**而不是实例：会话可能在窗口开着的时候断开/重建，
/// 每次请求都重新取一次，才不会把窗口钉在一个已经死掉的通道上。
class FileProxyHost {
  FileProxyHost({required this.binding});

  final RemoteFilesBinding? Function() binding;

  /// 窗口方法通道的处理体。永远返回一个信封，**不抛**：
  /// 跨引擎抛异常只会在另一边变成一个 `PlatformException`，用户看到的是英文栈。
  Future<Object?> handle(MethodCall call) async {
    final RemoteFilesBinding? remote = binding();
    try {
      if (call.method == kFileProxyAvailable) {
        return _ok(remote?.source.available ?? false);
      }
      if (remote == null) {
        throw const FileOpError('没有可用的被控端会话：先连上会话再打开文件管理', code: 'SESSION_UNAVAILABLE');
      }
      if (!remote.source.available) {
        throw FileOpError(remote.source.unavailableReason ?? '被控端文件通道不可用', code: 'FILE_CHANNEL_UNAVAILABLE');
      }
      final Map<String, Object?> args = _argsOf(call.arguments);
      switch (call.method) {
        case kFileProxyList:
          final String path = _string(args['path'], '.');
          final String pageToken = _string(args['pageToken'], '');
          final FileListing listing = pageToken.isEmpty
              ? await remote.source.list(path)
              : await remote.source.listMore(path, pageToken);
          return _ok(_listingToJson(listing));
        case kFileProxyExists:
          return _ok(await remote.ops.exists(
            _string(args['directory'], '.'),
            _string(args['name'], ''),
          ));
        case kFileProxyRemove:
          await remote.ops.remove(
            path: _string(args['path'], '.'),
            isDirectory: args['isDirectory'] == true,
          );
          return _ok(null);
        case kFileProxyMakeDirectory:
          await remote.ops.makeDirectory(
            directory: _string(args['directory'], '.'),
            name: _string(args['name'], ''),
          );
          return _ok(null);
        case kFileProxyRename:
          await remote.ops.rename(
            path: _string(args['path'], '.'),
            newName: _string(args['name'], ''),
          );
          return _ok(null);
      }
      throw FileOpError('主窗口不认识这个请求（${call.method}）');
    } on FileOpError catch (error) {
      return _fail(error.message, code: error.code);
    } on Object catch (error) {
      // 磁盘异常（FileSystemException）与协议错误都在这里变成一句人话。
      return _fail(describeFileError(error));
    }
  }
}

/// 子窗口这一侧的实现：同一套 [RemoteFilesBinding] 接口，每个方法过一次窗口通道。
class ProxiedRemoteFiles implements RemoteFilesBinding {
  ProxiedRemoteFiles(
    this.invoke, {
    this.displayNameValue = '被控端',
    this.listTimeout = const Duration(seconds: 5),
    this.actionTimeout = const Duration(seconds: 30),
  }) {
    _source = ProxiedRemoteFileSource(this);
    _ops = ProxiedRemoteFileOps(this);
  }

  /// 往主窗口发一条请求。生产实现是 `WindowMethodChannel.invokeMethod`。
  final Future<Object?> Function(String method, Object? arguments) invoke;

  final String displayNameValue;

  /// 与 `FfiRemoteFiles` 同一套超时口径：跨引擎之后多了一跳，但用户等的还是同一件事。
  final Duration listTimeout;
  final Duration actionTimeout;

  /// 这一侧此刻能不能用。窗口入口先 ping 一次再建界面（[refresh]）；
  /// 之后每次动作失败会把它翻成 false —— 界面据此把按钮变灰，而不是给一个必然失败的入口。
  bool available = false;

  late final ProxiedRemoteFileSource _source;
  late final ProxiedRemoteFileOps _ops;

  @override
  FileSource get source => _source;

  @override
  FileSideOps get ops => _ops;

  /// 问一次主窗口「这一侧还能不能用」。
  ///
  /// 必须**不许抛**：这是开窗流程里的第一跳，通道还没热起来（或者主窗口正在退）时
  /// 抛出去会杀掉整个子窗口入口 —— 表现是「窗口开出来是一片白」，而不是「远端那一栏
  /// 写着连不上」。问不到就按不可用处理，界面自然会写原因。
  Future<void> refresh() async {
    final Object? value = await _call(
      kFileProxyAvailable,
      const <String, Object?>{},
      timeout: listTimeout,
      optional: true,
    );
    available = value == true;
  }

  /// 发一条请求并解信封。所有失败都变成 [FileOpError]，消息可直接上屏。
  /// [optional] = 这次只是「探一下」，失败不该把调用方带崩（结果按 null 处理）。
  Future<Object?> _call(
    String method,
    Map<String, Object?> arguments, {
    Duration? timeout,
    bool optional = false,
  }) async {
    Object? raw;
    try {
      raw = await invoke(method, arguments).timeout(timeout ?? actionTimeout);
    } on TimeoutException {
      available = false;
      if (optional) {
        return null;
      }
      throw const FileOpError('被控端没有回应（窗口通道超时）：刷新一下再试');
    } on Object catch (error) {
      available = false;
      if (optional) {
        return null;
      }
      throw FileOpError('文件管理窗口与主窗口的连接断了（$error）：关掉重开一次');
    }
    if (raw is! Map) {
      available = false;
      if (optional) {
        return null;
      }
      throw const FileOpError('主窗口回了意外的应答：刷新一下再看');
    }
    if (raw['ok'] == true) {
      return raw['value'];
    }
    final Object? rawCode = raw['code'];
    final String? code = rawCode is String && rawCode.isNotEmpty ? rawCode : null;
    // 普通业务拒绝（权限、重名、不存在、磁盘满）不代表 IPC 或会话断开。
    // 只有明确的会话/文件通道不可用状态才翻转 available。
    if (code == 'SESSION_UNAVAILABLE' ||
        code == 'FILE_CHANNEL_UNAVAILABLE' ||
        code == 'FILE_DENIED' ||
        code == 'IPC_UNAUTHORIZED') {
      available = false;
    }
    final String message = _string(raw['message'], '主窗口没有说明原因');
    if (optional) {
      return null;
    }
    throw FileOpError(message, code: code);
  }

  Future<FileListing> list(String path, {String pageToken = ''}) async {
    final Object? value = await _call(
      kFileProxyList,
      <String, Object?>{'path': path, 'pageToken': pageToken},
      timeout: listTimeout,
    );
    final FileListing listing = _listingFromJson(value, path);
    if (listing.rootLabel.isNotEmpty) {
      _source.rootLabelValue = listing.rootLabel;
    }
    return listing;
  }

  void dispose() {
    available = false;
  }
}

/// 被控端的读面：路径口径仍是 [RelativeRemoteSource]（`.` = 根，`/` 分隔）。
class ProxiedRemoteFileSource extends RelativeRemoteSource {
  ProxiedRemoteFileSource(this.files);

  final ProxiedRemoteFiles files;

  /// 被控端允许的根的绝对路径（只用于告诉用户「你在对方哪台机器的哪个目录」）。
  String rootLabelValue = '';

  String get rootLabel => rootLabelValue;

  @override
  String get displayName => files.displayNameValue;

  @override
  bool get available => files.available;

  @override
  String? get unavailableReason => available
      ? null
      : '被控端文件通道没有挂上：回到主窗口连上会话，再点一次「文件」';

  @override
  Future<FileListing> list(String path) => files.list(path);

  @override
  Future<FileListing> listMore(String path, String pageToken) =>
      files.list(path, pageToken: pageToken);
}

/// 被控端的动作面：删除 / 改名 / 新建目录都在被控端上做（不下载再上传）。
///
/// 跨机复制仍然不可用，理由与 `FfiRemoteFileOps` 一字不差（共用
/// [kRemoteTransferUnavailableReason]）：这不是「窗口代理还没接」，而是能力层这一版
/// 就没有这条通路。混着说会让用户以为多点一次就能成。
class ProxiedRemoteFileOps implements FileSideOps {
  ProxiedRemoteFileOps(this.files);

  final ProxiedRemoteFiles files;

  @override
  FileSide get side => FileSide.remote;

  @override
  bool get available => files.available;

  @override
  String? get unavailableReason =>
      available ? null : '被控端文件通道没有挂上：回到主窗口连上会话，再点一次「文件」';

  @override
  bool get transferAvailable => false;

  @override
  String? get transferUnavailableReason => kRemoteTransferUnavailableReason;

  @override
  Future<bool> exists(String directory, String name) async =>
      await files._call(
        kFileProxyExists,
        <String, Object?>{'directory': directory, 'name': name},
      ) ==
      true;

  @override
  Future<void> remove({required String path, required bool isDirectory}) => files._call(
        kFileProxyRemove,
        <String, Object?>{'path': path, 'isDirectory': isDirectory},
      );

  @override
  Future<void> makeDirectory({
    required String directory,
    required String name,
  }) =>
      files._call(
        kFileProxyMakeDirectory,
        <String, Object?>{'directory': directory, 'name': name},
      );

  @override
  Future<void> rename({required String path, required String newName}) => files._call(
        kFileProxyRename,
        <String, Object?>{'path': path, 'name': newName},
      );

  @override
  Future<void> receive({
    required String localPath,
    required bool isDirectory,
    required String directory,
    required String name,
    required ConflictPolicy policy,
    required ByteProgress onBytes,
    required CancelCheck cancelled,
  }) async =>
      throw FileOpError(kRemoteTransferUnavailableReason);

  @override
  Future<void> send({
    required String path,
    required bool isDirectory,
    required String localDirectory,
    required String name,
    required ConflictPolicy policy,
    required ByteProgress onBytes,
    required CancelCheck cancelled,
  }) async =>
      throw FileOpError(kRemoteTransferUnavailableReason);
}

Map<String, Object?> _ok(Object? value) => <String, Object?>{'ok': true, 'value': value};

Map<String, Object?> _fail(String message, {String? code}) => <String, Object?>{
      'ok': false,
      'message': message,
      if (code != null && code.isNotEmpty) 'code': code,
    };

Map<String, Object?> _argsOf(Object? arguments) => arguments is Map
    ? arguments.map<String, Object?>((Object? key, Object? value) =>
        MapEntry<String, Object?>('$key', value))
    : const <String, Object?>{};

String _string(Object? value, String fallback) => value is String ? value : fallback;

/// 列目录结果 → JSON。`FileItem` 的四个字段按短键发：这条通道的每一帧都要过引擎边界。
Map<String, Object?> _listingToJson(FileListing listing) => <String, Object?>{
      'path': listing.path,
      'rootLabel': listing.rootLabel,
      'nextPageToken': listing.nextPageToken,
      'items': <Object?>[
        for (final FileItem item in listing.items)
          <String, Object?>{
            'n': item.name,
            'd': item.isDirectory,
            's': item.sizeBytes,
          },
      ],
    };

/// JSON → 列目录结果。[fallbackPath] 用于主窗口没给规范化路径时（老版本）的回退。
FileListing _listingFromJson(Object? raw, String fallbackPath) {
  if (raw is! Map) {
    throw const FileOpError('主窗口回的目录内容看不懂：刷新一下再看');
  }
  final Object? items = raw['items'];
  return FileListing(
    path: _string(raw['path'], fallbackPath.isEmpty ? '.' : fallbackPath),
    rootLabel: _string(raw['rootLabel'], ''),
    nextPageToken: _string(raw['nextPageToken'], ''),
    items: <FileItem>[
      if (items is List)
        for (final Object? entry in items)
          if (entry is Map)
            FileItem(
              name: _string(entry['n'], ''),
              isDirectory: entry['d'] == true,
              sizeBytes: entry['s'] is int ? entry['s'] as int : 0,
            ),
    ],
  );
}

/// 只在调试/测试里用：把一次请求压成一行（排查「为什么子窗口拿不到数据」）。
@visibleForTesting
String debugProxyCall(MethodCall call) => '${call.method} ${call.arguments}';
