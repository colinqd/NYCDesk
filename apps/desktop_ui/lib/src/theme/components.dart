// 与 ycdesk 一一对应的组件：card / card-title / page-top / status-badge /
// segmented-control / collapsible-section / history-list 行 / log-box / notice。
//
// 为什么集中在一个文件：这四个页面里有十来处"同一块卡片、同一种徽标、同一条日志框"。
// 每个页面各抄一份的后果不是丑，而是**改一处漏三处**——外壳换了、页面还是旧样式，
// 用户看到的是两套圆角。dup 门禁也会把这种复制按 token 计进重复率。
//
// 键盘可达的口径写在这里，而不是每个调用点各想一遍（规格 §8）：
//   * 可点区域一律用 [AppTappable]：Tab 能到、Enter/Space 能按、聚焦时画 2px 焦点环；
//   * 分段控件 = 一个 tab 停靠点，方向键换选中项（与单选组一致）；
//   * 折叠头用 [CollapsibleSection]，Enter/Space 展开收起，语义树里带 expanded。

import 'package:flutter/material.dart';
import 'package:flutter/services.dart';

import 'desktop_theme.dart';

/// 状态语气：只决定徽标/圆点的颜色，不决定文案。
///
/// 状态机（`shell/status_bar.dart`）用同一个枚举描述"这条链路是什么语气"，
/// 避免"状态条用一套、页面徽标用另一套"这种两处说法不一致。
enum StatusTone { neutral, progress, ok, warning, error }

// ---------------------------------------------------------------------------
// 页面骨架
// ---------------------------------------------------------------------------

/// 内容区：可滚动、最大宽 980、左右 24、卡片间距 16（规格 §2）。
class AppPageBody extends StatelessWidget {
  const AppPageBody({super.key, required this.children, this.maxWidth = kContentMaxWidth});

  final List<Widget> children;
  final double maxWidth;

  @override
  Widget build(BuildContext context) {
    final List<Widget> spaced = <Widget>[];
    for (int i = 0; i < children.length; ++i) {
      if (i > 0) {
        spaced.add(const SizedBox(height: kCardGap));
      }
      spaced.add(children[i]);
    }
    return SingleChildScrollView(
      padding: const EdgeInsets.all(kPagePadding),
      child: Center(
        child: ConstrainedBox(
          constraints: BoxConstraints(maxWidth: maxWidth),
          child: Column(
            crossAxisAlignment: CrossAxisAlignment.stretch,
            children: spaced,
          ),
        ),
      ),
    );
  }
}

/// 页头：h2 标题 + 右侧状态徽标（规格 §2 `page-top`）。
class PageHeader extends StatelessWidget {
  const PageHeader({super.key, required this.title, this.badges = const <Widget>[]});

  final String title;
  final List<Widget> badges;

  @override
  Widget build(BuildContext context) {
    return Row(
      children: <Widget>[
        Expanded(
          child: Text(title, style: Theme.of(context).textTheme.headlineSmall),
        ),
        for (final Widget badge in badges) ...<Widget>[const SizedBox(width: 8), badge],
      ],
    );
  }
}

// ---------------------------------------------------------------------------
// 卡片
// ---------------------------------------------------------------------------

/// 白底、圆角 10、阴影、内边距 16 的卡片（规格 §3 `card`）。
///
/// [title] 与 [header] 二选一：[header] 给需要自定义的头部（卡片小标签 + 右侧提示），
/// [title] 走标准 `card-title`（主色竖条 + 14px/600 标题 + 可选问号 + 右上动作）。
class AppCard extends StatelessWidget {
  const AppCard({
    super.key,
    this.title,
    this.icon,
    this.titleTip,
    this.trailing,
    this.header,
    this.child,
    this.padding = const EdgeInsets.all(16),
    this.color,
    this.borderColor,
  });

  final String? title;
  final IconData? icon;
  final Widget? titleTip;
  final Widget? trailing;
  final Widget? header;
  final Widget? child;
  final EdgeInsets padding;

  /// 覆盖底色（「本机已有一个被控端在运行」这类警示卡）；null = 卡片白。
  final Color? color;

  /// 覆盖描边；null = 主题描边。
  final Color? borderColor;

  @override
  Widget build(BuildContext context) {
    final ThemeData theme = Theme.of(context);
    final Widget? head = header ?? _titleRow(theme);
    return Container(
      decoration: BoxDecoration(
        color: color ?? theme.colorScheme.surfaceContainerLow,
        borderRadius: BorderRadius.circular(kRadius),
        border: Border.all(color: borderColor ?? theme.colorScheme.outline),
        boxShadow: kCardShadow,
      ),
      padding: padding,
      child: Column(
        crossAxisAlignment: CrossAxisAlignment.stretch,
        children: <Widget>[
          if (head != null) ...<Widget>[head, const SizedBox(height: 12)],
          if (child != null) child!,
        ],
      ),
    );
  }

  Widget? _titleRow(ThemeData theme) {
    final String? text = title;
    if (text == null) {
      return trailing;
    }
    return Row(
      children: <Widget>[
        // ycdesk 的 card-title 前面有一根 3px 主色竖条。
        Container(
          width: 3,
          height: 16,
          decoration: BoxDecoration(
            color: theme.colorScheme.primary,
            borderRadius: BorderRadius.circular(2),
          ),
        ),
        const SizedBox(width: 8),
        if (icon != null) ...<Widget>[
          Icon(icon, size: 16, color: theme.colorScheme.onSurfaceVariant),
          const SizedBox(width: 6),
        ],
        Flexible(child: Text(text, style: theme.textTheme.titleMedium)),
        if (titleTip != null) titleTip!,
        const Spacer(),
        if (trailing != null) trailing!,
      ],
    );
  }
}

/// 卡片内的小节标题（12px 次要色），右侧可带一句提示——对应 `card-header`。
class SectionHeader extends StatelessWidget {
  const SectionHeader({super.key, required this.label, this.hint});

  final String label;
  final Widget? hint;

  @override
  Widget build(BuildContext context) {
    final ThemeData theme = Theme.of(context);
    return Row(
      children: <Widget>[
        Text(
          label,
          style: theme.textTheme.labelSmall?.copyWith(letterSpacing: 0.5),
        ),
        const Spacer(),
        if (hint != null) hint!,
      ],
    );
  }
}

/// 小节标题行（13px/600）+ 可选问号。
class SectionTitle extends StatelessWidget {
  const SectionTitle({super.key, required this.text, this.tip, this.trailing});

  final String text;
  final Widget? tip;
  final Widget? trailing;

  @override
  Widget build(BuildContext context) {
    return Row(
      children: <Widget>[
        Flexible(child: Text(text, style: Theme.of(context).textTheme.titleSmall)),
        if (tip != null) tip!,
        const Spacer(),
        if (trailing != null) trailing!,
      ],
    );
  }
}

// ---------------------------------------------------------------------------
// 状态徽标
// ---------------------------------------------------------------------------

/// 圆点 + 12px 文案的胶囊（规格 §3 `status-badge`）。
class StatusBadge extends StatelessWidget {
  const StatusBadge({super.key, required this.label, required this.tone, this.labelKey});

  final String label;
  final StatusTone tone;

  /// 键放在文字上：状态词是页面级断言读的那个字段（`controlledPhaseLabel` 等）。
  final Key? labelKey;

  @override
  Widget build(BuildContext context) {
    final (Color background, Color foreground, Color dot) = _toneColors(Theme.of(context), tone);
    return Container(
      padding: const EdgeInsets.symmetric(horizontal: 12, vertical: 6),
      decoration: BoxDecoration(
        color: background,
        borderRadius: BorderRadius.circular(20),
        border: Border.all(color: dot.withValues(alpha: 0.35)),
      ),
      child: Row(
        mainAxisSize: MainAxisSize.min,
        children: <Widget>[
          Container(
            width: 8,
            height: 8,
            decoration: BoxDecoration(color: dot, shape: BoxShape.circle),
          ),
          const SizedBox(width: 8),
          Text(
            label,
            key: labelKey,
            style: uiText(size: 12, weight: FontWeight.w600, color: foreground),
          ),
        ],
      ),
    );
  }
}

(Color, Color, Color) _toneColors(ThemeData theme, StatusTone tone) {
  switch (tone) {
    case StatusTone.neutral:
      return (kNeutralSoft, kTextSecondaryAa, kTextMuted);
    case StatusTone.progress:
      return (kWarningSoft, kWarningText, kWarning);
    case StatusTone.ok:
      return (kOkSoft, kOkText, kSuccess);
    case StatusTone.warning:
      return (kWarningSoft, kWarningText, kWarning);
    case StatusTone.error:
      return (kDangerSoft, kDangerOnSoft, kDanger);
  }
}

// ---------------------------------------------------------------------------
// 可点区域（键盘 + 焦点环）
// ---------------------------------------------------------------------------

/// 可点区域：Tab 可达、Enter/Space 可激活、聚焦时 2px 主色焦点环。
///
/// 为什么不用裸 InkWell：InkWell 聚焦只给一层很淡的水波纹，键盘用户看不出焦点在哪
/// （规格 §8 要求"焦点环可见"）。这里把焦点环画成实线描边，鼠标用户看不到它。
class AppTappable extends StatefulWidget {
  const AppTappable({
    super.key,
    required this.child,
    required this.onTap,
    this.borderRadius = kRadius,
    this.semanticLabel,
    this.semanticValue,
    this.selected,
    this.hoverColor,
    this.focusNode,
  });

  final Widget child;
  final VoidCallback? onTap;
  final double borderRadius;
  final String? semanticLabel;
  final String? semanticValue;
  final bool? selected;

  /// 悬停底色；null = 主题的主色 6%（深色侧栏上要自己给一个）。
  final Color? hoverColor;

  /// 外部持有的焦点节点：导航项用它标 `debugLabel`，测试据此断言 Tab 顺序。
  final FocusNode? focusNode;

  @override
  State<AppTappable> createState() => _AppTappableState();
}

class _AppTappableState extends State<AppTappable> {
  bool _focused = false;

  @override
  Widget build(BuildContext context) {
    final ThemeData theme = Theme.of(context);
    final Radius radius = Radius.circular(widget.borderRadius);
    return Semantics(
      button: widget.onTap != null,
      selected: widget.selected,
      label: widget.semanticLabel,
      value: widget.semanticValue,
      child: FocusableActionDetector(
        enabled: widget.onTap != null,
        focusNode: widget.focusNode,
        onShowFocusHighlight: (bool value) {
          if (value != _focused) {
            setState(() => _focused = value);
          }
        },
        actions: <Type, Action<Intent>>{
          ActivateIntent: CallbackAction<ActivateIntent>(
            onInvoke: (ActivateIntent intent) {
              widget.onTap?.call();
              return null;
            },
          ),
        },
        child: Material(
          color: Colors.transparent,
          child: InkWell(
            onTap: widget.onTap,
            // 外层 FocusableActionDetector 已经是这个可点区域的 tab 停靠点；
            // InkWell 自己再要一次焦点，会让每个按钮占两个 Tab（顺序也难对上视觉顺序）。
            canRequestFocus: false,
            borderRadius: BorderRadius.all(radius),
            hoverColor: widget.hoverColor ?? theme.colorScheme.primary.withValues(alpha: 0.06),
            child: Stack(
              children: <Widget>[
                widget.child,
                if (_focused)
                  Positioned.fill(
                    child: IgnorePointer(
                      child: DecoratedBox(
                        decoration: BoxDecoration(
                          borderRadius: BorderRadius.all(radius),
                          border: Border.all(color: theme.colorScheme.primary, width: 2),
                        ),
                      ),
                    ),
                  ),
              ],
            ),
          ),
        ),
      ),
    );
  }
}

// ---------------------------------------------------------------------------
// 分段控件
// ---------------------------------------------------------------------------

class AppSegment<T> {
  const AppSegment({required this.value, required this.label, this.icon, this.key});

  final T value;
  final String label;
  final IconData? icon;

  /// 键放在**文字**上（不是整个控件）：测试与无障碍都要能指着具体那一段说话。
  final Key? key;
}

/// 胶囊分段控件（规格 §3 `segmented-control`）：`#F7F8FA` 底、内描边、两段等宽、高 36。
///
/// 键盘口径：整组是一个 tab 停靠点，方向键换选中项，Home/End 跳首尾。
/// 为什么不让每段各自成为 tab 停靠点：三段各自停一次，键盘用户要按三次 Tab 才能越过
/// 一个"二选一"，而它们本来就是同一个值。
class AppSegmentedControl<T> extends StatefulWidget {
  const AppSegmentedControl({
    super.key,
    required this.segments,
    required this.value,
    required this.onChanged,
    this.height = 36,
  });

  final List<AppSegment<T>> segments;
  final T value;
  final ValueChanged<T> onChanged;
  final double height;

  @override
  State<AppSegmentedControl<T>> createState() => _AppSegmentedControlState<T>();
}

class _AppSegmentedControlState<T> extends State<AppSegmentedControl<T>> {
  final FocusNode _focus = FocusNode(debugLabel: 'AppSegmentedControl');
  bool _focused = false;

  @override
  void initState() {
    super.initState();
    _focus.addListener(_onFocus);
  }

  @override
  void dispose() {
    _focus.removeListener(_onFocus);
    _focus.dispose();
    super.dispose();
  }

  void _onFocus() => setState(() => _focused = _focus.hasFocus);

  int get _index => widget.segments.indexWhere((AppSegment<T> s) => s.value == widget.value);

  void _move(int delta) {
    final int count = widget.segments.length;
    if (count == 0) {
      return;
    }
    final int current = _index < 0 ? 0 : _index;
    final int next = (current + delta).clamp(0, count - 1);
    if (next != current) {
      widget.onChanged(widget.segments[next].value);
    }
  }

  KeyEventResult _onKey(FocusNode node, KeyEvent event) {
    if (event is! KeyDownEvent && event is! KeyRepeatEvent) {
      return KeyEventResult.ignored;
    }
    final LogicalKeyboardKey key = event.logicalKey;
    if (key == LogicalKeyboardKey.arrowRight || key == LogicalKeyboardKey.arrowDown) {
      _move(1);
      return KeyEventResult.handled;
    }
    if (key == LogicalKeyboardKey.arrowLeft || key == LogicalKeyboardKey.arrowUp) {
      _move(-1);
      return KeyEventResult.handled;
    }
    if (key == LogicalKeyboardKey.home) {
      widget.onChanged(widget.segments.first.value);
      return KeyEventResult.handled;
    }
    if (key == LogicalKeyboardKey.end) {
      widget.onChanged(widget.segments.last.value);
      return KeyEventResult.handled;
    }
    return KeyEventResult.ignored;
  }

  @override
  Widget build(BuildContext context) {
    final ThemeData theme = Theme.of(context);
    return Semantics(
      container: true,
      label: '连接方式',
      child: Focus(
        focusNode: _focus,
        onKeyEvent: _onKey,
        child: Container(
          height: widget.height,
          padding: const EdgeInsets.all(3),
          decoration: BoxDecoration(
            color: theme.colorScheme.surfaceContainer,
            borderRadius: BorderRadius.circular(kRadius),
            border: Border.all(
              color: _focused ? theme.colorScheme.primary : theme.colorScheme.outline,
              width: _focused ? 2 : 1,
            ),
          ),
          child: Row(
            children: <Widget>[
              for (final AppSegment<T> segment in widget.segments)
                Expanded(
                  child: _segment(theme, segment, segment.value == widget.value),
                ),
            ],
          ),
        ),
      ),
    );
  }

  Widget _segment(ThemeData theme, AppSegment<T> segment, bool selected) {
    final Color foreground = selected ? kSurface : kTextSecondaryAa;
    return Padding(
      padding: const EdgeInsets.symmetric(horizontal: 2),
      child: AppTappable(
        borderRadius: kRadiusSm,
        selected: selected,
        semanticLabel: segment.label,
        onTap: selected ? null : () => widget.onChanged(segment.value),
        child: AnimatedContainer(
          duration: const Duration(milliseconds: 120),
          alignment: Alignment.center,
          decoration: BoxDecoration(
            color: selected ? kSidebarActive : Colors.transparent,
            borderRadius: BorderRadius.circular(kRadiusSm),
            boxShadow: selected
                ? const <BoxShadow>[BoxShadow(color: Color(0x1A000000), blurRadius: 4, offset: Offset(0, 1))]
                : null,
          ),
          child: Row(
            mainAxisAlignment: MainAxisAlignment.center,
            mainAxisSize: MainAxisSize.min,
            children: <Widget>[
              if (segment.icon != null) ...<Widget>[
                Icon(segment.icon, size: 16, color: foreground),
                const SizedBox(width: 6),
              ],
              Text(
                segment.label,
                key: segment.key,
                style: uiText(size: kFontSizeBody, weight: FontWeight.w600, color: foreground),
              ),
            ],
          ),
        ),
      ),
    );
  }
}

// ---------------------------------------------------------------------------
// 折叠区
// ---------------------------------------------------------------------------

/// 折叠区（规格 §3 `collapsible-section`）：标题行（图标 + 文字 + 右侧 chevron），
/// 点击或 Enter/Space 展开收起。
class CollapsibleSection extends StatelessWidget {
  const CollapsibleSection({
    super.key,
    required this.title,
    required this.expanded,
    required this.onToggle,
    required this.child,
    this.icon,
    this.trailing,
    this.bodyKey,
  });

  final String title;
  final bool expanded;
  final VoidCallback onToggle;
  final Widget child;
  final IconData? icon;
  final Widget? trailing;
  final Key? bodyKey;

  @override
  Widget build(BuildContext context) {
    final ThemeData theme = Theme.of(context);
    return Container(
      decoration: BoxDecoration(
        color: theme.colorScheme.surfaceContainer,
        borderRadius: BorderRadius.circular(kRadius),
        border: Border.all(color: theme.colorScheme.outline),
      ),
      clipBehavior: Clip.antiAlias,
      child: Column(
        crossAxisAlignment: CrossAxisAlignment.stretch,
        children: <Widget>[
          Semantics(
            expanded: expanded,
            child: AppTappable(
              borderRadius: kRadius,
              semanticLabel: title,
              onTap: onToggle,
              child: Padding(
                padding: const EdgeInsets.symmetric(horizontal: 14, vertical: 10),
                child: Row(
                  children: <Widget>[
                    if (icon != null) ...<Widget>[
                      Icon(icon, size: 16, color: theme.colorScheme.onSurfaceVariant),
                      const SizedBox(width: 8),
                    ],
                    Expanded(
                      child: Text(title, style: theme.textTheme.titleSmall),
                    ),
                    if (trailing != null) trailing!,
                    Icon(
                      expanded ? Icons.expand_less : Icons.expand_more,
                      size: 18,
                      color: theme.colorScheme.onSurfaceVariant,
                    ),
                  ],
                ),
              ),
            ),
          ),
          if (expanded)
            Padding(
              key: bodyKey,
              padding: const EdgeInsets.fromLTRB(14, 0, 14, 12),
              child: child,
            ),
        ],
      ),
    );
  }
}

// ---------------------------------------------------------------------------
// 日志框
// ---------------------------------------------------------------------------

/// 默认收起的日志框（规格 §3 `log-box`）：深色底、等宽、可滚动、最大高 200。
///
/// 为什么默认收起：日志是取证用的，展开一次只是为了确认某一行；常驻展开会把
/// "现在要做的那件事"（配对码/端口/连接按钮）挤出首屏——这正是被用户抱怨过的版面。
class LogBox extends StatefulWidget {
  const LogBox({
    super.key,
    required this.title,
    required this.lines,
    required this.emptyText,
    required this.keyPrefix,
    this.trailing = const <Widget>[],
    this.initiallyExpanded = false,
    this.maxHeight = 200,
    this.onClear,
    this.onOpenAll,
    this.clearHint = kLogClearHint,
  });

  final String title;
  final List<String> lines;
  final String emptyText;

  /// 同一页可能有两处日志框：键前缀让断言能指着其中一处说话。
  final String keyPrefix;
  final List<Widget> trailing;
  final bool initiallyExpanded;
  final double maxHeight;

  /// 一键清空**界面缓冲**。null = 这一处不给清除（没有可清的来源）。
  final VoidCallback? onClear;

  /// 「查看全部」：跳到整页日志。null = 这个入口没有整页日志（独立测试/嵌入模式）。
  final VoidCallback? onOpenAll;

  /// 清除按钮的说明：日志文件在磁盘上，清缓冲不等于删文件。
  final String clearHint;

  @override
  State<LogBox> createState() => _LogBoxState();
}

class _LogBoxState extends State<LogBox> {
  late bool _expanded = widget.initiallyExpanded;

  @override
  Widget build(BuildContext context) {
    final bool empty = widget.lines.isEmpty;
    return Container(
      decoration: BoxDecoration(
        color: kLogBg,
        borderRadius: BorderRadius.circular(kRadius),
      ),
      padding: const EdgeInsets.fromLTRB(16, 10, 16, 10),
      child: Column(
        crossAxisAlignment: CrossAxisAlignment.stretch,
        children: <Widget>[
          Row(
            children: <Widget>[
              Icon(Icons.terminal, size: 15, color: kLogMuted),
              const SizedBox(width: 8),
              Text(
                widget.title,
                key: Key('${widget.keyPrefix}Title'),
                style: uiText(size: 12, weight: FontWeight.w600, color: kLogMuted),
              ),
              const SizedBox(width: 8),
              Text(
                '${widget.lines.length} 行',
                style: uiText(size: 11, color: kLogMuted),
              ),
              const Spacer(),
              ...widget.trailing,
              if (widget.onClear != null)
                IconButton(
                  key: Key('${widget.keyPrefix}Clear'),
                  tooltip: widget.clearHint,
                  style: IconButton.styleFrom(foregroundColor: kLogMuted),
                  onPressed: empty ? null : widget.onClear,
                  icon: const Icon(Icons.delete_sweep_outlined, size: 16),
                ),
              if (widget.onOpenAll != null)
                TextButton(
                  key: Key('${widget.keyPrefix}OpenAll'),
                  onPressed: widget.onOpenAll,
                  style: TextButton.styleFrom(
                    foregroundColor: kLogMuted,
                    minimumSize: const Size(0, 28),
                    padding: const EdgeInsets.symmetric(horizontal: 8),
                  ),
                  child: Text(
                    '查看全部',
                    style: uiText(size: 11, weight: FontWeight.w600, color: kLogMuted),
                  ),
                ),
              TextButton(
                key: Key('${widget.keyPrefix}Toggle'),
                onPressed: () => setState(() => _expanded = !_expanded),
                style: TextButton.styleFrom(
                  foregroundColor: kLogMuted,
                  minimumSize: const Size(0, 28),
                  padding: const EdgeInsets.symmetric(horizontal: 10),
                  side: const BorderSide(color: kLogBorder),
                  shape: RoundedRectangleBorder(borderRadius: BorderRadius.circular(4)),
                ),
                child: Text(
                  _expanded ? '收起' : '展开',
                  style: uiText(size: 11, weight: FontWeight.w600, color: kLogMuted),
                ),
              ),
            ],
          ),
          // 空态不受折叠影响：没有内容时"展开"没有意义，而清完日志的那一下
          // 用户看到的必须是"没有了"，不是一片空白加一个还能点的按钮。
          if (empty)
            Padding(
              padding: const EdgeInsets.only(top: 8),
              child: Text(
                widget.emptyText,
                key: Key('${widget.keyPrefix}Empty'),
                style: uiText(size: 12, color: kLogMuted),
              ),
            )
          else if (_expanded)
            Padding(
              padding: const EdgeInsets.only(top: 8),
              child: Container(
                key: Key('${widget.keyPrefix}Box'),
                constraints: BoxConstraints(maxHeight: widget.maxHeight),
                child: SingleChildScrollView(
                  key: Key('${widget.keyPrefix}Scroll'),
                  reverse: true,
                  child: SelectableText(
                    widget.lines.join('\n'),
                    key: Key('${widget.keyPrefix}Text'),
                    style: uiText(
                      size: 11,
                      height: 1.6,
                      color: kLogText,
                    ).copyWith(fontFamily: kMonoFontFamily, fontFamilyFallback: kMonoFontFallback),
                  ),
                ),
              ),
            ),
        ],
      ),
    );
  }
}

// ---------------------------------------------------------------------------
// 提示条 / 值行
// ---------------------------------------------------------------------------

/// 浅主色底的解释性提示（规格 §3 `notice`）。
class AppNotice extends StatelessWidget {
  const AppNotice({super.key, this.text = '', this.tone = StatusTone.warning, this.child});

  final String text;
  final StatusTone tone;
  final Widget? child;

  @override
  Widget build(BuildContext context) {
    final ThemeData theme = Theme.of(context);
    final (Color background, Color foreground, Color _) = _toneColors(theme, tone);
    return Container(
      width: double.infinity,
      padding: const EdgeInsets.all(12),
      decoration: BoxDecoration(
        color: background,
        borderRadius: BorderRadius.circular(kRadiusSm),
      ),
      child: DefaultTextStyle(
        style: uiText(size: 12, color: foreground, height: 1.5),
        child: child ?? Text(text),
      ),
    );
  }
}

/// 一行「标签 + 值（可选中/可复制）」。四个页面共用的那一种，不再各写一份。
class ValueRow extends StatelessWidget {
  const ValueRow({
    super.key,
    required this.label,
    required this.value,
    this.keyValue,
    this.mono = true,
    this.fontSize = 13,
    this.letterSpacing,
    this.copyable = true,
    this.copyKey,
    this.labelWidth = 88,
    this.trailing,
  });

  final String label;
  final String value;
  final Key? keyValue;
  final bool mono;
  final double fontSize;
  final double? letterSpacing;
  final bool copyable;

  /// 复制按钮的 key：调用方要断言"这一行能不能复制"时就靠它（同一页有两三行可复制）。
  final Key? copyKey;
  final double labelWidth;
  final Widget? trailing;

  @override
  Widget build(BuildContext context) {
    final ThemeData theme = Theme.of(context);
    return Padding(
      padding: const EdgeInsets.symmetric(vertical: 3),
      child: Row(
        crossAxisAlignment: CrossAxisAlignment.center,
        children: <Widget>[
          SizedBox(
            width: labelWidth,
            child: Text(label, style: theme.textTheme.bodyMedium),
          ),
          Expanded(
            child: SelectableText(
              value,
              key: keyValue,
              style: mono
                  ? uiMono(size: fontSize, letterSpacing: letterSpacing)
                  : uiText(size: fontSize),
            ),
          ),
          if (trailing != null) trailing!,
          if (copyable)
            IconButton(
              key: copyKey,
              tooltip: '复制$label',
              onPressed: value.trim().isEmpty
                  ? null
                  : () => Clipboard.setData(ClipboardData(text: value)),
              icon: const Icon(Icons.copy, size: 16),
            ),
        ],
      ),
    );
  }
}
