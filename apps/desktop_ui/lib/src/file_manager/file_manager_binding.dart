// 被控端文件面的注入点。
//
// 桌面 UI 只认识这一个接口：会话页拿到它就把两栏里的「被控端」接上；
// 拿不到（本版本）就显示原因。能力层（NYCD-264 的 FFI）落地时，
// 它只需要实现 [FileSource] + [FileSideOps] 并在会话页传进来 —— 界面一行都不用改。
//
// 为什么不让会话页自己去 new 一个 FFI 适配器：那样 widget 就与 DLL、
// 会话线程绑在一起，widget 测试再也跑不起来（这正是本线程「状态放在可注入接口后面」
// 的硬要求）。

import 'file_ops.dart';
import 'file_source.dart';

abstract class RemoteFilesBinding {
  /// 列目录的那一面（`file_list`）。
  FileSource get source;

  /// 动作面（删除/改名/建目录，以及跨机的收发；`file_put` 与契约里的删除/移动）。
  FileSideOps get ops;
}

/// 「还没接入」时给用户看的那一句。会话页与窗口共用同一个常量，
/// 免得两处各写一句、改一处另一处就永远对不上。
const String kRemoteFilesUnavailableReason = '本版本还没有接入被控端文件浏览（等待能力层 NYCD-264）';

const String kRemoteFilesUnavailableActionReason =
    '本版本还没有接入被控端文件操作（等待能力层 NYCD-264）';

/// 跨机复制（本机 ⇄ 被控端指定目录）没有通路时给用户看的那一句。
///
/// 与上面两条分开：被控端**能在自己命名空间里删/改名/建目录**，同时**没有**
/// 「把本机文件推进来」的通路。两件事共用一个开关会让界面要么全部点亮、要么全部变灰，
/// 而用户看到的区别正是「这条按钮为什么是灰的」。
const String kRemoteTransferUnavailableReason =
    '跨机复制还没有通路：能力层这一版只有被控端内部的操作（本机 ↔ 被控端指定目录要等 file_get/file_put 的 FFI 导出）';
