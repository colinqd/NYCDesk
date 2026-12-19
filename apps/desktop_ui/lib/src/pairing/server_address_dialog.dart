// 被控端地址的添加 / 编辑对话框。
//
// 为什么不是 `showTextPromptDialog`（那个通用单格输入框）：它是给「改个名字」这类
// 一字段动作准备的 —— 没有校验位置、按钮固定「确定」。而地址是这条记录的身份，
// 填错一个端口就变成一条连不上的新记录，所以错误必须出现在输入格上、按钮必须是
// 取消/保存。被控端的信令服务器对话框（`showSignalingServerDialog`）就是这么做的，
// 主控端这一格跟它对齐（用户 2026-12-19：两端的添加/编辑必须长一样）。
//
// 与信令那一份的差别只有字段数：这里只有「地址」一个字段（host:port 一个整体），
// 被控端信令那份还有名称与身份指纹。
import 'package:flutter/material.dart';

import '../connect/connect_string.dart';

/// 添加 / 编辑一条被控端地址。取消返回 null。
///
/// [validate] 在解析成功之后调用，用来把「这条地址已经在列表里」这类跨记录的判断
/// 也放进同一格错误位上（调用方持有列表，对话框不读它）。
Future<({String host, int port})?> showServerAddressDialog(
  BuildContext context, {
  String? existing,
  required Key dialogKey,
  required Key fieldKey,
  required Key cancelKey,
  required Key confirmKey,
  String? Function(String host, int port)? validate,
}) =>
    showDialog<({String host, int port})>(
      context: context,
      builder: (BuildContext dialogContext) => _ServerAddressDialog(
        existing: existing,
        dialogKey: dialogKey,
        fieldKey: fieldKey,
        cancelKey: cancelKey,
        confirmKey: confirmKey,
        validate: validate,
      ),
    );

class _ServerAddressDialog extends StatefulWidget {
  const _ServerAddressDialog({
    required this.dialogKey,
    required this.fieldKey,
    required this.cancelKey,
    required this.confirmKey,
    this.existing,
    this.validate,
  });

  final String? existing;
  final Key dialogKey;
  final Key fieldKey;
  final Key cancelKey;
  final Key confirmKey;
  final String? Function(String host, int port)? validate;

  @override
  State<_ServerAddressDialog> createState() => _ServerAddressDialogState();
}

class _ServerAddressDialogState extends State<_ServerAddressDialog> {
  late final TextEditingController _addr =
      TextEditingController(text: widget.existing ?? '');
  String? _error;

  @override
  void dispose() {
    _addr.dispose();
    super.dispose();
  }

  void _save() {
    final String text = _addr.text.trim();
    String? error;
    String? host;
    int? port;
    if (text.isEmpty) {
      error = '要填地址，例如 192.168.1.10:7812';
    } else {
      try {
        final (String parsedHost, int parsedPort) = parseServerAddress(text);
        host = parsedHost;
        port = parsedPort;
      } on ConnectInputError catch (caught) {
        error = caught.message;
      }
    }
    if (host != null && port != null) {
      error = widget.validate?.call(host, port);
    }
    if (error != null) {
      setState(() => _error = error);
      return;
    }
    Navigator.of(context).pop((host: host!, port: port!));
  }

  @override
  Widget build(BuildContext context) {
    return AlertDialog(
      key: widget.dialogKey,
      title: Text(widget.existing == null ? '添加被控端' : '编辑被控端'),
      content: SizedBox(
        width: 420,
        child: TextField(
          key: widget.fieldKey,
          controller: _addr,
          autofocus: true,
          decoration: InputDecoration(
            labelText: '地址',
            hintText: '例如 192.168.1.10:7812',
            helperText: '主机:端口，填对端能访问到的那个地址',
            errorText: _error,
            border: const OutlineInputBorder(),
          ),
          onChanged: (_) {
            // 改了内容就把上一次的判定撤掉：旧的红字留着会指着新输入说话。
            if (_error != null) {
              setState(() => _error = null);
            }
          },
          onSubmitted: (_) => _save(),
        ),
      ),
      actions: <Widget>[
        TextButton(
          key: widget.cancelKey,
          onPressed: () => Navigator.of(context).pop(),
          child: const Text('取消'),
        ),
        FilledButton(
          key: widget.confirmKey,
          onPressed: _save,
          child: const Text('保存'),
        ),
      ],
    );
  }
}
