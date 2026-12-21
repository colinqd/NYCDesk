// 剪贴板（schema_rev 34，NYCD-328 阶段二）：界面层的模型与控制器。
//
// 延迟渲染在界面上的样子：对端复制了东西，本端**只**知道"有什么、多大"，
// 内容还在对端。用户点「粘贴到本机」才拉一次，拉完再写进本机剪贴板。
//
// 为什么界面必须把这两步分开显示：
//   * 用户点一下就把对端剪贴板覆盖到本机，等于"我只是想看看那是什么"变成了一次
//     不可撤销的覆盖（本机原来复制的东西没了）；
//   * 两步的失败原因不同 —— 拉失败是"对端内容变了"，写失败是"本机剪贴板被占用"，
//     合成一步之后界面只能说一句"粘贴失败"，而用户不知道该重试还是该关掉别的程序。
//
// 敏感内容（密码管理器标记）：本端**仍然**显示"远端有内容"，但按钮文案换成
// 「确认粘贴敏感内容」，且不提供"自动粘贴"。静默同步一份密码是本功能最坏的一种错法。

import 'dart:async';

import 'package:flutter/foundation.dart';

/// 协议里的剪贴板格式。`bit` 与 `nycdesk_ffi.h` 的 `NYCDESK_CLIPBOARD_FORMAT_*` 一致，
/// `wireIndex` 是原生 `nycdesk_clipboard_fetch` 要的**位号**（不是位掩码）。
///
/// 字段名不能叫 `index`：Dart 的 enum 自带 `index`，再声明一个同名成员是编译错误。
enum ClipboardFormat {
  text(0x1, 0, '文本'),
  png(0x2, 1, '图片'),
  dib(0x4, 2, '图片'),
  files(0x8, 3, '文件');

  const ClipboardFormat(this.bit, this.wireIndex, this.label);

  final int bit;
  final int wireIndex;
  final String label;
}

/// 对端剪贴板的一份快照（原生事实，未加工）。
@immutable
class RemoteClipboard {
  const RemoteClipboard({
    this.hasContent = false,
    this.seq = 0,
    this.formats = 0,
    this.hint = '',
    this.sensitive = false,
    this.pendingReady = false,
    this.assemblingTotal = 0,
    this.assemblingReceived = 0,
    this.detail = '',
  });

  /// 对端通知过（false = 对端没开剪贴板，或还没复制过东西）。
  final bool hasContent;
  final int seq;

  /// `ClipboardFormat.bit` 的位或。
  final int formats;

  /// 原生给的提示（"文本 1.2 KB" / "图片 1920x1080" / "3 个文件"）。
  final String hint;

  /// 源应用标记为敏感（密码管理器）。界面必须显式提示。
  final bool sensitive;

  /// 已经拉到内容，可以 apply。
  final bool pendingReady;

  final int assemblingTotal;
  final int assemblingReceived;

  /// 最近一次动作的结果/失败原因（不含内容）。
  final String detail;

  bool has(ClipboardFormat format) => (formats & format.bit) != 0;

  /// 正在收的那一份的进度（0 = 没有在收）。
  double get assemblingProgress =>
      assemblingTotal == 0 ? 0 : assemblingReceived / assemblingTotal;

  bool get assembling => assemblingTotal > 0 && assemblingReceived < assemblingTotal;

  /// 用户最可能想要的那一种格式：图片 > 文件 > 文本。
  ///
  /// 与原生 `ClipboardHint` 同一个优先级 —— 截图通常同时带一个文本格式（某些应用会
  /// 附带文件名），先给文本会贴出一串文件名而不是那张图。
  ClipboardFormat? get preferred {
    for (final ClipboardFormat format in <ClipboardFormat>[
      ClipboardFormat.png,
      ClipboardFormat.dib,
      ClipboardFormat.files,
      ClipboardFormat.text,
    ]) {
      if (has(format)) {
        return format;
      }
    }
    return null;
  }

  RemoteClipboard copyWith({
    bool? hasContent,
    int? seq,
    int? formats,
    String? hint,
    bool? sensitive,
    bool? pendingReady,
    int? assemblingTotal,
    int? assemblingReceived,
    String? detail,
  }) {
    return RemoteClipboard(
      hasContent: hasContent ?? this.hasContent,
      seq: seq ?? this.seq,
      formats: formats ?? this.formats,
      hint: hint ?? this.hint,
      sensitive: sensitive ?? this.sensitive,
      pendingReady: pendingReady ?? this.pendingReady,
      assemblingTotal: assemblingTotal ?? this.assemblingTotal,
      assemblingReceived: assemblingReceived ?? this.assemblingReceived,
      detail: detail ?? this.detail,
    );
  }
}

/// 原生侧提供剪贴板的最小面（真实现是 `FfiDesktopNative`）。
///
/// 抽成接口而不是直接吃 `FfiDesktopNative`：控制器要能用假通道单测，
/// 而真实现背后是 DLL + 会话线程，widget 测试里起不来。
abstract interface class ClipboardGateway {
  /// 剪贴板通道是否已挂载（常驻会话在跑）。false = 界面不显示这一区。
  bool get available;

  /// 本端剪贴板后端是否可用（Linux 本版为 false）。false = 只能看不能贴。
  bool get localAvailable;

  /// 对端剪贴板状态变化。
  Stream<RemoteClipboard> get remoteChanges;

  /// 当前快照（原生侧轮询得到的最新事实）。
  RemoteClipboard get remote;

  /// 拉对端某一版的内容。返回 false = 对端还没有内容（没有可要的版本）。
  bool fetch(ClipboardFormat format);

  /// 把拉到的内容写进本机剪贴板。返回 false = 还没拉到内容。
  bool apply();

  /// 把本端剪贴板推给对端。返回 false = 本端没有剪贴板后端。
  bool push();
}

/// 控制面板里的剪贴板区。
class ClipboardController extends ChangeNotifier {
  ClipboardController({required this.gateway}) {
    _remote = gateway.remote;
    _changes = gateway.remoteChanges.listen(_onRemote);
  }

  final ClipboardGateway gateway;

  late RemoteClipboard _remote;
  StreamSubscription<RemoteClipboard>? _changes;
  bool _disposed = false;

  RemoteClipboard get remote => _remote;
  bool get available => gateway.available;
  bool get localAvailable => gateway.localAvailable;

  /// 能不能点「粘贴到本机」：拉到了内容、本端有后端、且不是文件格式
  /// （文件要逐条 file_get 落盘，不走剪贴板）。
  bool get canApply =>
      _remote.pendingReady && gateway.localAvailable && _remote.preferred != ClipboardFormat.files;

  /// 能不能点「拉取」：对端有内容，且不是正在收。
  bool get canFetch => _remote.hasContent && !_remote.assembling;

  /// 按钮文案。敏感内容必须让用户看见"这是密码"再决定。
  String get applyLabel {
    if (_remote.sensitive) {
      return '确认粘贴敏感内容';
    }
    return '粘贴到本机';
  }

  /// 拉对端内容（用户点了「拉取」）。
  bool fetchRemote() {
    final ClipboardFormat? format = _remote.preferred;
    if (format == null || !gateway.available) {
      return false;
    }
    return gateway.fetch(format);
  }

  /// 写进本机剪贴板（用户点了「粘贴到本机」）。
  bool applyRemote() {
    if (!canApply) {
      return false;
    }
    return gateway.apply();
  }

  /// 把本端剪贴板推给对端。
  bool pushLocal() {
    if (!gateway.available || !gateway.localAvailable) {
      return false;
    }
    return gateway.push();
  }

  void _onRemote(RemoteClipboard snapshot) {
    if (_disposed) {
      return;
    }
    _remote = snapshot;
    notifyListeners();
  }

  @override
  void dispose() {
    _disposed = true;
    unawaited(_changes?.cancel());
    _changes = null;
    super.dispose();
  }
}

/// 原生侧提供剪贴板的最小面（真实现是 `FfiDesktopNative`）。
///
/// 与 [ClipboardGateway] 分开：这一层是"原生给了什么"（同步调用 + 事件流），
/// 上面那层是"界面要什么"（可测的控制器接口）。两层之间的翻译只有一处
/// （`FfiClipboardGateway`），否则"某处把格式当位掩码、某处当位号"迟早配不上。
abstract interface class ClipboardChannel {
  bool get clipboardAvailable;
  bool get clipboardLocalAvailable;
  RemoteClipboard get clipboardRemote;
  Stream<RemoteClipboard> get clipboardEvents;

  /// [format] 的 `index` 会被当作**位号**传给原生（0=Text 1=Png 2=Dib 3=Files）。
  bool clipboardFetch(ClipboardFormat format);
  bool clipboardApply();
  bool clipboardPush();
}
