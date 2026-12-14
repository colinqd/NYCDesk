// 文件管理器的两个对话框：同名冲突与「带名字」的提示。
//
// 冲突对话框的默认选项是「跳过」，不是「覆盖」：覆盖会**永久丢掉**目标侧那个文件，
// 而用户点开这个对话框只是想做一次复制 —— 不可逆的那一项不该是回车就中的默认值。
// 三个选项 +「对本次全部应用」必须出现在**同一个**地方，否则 120 个文件的批量复制
// 会被问 120 次。
//
// 名字输入与永久删除确认走 `shell/` 的两个公共对话框（`showTextPromptDialog` /
// `showConfirmDialog`）：配对页「添加服务器」用的是同一个形状，两处各写一份就会慢慢不一样。

import 'package:flutter/material.dart';

import '../shell/confirm_dialog.dart';
import '../shell/text_prompt_dialog.dart';
import 'file_manager_controller.dart';
import 'file_ops.dart';
import 'file_source.dart';

Future<ConflictDecision?> showFileConflictDialog(
  BuildContext context,
  ConflictPrompt prompt,
) {
  return showDialog<ConflictDecision>(
    context: context,
    barrierDismissible: false,
    builder: (BuildContext dialogContext) => _ConflictDialog(prompt: prompt),
  );
}

class _ConflictDialog extends StatefulWidget {
  const _ConflictDialog({required this.prompt});

  final ConflictPrompt prompt;

  @override
  State<_ConflictDialog> createState() => _ConflictDialogState();
}

class _ConflictDialogState extends State<_ConflictDialog> {
  ConflictPolicy _policy = ConflictPolicy.skip;
  bool _applyToAll = false;

  void _choose(ConflictPolicy value) => setState(() => _policy = value);

  @override
  Widget build(BuildContext context) {
    final ThemeData theme = Theme.of(context);
    return AlertDialog(
      key: const Key('fmConflictDialog'),
      title: const Text('目标里已有同名项目'),
      content: Column(
        mainAxisSize: MainAxisSize.min,
        crossAxisAlignment: CrossAxisAlignment.start,
        children: <Widget>[
          Text(
            '${fileSideLabel(widget.prompt.targetSide)}的「${widget.prompt.directory}」'
            '里已经有「${widget.prompt.name}」。',
            style: theme.textTheme.bodyMedium,
          ),
          const SizedBox(height: 8),
          for (final (Key key, ConflictPolicy policy, String label) choice in <(Key, ConflictPolicy, String)>[
            (const Key('fmConflictSkip'), ConflictPolicy.skip, '跳过这一个（目标里原来的文件不动）'),
            (const Key('fmConflictOverwrite'), ConflictPolicy.overwrite, '覆盖目标里的同名项目'),
            (const Key('fmConflictRename'), ConflictPolicy.rename, '重命名后放进去（自动加「 (1)」这样的序号）'),
          ])
            RadioListTile<ConflictPolicy>(
              key: choice.$1,
              value: choice.$2,
              groupValue: _policy,
              dense: true,
              contentPadding: EdgeInsets.zero,
              onChanged: (ConflictPolicy? value) => _choose(value!),
              title: Text(choice.$3),
            ),
          CheckboxListTile(
            key: const Key('fmConflictApplyAll'),
            value: _applyToAll,
            dense: true,
            contentPadding: EdgeInsets.zero,
            controlAffinity: ListTileControlAffinity.leading,
            onChanged: (bool? value) => setState(() => _applyToAll = value ?? false),
            title: const Text('对本次全部应用'),
          ),
        ],
      ),
      actions: <Widget>[
        TextButton(
          key: const Key('fmConflictCancel'),
          onPressed: () => Navigator.of(context).pop(),
          child: const Text('取消'),
        ),
        FilledButton(
          key: const Key('fmConflictConfirm'),
          onPressed: () => Navigator.of(context).pop(
            ConflictDecision(_policy, applyToAll: _applyToAll),
          ),
          child: const Text('确定'),
        ),
      ],
    );
  }
}

/// 输入一个名字（新建文件夹 / 重命名）。返回 null = 取消。
Future<String?> showFileNameDialog(
  BuildContext context, {
  required String title,
  required String label,
  required String initialValue,
  required String confirmLabel,
}) {
  return showTextPromptDialog(
    context,
    dialogKey: const Key('fmPromptDialog'),
    title: title,
    label: label,
    initialValue: initialValue,
    cancelLabel: '取消',
    confirmLabel: confirmLabel,
    fieldKey: const Key('fmPromptField'),
    cancelKey: const Key('fmPromptCancel'),
    confirmKey: const Key('fmPromptConfirm'),
  );
}

/// 永久删除确认：说清「删掉几项、其中有没有整个目录、不进回收站」。
///
/// 删除是本产品里唯一不可撤销的动作，所以它比复制多问一次；一次问清条数，
/// 而不是对 120 项弹 120 次。文案里的「永久」是协议事实
/// （`file_delete` 的 `permanent` 恒为 true），界面不许改写成「移到回收站」。
Future<bool> confirmFileDelete(
  BuildContext context, {
  required int count,
  required int directoryCount,
  required List<String> names,
}) async {
  final StringBuffer detail = StringBuffer('将永久删除 $count 项（不进回收站，无法还原）');
  if (directoryCount > 0) {
    detail.write('；其中 $directoryCount 个目录会连同里面的内容一起删掉');
  }
  detail.write('。');
  final String preview = names.take(5).join('\n');
  return showConfirmDialog(
    context,
    dialogKey: const Key('fmDeleteConfirm'),
    title: const Text('永久删除这些项目？'),
    content: Column(
      mainAxisSize: MainAxisSize.min,
      crossAxisAlignment: CrossAxisAlignment.start,
      children: <Widget>[
        Text('$detail'),
        const SizedBox(height: 8),
        Text(
          names.length > 5 ? '$preview\n…等 ${names.length} 项' : preview,
          key: const Key('fmDeletePreview'),
          style: Theme.of(context).textTheme.bodySmall,
        ),
      ],
    ),
    cancelLabel: '取消',
    confirmLabel: '删除',
    cancelKey: const Key('fmDeleteCancel'),
    confirmKey: const Key('fmDeleteConfirmButton'),
    destructive: true,
  );
}
