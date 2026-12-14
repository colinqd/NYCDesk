import 'package:flutter/material.dart';

/// 二选一的确认框：取消走回 false，确认走回 true（点外面关掉 = false）。
///
/// 为什么抽成一处：信令列表删除、服务器身份变了、托盘里缺配对码这三个框的
/// 按钮结构一字不差。各写一份时，改一处（按键、顺序、谁的默认焦点）就得记着改三处，
/// 而漏掉的那一处不会有测试变红——它只是变得和另外两个不一样了。
///
/// [title] / [content] 收 Widget 而不是字符串：身份变更那个框的正文是几行指纹，
/// 强行压成一句话会把「之前/现在」的对照压没。
Future<bool> showConfirmDialog(
  BuildContext context, {
  required Widget title,
  required Widget content,
  required String cancelLabel,
  required String confirmLabel,
  Key? dialogKey,
  Key? cancelKey,
  Key? confirmKey,
  bool destructive = false,
}) async {
  final bool? answer = await showDialog<bool>(
    context: context,
    builder: (BuildContext dialogContext) => AlertDialog(
      key: dialogKey,
      title: title,
      content: content,
      actions: <Widget>[
        TextButton(
          key: cancelKey,
          onPressed: () => Navigator.of(dialogContext).pop(false),
          child: Text(cancelLabel),
        ),
        FilledButton(
          key: confirmKey,
          // 不可逆的动作（永久删除）用错误色：与「普通确认」一眼分得开。
          style: destructive
              ? FilledButton.styleFrom(
                  backgroundColor: Theme.of(dialogContext).colorScheme.error,
                )
              : null,
          onPressed: () => Navigator.of(dialogContext).pop(true),
          child: Text(confirmLabel),
        ),
      ],
    ),
  );
  return answer == true;
}
