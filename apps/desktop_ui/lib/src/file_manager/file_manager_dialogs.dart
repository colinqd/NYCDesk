// 文件管理器的三个对话框：同名冲突、名字输入（新建/重命名）、删除确认。
//
// 冲突对话框的默认选项是「跳过」，不是「覆盖」：覆盖会**永久丢掉**目标侧那个文件，
// 而用户点开这个对话框只是想做一次复制 —— 不可逆的那一项不该是回车就中的默认值。
// 三个选项 +「对本次全部应用」必须出现在**同一个**地方，否则 120 个文件的批量复制
// 会被问 120 次。

import 'package:flutter/material.dart';

import 'file_ops.dart';
import 'file_source.dart';
import 'file_manager_controller.dart';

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
          RadioListTile<ConflictPolicy>(
            key: const Key('fmConflictSkip'),
            value: ConflictPolicy.skip,
            groupValue: _policy,
            dense: true,
            contentPadding: EdgeInsets.zero,
            onChanged: (ConflictPolicy? value) => setState(() => _policy = value!),
            title: const Text('跳过这一个（目标里原来的文件不动）'),
          ),
          RadioListTile<ConflictPolicy>(
            key: const Key('fmConflictOverwrite'),
            value: ConflictPolicy.overwrite,
            groupValue: _policy,
            dense: true,
            contentPadding: EdgeInsets.zero,
            onChanged: (ConflictPolicy? value) => setState(() => _policy = value!),
            title: const Text('覆盖目标里的同名项目'),
          ),
          RadioListTile<ConflictPolicy>(
            key: const Key('fmConflictRename'),
            value: ConflictPolicy.rename,
            groupValue: _policy,
            dense: true,
            contentPadding: EdgeInsets.zero,
            onChanged: (ConflictPolicy? value) => setState(() => _policy = value!),
            title: const Text('重命名后放进去（自动加「 (1)」这样的序号）'),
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
  return showDialog<String>(
    context: context,
    builder: (BuildContext dialogContext) => _NameDialog(
      title: title,
      label: label,
      initialValue: initialValue,
      confirmLabel: confirmLabel,
    ),
  );
}

class _NameDialog extends StatefulWidget {
  const _NameDialog({
    required this.title,
    required this.label,
    required this.initialValue,
    required this.confirmLabel,
  });

  final String title;
  final String label;
  final String initialValue;
  final String confirmLabel;

  @override
  State<_NameDialog> createState() => _NameDialogState();
}

class _NameDialogState extends State<_NameDialog> {
  late final TextEditingController _controller =
      TextEditingController(text: widget.initialValue);

  @override
  void dispose() {
    _controller.dispose();
    super.dispose();
  }

  @override
  Widget build(BuildContext context) {
    return AlertDialog(
      key: const Key('fmPromptDialog'),
      title: Text(widget.title),
      content: TextField(
        key: const Key('fmPromptField'),
        controller: _controller,
        autofocus: true,
        decoration: InputDecoration(labelText: widget.label),
        onSubmitted: (String value) {
          if (value.trim().isNotEmpty) {
            Navigator.of(context).pop(value.trim());
          }
        },
      ),
      actions: <Widget>[
        TextButton(
          key: const Key('fmPromptCancel'),
          onPressed: () => Navigator.of(context).pop(),
          child: const Text('取消'),
        ),
        FilledButton(
          key: const Key('fmPromptConfirm'),
          onPressed: () {
            final String value = _controller.text.trim();
            if (value.isNotEmpty) {
              Navigator.of(context).pop(value);
            }
          },
          child: Text(widget.confirmLabel),
        ),
      ],
    );
  }
}

/// 删除确认：说清「删掉几项、其中有没有整个目录」。
///
/// 删除是本产品里唯一不可撤销的动作，所以它比复制多问一次；一次问清条数，
/// 而不是对 120 项弹 120 次。
Future<bool> confirmFileDelete(
  BuildContext context, {
  required int count,
  required int directoryCount,
  required List<String> names,
}) async {
  // 「永久删除」是协议里的事实（file_delete 的 permanent 恒为 true，不进回收站），
  // 界面不许把它改写成「移到回收站」—— 那会让人以为删错了还能还原。
  final StringBuffer detail = StringBuffer('将永久删除 $count 项（不进回收站，无法还原）');
  if (directoryCount > 0) {
    detail.write('；其中 $directoryCount 个目录会连同里面的内容一起删掉');
  }
  detail.write('。');
  final String preview = names.take(5).join('\n');
  final bool? result = await showDialog<bool>(
    context: context,
    builder: (BuildContext dialogContext) => AlertDialog(
      key: const Key('fmDeleteConfirm'),
      title: const Text('永久删除这些项目？'),
      content: Column(
        mainAxisSize: MainAxisSize.min,
        crossAxisAlignment: CrossAxisAlignment.start,
        children: <Widget>[
          Text('$detail'),
          const SizedBox(height: 8),
          Text(
            names.length > 5 ? '$preview\n…等 ${names.length} 项' : preview,
            style: Theme.of(dialogContext).textTheme.bodySmall,
          ),
        ],
      ),
      actions: <Widget>[
        TextButton(
          key: const Key('fmDeleteCancel'),
          onPressed: () => Navigator.of(dialogContext).pop(false),
          child: const Text('取消'),
        ),
        FilledButton(
          key: const Key('fmDeleteConfirmButton'),
          style: FilledButton.styleFrom(
            backgroundColor: Theme.of(dialogContext).colorScheme.error,
          ),
          onPressed: () => Navigator.of(dialogContext).pop(true),
          child: const Text('删除'),
        ),
      ],
    ),
  );
  return result ?? false;
}
