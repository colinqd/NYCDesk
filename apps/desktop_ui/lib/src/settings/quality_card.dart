// 画面质量卡：预设 + 「高级」折叠（帧率 / 码率 / 最大宽度 / 捕获源）。
//
// 位置三次变化，每次都是用户定的：
//   2026-12-10 从设置页搬到被控端页（它是被控端的采集参数）；
//   2026-12-18 又搬回设置页，放在「设备信息」卡片下方——被控端页现在只留
//   「选连接方式 → 配对码 → 开启监听」三件事，采集参数不该夹在那三步中间。
//
// 键名仍是 `controlled*`：这些值只有被控端宿主会读（启动参数），换到哪一页都不改
// 归属，键名跟着语义而不是跟着页面走（旧断言与排障记录都按这套名字找）。

import 'dart:async';

import 'package:flutter/material.dart';

import '../controlled/controlled_session_controller.dart';
import '../controlled/listen_port.dart' show kRestartNowLabel;
import '../shell/info_tip.dart';
import '../theme/components.dart';
import 'desktop_settings.dart';

class ControlledQualityCard extends StatefulWidget {
  const ControlledQualityCard({
    super.key,
    required this.settingsStore,
    this.onSettingsChanged,
    this.session,
  });

  /// 写盘用的那一份设置（与设置页、被控页同一个 store）。
  final SettingsStore settingsStore;

  /// 改完把新设置交回壳：宿主启动参数与别的页面读的都是壳手里那一份。
  final ValueChanged<DesktopSettings>? onSettingsChanged;

  /// 正在监听的被控端：有了它才给「立即重启」——改完不重启，正在跑的宿主仍按老参数发画面。
  final ControlledSessionController? session;

  @override
  State<ControlledQualityCard> createState() => _ControlledQualityCardState();
}

class _ControlledQualityCardState extends State<ControlledQualityCard> {
  /// 高级四项默认收起：首屏只给预设。
  bool _advancedOpen = false;
  String? _error;
  String? _notice;

  @override
  Widget build(BuildContext context) {
    final ThemeData theme = Theme.of(context);
    final DesktopSettings settings = widget.settingsStore.current ?? const DesktopSettings();
    final ControlledSettings controlled = settings.controlled;
    final String? migration = settings.qualityMigrationNotice;
    return AppCard(
      key: const Key('controlledQualityCard'),
      title: '画面质量',
      titleTip: const InfoTip(
        // 键名与画面质量在**被控页**信令卡上的那一枚区分开：两张页在同一条
        // IndexedStack 树里共存，同名键会让"这个位置的问号有没有搬对"只验得到一条
        // （人审 NYCD-306 ②）。
        key: Key('settingsQualityTip'),
        message: '分辨率与码率合起来才是"清晰度"：只降码率会得到「码率稳定、字一直是糊的」，'
            '弱网想省流量请降分辨率。改完在下次「开启监听」时生效；'
            '正在跑的被控仍按启动时的那组值发画面。',
      ),
      child: Column(
        crossAxisAlignment: CrossAxisAlignment.stretch,
        children: <Widget>[
          Wrap(
            spacing: 8,
            runSpacing: 8,
            children: <Widget>[
              for (final QualityPreset preset in QualityPreset.values)
                ChoiceChip(
                  key: Key('controlledQualityPreset_${preset.name}'),
                  label: Text(preset.label),
                  selected: controlled.qualityPreset == preset,
                  onSelected: (bool selected) {
                    if (!selected) {
                      return;
                    }
                    unawaited(_apply(controlled.withQualityPreset(preset)));
                  },
                ),
            ],
          ),
          const SizedBox(height: 6),
          Text(
            '当前生效：${describeControlledQuality(controlled)}',
            key: const Key('controlledQualityEffective'),
            style: theme.textTheme.bodySmall,
          ),
          if (migration != null) ...<Widget>[
            const SizedBox(height: 8),
            AppNotice(
              key: const Key('controlledQualityMigrationNotice'),
              tone: StatusTone.warning,
              text: migration,
            ),
          ],
          if (_error != null) ...<Widget>[
            const SizedBox(height: 8),
            Text(
              _error!,
              key: const Key('controlledQualityError'),
              style: theme.textTheme.bodySmall?.copyWith(color: theme.colorScheme.error),
            ),
          ],
          if (_notice != null) ...<Widget>[
            const SizedBox(height: 8),
            AppNotice(
              key: const Key('controlledQualityNotice'),
              tone: StatusTone.warning,
              text: _notice!,
            ),
          ],
          const SizedBox(height: 8),
          CollapsibleSection(
            key: const Key('controlledQualityAdvanced'),
            title: '高级：帧率 / 码率 / 最大宽度 / 捕获源',
            icon: Icons.tune,
            expanded: _advancedOpen,
            onToggle: () => setState(() => _advancedOpen = !_advancedOpen),
            bodyKey: const Key('controlledQualityAdvancedBody'),
            child: Column(
              crossAxisAlignment: CrossAxisAlignment.stretch,
              children: <Widget>[
                const SectionTitle(text: '帧率'),
                const SizedBox(height: 6),
                AppSegmentedControl<int>(
                  key: const Key('controlledFpsSelector'),
                  value: controlled.fps,
                  height: 34,
                  segments: <AppSegment<int>>[
                    for (final int fps in kAllowedFps)
                      AppSegment<int>(
                        value: fps,
                        label: '$fps fps',
                        key: Key('controlledFps-$fps'),
                      ),
                  ],
                  onChanged: (int fps) => unawaited(_apply(controlled.copyWith(fps: fps))),
                ),
                const SizedBox(height: 12),
                DropdownButtonFormField<int>(
                  key: const Key('controlledBitrateDropdown'),
                  value: controlled.bitrateKbps,
                  decoration: const InputDecoration(
                    labelText: '目标码率',
                    helperText: '比地板低会被当场抬到地板；省流量请降分辨率。',
                  ),
                  items: <DropdownMenuItem<int>>[
                    for (final int kbps in kAllowedBitrates)
                      DropdownMenuItem<int>(
                        value: kbps,
                        child: Text(kbps == 0 ? '不限制' : '$kbps kbps'),
                      ),
                  ],
                  onChanged: (int? kbps) {
                    if (kbps == null) {
                      return;
                    }
                    unawaited(_apply(controlled.copyWith(bitrateKbps: kbps)));
                  },
                ),
                const SizedBox(height: 12),
                DropdownButtonFormField<int>(
                  key: const Key('controlledMaxWidthDropdown'),
                  value: controlled.maxWidth,
                  decoration: const InputDecoration(labelText: '分辨率上限'),
                  items: <DropdownMenuItem<int>>[
                    for (final int width in kAllowedMaxWidths)
                      DropdownMenuItem<int>(
                        value: width,
                        child: Text(width == 0 ? '不缩放（原分辨率）' : '≤ $width 宽'),
                      ),
                  ],
                  onChanged: (int? width) {
                    if (width == null) {
                      return;
                    }
                    unawaited(_apply(controlled.copyWith(maxWidth: width)));
                  },
                ),
                const SizedBox(height: 12),
                DropdownButtonFormField<CapturePreference>(
                  key: const Key('controlledCaptureDropdown'),
                  value: controlled.capture,
                  decoration: const InputDecoration(
                    labelText: '捕获源',
                    helperText: '默认「自动」；画不出画面时才逐级换。',
                  ),
                  items: <DropdownMenuItem<CapturePreference>>[
                    for (final CapturePreference value in CapturePreference.values)
                      DropdownMenuItem<CapturePreference>(
                        value: value,
                        child: Text(value.label),
                      ),
                  ],
                  onChanged: (CapturePreference? value) {
                    if (value == null) {
                      return;
                    }
                    unawaited(_apply(controlled.copyWith(capture: value)));
                  },
                ),
              ],
            ),
          ),
          const SizedBox(height: 8),
          Row(
            children: <Widget>[
              Expanded(
                child: Text(
                  '改完在下次「开启监听」时生效；正在运行的被控仍按启动时的那组值发画面。',
                  key: const Key('controlledQualityRestartHint'),
                  style: theme.textTheme.bodySmall,
                ),
              ),
              if (widget.session?.isListening ?? false)
                TextButton(
                  key: const Key('controlledQualityRestartButton'),
                  onPressed: (widget.session?.inventoryBusy ?? false)
                      ? null
                      : () => unawaited(widget.session!.restartHost()),
                  child: const Text(kRestartNowLabel),
                ),
            ],
          ),
        ],
      ),
    );
  }

  /// 画质写盘：与端口/配对码同一条路（同一个 store、同一个回调），不用按保存。
  ///
  /// 违规组合（码率低于该分辨率的地板）在这里就纠正并当面说清，与宿主启动时的兜底
  /// 同一条规则（[fixQualityFloor]）：非法值一旦留在盘上，下一次启动又是一屏幕糊字。
  Future<void> _apply(ControlledSettings next) async {
    final QualityFloorFix? fix = fixQualityFloor(next.maxWidth, next.bitrateKbps);
    final ControlledSettings fixed =
        fix == null ? next : next.copyWith(bitrateKbps: fix.bitrateKbps);
    final SettingsStore store = widget.settingsStore;
    final DesktopSettings base = store.current ?? const DesktopSettings();
    final DesktopSettings updated = base.copyWith(controlled: fixed);
    try {
      await store.save(updated);
    } on Object catch (error) {
      if (!mounted) {
        return;
      }
      setState(() => _error = '画面质量没能保存：$error');
      return;
    }
    widget.onSettingsChanged?.call(updated);
    if (!mounted) {
      return;
    }
    setState(() {
      _error = null;
      _notice = fix?.message;
    });
  }
}
