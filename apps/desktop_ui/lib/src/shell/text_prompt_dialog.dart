// 带一个输入框的提示对话框（新建/改名/添加地址）。
//
// 为什么抽到 shell：这个形状在配对页（添加服务器）、文件名对话框（新建文件夹/重命名）、
// 以及后续同类入口里一字不差 —— 标题、输入框、取消、确认四个部件，加「回车=确认」。
// 各写一份时，改了其中一处（例如把回车行为改掉）另外几处不会红，只是慢慢变得不一样。
//
// 返回值是**原样的输入**（不 trim、不校验）：调用方各自知道空串/带空格的名字意味着什么。

import 'package:flutter/material.dart';

Future<String?> showTextPromptDialog(
  BuildContext context, {
  required Key dialogKey,
  required String title,
  required String label,
  String? hint,
  String initialValue = '',
  required String cancelLabel,
  required String confirmLabel,
  Key? fieldKey,
  Key? cancelKey,
  Key? confirmKey,
}) {
  return showDialog<String>(
    context: context,
    builder: (BuildContext dialogContext) => _TextPromptDialog(
      dialogKey: dialogKey,
      title: title,
      label: label,
      hint: hint,
      initialValue: initialValue,
      cancelLabel: cancelLabel,
      confirmLabel: confirmLabel,
      fieldKey: fieldKey,
      cancelKey: cancelKey,
      confirmKey: confirmKey,
    ),
  );
}

class _TextPromptDialog extends StatefulWidget {
  const _TextPromptDialog({
    required this.dialogKey,
    required this.title,
    required this.label,
    required this.hint,
    required this.initialValue,
    required this.cancelLabel,
    required this.confirmLabel,
    required this.fieldKey,
    required this.cancelKey,
    required this.confirmKey,
  });

  final Key dialogKey;
  final String title;
  final String label;
  final String? hint;
  final String initialValue;
  final String cancelLabel;
  final String confirmLabel;
  final Key? fieldKey;
  final Key? cancelKey;
  final Key? confirmKey;

  @override
  State<_TextPromptDialog> createState() => _TextPromptDialogState();
}

class _TextPromptDialogState extends State<_TextPromptDialog> {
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
      key: widget.dialogKey,
      title: Text(widget.title),
      content: TextField(
        key: widget.fieldKey,
        controller: _controller,
        autofocus: true,
        decoration: InputDecoration(
          labelText: widget.label,
          hintText: widget.hint,
          border: const OutlineInputBorder(),
        ),
        onSubmitted: (String value) => Navigator.of(context).pop(value),
      ),
      actions: <Widget>[
        TextButton(
          key: widget.cancelKey,
          onPressed: () => Navigator.of(context).pop(),
          child: Text(widget.cancelLabel),
        ),
        FilledButton(
          key: widget.confirmKey,
          onPressed: () => Navigator.of(context).pop(_controller.text),
          child: Text(widget.confirmLabel),
        ),
      ],
    );
  }
}
