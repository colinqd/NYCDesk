// 文件管理写操作的 Dart FFI 绑定（schema_rev 31，NYCD-264）。
//
// 为什么这里不做"把应答拆成几个字段"的类：消息的字段表在 protocol.toml，生成 codec 已经
// 有一份。这一层只负责**把 JSON 原样交出去**并把类型换成生成物 —— 再抄一份字段表，
// 下一版加字段时就会有一条路径悄悄丢掉它。
//
// 事件顺序与线上一致：先 file_list 应答，才轮到下一次请求；复制是 start → progress* → done，
// 用 copy_id 认领。原生侧队列在会话线程，UI 只在这里读快照。

import 'dart:convert';
import 'dart:ffi';

import 'package:ffi/ffi.dart';

import '../../protocol/gen/messages_gen.dart';

/// 原生事件类型（与 `nycdesk_ffi.h` 的 `NYCDESK_FILE_OP_*` 一一对应）。
enum FileOpKind {
  list,
  mkdir,
  delete,
  move,
  rename,
  stat,
  copyStart,
  copyProgress,
  copyDone,
}

FileOpKind? fileOpKindOf(int value) {
  if (value < 0 || value >= FileOpKind.values.length) {
    return null;
  }
  return FileOpKind.values[value];
}

/// 复制冲突策略（零值 = 绝不覆盖）。
enum FileConflictPolicy { fail, overwrite, skip, rename }

/// 一条文件管理事件：类型 + 生成 codec 解出来的消息对象。
class FfiFileOpEvent {
  const FfiFileOpEvent(this.kind, this.message);

  final FileOpKind kind;
  final Object message;
}

typedef _InstanceCharCharInt32Native = Int32 Function(
    Pointer<Void>, Pointer<Utf8>, Pointer<Utf8>);
typedef _InstanceCharCharInt32Dart = int Function(
    Pointer<Void>, Pointer<Utf8>, Pointer<Utf8>);

typedef _InstanceCharInt32Int32Native = Int32 Function(
    Pointer<Void>, Pointer<Utf8>, Int32);
typedef _InstanceCharInt32Int32Dart = int Function(
    Pointer<Void>, Pointer<Utf8>, int);

typedef _InstanceCharCharCharInt32Native = Int32 Function(
    Pointer<Void>, Pointer<Utf8>, Pointer<Utf8>);
typedef _InstanceCharCharCharInt32Dart = int Function(
    Pointer<Void>, Pointer<Utf8>, Pointer<Utf8>);

typedef _StatNative = Int32 Function(
    Pointer<Void>, Pointer<Pointer<Utf8>>, Uint32);
typedef _StatDart = int Function(Pointer<Void>, Pointer<Pointer<Utf8>>, int);

typedef _CopyNative = Int32 Function(
    Pointer<Void>, Pointer<Utf8>, Pointer<Pointer<Utf8>>, Uint32, Pointer<Utf8>,
    Int32, Int32);
typedef _CopyDart = int Function(Pointer<Void>, Pointer<Utf8>,
    Pointer<Pointer<Utf8>>, int, Pointer<Utf8>, int, int);

typedef _InstanceInt32Native = Int32 Function(Pointer<Void>);
typedef _InstanceInt32Dart = int Function(Pointer<Void>);

typedef _InstanceStringNative = Pointer<Utf8> Function(Pointer<Void>);
typedef _InstanceStringDart = Pointer<Utf8> Function(Pointer<Void>);

/// `nycdesk_ffi.h` 文件管理函数的逐条绑定。
///
/// 构造时逐符号查找；缺符号（旧 DLL）就是 [supported] == false，而不是运行期崩溃。
class FfiFileManager {
  FfiFileManager(DynamicLibrary library) {
    try {
      _available = library.lookupFunction<_InstanceInt32Native, _InstanceInt32Dart>(
          'nycdesk_file_available');
      _list = library.lookupFunction<_InstanceCharCharInt32Native,
          _InstanceCharCharInt32Dart>('nycdesk_file_list');
      _mkdir = library.lookupFunction<_InstanceCharInt32Int32Native,
          _InstanceCharInt32Int32Dart>('nycdesk_file_mkdir');
      _delete = library.lookupFunction<_InstanceCharInt32Int32Native,
          _InstanceCharInt32Int32Dart>('nycdesk_file_delete');
      _move = library.lookupFunction<_InstanceCharCharCharInt32Native,
          _InstanceCharCharCharInt32Dart>('nycdesk_file_move');
      _rename = library.lookupFunction<_InstanceCharCharCharInt32Native,
          _InstanceCharCharCharInt32Dart>('nycdesk_file_rename');
      _stat = library.lookupFunction<_StatNative, _StatDart>('nycdesk_file_stat');
      _copy = library.lookupFunction<_CopyNative, _CopyDart>('nycdesk_file_copy');
      _kind = library.lookupFunction<_InstanceInt32Native, _InstanceInt32Dart>(
          'nycdesk_file_op_kind');
      _json = library.lookupFunction<_InstanceStringNative, _InstanceStringDart>(
          'nycdesk_file_op_json');
    } on ArgumentError {
      _available = null;
    }
  }

  _InstanceInt32Dart? _available;
  _InstanceCharCharInt32Dart? _list;
  _InstanceCharInt32Int32Dart? _mkdir;
  _InstanceCharInt32Int32Dart? _delete;
  _InstanceCharCharCharInt32Dart? _move;
  _InstanceCharCharCharInt32Dart? _rename;
  _StatDart? _stat;
  _CopyDart? _copy;
  _InstanceInt32Dart? _kind;
  _InstanceStringDart? _json;

  bool get supported =>
      _available != null && _list != null && _mkdir != null && _delete != null;

  bool available(Pointer<Void> instance) =>
      _available != null && _available!(instance) != 0;

  int list(Pointer<Void> instance, String path, {String pageToken = ''}) {
    if (_list == null) {
      return -2;
    }
    final Pointer<Utf8> nativePath = path.toNativeUtf8();
    final Pointer<Utf8> nativeToken = pageToken.toNativeUtf8();
    try {
      return _list!(instance, nativePath, nativeToken);
    } finally {
      malloc.free(nativePath);
      malloc.free(nativeToken);
    }
  }

  int mkdir(Pointer<Void> instance, String path, {bool parents = false}) {
    if (_mkdir == null) {
      return -2;
    }
    final Pointer<Utf8> nativePath = path.toNativeUtf8();
    try {
      return _mkdir!(instance, nativePath, parents ? 1 : 0);
    } finally {
      malloc.free(nativePath);
    }
  }

  int delete(Pointer<Void> instance, String path, {bool recursive = false}) {
    if (_delete == null) {
      return -2;
    }
    final Pointer<Utf8> nativePath = path.toNativeUtf8();
    try {
      return _delete!(instance, nativePath, recursive ? 1 : 0);
    } finally {
      malloc.free(nativePath);
    }
  }

  int move(Pointer<Void> instance, String from, String to) {
    if (_move == null) {
      return -2;
    }
    final Pointer<Utf8> nativeFrom = from.toNativeUtf8();
    final Pointer<Utf8> nativeTo = to.toNativeUtf8();
    try {
      return _move!(instance, nativeFrom, nativeTo);
    } finally {
      malloc.free(nativeFrom);
      malloc.free(nativeTo);
    }
  }

  int rename(Pointer<Void> instance, String path, String name) {
    if (_rename == null) {
      return -2;
    }
    final Pointer<Utf8> nativePath = path.toNativeUtf8();
    final Pointer<Utf8> nativeName = name.toNativeUtf8();
    try {
      return _rename!(instance, nativePath, nativeName);
    } finally {
      malloc.free(nativePath);
      malloc.free(nativeName);
    }
  }

  int stat(Pointer<Void> instance, List<String> paths) {
    if (_stat == null) {
      return -2;
    }
    final Pointer<Pointer<Utf8>> array =
        malloc<Pointer<Utf8>>(paths.isEmpty ? 1 : paths.length);
    try {
      for (int index = 0; index < paths.length; index++) {
        array[index] = paths[index].toNativeUtf8();
      }
      try {
        return _stat!(instance, array, paths.length);
      } finally {
        for (int index = 0; index < paths.length; index++) {
          malloc.free(array[index]);
        }
      }
    } finally {
      malloc.free(array);
    }
  }

  int copy(
    Pointer<Void> instance,
    String copyId,
    List<String> sources,
    String destDir, {
    bool recursive = false,
    FileConflictPolicy conflict = FileConflictPolicy.fail,
  }) {
    if (_copy == null) {
      return -2;
    }
    final Pointer<Utf8> nativeId = copyId.toNativeUtf8();
    final Pointer<Utf8> nativeDest = destDir.toNativeUtf8();
    final Pointer<Pointer<Utf8>> array =
        malloc<Pointer<Utf8>>(sources.isEmpty ? 1 : sources.length);
    try {
      for (int index = 0; index < sources.length; index++) {
        array[index] = sources[index].toNativeUtf8();
      }
      try {
        return _copy!(instance, nativeId, array, sources.length, nativeDest,
            recursive ? 1 : 0, conflict.index);
      } finally {
        for (int index = 0; index < sources.length; index++) {
          malloc.free(array[index]);
        }
      }
    } finally {
      malloc.free(nativeId);
      malloc.free(nativeDest);
      malloc.free(array);
    }
  }

  /// 读最近一条事件；没有事件时返回 null。消息 JSON 解失败也返回 null（旧 DLL 的
  /// 字段表若不兼容，界面应当显示"通道不可用"，而不是把一条残消息当成功）。
  FfiFileOpEvent? pollEvent(Pointer<Void> instance) {
    if (_kind == null || _json == null) {
      return null;
    }
    final int rawKind = _kind!(instance);
    final FileOpKind? kind = fileOpKindOf(rawKind);
    if (kind == null) {
      return null;
    }
    final String text = _json!(instance).toDartString();
    if (text.isEmpty) {
      return null;
    }
    try {
      final Map<String, dynamic> json =
          jsonDecode(text) as Map<String, dynamic>;
      return FfiFileOpEvent(kind, decodeFileOpMessage(kind, json));
    } catch (_) {
      return null;
    }
  }
}

/// 把 wire JSON 映射到生成物。新增消息时这里必须加一条 —— 漏了会在编译期报
/// "没有默认分支"（switch 覆盖 enum），而不是运行期静默返回空。
Object decodeFileOpMessage(FileOpKind kind, Map<String, dynamic> json) {
  switch (kind) {
    case FileOpKind.list:
      return FileList.fromJson(json);
    case FileOpKind.mkdir:
      return FileMkdir.fromJson(json);
    case FileOpKind.delete:
      return FileDelete.fromJson(json);
    case FileOpKind.move:
      return FileMove.fromJson(json);
    case FileOpKind.rename:
      return FileRename.fromJson(json);
    case FileOpKind.stat:
      return FileStat.fromJson(json);
    case FileOpKind.copyStart:
      return FileCopyStart.fromJson(json);
    case FileOpKind.copyProgress:
      return FileCopyProgress.fromJson(json);
    case FileOpKind.copyDone:
      return FileCopyDone.fromJson(json);
  }
}

/// 原生事件 kind：文件管理（`nycdesk_ffi.h` 的 `NYCDESK_EVENT_FILE_OP`）。
const int nycdeskEventFileOp = 15;

/// 一个已挂上会话实例的文件管理通道：把 [FfiFileManager] 的「传 instance」抹平成方法调用，
/// 并把事件流一并交给调用方。
///
/// 为什么要这一层：会话页只认识「通道」这件事，不该知道 DLL 指针怎么来的；
/// 测试里换成假通道，`FfiRemoteFiles` 的行为（请求/应答关联、超时、copy_id 认领）
/// 就能在 JVM/Dart 侧测完，不需要真 DLL。
/// 文件管理通道的接口。生产实现是 [FileManagerChannel]（真 DLL），测试用假通道
/// —— `FfiRemoteFiles` 的请求/应答关联、超时、copy_id 认领都是纯逻辑，不该靠真库才测得到。
abstract class FileOpsChannel {
  bool get available;

  Stream<FfiFileOpEvent> get events;

  int list(String path, {String pageToken = ''});

  int mkdir(String path, {bool parents = false});

  int delete(String path, {bool recursive = false});

  int move(String from, String to);

  int rename(String path, String name);

  int stat(List<String> paths);

  int copy(
    String copyId,
    List<String> sources,
    String destDir, {
    bool recursive = false,
    FileConflictPolicy conflict = FileConflictPolicy.fail,
  });
}

class FileManagerChannel implements FileOpsChannel {
  const FileManagerChannel({
    required this.manager,
    required this.instance,
    required this.events,
  });

  final FfiFileManager manager;
  final Pointer<Void> instance;
  @override
  final Stream<FfiFileOpEvent> events;

  bool get supported => manager.supported;

  /// 会话这一刻能不能发文件管理请求（没有常驻会话 = false）。
  @override
  bool get available => manager.available(instance);

  @override
  int list(String path, {String pageToken = ''}) =>
      manager.list(instance, path, pageToken: pageToken);

  @override
  int mkdir(String path, {bool parents = false}) =>
      manager.mkdir(instance, path, parents: parents);

  @override
  int delete(String path, {bool recursive = false}) =>
      manager.delete(instance, path, recursive: recursive);

  @override
  int move(String from, String to) => manager.move(instance, from, to);

  @override
  int rename(String path, String name) => manager.rename(instance, path, name);

  @override
  int stat(List<String> paths) => manager.stat(instance, paths);

  @override
  int copy(
    String copyId,
    List<String> sources,
    String destDir, {
    bool recursive = false,
    FileConflictPolicy conflict = FileConflictPolicy.fail,
  }) =>
      manager.copy(instance, copyId, sources, destDir,
          recursive: recursive, conflict: conflict);
}
