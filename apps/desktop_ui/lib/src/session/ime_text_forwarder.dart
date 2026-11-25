import 'package:flutter/material.dart';
/// 把本地输入法的**上屏文本**转发给远端。
///
/// # 为什么必须用隐藏 TextField 而不是自己读键
///
/// 输入法是操作系统级的组件：用户敲 `nihao` 时，IME 会先显示候选窗，用户选字后
/// 才把「你好」交给应用。这期间**没有任何按键事件对应「你」这个字**——扫描码只能
/// 表达「按了 N 键」，表达不了「用户选中的是哪个汉字」。所以中文输入必须走文本通道
/// （`session.text`），让 IME 把最终结果交给我们。
///
/// 隐藏 [TextField] 的作用是「给 IME 一个落点」：它有 focus 就代表「这里能输入」，
/// IME 才会激活并调用编辑操作（insertText / setEditingState）。这是 Flutter 里
/// 拿到 IME 输出的标准做法，比自绘 EditableText 简单也可靠得多。
///
/// # 关键设计：用**差分**取新增文本，而不是整段重发
///
/// [TextEditingController] 里的内容会随着 IME 组合不断变化（`n` → `ni` → `nih` …）。
/// 直接发 `controller.text` 会把整段重发，远端会看到「n」「nni」「nnih」这种叠加错乱。
/// 正确做法是记住「上次已发到哪」，只发新增部分。
///
/// 但光有差分还不够，还有两个真实场景：
///   1. **回改**：输入法把已上屏的字改掉（如语音识别逐字修正），此时新文本不是旧文本
///      的前缀。这时要告诉远端「先删末尾 N 个码元，再插新的」，即 `replace_len`。
///   2. **组合中**：拼音串 `nihao` 本身不该上屏。判断依据是 [TextEditingValue.composing]
///      非空——只要有组合区间，就说明 IME 还在编辑，此时不发。
///
/// # 为什么不拦截系统快捷键
///
/// 本 widget 不消费任何键盘事件（`KeyEventResult.ignored`）：Ctrl+C 之类必须照常
/// 走本地。文本通道只负责「IME 交出来的字」，按键转发由 `KeyboardForwarder` 负责。
class ImeTextForwarder extends StatefulWidget {
  const ImeTextForwarder({
    super.key,
    required this.enabled,
    required this.onText,
    this.child,
  });

  /// 会话可操作时为 true；false 时不接收输入、并清空本地已发记录。
  final bool enabled;

  /// 文本发送回调。返回 FFI 错误码：0 表示成功入队。
  ///
  /// **返回 BUSY 时本 widget 会重试**：文本丢一次就是永久缺字，不能静默丢弃。
  final int Function(String text, int replaceLen) onText;

  /// 页面上要显示的内容；本 widget 只负责在它上面叠一个透明的输入落点。
  final Widget? child;

  @override
  State<ImeTextForwarder> createState() => _ImeTextForwarderState();
}

class _ImeTextForwarderState extends State<ImeTextForwarder> {
  final TextEditingController _controller = TextEditingController();
  final FocusNode _focusNode = FocusNode(debugLabel: 'nycdesk-ime');

  /// 已经成功发给远端的文本前缀。
  ///
  /// 只记「已发出去的部分」而不是整段 controller 内容：差分要以远端实际状态为基准，
  /// 用本地内容做基准会把「发送失败的部分」当成已发，导致后续差分漏字。
  String _sent = '';

  /// 队满重试的待发内容；null 表示没有待发。
  String? _pending;

  @override
  void didUpdateWidget(ImeTextForwarder oldWidget) {
    super.didUpdateWidget(oldWidget);
    if (oldWidget.enabled && !widget.enabled) {
      // 会话断开：清空本地基准，避免重连后差分把旧内容当成「已发」而漏掉新输入。
      _sent = '';
      _pending = null;
      _controller.clear();
    }
  }

  @override
  void dispose() {
    _controller.dispose();
    _focusNode.dispose();
    super.dispose();
  }

  /// IME 内容变化时调用：算出该发给远端的增量，并处理回改。
  void _onChanged() {
    if (!widget.enabled) {
      return;
    }
    final TextEditingValue value = _controller.value;
    // 组合中（拼音串还没选字）：一个字符都不发。此时 value.text 里是 "nihao"，
    // 发出去远端就会看到拼音串，用户选了字之后还得再删——非常难看。
    if (!value.composing.isCollapsed) {
      return;
    }
    final String current = value.text;
    if (current == _sent) {
      return; // 无变化（例如只移动了光标）
    }
    _dispatch(current);
  }

  /// 把 controller 的当前内容与 [_sent] 做差分并发送。
  void _dispatch(String current) {
    if (current.startsWith(_sent)) {
      // 纯追加：最常见路径（正常打字、选字上屏）。
      final String added = current.substring(_sent.length);
      if (added.isEmpty) {
        return;
      }
      _send(added, 0);
      return;
    }
    // 不是前缀 → IME 回改了已上屏内容。找公共前缀，把后面不同的部分替换掉。
    final int common = _commonPrefix(_sent, current);
    final int removed = _sent.length - common; // 要删的 UTF-16 码元数
    final String added = current.substring(common);
    if (removed == 0 && added.isEmpty) {
      return;
    }
    _send(added, removed);
  }

  /// 发送并更新基准；遇 BUSY 记下来等下一拍重试。
  void _send(String text, int replaceLen) {
    final int code = widget.onText(text, replaceLen);
    if (code == 0) {
      // 成功：基准推进到「新内容」。用 controller 的当前值作为新基准，
      // 而不是 _sent + text —— 回改时 _sent + text 不等于新内容。
      _sent = _controller.text;
      _pending = null;
      return;
    }
    // 失败（含 BUSY 队满）：基准**不推进**，把目标内容记下来重试。
    // 这样下一次 _onChanged 的差分仍然相对「远端真实已有的内容」计算，不会漏字。
    _pending = _controller.text;
  }

  /// 重试待发内容（由页面在帧回调里驱动，避免 Timer 泄漏）。
  void retryPending() {
    final String? target = _pending;
    if (target == null || !widget.enabled) {
      return;
    }
    _dispatch(target);
  }

  static int _commonPrefix(String a, String b) {
    final int limit = a.length < b.length ? a.length : b.length;
    int i = 0;
    while (i < limit && a.codeUnitAt(i) == b.codeUnitAt(i)) {
      i++;
    }
    return i;
  }

  @override
  Widget build(BuildContext context) {
    // 输入落点：1x1 透明、不在视觉上占据任何空间。
    //
    // 为什么不能用 Offstage/Visibility：它们会让 TextField 失去焦点，IME 随之关闭。
    // 用一个极小但**仍参与布局与焦点树**的容器，IME 才能正常工作。
    final Widget probe = SizedBox(
      width: 1,
      height: 1,
      child: Opacity(
        opacity: 0,
        child: TextField(
          key: const Key('sessionImeField'),
          controller: _controller,
          focusNode: _focusNode,
          enabled: widget.enabled,
          autocorrect: false,
          enableSuggestions: false,
          maxLines: 1,
          showCursor: false,
          decoration: const InputDecoration(
            border: InputBorder.none,
            isCollapsed: true,
            contentPadding: EdgeInsets.zero,
          ),
          onChanged: (String _) => _onChanged(),
        ),
      ),
    );

    return Stack(
      children: <Widget>[
        if (widget.child != null) widget.child!,
        Positioned(left: 0, top: 0, child: probe),
      ],
    );
  }
}
