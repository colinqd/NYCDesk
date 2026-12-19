/// 「成功连接过的设备」卡片（主控端页面底部）。
///
/// 为什么它是一张独立的卡而不是塞进「连接方式」：
///   * 「连接方式」回答"这一次连谁、怎么连"——字段、分段、按钮都在里面；
///   * 这一张回答"我以前连上过谁、他们现在还在不在"——只由连接成功写入，用户不在这里填。
///
/// 在线探测的节奏与颗粒度是本卡的核心约束（用户 2026-12-19 02:28）：直连条目每 15 秒
/// 连一次那个地址，页面不可见（切到别的页签 / 窗口在后台）一律停——不留一条在后台
/// 扫用户设备的定时器。信令条目本机查不到（见 `probeDeviceOnline` 的理由），显示
/// 「最近在线」而不是一个假的离线。
library;

import 'dart:async';

import 'package:flutter/material.dart';

import '../shell/info_tip.dart';
import '../theme/components.dart';
import '../theme/desktop_theme.dart';
import 'device_history.dart';
import 'device_online.dart';

/// 一条记录的探测函数；测试注入同步假实现。
typedef DeviceProbe = Future<DeviceOnlineState> Function(DeviceHistoryEntry entry);

class DeviceHistoryCard extends StatefulWidget {
  const DeviceHistoryCard({
    super.key,
    required this.history,
    required this.onDelete,
    required this.onClear,
    this.visible = true,
    this.probe,
    this.pollInterval = kDeviceProbeInterval,
  });

  final DeviceHistory history;

  /// 删一条（键是 [DeviceHistoryEntry.dedupeKey]）。二次确认在页面层做：
  /// 与「被控端地址」列表的删除走同一处确认弹窗，两处口径一致。
  final Future<void> Function(String dedupeKey) onDelete;

  /// 清空全部（同样由页面层二次确认）。
  final Future<void> Function() onClear;

  /// 这张卡此刻是否真的让人看得见：壳切到别的页签时为 false，轮询随之停。
  final bool visible;

  /// null = 用真实 TCP 探测。
  final DeviceProbe? probe;

  final Duration pollInterval;

  @override
  State<DeviceHistoryCard> createState() => _DeviceHistoryCardState();
}

class _DeviceHistoryCardState extends State<DeviceHistoryCard> with WidgetsBindingObserver {
  final DeviceOnlineTable _online = DeviceOnlineTable();
  Timer? _timer;

  /// 同一时刻只允许一批探测在飞：弱网下一次探测可能比间隔还久，堆起来就是自己打自己。
  bool _probing = false;

  /// 窗口是否在前台（最小化 / 切到后台时停掉轮询）。
  bool _resumed = true;

  bool get _needsPolling =>
      widget.visible &&
      _resumed &&
      widget.history.entries.any((DeviceHistoryEntry entry) => !entry.viaSignaling);

  @override
  void initState() {
    super.initState();
    WidgetsBinding.instance.addObserver(this);
    final AppLifecycleState? state = WidgetsBinding.instance.lifecycleState;
    // 桌面端启动瞬间拿到的是 null（还没收到第一帧）：当成前台，否则列表一上来就没有状态。
    _resumed = state == null || state == AppLifecycleState.resumed;
    _syncPolling();
  }

  @override
  void didUpdateWidget(DeviceHistoryCard oldWidget) {
    super.didUpdateWidget(oldWidget);
    final bool entriesChanged = !_sameEntries(oldWidget.history, widget.history);
    if (entriesChanged) {
      _online.retainOnly(widget.history.entries);
    }
    if (entriesChanged || oldWidget.visible != widget.visible) {
      _syncPolling();
    }
  }

  @override
  void didChangeAppLifecycleState(AppLifecycleState state) {
    final bool resumed = state == AppLifecycleState.resumed;
    if (resumed == _resumed) {
      return;
    }
    _resumed = resumed;
    _syncPolling();
  }

  @override
  void dispose() {
    WidgetsBinding.instance.removeObserver(this);
    _timer?.cancel();
    _timer = null;
    super.dispose();
  }

  bool _sameEntries(DeviceHistory left, DeviceHistory right) {
    if (left.entries.length != right.entries.length) {
      return false;
    }
    for (int i = 0; i < left.entries.length; ++i) {
      final DeviceHistoryEntry a = left.entries[i];
      final DeviceHistoryEntry b = right.entries[i];
      if (a.dedupeKey != b.dedupeKey || a.lastConnectedAt != b.lastConnectedAt) {
        return false;
      }
    }
    return true;
  }

  /// 按"该不该探"开停定时器；开的时候立刻先探一次（刚打开页面不该等一个周期）。
  void _syncPolling() {
    final bool wanted = _needsPolling;
    if (!wanted) {
      _timer?.cancel();
      _timer = null;
      return;
    }
    unawaited(_probeAll());
    _timer ??= Timer.periodic(widget.pollInterval, (_) => unawaited(_probeAll()));
  }

  Future<void> _probeAll() async {
    if (_probing || !mounted) {
      return;
    }
    _probing = true;
    try {
      final DeviceProbe probe = widget.probe ?? (DeviceHistoryEntry entry) => probeDeviceOnline(entry);
      final List<DeviceHistoryEntry> direct = <DeviceHistoryEntry>[
        for (final DeviceHistoryEntry entry in widget.history.entries)
          if (!entry.viaSignaling) entry,
      ];
      for (final DeviceHistoryEntry entry in direct) {
        final DeviceOnlineState state = await probe(entry);
        if (!mounted) {
          return;
        }
        setState(() {
          _online.put(entry.dedupeKey, DeviceProbeResult(state: state, checkedAt: DateTime.now()));
        });
      }
    } finally {
      _probing = false;
      _online.retainOnly(widget.history.entries);
    }
  }

  @override
  Widget build(BuildContext context) {
    final ThemeData theme = Theme.of(context);
    final bool hasEntries = widget.history.entries.isNotEmpty;
    return AppCard(
      key: const Key('deviceHistoryCard'),
      title: '成功连接过的设备',
      titleTip: const InfoTip(
        key: Key('deviceHistoryTip'),
        message: '连上之后自动记一条：设备名、地址、当时用的配对码。'
            '直连的设备每 15 秒连一次看还在不在；经服务器连上的由服务器中转，'
            '本机查不到在线状态，只显示最近一次连上的时间。',
      ),
      trailing: hasEntries
          ? TextButton(
              key: const Key('deviceHistoryClear'),
              onPressed: () => unawaited(widget.onClear()),
              child: const Text('清空'),
            )
          : null,
      child: hasEntries ? _buildRows(theme) : _buildEmpty(theme),
    );
  }

  Widget _buildEmpty(ThemeData theme) => Padding(
        padding: const EdgeInsets.symmetric(vertical: 10),
        child: Text(
          '还没有连上过任何设备。连上之后这里会记下设备名、地址与配对码，下次不用再翻。',
          key: const Key('deviceHistoryEmpty'),
          style: theme.textTheme.bodySmall,
        ),
      );

  Widget _buildRows(ThemeData theme) => Column(
        crossAxisAlignment: CrossAxisAlignment.stretch,
        children: <Widget>[
          for (final DeviceHistoryEntry entry in widget.history.entries)
            Padding(
              padding: const EdgeInsets.only(bottom: 4),
              child: _buildRow(theme, entry),
            ),
        ],
      );

  Widget _buildRow(ThemeData theme, DeviceHistoryEntry entry) {
    final DeviceProbeResult? result = _online[entry.dedupeKey];
    return Container(
      key: Key('deviceHistoryRow-${entry.dedupeKey}'),
      padding: const EdgeInsets.symmetric(horizontal: 10, vertical: 8),
      decoration: BoxDecoration(
        color: theme.colorScheme.surfaceContainerLow,
        borderRadius: BorderRadius.circular(kRadiusSm),
        border: Border.all(color: theme.colorScheme.outline),
      ),
      child: Row(
        children: <Widget>[
          Icon(
            entry.viaSignaling ? Icons.cloud_outlined : Icons.computer_outlined,
            size: 16,
            color: theme.colorScheme.onSurfaceVariant,
          ),
          const SizedBox(width: 8),
          Expanded(
            child: Column(
              crossAxisAlignment: CrossAxisAlignment.start,
              children: <Widget>[
                Text(entry.displayName, style: theme.textTheme.titleSmall),
                Text(
                  _factsLine(entry, result),
                  key: Key('deviceHistoryFacts-${entry.dedupeKey}'),
                  style: theme.textTheme.bodySmall,
                ),
              ],
            ),
          ),
          if (!entry.viaSignaling) _onlineBadge(result),
          IconButton(
            key: Key('deviceHistoryRemove-${entry.dedupeKey}'),
            tooltip: '删除「${entry.displayName}」这条记录',
            icon: const Icon(Icons.delete_outline, size: 16),
            onPressed: () => unawaited(widget.onDelete(entry.dedupeKey)),
          ),
        ],
      ),
    );
  }

  /// 一行事实：地址 · 配对码 · 最近连接/最近在线。
  ///
  /// 信令条目写「最近在线」而不是「在线」：那是本机能给出的唯一时刻，写成"在线"
  /// 就是在说一件没有观测过的事。
  String _factsLine(DeviceHistoryEntry entry, DeviceProbeResult? result) {
    final List<String> parts = <String>[
      entry.address,
      entry.code.isEmpty ? '配对码（未记录）' : '配对码 ${entry.code}',
    ];
    if (entry.viaSignaling) {
      final String server = entry.signalingServer == null ? '' : ' · 经 ${entry.signalingServer}';
      parts.add('最近在线 ${deviceHistoryTimestamp(entry.lastConnectedAt)}$server');
    } else {
      parts.add('最近连接 ${deviceHistoryTimestamp(entry.lastConnectedAt)}');
    }
    return parts.join(' · ');
  }

  /// 直连条目的在线徽标：绿=在线、灰=离线、黄=正在查（第三种答案不许画成否定）。
  Widget _onlineBadge(DeviceProbeResult? result) {
    final (String label, StatusTone tone) = switch (result?.state) {
      DeviceOnlineState.online => ('在线', StatusTone.ok),
      DeviceOnlineState.offline => ('离线', StatusTone.neutral),
      DeviceOnlineState.unknown => ('未查到', StatusTone.warning),
      null => ('检测中', StatusTone.progress),
    };
    return Padding(
      padding: const EdgeInsets.only(right: 4),
      child: StatusBadge(
        key: Key('deviceHistoryOnline-$label'),
        label: label,
        tone: tone,
      ),
    );
  }
}
