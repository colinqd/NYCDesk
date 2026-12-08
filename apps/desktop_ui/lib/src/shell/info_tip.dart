// 「说明」与「界面」的分界线：能改变用户下一步动作的信息留在脸上；只影响理解的收进这里。
//
// 为什么不是每段说明都直接删：有些话（这个端口为什么不能随机、pin 从哪来）在排障时
// 必须能查到，摆着又占掉半屏。折叠一次点击/悬停就能看到，比"删掉再翻文档"更近。
//
// 为什么不用纯 Tooltip：Tooltip 只包一个图标时，键盘用户拿不到那段话（它不会因为
// 聚焦就展开），读屏用户听到的也只是 tooltip 属性而不是正文。这里把三件事接齐：
//   * 鼠标悬停：Tooltip 自己的 MouseRegion；
//   * 键盘聚焦 / 点按 / 触摸长按：手动 ensureTooltipVisible；
//   * 读屏：Semantics(label: 全文)，Tooltip 本体不再进语义树（避免读两遍）。
//
// 判据写在 docs/ui-ia.md §6。

import 'package:flutter/material.dart';

/// 一枚问号图标：完整说明在提示气泡里，图标本身进语义树时带整段正文。
class InfoTip extends StatefulWidget {
  const InfoTip({super.key, required this.message});

  /// 被收起来的说明。必须与原先界面上的那段语义一致：可以精简措辞，不能少信息。
  final String message;

  /// 展开后的宽度上限。再宽就不是"提示"，而是一段要读的正文了。
  static const double maxWidth = 320;

  @override
  State<InfoTip> createState() => _InfoTipState();
}

class _InfoTipState extends State<InfoTip> {
  /// 3.29 的 Tooltip 没有 constraints，纯文本会一路拉满整窗；用 WidgetSpan 才能限宽换行。
  final GlobalKey<TooltipState> _tooltip = GlobalKey<TooltipState>();
  final FocusNode _focus = FocusNode(debugLabel: 'InfoTip');

  @override
  void initState() {
    super.initState();
    // 与点击共用同一个焦点节点：InkResponse 自己也会建一个，分开的话 Tab 落在哪个上不确定。
    _focus.addListener(_onFocusChanged);
  }

  @override
  void dispose() {
    _focus.removeListener(_onFocusChanged);
    _focus.dispose();
    super.dispose();
  }

  void _onFocusChanged() {
    if (_focus.hasFocus) {
      _show();
    }
  }

  void _show() {
    _tooltip.currentState?.ensureTooltipVisible();
  }

  @override
  Widget build(BuildContext context) {
    final ThemeData theme = Theme.of(context);
    // 自己定底色与字色：Tooltip 的默认配色在深色主题下是白底，而正文如果是写死的白字就看不见了。
    final Color background = theme.colorScheme.inverseSurface;
    final Color foreground = theme.colorScheme.onInverseSurface;
    final WidgetSpan body = WidgetSpan(
      alignment: PlaceholderAlignment.middle,
      child: ConstrainedBox(
        constraints: const BoxConstraints(maxWidth: InfoTip.maxWidth),
        child: Text(
          widget.message,
          style: TextStyle(fontSize: 12, height: 1.5, color: foreground),
        ),
      ),
    );
    return Semantics(
      label: widget.message,
      button: true,
      onTap: _show,
      child: ExcludeSemantics(
        child: Tooltip(
          key: _tooltip,
          richMessage: TextSpan(children: <InlineSpan>[body]),
          excludeFromSemantics: true,
          triggerMode: TooltipTriggerMode.manual,
          decoration: BoxDecoration(
            color: background,
            borderRadius: const BorderRadius.all(Radius.circular(6)),
          ),
          // 焦点来的提示不该两秒就消失：读一长段话需要时间。
          showDuration: const Duration(seconds: 20),
          child: Focus(
            focusNode: _focus,
            child: InkResponse(
              onTap: _show,
              onLongPress: _show,
              radius: 16,
              child: Padding(
                padding: const EdgeInsets.all(2),
                child: Icon(
                  Icons.help_outline,
                  size: 18,
                  color: theme.colorScheme.onSurfaceVariant,
                ),
              ),
            ),
          ),
        ),
      ),
    );
  }
}
