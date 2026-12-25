// 被控端文件面的注入点。
//
// 桌面 UI 只认识这一个接口：会话页拿到它就把两栏里的「被控端」接上；
// 拿不到（本版本）就显示原因。能力层（NYCD-264 的 FFI）落地时，
// 它只需要实现 [FileSource] + [FileSideOps] 并在会话页传进来 —— 界面一行都不用改。
//
// 为什么不让会话页自己去 new 一个 FFI 适配器：那样 widget 就与 DLL、
// 会话线程绑在一起，widget 测试再也跑不起来（这正是本线程「状态放在可注入接口后面」
// 的硬要求）。

import '../transfer/file_transfer.dart';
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
/// 与上面两条分开：被控端**能在自己命名空间里删/改名/建目录**，同时可能**没有**
/// 「把本机文件推进来 / 从被控端取回去」的通路（老 DLL 缺 v1.28 的导出，或会话没挂
/// 文件通道）。两件事共用一个开关会让界面要么全部点亮、要么全部变灰，
/// 而用户看到的区别正是「这条按钮为什么是灰的」。
const String kRemoteTransferUnavailableReason =
    '跨机复制还没有通路：需要 v1.28 的 file_get / transfer_send_to 导出，且会话已挂上文件通道';

/// 文件管理器自己发起的下载会先收到一条 incoming offer；控制面板的「接收文件」弹窗
/// 不该再问一次（用户已经在文件管理器里选了目标目录）。
abstract interface class IncomingOfferClaimer {
  bool claimIncoming(IncomingFileRequest request);
}

/// 让文件管理器的跨机复制挂进会话页那条传输队列：控制面板能看到同一条进度与结局。
abstract interface class TransferQueueAware {
  void attachTransferQueue(FileTransferController controller);
  void detachTransferQueue();
}
