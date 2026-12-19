// 信令服务器列表的界面：被控页与配对页**共用同一套**行、对话框与拒绝文案。
//
// 为什么抽成一个文件而不是各写一份：两页的行内操作（选择 / 编辑 / 删除）、pin 状态口径
// 与二次确认文案必须一致；各写一份时，「被控页说缺 pin 不能选、配对页却放行」只是时间问题。
// 这也是 dup 门禁盯的那类复制。

import 'package:flutter/material.dart';

import '../shell/confirm_dialog.dart';
import 'connect_string.dart' show ConnectInputError, parseServerAddress;
import 'signaling_pin_probe.dart';
import 'signaling_servers.dart';
import 'signaling_servers_controller.dart';

/// 列表整块：一行一台、行内操作、底部「＋ 添加服务器…」，以及没保存的建议值那一行。
///
/// 选中一台 = 使用它（被控端立刻用它注册、主控端下次连接用它 lookup），没有单独开关。
class SignalingServerListCard extends StatelessWidget {
  const SignalingServerListCard({
    super.key,
    required this.controller,
    required this.keyPrefix,
    this.pinProbe,
  });

  final SignalingServersController controller;

  /// 身份探测（TOFU）。null = 用真实实现；widget 测试注入假实现，不碰 DLL 与网络。
  final SignalingPinProbe? pinProbe;

  /// 两页的 Key 前缀（`controlled` / `pairing`）：同一个组件出现在两个页面上，
  /// 断言要能指着其中一页说话。
  final String keyPrefix;

  String _key(String suffix) => '$keyPrefix$suffix';

  @override
  Widget build(BuildContext context) {
    return ListenableBuilder(
      listenable: controller,
      builder: (BuildContext context, Widget? _) {
        final ThemeData theme = Theme.of(context);
        final SignalingServerList list = controller.list;
        final SignalingServerEntry? selected = list.selectedEntry;
        return Column(
          crossAxisAlignment: CrossAxisAlignment.stretch,
          children: <Widget>[
            for (final SignalingServerEntry entry in list.servers) ...<Widget>[
              _row(context, theme, entry, selected?.addr == entry.addr),
              const SizedBox(height: 4),
            ],
            if (list.isEmpty) ...<Widget>[
              Text(
                '还没有保存的信令服务器。添加一台（需要它的地址与服务端 pin）之后才能经它连接。',
                key: Key(_key('SignalingServersEmpty')),
                style: theme.textTheme.bodySmall,
              ),
              const SizedBox(height: 4),
            ],
            if (controller.hasUnsavedSuggestion)
              _suggestionRow(context, theme, controller.suggestion!),
            Align(
              alignment: Alignment.centerLeft,
              child: TextButton.icon(
                key: Key(_key('SignalingServerAdd')),
                onPressed: () => _add(context),
                icon: const Icon(Icons.add, size: 18),
                label: const Text('添加服务器…'),
              ),
            ),
            if (controller.warning != null)
              Padding(
                padding: const EdgeInsets.only(top: 4),
                child: Text(
                  controller.warning!,
                  key: Key(_key('SignalingServersWarning')),
                  style: theme.textTheme.bodySmall?.copyWith(color: theme.colorScheme.error),
                ),
              ),
          ],
        );
      },
    );
  }

  Widget _row(
    BuildContext context,
    ThemeData theme,
    SignalingServerEntry entry,
    bool selected,
  ) {
    final bool usable = entry.hasPin;
    return Container(
      key: Key(_key('SignalingServerRow-${entry.addr}')),
      padding: const EdgeInsets.symmetric(horizontal: 10, vertical: 6),
      decoration: BoxDecoration(
        borderRadius: BorderRadius.circular(8),
        color: selected ? theme.colorScheme.primaryContainer : theme.colorScheme.surfaceContainerHighest,
      ),
      child: Row(
        children: <Widget>[
          Icon(
            Icons.dns_outlined,
            size: 18,
            color: usable ? theme.colorScheme.primary : theme.colorScheme.error,
          ),
          const SizedBox(width: 8),
          Expanded(
            child: Column(
              crossAxisAlignment: CrossAxisAlignment.start,
              children: <Widget>[
                Text(entry.title, style: theme.textTheme.bodyMedium),
                Text(
                  '${entry.addr} · ${entry.pinStatus}',
                  style: theme.textTheme.bodySmall,
                ),
              ],
            ),
          ),
          TextButton(
            key: Key(_key('SignalingServerSelect-${entry.addr}')),
            onPressed: selected
                ? null
                : () async {
                    final String? refusal = controller.refusalFor(entry.addr);
                    if (refusal != null) {
                      _refuse(context, refusal);
                      return;
                    }
                    await controller.select(entry.addr);
                  },
            child: Text(selected ? '使用中' : '选择'),
          ),
          IconButton(
            key: Key(_key('SignalingServerEdit-${entry.addr}')),
            tooltip: '编辑',
            icon: const Icon(Icons.edit_outlined, size: 18),
            onPressed: () => _edit(context, entry),
          ),
          IconButton(
            key: Key(_key('SignalingServerDelete-${entry.addr}')),
            tooltip: '删除',
            icon: const Icon(Icons.delete_outline, size: 18),
            onPressed: () => _delete(context, entry),
          ),
        ],
      ),
    );
  }

  Widget _suggestionRow(BuildContext context, ThemeData theme, SignalingSuggestion suggestion) {
    return Container(
      key: Key(_key('SignalingSuggestion')),
      padding: const EdgeInsets.symmetric(horizontal: 10, vertical: 6),
      decoration: BoxDecoration(
        borderRadius: BorderRadius.circular(8),
        border: Border.all(color: theme.colorScheme.outlineVariant),
      ),
      child: Row(
        children: <Widget>[
          const Icon(Icons.auto_awesome_outlined, size: 18),
          const SizedBox(width: 8),
          Expanded(
            child: Column(
              crossAxisAlignment: CrossAxisAlignment.start,
              children: <Widget>[
                const Text('建议值 · 还没保存'),
                Text(
                  '${suggestion.addr} · 来自产物目录的 signaling.json',
                  style: theme.textTheme.bodySmall,
                ),
              ],
            ),
          ),
          TextButton(
            key: Key(_key('SignalingSuggestionSave')),
            onPressed: () => controller.saveSuggestion(),
            child: const Text('保存这台'),
          ),
        ],
      ),
    );
  }

  Future<void> _add(BuildContext context) async {
    final SignalingServerEntry? created = await showSignalingServerDialog(
      pinProbe: pinProbe,
      context,
      bundled: controller.suggestion,
    );
    if (created != null) {
      await controller.upsert(created);
    }
  }

  Future<void> _edit(BuildContext context, SignalingServerEntry existing) =>
      editSignalingServer(context, controller: controller, entry: existing, pinProbe: pinProbe);

  Future<void> _delete(BuildContext context, SignalingServerEntry entry) =>
      deleteSignalingServer(context, controller: controller, entry: entry);
}

/// 重新检测这台的身份（行上的「重新检测」与保存时走同一条 probe）。
///
/// 只更新结论与时刻，**不改 pin**：拿到指纹不等于用户确认过身份，静默落盘 pin
/// 等于替用户信任了一台服务器。拿到了也只记成「待确认」，让他点编辑保存去当面确认。
Future<void> probeSignalingServer(
  BuildContext context, {
  required SignalingServersController controller,
  required SignalingServerEntry entry,
  SignalingPinProbe? pinProbe,
}) async {
  final (String host, int port) = parseServerAddress(entry.addr);
  final SignalingPinProbe probe = pinProbe ?? const NativeSignalingPinProbe();
  final PinProbeResult result = await probe.probe(host, port);
  final String now = DateTime.now().toUtc().toIso8601String();
  final SignalingProbeOutcome outcome = switch (result) {
    PinProbeFound() => SignalingProbeOutcome.unconfirmed,
    PinProbeNoIdentity() => SignalingProbeOutcome.noIdentity,
    PinProbeUnreachable() => SignalingProbeOutcome.unreachable,
  };
  debugPrint('[nycdesk] 信令身份重新检测：${entry.addr} → ${outcome.wire}');
  await controller.upsert(entry.copyWith(lastProbe: outcome, lastProbeAt: now));
}

/// 编辑一台：地址变了就当换了一台机器（先删旧键再写新键）。
Future<void> editSignalingServer(
  BuildContext context, {
  required SignalingServersController controller,
  required SignalingServerEntry entry,
  SignalingPinProbe? pinProbe,
}) async {
  final SignalingServerEntry? edited = await showSignalingServerDialog(
    pinProbe: pinProbe,
    context,
    existing: entry,
    bundled: controller.suggestion,
  );
  if (edited == null) {
    return;
  }
  final bool wasSelected = controller.selectedAddress == entry.addr;
  if (edited.addr != entry.addr) {
    // 改地址 = 换了一台机器：按 addr 覆盖会留下旧的空壳，所以先删旧键再写新的。
    await controller.remove(entry.addr);
  }
  await controller.upsert(edited);
  if (wasSelected && edited.addr != entry.addr && edited.hasPin) {
    await controller.select(edited.addr);
  }
}

/// 删除一台：删除这种动作必须二次确认（误删等于要用户重填一遍地址与身份）。
Future<void> deleteSignalingServer(
  BuildContext context, {
  required SignalingServersController controller,
  required SignalingServerEntry entry,
}) async {
  final bool confirmed = await showConfirmDialog(
    context,
    dialogKey: const Key('signalingServerDeleteDialog'),
    title: Text('删除「${entry.title}」？'),
    content: const Text('删除后这台不再出现在列表里，已连接的会话不受影响。'),
    cancelLabel: '取消',
    cancelKey: const Key('signalingServerDeleteCancel'),
    confirmLabel: '删除',
    confirmKey: const Key('signalingServerDeleteConfirm'),
  );
  if (confirmed) {
    await controller.remove(entry.addr);
  }
}

/// 一台服务器的「管理」行：名字 + 身份状态 + 编辑 / 删除。
///
/// 为什么单独抽出来：被控页 2026-12-18 把整表换成了下拉，条目上的两个操作也跟着消失，
/// 用户加完一台「未确认」的服务器就没法再编辑或删掉它（2026-12-19 现场）。下拉只负责
/// 选，增删改必须另有**看得见**的入口，两个页面共用这一行。
class SignalingServerManageRow extends StatelessWidget {
  const SignalingServerManageRow({
    super.key,
    required this.controller,
    required this.entry,
    required this.keyPrefix,
    this.pinProbe,
    this.selected = false,
    this.onSelect,
  });

  final SignalingServersController controller;
  final SignalingServerEntry entry;

  /// 与 [SignalingServerListCard] 同一套 Key 前缀约定，断言能指着具体一页说话。
  final String keyPrefix;

  final SignalingPinProbe? pinProbe;

  /// 这一台就是当前选中的（下次注册到它）：用行高亮 + 「使用中」标出来，
  /// 而不是在列表上方再写一行「当前：地址 · 身份状态」把同样的字重复一遍。
  final bool selected;

  /// 点这一行 = 选它（下拉已经去掉：同一份信息不再在三个地方各说一遍）。
  /// null = 这一行不可选（比如只做管理、不做选择的场合）。
  final VoidCallback? onSelect;

  String _key(String suffix) => '$keyPrefix$suffix';

  @override
  Widget build(BuildContext context) {
    final ThemeData theme = Theme.of(context);
    return Material(
      key: Key(_key('SignalingServerManage-${entry.addr}')),
      color: selected ? theme.colorScheme.primaryContainer : Colors.transparent,
      borderRadius: BorderRadius.circular(8),
      child: InkWell(
        borderRadius: BorderRadius.circular(8),
        onTap: onSelect,
        child: Padding(
          padding: const EdgeInsets.symmetric(horizontal: 6, vertical: 2),
          child: Row(
      children: <Widget>[
        Icon(
          entry.hasPin ? Icons.verified_user_outlined : Icons.gpp_maybe_outlined,
          size: 16,
          color: entry.hasPin ? theme.colorScheme.primary : theme.colorScheme.error,
        ),
        const SizedBox(width: 8),
        Expanded(
          child: Column(
            crossAxisAlignment: CrossAxisAlignment.start,
            children: <Widget>[
              Text(entry.title, style: theme.textTheme.bodyMedium),
              Text(
                '${entry.addr} · ${entry.pinStatus}',
                key: Key(_key('SignalingServerManageStatus-${entry.addr}')),
                style: theme.textTheme.bodySmall,
              ),
            ],
          ),
        ),
        if (selected)
          Padding(
            padding: const EdgeInsets.only(left: 4),
            child: Text(
              '使用中',
              key: Key(_key('SignalingServerManageSelected-${entry.addr}')),
              style: theme.textTheme.labelMedium?.copyWith(
                color: theme.colorScheme.onPrimaryContainer,
              ),
            ),
          ),
        IconButton(
          key: Key(_key('SignalingServerManageProbe-${entry.addr}')),
          tooltip: '重新检测「${entry.title}」现在的身份状态',
          icon: const Icon(Icons.refresh, size: 18),
          onPressed: () => probeSignalingServer(
            context,
            controller: controller,
            entry: entry,
            pinProbe: pinProbe,
          ),
        ),
        IconButton(
          key: Key(_key('SignalingServerManageEdit-${entry.addr}')),
          tooltip: '编辑「${entry.title}」',
          icon: const Icon(Icons.edit_outlined, size: 18),
          onPressed: () => editSignalingServer(
            context,
            controller: controller,
            entry: entry,
            pinProbe: pinProbe,
          ),
        ),
        IconButton(
          key: Key(_key('SignalingServerManageDelete-${entry.addr}')),
          tooltip: '删除「${entry.title}」',
          icon: const Icon(Icons.delete_outline, size: 18),
          onPressed: () => deleteSignalingServer(
            context,
            controller: controller,
            entry: entry,
          ),
        ),
      ],
          ),
        ),
      ),
    );
  }
}

/// 点了不可用的那一台（没有 pin）时的解释。
///
/// 为什么不是"按钮灰掉就完了"：灰按钮不解释原因，用户会以为程序坏了，然后去找
/// 「跳过校验」这种不存在的开关。理由必须说出来，且不给绕过的入口（规格 §4）。
void _refuse(BuildContext context, String reason) {
  ScaffoldMessenger.of(context).showSnackBar(
    SnackBar(
      key: const Key('signalingServerRefusal'),
      content: Text(reason),
    ),
  );
}

/// 添加 / 编辑对话框；返回 null = 取消。
///
/// 就地校验：错误写在字段下，不弹第二个对话框——第二个对话框会让人以为自己填对了。
Future<SignalingServerEntry?> showSignalingServerDialog(
  BuildContext context, {
  SignalingServerEntry? existing,
  // 探测信令服务器身份（TOFU）。注入是为了让 widget 测试不碰 DLL 与网络；
  // 不注入时用真实实现（独立 isolate 里做一次 TLS 握手）。
  SignalingPinProbe? pinProbe,
  // 发布包 `signaling.json` 的建议值：地址一致就自动带上服务端身份。唯一来源是控制器的
  // suggestion —— 不在这里再读一次盘（同一份配置读两次会得到两个真相）。
  SignalingSuggestion? bundled,
}) =>
    showDialog<SignalingServerEntry>(
      context: context,
      builder: (BuildContext dialogContext) => _SignalingServerDialog(
        existing: existing,
        bundled: bundled,
        pinProbe: pinProbe,
      ),
    );

class _SignalingServerDialog extends StatefulWidget {
  const _SignalingServerDialog({this.existing, this.bundled, this.pinProbe});

  final SignalingServerEntry? existing;
  final SignalingSuggestion? bundled;
  final SignalingPinProbe? pinProbe;

  @override
  State<_SignalingServerDialog> createState() => _SignalingServerDialogState();
}

class _SignalingServerDialogState extends State<_SignalingServerDialog> {
  late final TextEditingController _name =
      TextEditingController(text: widget.existing?.name ?? '');
  late final TextEditingController _addr =
      TextEditingController(text: widget.existing?.addr ?? '');
  late final TextEditingController _pin =
      TextEditingController(text: widget.existing?.pin ?? '');

  String? _addrError;
  String? _pinError;

  @override
  void dispose() {
    _name.dispose();
    _addr.dispose();
    _pin.dispose();
    super.dispose();
  }

  /// 正在向服务器要身份（TOFU）。探测最长 6 秒，这期间按钮要能看出在忙，
  /// 否则用户会以为点了没反应而连点 —— 连点就是连着开两次握手。
  bool _probing = false;

  Future<void> _save() async {
    if (_probing) {
      return;
    }
    final String addrText = _addr.text.trim();
    final String pinText = _pin.text.trim();
    String? addrError;
    if (addrText.isEmpty) {
      addrError = '要填地址，例如 signal.example.com:8443';
    } else {
      try {
        parseServerAddress(addrText);
      } on ConnectInputError catch (error) {
        addrError = error.message;
      }
    }
    String? pinError;
    if (pinText.isNotEmpty && !isValidSignalingPin(pinText)) {
      pinError = 'pin 必须是 64 位十六进制（签发叶子证书的中间 CA SPKI SHA-256）；留空 = 重新探测并确认身份';
    }
    if (addrError != null || pinError != null) {
      setState(() {
        _addrError = addrError;
        _pinError = pinError;
      });
      return;
    }
    // 服务端 pin 由程序决定：内置配置 → 已保存 → 高级手填 → 未确认（这台将不可选）。
    final (SignalingPinSource _, String resolvedPin) = resolveSignalingPin(
      addr: addrText,
      bundledAddr: widget.bundled?.addr,
      bundledPin: widget.bundled?.pin,
      // 地址没变才继承旧 pin：换地址 = 换了一台机器，旧身份不能跟过去。
      // 只有字段仍保留原值时才继承已保存 pin。用户清空字段是在明确请求重新 TOFU；
      // 手填新值也必须能覆盖旧 pin，而不能被 savedPin 的优先级吞掉。
      savedPin: widget.existing != null &&
              widget.existing!.addr == addrText &&
              pinText == widget.existing!.pin
          ? widget.existing!.pin
          : null,
      manualPin: pinText,
    );
    // TOFU（COL-277）：没有 pin 的条目以前只能让用户去服务器界面手抄 64 位十六进制。
    // 这里改成「当面问一次」：握手一次、把服务器出示的指纹摆出来、用户点一次确认就记住。
    //
    // 三条纪律：
    //   * 拿到指纹 ≠ 已信任：这条路径只有用户点了保存才落盘，取消就照旧是「未确认身份」；
    //   * 探测失败不拦保存：服务器可能还没起来，保存条目本身没有副作用；
    //   * 确认后的 pin 随条目落盘，下一次不再问。
    String pin = resolvedPin;
    // 探测结论随条目落盘：三种失败要给三种下一步，不能都写成同一句「未确认」。
    SignalingProbeOutcome? outcome = pin.isEmpty ? widget.existing?.lastProbe : null;
    if (pin.isEmpty) {
      final (String host, int port) = parseServerAddress(addrText);
      final SignalingPinProbe probe = widget.pinProbe ?? const NativeSignalingPinProbe();
      setState(() {
        _probing = true;
      });
      final PinProbeResult result = await probe.probe(host, port);
      if (!mounted) {
        return;
      }
      setState(() {
        _probing = false;
      });
      switch (result) {
        case PinProbeFound(pin: final String found):
          pin = found;
          outcome = null;
        case PinProbeNoIdentity(reason: final String reason):
          // 服务器在，但没给出可用的身份：多半不是 NYCDesk 信令服务。结论进条目，
          // 界面那行会告诉用户下一步该确认什么；原因同时留在日志里备查。
          outcome = SignalingProbeOutcome.noIdentity;
          debugPrint('[nycdesk] 信令身份探测：$addrText 无可用的证书身份（$reason）');
        case PinProbeUnreachable(reason: final String reason):
          outcome = SignalingProbeOutcome.unreachable;
          debugPrint('[nycdesk] 信令身份探测：连不上 $addrText（$reason）');
      }
    }
    if (!mounted) {
      return;
    }
    Navigator.of(context).pop(SignalingServerEntry(
      name: _name.text.trim(),
      addr: addrText,
      pin: pin,
      lastUsed: widget.existing?.lastUsed,
      lastProbe: outcome,
      // 结论要带时刻：没有时间语境的「连不上」会在服务器恢复之后继续说假话。
      lastProbeAt: outcome == null
          ? widget.existing?.lastProbeAt
          : DateTime.now().toUtc().toIso8601String(),
    ));
  }

  /// 服务端身份会从哪来：把**结论**写给用户看，而不是让他去理解 pin 是什么。
  Widget _pinPreview(BuildContext context) {
    final String addrText = _addr.text.trim();
    final (SignalingPinSource source, String _) = resolveSignalingPin(
      addr: addrText,
      bundledAddr: widget.bundled?.addr,
      bundledPin: widget.bundled?.pin,
      savedPin: widget.existing != null &&
              widget.existing!.addr == addrText &&
              _pin.text.trim() == widget.existing!.pin
          ? widget.existing!.pin
          : null,
      manualPin: _pin.text,
    );
    final String text = switch (source) {
      SignalingPinSource.bundled => '服务端身份：内置配置（无需手填）',
      SignalingPinSource.saved => '服务端身份：沿用这条已保存的指纹',
      SignalingPinSource.manual => '服务端身份：按「高级」里手填的指纹',
      SignalingPinSource.none =>
        '还没确认这台服务器的身份：保存后这台不能使用（可以在「高级」里手动指定指纹）',
    };
    return Text(
      text,
      key: const Key('signalingServerPinSource'),
      style: Theme.of(context).textTheme.bodySmall?.copyWith(
            color: source == SignalingPinSource.none
                ? Theme.of(context).colorScheme.error
                : null,
          ),
    );
  }

  @override
  Widget build(BuildContext context) {
    final bool editing = widget.existing != null;
    return AlertDialog(
      key: const Key('signalingServerDialog'),
      title: Text(editing ? '编辑信令服务器' : '添加信令服务器'),
      content: SizedBox(
        width: 420,
        child: Column(
          mainAxisSize: MainAxisSize.min,
          crossAxisAlignment: CrossAxisAlignment.stretch,
          children: <Widget>[
            TextField(
              key: const Key('signalingServerNameField'),
              controller: _name,
              decoration: InputDecoration(
                labelText: '名称（可选）',
                hintText: '例如 生产',
                border: const OutlineInputBorder(),
              ),
            ),
            const SizedBox(height: 12),
            TextField(
              key: const Key('signalingServerAddrField'),
              controller: _addr,
              decoration: InputDecoration(
                labelText: '地址',
                hintText: '例如 signal.example.com:8443',
                errorText: _addrError,
                border: const OutlineInputBorder(),
              ),
              onChanged: (_) {
                setState(() {
                  _addrError = null;
                  // 换了地址 = 换了一台机器：那一格里如果只是原来的旧 pin（用户没手改过），
                  // 必须清掉，否则旧身份会被当成"手填的指纹"钉到新地址上。
                  final SignalingServerEntry? existing = widget.existing;
                  if (existing != null &&
                      _addr.text.trim() != existing.addr &&
                      _pin.text == existing.pin) {
                    _pin.clear();
                  }
                });
              },
            ),
            const SizedBox(height: 12),
            // 服务端身份由程序决定：正常人只填地址。这里只把**结论**说出来。
            _pinPreview(context),
            const SizedBox(height: 4),
            // 高安全场景才需要手打 64 位十六进制：默认收起，不是必经之路。
            ExpansionTile(
              key: const Key('signalingServerAdvancedPin'),
              tilePadding: EdgeInsets.zero,
              childrenPadding: const EdgeInsets.only(top: 4),
              title: Text('高级：手动指定服务端指纹', style: Theme.of(context).textTheme.bodySmall),
              children: <Widget>[
                TextField(
                  key: const Key('signalingServerPinField'),
                  controller: _pin,
                  decoration: InputDecoration(
                    labelText: '服务端指纹（64 位十六进制）',
                    helperText: '信令服务器的中间 CA SPKI SHA-256；留空会重新探测，填了就以这里为准',
                    errorText: _pinError,
                    border: const OutlineInputBorder(),
                  ),
                  onChanged: (_) {
                    setState(() => _pinError = null);
                  },
                ),
              ],
            ),
          ],
        ),
      ),
      actions: <Widget>[
        TextButton(
          key: const Key('signalingServerCancel'),
          onPressed: () => Navigator.of(context).pop(),
          child: const Text('取消'),
        ),
        FilledButton(
          key: const Key('signalingServerSave'),
          onPressed: _save,
          child: const Text('保存'),
        ),
      ],
    );
  }
}
