// 文件互传的界面：控制面板里的「发送文件…」、传输队列、以及接收确认框。
//
// 三条硬要求（用户评审提的）：
// 1. 进度是后端回调的**真实字节**，不是动画；
// 2. 失败要说清是磁盘满 / 被拒 / 校验失败 —— "传输失败"四个字没法让人决定下一步；
// 3. 传输不许阻塞界面 —— 传输跑在后端，这里只读状态。

import 'dart:io';

import 'package:file_selector/file_selector.dart';
import 'package:flutter/material.dart';

import '../platform/user_directories.dart';
import '../shell/info_tip.dart';
import 'file_transfer.dart';

/// 控制面板里的互传区：一个入口按钮 + 最近几条传输的状态行。
class FileTransferSection extends StatelessWidget {
  const FileTransferSection({super.key, required this.controller});

  final FileTransferController controller;

  @override
  Widget build(BuildContext context) {
    final ThemeData theme = Theme.of(context);
    return ListenableBuilder(
      listenable: controller,
      builder: (BuildContext context, Widget? _) {
        final List<FileTransferEntry> entries = controller.entries;
        return Column(
          crossAxisAlignment: CrossAxisAlignment.stretch,
          children: <Widget>[
            Row(
              children: <Widget>[
                Expanded(child: Text('文件互传', style: theme.textTheme.titleSmall)),
                Text(
                  controller.activeCount == 0 ? '' : '${controller.activeCount} 个进行中',
                  key: const Key('transferActiveCount'),
                  style: theme.textTheme.labelSmall,
                ),
              ],
            ),
            const SizedBox(height: 4),
            if (!controller.available)
              Text(
                '本版本未接入文件互传后端',
                key: const Key('transferUnavailable'),
                style: theme.textTheme.bodySmall?.copyWith(color: theme.colorScheme.outline),
              )
            else
              OutlinedButton.icon(
                key: const Key('sendFileButton'),
                icon: const Icon(Icons.upload_file, size: 16),
                label: const Text('发送文件…'),
                onPressed: () => controller.sendFile(),
              ),
            for (final FileTransferEntry entry in entries)
              _TransferRow(key: Key('transferRow_${entry.id}'), entry: entry, controller: controller),
          ],
        );
      },
    );
  }
}

class _TransferRow extends StatelessWidget {
  const _TransferRow({super.key, required this.entry, required this.controller});

  final FileTransferEntry entry;
  final FileTransferController controller;

  @override
  Widget build(BuildContext context) {
    final ThemeData theme = Theme.of(context);
    final double? fraction = entry.fraction;
    final bool failed = entry.state == TransferState.failed;
    return Padding(
      padding: const EdgeInsets.only(top: 6),
      child: Column(
        crossAxisAlignment: CrossAxisAlignment.stretch,
        children: <Widget>[
          Row(
            children: <Widget>[
              Icon(
                entry.direction == TransferDirection.send ? Icons.arrow_upward : Icons.arrow_downward,
                size: 14,
                color: failed ? theme.colorScheme.error : theme.colorScheme.onSurfaceVariant,
              ),
              const SizedBox(width: 4),
              Expanded(
                child: Text(
                  entry.fileName,
                  style: theme.textTheme.bodySmall,
                  overflow: TextOverflow.ellipsis,
                ),
              ),
              if (entry.isActive && controller.gateway.supportsPause)
                IconButton(
                  key: Key('transferPause_${entry.id}'),
                  icon: Icon(entry.paused ? Icons.play_arrow : Icons.pause, size: 14),
                  visualDensity: VisualDensity.compact,
                  tooltip: entry.paused ? '继续' : '暂停',
                  onPressed: () => entry.paused
                      ? controller.resume(entry.id)
                      : controller.pause(entry.id),
                ),
              if (entry.isActive)
                IconButton(
                  key: Key('transferCancel_${entry.id}'),
                  icon: const Icon(Icons.close, size: 14),
                  visualDensity: VisualDensity.compact,
                  tooltip: '取消',
                  onPressed: () => controller.cancel(entry.id),
                ),
            ],
          ),
          if (entry.state == TransferState.running) ...<Widget>[
            const SizedBox(height: 2),
            LinearProgressIndicator(
              key: Key('transferProgress_${entry.id}'),
              // 总字节未知时是确定的"不确定"：进度条走 indeterminate，而数字照实显示已传字节。
              value: fraction,
              minHeight: 3,
            ),
          ],
          Text(
            entry.statusLabel,
            key: Key('transferStatus_${entry.id}'),
            style: theme.textTheme.labelSmall?.copyWith(
              color: failed ? theme.colorScheme.error : theme.colorScheme.onSurfaceVariant,
            ),
          ),
        ],
      ),
    );
  }
}

/// 弹系统目录选择器（接收方自己决定存哪里）。null = 用户取消。
typedef DirectoryPicker = Future<String?> Function();

Future<String?> pickDirectoryWithSystemDialog() => getDirectoryPath();

/// 默认落盘目录：`%USERPROFILE%\Downloads`，不存在就退到用户主目录。
String defaultDownloadDirectory([Map<String, String>? environment]) {
  final String? home = userHomeDirectory(environment);
  if (home == null) {
    return '.';
  }
  final Directory downloads = Directory('$home\\Downloads');
  return downloads.existsSync() ? downloads.path : home;
}

/// 接收确认框：文件名、大小、来源设备、**落盘目录**，拒绝一键。
///
/// 返回用户选定的目录；null = 拒绝（也是"点关了/按了 Esc"的默认结果）。
/// 为什么默认是拒绝：收文件是往用户磁盘写东西，不问就收等于让远端决定本机存什么。
Future<String?> showIncomingFileDialog(
  BuildContext context,
  IncomingFileRequest request, {
  String? defaultDirectory,
  DirectoryPicker pickDirectory = pickDirectoryWithSystemDialog,
}) {
  return showDialog<String>(
    context: context,
    barrierDismissible: false,
    builder: (BuildContext dialogContext) => _IncomingFileDialog(
      request: request,
      initialDirectory: defaultDirectory ?? defaultDownloadDirectory(),
      pickDirectory: pickDirectory,
    ),
  );
}

class _IncomingFileDialog extends StatefulWidget {
  const _IncomingFileDialog({
    required this.request,
    required this.initialDirectory,
    required this.pickDirectory,
  });

  final IncomingFileRequest request;
  final String initialDirectory;
  final DirectoryPicker pickDirectory;

  @override
  State<_IncomingFileDialog> createState() => _IncomingFileDialogState();
}

class _IncomingFileDialogState extends State<_IncomingFileDialog> {
  late String _directory = widget.initialDirectory;

  Future<void> _changeDirectory() async {
    final String? picked = await widget.pickDirectory();
    if (picked != null && picked.isNotEmpty && mounted) {
      setState(() => _directory = picked);
    }
  }

  @override
  Widget build(BuildContext context) {
    final IncomingFileRequest request = widget.request;
    return AlertDialog(
      key: const Key('incomingFileDialog'),
      title: Row(
        children: <Widget>[
          const Flexible(child: Text('收到文件')),
          InfoTip(
            key: const Key('incomingFileNameTip'),
            message: '重名会自动加序号（如 " (1)"）。',
          ),
        ],
      ),
      content: Column(
        mainAxisSize: MainAxisSize.min,
        crossAxisAlignment: CrossAxisAlignment.start,
        children: <Widget>[
          _row('文件', request.fileName),
          _row('大小', formatBytes(request.totalBytes)),
          _row('来自', request.peerName),
          _row('保存到', _directory),
          const SizedBox(height: 4),
          Text(
            '不选就是拒绝，对端会立刻停下来。',
            key: const Key('incomingFileHint'),
            style: Theme.of(context).textTheme.bodySmall,
          ),
        ],
      ),
      actions: <Widget>[
        TextButton(
          key: const Key('incomingFileChangeDirectory'),
          onPressed: () => _changeDirectory(),
          child: const Text('更改目录…'),
        ),
        TextButton(
          key: const Key('incomingFileReject'),
          onPressed: () => Navigator.of(context).pop(),
          child: const Text('拒绝'),
        ),
        FilledButton(
          key: const Key('incomingFileAccept'),
          onPressed: () => Navigator.of(context).pop(_directory),
          child: const Text('接收'),
        ),
      ],
    );
  }
}

Widget _row(String label, String value) {
  return Padding(
    padding: const EdgeInsets.only(bottom: 6),
    child: Row(
      crossAxisAlignment: CrossAxisAlignment.start,
      children: <Widget>[
        SizedBox(width: 64, child: Text('$label：')),
        Expanded(child: Text(value)),
      ],
    ),
  );
}
