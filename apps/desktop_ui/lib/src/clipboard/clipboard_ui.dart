// 剪贴板区的界面：控制面板里的一小块。
//
// 三件事必须在界面上说清（与 file_transfer_ui.dart 同一条纪律）：
// 1. 对端有什么 —— 一句提示（"文本 1.2 KB"），不是"有内容"这种没法判断的话；
// 2. 内容还没过来 —— 延迟渲染是**设计**，不是卡住；按钮写「拉取」而不是「粘贴」；
// 3. 敏感内容 —— 按钮文案换成「确认粘贴敏感内容」，且不提供自动粘贴。

import 'package:flutter/material.dart';

import 'clipboard.dart';

/// 控制面板里的剪贴板区。
class ClipboardSection extends StatelessWidget {
  const ClipboardSection({super.key, required this.controller});

  final ClipboardController controller;

  @override
  Widget build(BuildContext context) {
    final ThemeData theme = Theme.of(context);
    return ListenableBuilder(
      listenable: controller,
      builder: (BuildContext context, Widget? _) {
        final RemoteClipboard remote = controller.remote;
        return Column(
          crossAxisAlignment: CrossAxisAlignment.stretch,
          children: <Widget>[
            Row(
              children: <Widget>[
                Expanded(child: Text('剪贴板', style: theme.textTheme.titleSmall)),
                if (remote.sensitive)
                  Text(
                    '敏感',
                    key: const Key('clipboardSensitiveBadge'),
                    style: theme.textTheme.labelSmall?.copyWith(color: theme.colorScheme.error),
                  ),
              ],
            ),
            const SizedBox(height: 4),
            if (!controller.available)
              Text(
                '本版本未接入剪贴板通道',
                key: const Key('clipboardUnavailable'),
                style: theme.textTheme.bodySmall?.copyWith(color: theme.colorScheme.outline),
              )
            else ...<Widget>[
              Text(
                remote.hasContent ? '远端：${remote.hint}' : '远端剪贴板为空',
                key: const Key('clipboardRemoteHint'),
                style: theme.textTheme.bodySmall,
              ),
              if (remote.assembling)
                Padding(
                  padding: const EdgeInsets.only(top: 4),
                  child: LinearProgressIndicator(
                    key: const Key('clipboardAssembling'),
                    value: remote.assemblingProgress,
                  ),
                ),
              if (remote.detail.isNotEmpty)
                Text(
                  remote.detail,
                  key: const Key('clipboardDetail'),
                  style: theme.textTheme.labelSmall?.copyWith(
                    color: theme.colorScheme.outline,
                  ),
                ),
              const SizedBox(height: 4),
              Wrap(
                spacing: 8,
                runSpacing: 4,
                children: <Widget>[
                  OutlinedButton.icon(
                    key: const Key('clipboardFetchButton'),
                    icon: const Icon(Icons.download, size: 16),
                    label: const Text('拉取'),
                    onPressed: controller.canFetch ? controller.fetchRemote : null,
                  ),
                  FilledButton.icon(
                    key: const Key('clipboardApplyButton'),
                    icon: const Icon(Icons.content_paste, size: 16),
                    label: Text(controller.applyLabel),
                    onPressed: controller.canApply ? controller.applyRemote : null,
                  ),
                  if (controller.localAvailable)
                    TextButton.icon(
                      key: const Key('clipboardPushButton'),
                      icon: const Icon(Icons.upload, size: 16),
                      label: const Text('发送本机剪贴板'),
                      onPressed: controller.pushLocal,
                    ),
                ],
              ),
              if (!controller.localAvailable)
                Text(
                  '本端没有剪贴板后端：只能看远端内容，不能贴到本机',
                  key: const Key('clipboardNoLocalBackend'),
                  style: theme.textTheme.labelSmall?.copyWith(
                    color: theme.colorScheme.outline,
                  ),
                ),
            ],
          ],
        );
      },
    );
  }
}
