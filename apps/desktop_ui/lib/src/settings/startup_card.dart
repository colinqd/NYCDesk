// 设置页「启动」卡：开机自启 + 监听自启（用户 2026-12-18 定）。
//
// 两个开关回答的是同一类问题 —— 「这台机器没人坐着的时候，它还该不该能被连上」——
// 所以放在一起，位置在「设备信息 → 画面质量」之后。
//
// 两张真相不是同一个来源，这一点决定了实现：
//   * 开机自启的真相在注册表 / 计划任务里（AutostartController），设置文件里**不存**布尔值。
//     每次读都去问它，把「谁在提供」原样显示出来 —— 这就是用户要的「不生效要能看得出来」：
//     点了开关而注册表没落地时，下一行立刻还是显示未开启，而不是留一个骗人的开关。
//   * 监听自启的真相在设置文件里（DesktopSettings.autoListen）。App 启动时由 main() 读它，
//     走 allow() 那条链路（见 auto_listen.dart），所以三态按钮一上来就是真实的「等待连接」。

import 'dart:async';

import 'package:flutter/material.dart';

import '../connect/link_mode.dart';
import '../controlled/autostart.dart';
import '../theme/components.dart';
import '../theme/desktop_theme.dart';
import 'desktop_settings.dart';

class StartupCard extends StatefulWidget {
  const StartupCard({
    super.key,
    this.autostart,
    required this.settingsStore,
    this.onSettingsChanged,
  });

  /// 开机自启的查询/开关；null = 本端没有这条能力（非 Windows，或测试没注入）。
  final AutostartController? autostart;

  /// 监听自启写盘用（与画面质量卡共用同一份设置文件与同一个回调）。
  final SettingsStore settingsStore;

  /// 写盘后把新设置交回壳：下次起宿主/下次启动读的都是壳手里那一份。
  final ValueChanged<DesktopSettings>? onSettingsChanged;

  @override
  State<StartupCard> createState() => StartupCardState();
}

class StartupCardState extends State<StartupCard> {
  AutostartStatus? _status;
  bool _busy = false;
  String? _notice;

  DesktopSettings get _settings =>
      widget.settingsStore.current ?? const DesktopSettings();

  @override
  void initState() {
    super.initState();
    unawaited(_loadAutostart());
  }

  Future<void> _loadAutostart() async {
    final AutostartController? controller = widget.autostart;
    if (controller == null) {
      return;
    }
    final AutostartStatus status = await controller.query();
    if (!mounted) {
      return;
    }
    setState(() => _status = status);
  }

  Future<void> _toggleAutostart(bool enable) async {
    final AutostartController? controller = widget.autostart;
    if (controller == null || _busy) {
      return;
    }
    setState(() {
      _busy = true;
      _notice = null;
    });
    final AutostartStatus status = enable ? await controller.enable() : await controller.disable();
    if (!mounted) {
      return;
    }
    // 「失败了要说出来」：开关位置由查询结果决定，所以 accept 与否只看 status。
    // 计划任务在管的时候开关本来就是禁用的，走不到这里。
    final String? notice = enable && !status.enabled
        ? '没能写入自启项（现在仍是「${status.owner.label}」）：'
            '注册表写入被拒时通常是被组策略或安全软件拦住了，托盘里也看不出区别。'
        : null;
    setState(() {
      _busy = false;
      _status = status;
      _notice = notice;
    });
  }

  Future<void> _save(DesktopSettings next) async {
    await widget.settingsStore.save(next);
    widget.onSettingsChanged?.call(next);
    if (mounted) {
      setState(() {});
    }
  }

  Future<void> _toggleAutoListen(bool enable) => _save(_settings.copyWith(autoListen: enable));

  Future<void> _setAutoListenMode(LinkMode mode) =>
      _save(_settings.copyWith(autoListenMode: mode));

  @override
  Widget build(BuildContext context) {
    final ThemeData theme = Theme.of(context);
    final DesktopSettings settings = _settings;
    final AutostartStatus? status = _status;
    final bool managedByTask = status?.owner == AutostartOwner.scheduledTask;
    return AppCard(
      key: const Key('settingsStartupCard'),
      title: '启动',
      child: Column(
        crossAxisAlignment: CrossAxisAlignment.stretch,
        children: <Widget>[
          if (widget.autostart == null)
            AppNotice(
              key: const Key('settingsStartupUnavailable'),
              text: '这台机器上没有「开机自启」这一项（只有 Windows 安装版有登录自启项）：'
                  '下面只剩「监听自启」。',
            )
          else ...<Widget>[
            SwitchListTile(
              key: const Key('settingsAutostartSwitch'),
              contentPadding: EdgeInsets.zero,
              dense: true,
              title: const Text('开机自启'),
              subtitle: Text(_autostartSubtitle(status)),
              value: status?.enabled ?? false,
              onChanged: _busy || status == null || managedByTask ? null : _toggleAutostart,
            ),
            if (managedByTask)
              AppNotice(
                key: const Key('settingsAutostartManagedByTask'),
                text: '自启由安装程序注册的计划任务 ${widget.autostart!.taskName} 提供'
                    '（登录即起 + 失败自动重启）。它需要管理员权限，所以这里不给开关；'
                    '要取消请用安装目录下的卸载脚本。',
              ),
            if (_notice != null)
              AppNotice(
                key: const Key('settingsAutostartNotice'),
                tone: StatusTone.error,
                text: _notice!,
              ),
            if (status?.detail != null)
              Padding(
                padding: const EdgeInsets.only(top: 6),
                child: SelectableText(
                  status!.detail!,
                  key: const Key('settingsAutostartDetail'),
                  style: uiMono(size: 12),
                ),
              ),
            const Divider(height: 24),
          ],
          SwitchListTile(
            key: const Key('settingsAutoListenSwitch'),
            contentPadding: EdgeInsets.zero,
            dense: true,
            title: const Text('监听自启'),
            subtitle: const Text('App 启动后立刻开始监听，不必每次手点「开启监听」。默认关闭。'),
            value: settings.autoListen,
            onChanged: _toggleAutoListen,
          ),
          if (settings.autoListen) ...<Widget>[
            const SizedBox(height: 4),
            Row(
              children: <Widget>[
                SizedBox(
                  width: 72,
                  child: Text('启动时用', style: theme.textTheme.bodyMedium),
                ),
                Expanded(
                  child: AppSegmentedControl<LinkMode>(
                    key: const Key('settingsAutoListenMode'),
                    segments: <AppSegment<LinkMode>>[
                      for (final LinkMode mode in LinkMode.values)
                        AppSegment<LinkMode>(
                          value: mode,
                          label: mode.label,
                          key: Key('settingsAutoListenMode_${mode.name}'),
                        ),
                    ],
                    value: settings.autoListenMode,
                    onChanged: _setAutoListenMode,
                  ),
                ),
              ],
            ),
            const SizedBox(height: 8),
            Text(
              '自启后的监听与手点「开启监听」是同一条链路：被控端页的灯和按钮会直接进'
              '「等待连接」。配对码必须是设置里固定过的那个 —— 没有码时监听会被拒，'
              '原因显示在被控端页（不会静默）。',
              key: const Key('settingsAutoListenHint'),
              style: theme.textTheme.bodySmall,
            ),
          ],
        ],
      ),
    );
  }

  /// 开关下面那一行：谁在提供自启、现在是不是真的开着。
  ///
  /// 查询还没回来时**不猜**（写「正在查询…」而不是先显示"关"）：用户在设置页看到的每一个字
  /// 都该是查出来的结果，否则「点了没生效」这件事就会被一个乐观的初值盖住。
  String _autostartSubtitle(AutostartStatus? status) {
    if (status == null) {
      return '正在查询…';
    }
    return status.enabled ? status.owner.label : '未开启：登录后不会自动运行本程序';
  }
}
