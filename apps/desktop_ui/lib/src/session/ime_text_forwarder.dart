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
    this.onPendingChanged,
    this.composing,
    this.takePhysicalKeyMark,
    this.dedupKeyEchoOnHost = false,
  });

  /// 会话可操作时为 true；false 时不接收输入、并清空本地已发记录。
  final bool enabled;

  /// 文本发送回调。返回 FFI 错误码：0 表示成功入队。
  ///
  /// **返回 BUSY 时本 widget 会重试**：文本丢一次就是永久缺字，不能静默丢弃。
  ///
  /// 第三个参数是 coveredKey（这段上屏是哪个物理键的副本，0 = 不是按键产生的）：
  /// 由被控端据此丢掉「同一个键在两条通道上各来一遍」的那一份。网关不支持时传 0，
  /// 本 widget 退回「自己丢副本」的老做法。
  final int Function(String text, int replaceLen, int coveredKey) onText;

  /// 页面上要显示的内容；本 widget 只负责在它上面叠一个透明的输入落点。
  final Widget? child;

  /// 待发内容出现/清空时通知页面（true = 有内容没发出去，需要页面驱动重试）。
  ///
  /// 为什么要回调而不是自己起 Timer：本 widget 可能在帧回调、布局、测试里被
  /// 反复重建，自己持有定时器就有泄漏与「销毁后仍在跑」的风险；重试节奏属于
  /// 页面（它知道会话还在不在、窗口还在不在）。
  final void Function(bool pending)? onPendingChanged;

  /// 组合状态出口：true = 本地输入法正在组合（拼音串还没选字）。
  ///
  /// 转发器据此决定「键盘归谁」：组合期间键盘必须归输入法，物理按键不能再往
  /// 远端灌（否则远端先收到一串拼音，再收到选中的汉字）。
  final ValueNotifier<bool>? composing;

  /// 询问「这一拍有没有物理按键已经走了扫描码通道」，问一次消耗一次；返回那条键的扫描码。
  ///
  /// 物理键在 Windows 上会产生**两条**消息：`WM_KEYDOWN`（→ 扫描码转发）和
  /// `WM_CHAR`（→ 落点文本框里的字符 → 文本通道）。两个通道都发，远端就是
  /// 「aa」。落点收到字符时问一下这个标记拿扫描码，再决定这一份怎么处理：
  ///   * 网关支持 coveredKey（DLL ABI ≥ v1.15）：**照发**并带上扫描码，由被控端按
  ///     「这条键真的注入成功过」去重。判据在被控端是事实，不会因为帧边界猜错；
  ///     万一那条 Key 帧丢了，文本这一份正好补上，一个字都不少。
  ///   * 网关不支持：[_revertToSent] 自己丢（老做法，唯一能做的）。
  final int? Function()? takePhysicalKeyMark;

  /// true = 副本带 coveredKey 交给被控端去重（DLL ABI ≥ v1.15）。
  ///
  /// false 时只能由客户端自己丢：那个字符已经由扫描码送到远端了，再经文本通道发一遍就是「aa」。
  final bool dedupKeyEchoOnHost;

  @override
  State<ImeTextForwarder> createState() => ImeTextForwarderState();
}

/// 公开 State：页面要用 `GlobalKey` 驱动 [retryPending]（BUSY 重试由页面排程）。
class ImeTextForwarderState extends State<ImeTextForwarder> {
  final TextEditingController _controller = TextEditingController();
  final FocusNode _focusNode = FocusNode(debugLabel: 'nycdesk-ime');

  @override
  void initState() {
    super.initState();
    _controller.addListener(_onControllerChanged);
    _claimFocusIfEnabled();
  }

  /// 上一次看到的落点值（文本 + 组合区间）。
  ///
  /// 监听 controller 而不是 `TextField.onChanged`：IME 选字上屏时，引擎先发一条
  /// 「结果串 + composing 仍覆盖它」，再发一条「文本不变、composing 收起」；
  /// 后一条 `EditableText` 不会调 `onChanged`（只有文本变了才调），只靠 onChanged
  /// 会永远收不到这次上屏，直到切英文再打字时把整段补发出去（NYCD-437）。
  TextEditingValue _lastValue = TextEditingValue.empty;

  /// 已经成功发给远端的文本前缀。
  ///
  /// 只记「已发出去的部分」而不是整段 controller 内容：差分要以远端实际状态为基准，
  /// 用本地内容做基准会把「发送失败的部分」当成已发，导致后续差分漏字。
  String _sent = '';

  /// 队满重试的待发内容；null 表示没有待发。
  String? _pending;

  /// 待发内容对应的 coveredKey（0 = 不是物理键副本）。
  ///
  /// 必须跟待发内容一起记：首次带凭据发送遇 BUSY 后，重试若把凭据丢了，
  /// 被控端会把同一字符再插一遍（扫描码通道已经注入过），远端出现「aa」。
  int _pendingCoveredKey = 0;

  /// 待发内容（页面据此判断要不要继续重试）；null = 没有待发。
  String? get pendingText => _pending;

  @override
  void didUpdateWidget(ImeTextForwarder oldWidget) {
    super.didUpdateWidget(oldWidget);
    if (oldWidget.enabled && !widget.enabled) {
      // 会话断开：清空本地基准，避免重连后差分把旧内容当成「已发」而漏掉新输入。
      _sent = '';
      _pending = null;
      _pendingCoveredKey = 0;
      widget.composing?.value = false;
      widget.onPendingChanged?.call(false);
      _controller.clear();
    }
    if (!oldWidget.enabled && widget.enabled) {
      // 重连：焦点要自己拿回来。autofocus 只在首次挂载生效，而断开期间用户
      // 可能已经点了别处——不重取焦点，输入法要等用户点一下页面才工作。
      _claimFocusIfEnabled();
    }
  }

  /// 让 IME 落点拿到焦点（挂载时与重连时各一次）。
  ///
  /// 为什么放到帧回调里：`initState` 阶段节点还没挂进焦点树，`requestFocus()`
  /// 会静默失败；`enabled` 刚由 false 变 true 时 `TextField` 这一帧才变成可聚焦。
  void _claimFocusIfEnabled() {
    if (!widget.enabled) {
      return;
    }
    WidgetsBinding.instance.addPostFrameCallback((_) {
      if (mounted && widget.enabled) {
        _focusNode.requestFocus();
      }
    });
  }

  /// 让落点重新拿焦点：挂载与重连之外的场景（捕获态里用户点过面板文本框、
  /// 或 Tab 把焦点移走后点回画面）由会话页在画面按下时驱动这一下，把键盘
  /// 归属钉回落点。不主动抢：只有会话页在「用户点了画面」这条路径上调用。
  ///
  /// 同步 requestFocus：调用点已在事件回调或帧末、节点已挂树。若沿用
  /// [_claimFocusIfEnabled] 的帧末回调，收回会多等一帧——远端画面静止时
  /// 帧 ticker 最长 1 秒，那一段按键会丢。
  void claimFocus() {
    if (mounted && widget.enabled) {
      _focusNode.requestFocus();
    }
  }

  @override
  void dispose() {
    _controller.removeListener(_onControllerChanged);
    _controller.dispose();
    _focusNode.dispose();
    super.dispose();
  }

  /// controller 变化入口：只在文本或组合区间真的变了时才处理。
  ///
  /// 光标/选区单独变化也会触发 controller 监听，但那不是上屏，跳过以免在
  /// BUSY 退避期间被选区变化提前重试。
  void _onControllerChanged() {
    final TextEditingValue value = _controller.value;
    final bool changed = value.text != _lastValue.text ||
        value.composing != _lastValue.composing;
    _lastValue = value;
    if (changed) {
      _onChanged();
    }
  }

  /// 把落点值里「已经上屏」的部分取出来：composing 区间是还在本地预编辑的拼音，
  /// 不属于远端文本。
  String _committedText(TextEditingValue value) {
    final TextRange composing = value.composing;
    if (composing.isCollapsed) {
      return value.text;
    }
    if (!composing.isValid || composing.end > value.text.length) {
      return value.text;
    }
    return value.text.replaceRange(composing.start, composing.end, '');
  }

  /// IME 内容变化时调用：算出该发给远端的增量，并处理回改。
  void _onChanged() {
    if (!widget.enabled) {
      return;
    }
    final TextEditingValue value = _controller.value;
    // 组合中（拼音串还没选字）：拼音串本身留在本地预编辑，不能发出去。
    // 但 composing 区间之外已经上屏的前缀（连续输入时上一段已选字）必须外发。
    final bool composingNow = !value.composing.isCollapsed;
    widget.composing?.value = composingNow;
    final String committed = _committedText(value);
    if (committed == _sent) {
      return; // 无变化（例如只移动了光标）
    }
    if (composingNow) {
      _dispatch(committed);
      return;
    }
    final int? keyEcho = widget.takePhysicalKeyMark?.call();
    if (keyEcho != null) {
      // 这一拍有物理按键刚走过扫描码通道，落点里的这个字符是它的副本（WM_CHAR）。
      // 能交给被控端去重时（且形态是「正好多出一个字符」）带凭据照发：即使那条 Key 帧
      // 丢了，这一份也补得上，一个字都不少。其余情况退回「自己丢」。
      if (widget.dedupKeyEchoOnHost &&
          committed.length == _sent.length + 1 &&
          committed.startsWith(_sent)) {
        _send(
          committed.substring(_sent.length),
          0,
          target: committed,
          coveredKey: keyEcho,
        );
        return;
      }
      // 回退到远端基准，否则下一拍差分会把副本补发出去。
      _revertToSent();
      return;
    }
    _dispatch(committed);
  }

  /// 把落点内容回退到「远端已有内容」，同时不动远端基准。
  void _revertToSent() {
    if (_controller.text == _sent) {
      return;
    }
    _controller.value = TextEditingValue(
      text: _sent,
      selection: TextSelection.collapsed(offset: _sent.length),
    );
  }

  /// 把已上屏内容 [target] 与 [_sent] 做差分并发送。
  ///
  /// [notifyPending] 只在「用户又输入了」这条路径上为 true：重试失败不能反过来
  /// 通知页面「又出现待发了」，否则页面每次重试都会重置退避计数，上限就形同虚设。
  void _dispatch(String target, {bool notifyPending = true, int coveredKey = 0}) {
    if (target.startsWith(_sent)) {
      // 纯追加：最常见路径（正常打字、选字上屏）。
      final String added = target.substring(_sent.length);
      if (added.isEmpty) {
        return;
      }
      _send(added, 0, target: target, coveredKey: coveredKey, notifyPending: notifyPending);
      return;
    }
    // 不是前缀 → IME 回改了已上屏内容。找公共前缀，把后面不同的部分替换掉。
    final int common = _commonPrefix(_sent, target);
    final int removed = _sent.length - common; // 要删的 UTF-16 码元数
    final String added = target.substring(common);
    if (removed == 0 && added.isEmpty) {
      return;
    }
    _send(added, removed, target: target, coveredKey: coveredKey, notifyPending: notifyPending);
  }

  /// 发送并更新基准；遇 BUSY 记下来等下一拍重试。
  void _send(
    String text,
    int replaceLen, {
    required String target,
    int coveredKey = 0,
    bool notifyPending = true,
  }) {
    final int code = widget.onText(text, replaceLen, coveredKey);
    if (code == 0) {
      // 成功：基准推进到「已上屏目标」。不能用 controller 的当前值——组合中
      // 它包含还没上屏的拼音，会把预编辑内容误当成已发。
      _sent = target;
      if (_pending != null) {
        _pending = null;
        _pendingCoveredKey = 0;
        widget.onPendingChanged?.call(false);
      }
      return;
    }
    // 失败（含 BUSY 队满）：基准**不推进**，把目标内容记下来重试。
    // 这样下一次 _onChanged 的差分仍然相对「远端真实已有的内容」计算，不会漏字。
    final bool hadPending = _pending != null;
    _pending = target;
    _pendingCoveredKey = coveredKey;
    if (notifyPending && !hadPending) {
      widget.onPendingChanged?.call(true);
    }
  }

  /// 重试待发内容（由页面在帧回调里驱动，避免 Timer 泄漏）。
  ///
  /// 返回 true 表示**重试之后仍然没发出去**（页面据此决定继续退避还是停手）。
  bool retryPending() {
    final String? target = _pending;
    if (target == null || !widget.enabled) {
      return false;
    }
    _dispatch(target, notifyPending: false, coveredKey: _pendingCoveredKey);
    return _pending != null;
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
          // 落点**不吃**默认的 onTapOutside：Windows 上 TextField 点外默认
          // 无条件 unfocus，而事件分发是先深层（画面按下 → 会话页收焦点）
          // 后根（TapRegionSurface → tap outside unfocus），同一轮事件里
          // 默认行为会把会话页刚收回的焦点原样撤掉（NYCD-434 high：撤完
          // 焦点落 FocusScope，KeyboardForwarder 收不到键，点画面等于白点）。
          // 键盘归属由会话页统一管（_enterCapture/_exitCapture），这里让位；
          // 面板文本框不受影响，它保留默认行为（点外面就交还焦点）。
          onTapOutside: (PointerDownEvent _) {},
          decoration: const InputDecoration(
            border: InputBorder.none,
            isCollapsed: true,
            contentPadding: EdgeInsets.zero,
          ),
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
