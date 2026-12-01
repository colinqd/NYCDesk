// 选文件：桌面自己的事，不归后端。
//
// 为什么把"弹对话框"从 [FileTransferGateway] 里拆出来：文件选择器是**本机 UI**，
// 后端只该收到"把这个路径发出去"。放在网关里会让后端实现者不得不关心 Windows 对话框，
// 也会让 widget 测试被迫造一个假的系统选择器才能测排队与进度。
//
// `file_selector` 用的是系统对话框（Windows 上是 IFileOpenDialog）：用户自己挑路径、
// 自己看见自己在挑哪里，比自绘一个假资源管理器安全。

import 'package:file_selector/file_selector.dart';

import 'file_transfer.dart';

/// 弹系统文件选择器；null = 用户取消。
Future<PickedFile?> pickFileWithSystemDialog() async {
  const XTypeGroup group = XTypeGroup(label: '任意文件');
  final XFile? file = await openFile(acceptedTypeGroups: <XTypeGroup>[group]);
  if (file == null) {
    return null;
  }
  // 大小要**先读**：排队行上写的是真实大小，等到传完才知道大小，那行就是骗人的。
  final int size = await file.length();
  return PickedFile(path: file.path, name: file.name, sizeBytes: size);
}

/// 选择器的注入点：widget 测试给一个返回固定文件的假实现，真机上用系统对话框。
typedef FilePicker = Future<PickedFile?> Function();
