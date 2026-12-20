// 设置页：只放**全局项**（与某个角色无关、也不在那两页上重复出现的东西）。
//
// 结构（用户 2026-12-10 定，COL-249；2026-12-18 加回画面质量与「启动」）：设置页只剩一张「通用」卡：
//   设备信息 · 画面质量 · 启动（开机自启 / 监听自启） · 安全与身份（身份 / manifest / 信任来源）
//   · 远程解锁服务 · 关于
//
// 为什么把其余四组整段删掉：它们全都在别的页面有一份**可编辑**的同名入口，
// 两个入口只会让用户看到两个不同的值，然后以为"改了没生效"。
//   * 监听端口 / 配对码 / TLS / 媒体授权 → 被控端页（那一页才是动作发生的地方，
//     而且改完要重启被控才能生效，提示必须紧挨着「开启监听」）；
//   * 历史连接（被控端地址列表）与信令服务器列表 → 主控端页；信令服务器列表在被控端页也有一份；
//   * 端点地址手填 → 早已被信令服务器列表取代。
// 删除依据与逐项落点见 `reports/COL-249.md`。
//
// 2026-12-14（用户明令）：诊断叠加层整段删除（设置项、会话内开关、两处叠加层）。
// 这一页因此不再写任何设置文件——它只读初始设置（loadWarning）并做身份/信任/解锁查询。

import 'dart:async';

import 'package:flutter/material.dart';

import '../controlled/autostart.dart';
import '../controlled/controlled_session_controller.dart';
import '../endpoint/endpoint_config.dart';
import '../shell/app_info.dart';
import '../shell/info_tip.dart';
import '../theme/components.dart';
import '../theme/desktop_theme.dart';
import '../trust/desktop_trust.dart';
import '../trust/manifest_trust.dart';
import '../trust/trust_hints.dart';
import '../trust/trust_keys.dart';
import 'desktop_settings.dart';
import 'identity_probe.dart';
import 'manifest_import.dart';
import 'quality_card.dart';
import 'startup_card.dart';
import 'unlock_service_control.dart';

/// 设置页。所有 IO 都是注入的（测试用临时目录 + 假验签器）。
class SettingsPage extends StatefulWidget {
  const SettingsPage({
    super.key,
    this.trust,
    this.identityProbe,
    this.initialSettings = const DesktopSettings(),
    this.onEndpointChanged,
    this.inspectManifest,
    this.unlockService,
    this.settingsStore,
    this.onSettingsChanged,
    this.controlled,
    this.autostart,
  });

  final DesktopTrust? trust;
  final IdentityProbe? identityProbe;

  final DesktopSettings initialSettings;

  /// 端点保存后通知壳（配对页要重新读一次，否则表单还停在上一个地址）。
  final VoidCallback? onEndpointChanged;

  /// 导入验签的注入点：默认读文件并验签（真实 IO）；测试注入一个纯函数结果。
  /// 抽成回调是为了让"验签失败要显示原因"这条能在 widget 测试里断言，
  /// 而真实的验签数学仍由 `manifest_trust.dart` 的实现负责（见 manifest_import_test）。
  final Future<ManifestInspection> Function(String path)? inspectManifest;

  /// 远程解锁服务（SCM）的查询/启停；null = 不显示这一格。
  ///
  /// 它管的是**系统服务**，与任何一种角色都无关，所以留在全局项里。
  final UnlockServiceControl? unlockService;

  /// 设置文件的写入口（画面质量卡改完就落盘）。null = 不画这张卡（测试给的只读快照）。
  final SettingsStore? settingsStore;

  /// 画质写盘后把新设置交回壳：别的页面与宿主启动参数读的都是壳手里那一份。
  final ValueChanged<DesktopSettings>? onSettingsChanged;

  /// 正在监听的被控端：画质卡用它决定要不要给「立即重启」。
  final ControlledSessionController? controlled;

  /// 开机自启的查询/开关（Windows 注册表 Run 键 / 安装脚本的计划任务）。
  /// null = 这台机器没有这条能力（非 Windows），「启动」卡会如实说明而不是画一个假开关。
  final AutostartController? autostart;

  @override
  State<SettingsPage> createState() => _SettingsPageState();
}

class _SettingsPageState extends State<SettingsPage> {
  // ---- 身份 ----
  IdentitySnapshot? _identity;
  String? _identityError;
  bool _identityBusy = false;

  // ---- 信任 ----
  ResolvedTrust? _resolvedTrust;
  String? _trustError;

  /// 失败分类：界面据此给出不同的处置动作（见 trust_hints.dart）。
  ManifestFailure? _trustFailure;
  bool _trustBusy = false;
  final TextEditingController _manifestPath = TextEditingController();
  ManifestInspection? _inspection;
  bool _inspectionBusy = false;
  String? _importMessage;

  String? _settingsWarning;

  UnlockServiceStatus? _unlockStatus;
  String? _unlockMessage;
  UnlockInstallResult? _unlockInstallResult;
  bool _serviceBusy = false;

  // 自动解锁（功能 2）：只有开关与状态行，**没有密码框** —— 口令由宿主在第一次成功的
  // 远程解锁时自己学走（用户 2026-12-19 口径）。
  AutoUnlockStatus? _autoUnlock;
  String? _autoUnlockMessage;
  bool _autoUnlockBusy = false;
  bool _autoUnlockForgetBusy = false;

  @override
  void initState() {
    super.initState();
    _settingsWarning = widget.initialSettings.loadWarning;
    unawaited(_loadTrust());
    unawaited(_loadIdentity());
    unawaited(_loadUnlockService());
    unawaited(_loadAutoUnlock());
  }

  @override
  void dispose() {
    _manifestPath.dispose();
    super.dispose();
  }

  Future<void> _loadIdentity() async {
    final IdentityProbe? probe = widget.identityProbe;
    if (probe == null) {
      return;
    }
    try {
      final IdentitySnapshot snapshot = await probe.read();
      if (!mounted) {
        return;
      }
      setState(() {
        _identity = snapshot;
        _identityError = null;
      });
    } on IdentityProbeException catch (error) {
      if (mounted) {
        setState(() => _identityError = error.message);
      }
    }
  }

  /// 重新生成身份：两次确认，第二次把后果逐条写出来。
  ///
  /// 为什么这么重：身份一变，服务端的 TOFU 会把它当成**另一台设备**拒绝掉
  /// （`IDENTITY_CHANGED`），用户必须重新配对。这不是"刷新一下"级别的动作。
  Future<void> _resetIdentity() async {
    final bool? understood = await showDialog<bool>(
      context: context,
      builder:
          (BuildContext context) => AlertDialog(
            key: const Key('settingsIdentityResetDialog1'),
            title: const Text('重新生成设备身份？'),
            content: const Text(
              '身份是这台机器的密钥对。重新生成后：\n\n'
              '· 本机在服务端眼里是一台**新设备**；\n'
              '· 之前配对的设备会因身份变化被拒绝，需要重新配对；\n'
              '· 旧身份对应的密钥容器会被删除，无法恢复。',
            ),
            actions: <Widget>[
              TextButton(
                onPressed: () => Navigator.of(context).pop(false),
                child: const Text('取消'),
              ),
              TextButton(
                key: const Key('settingsIdentityResetContinue'),
                onPressed: () => Navigator.of(context).pop(true),
                child: const Text('我已了解，继续'),
              ),
            ],
          ),
    );
    if (understood != true || !mounted) {
      return;
    }
    final bool? confirmed = await showDialog<bool>(
      context: context,
      builder:
          (BuildContext context) => AlertDialog(
            key: const Key('settingsIdentityResetDialog2'),
            title: const Text('最后确认'),
            content: const Text('现在删除当前身份并立即生成新的一对？'),
            actions: <Widget>[
              TextButton(
                onPressed: () => Navigator.of(context).pop(false),
                child: const Text('取消'),
              ),
              FilledButton(
                key: const Key('settingsIdentityResetConfirm'),
                onPressed: () => Navigator.of(context).pop(true),
                child: const Text('重新生成身份'),
              ),
            ],
          ),
    );
    if (confirmed != true || !mounted) {
      return;
    }
    setState(() => _identityBusy = true);
    try {
      final IdentitySnapshot snapshot = await widget.identityProbe!.reset();
      if (!mounted) {
        return;
      }
      setState(() {
        _identity = snapshot;
        _identityError = snapshot.error;
      });
    } on IdentityProbeException catch (error) {
      if (mounted) {
        setState(() => _identityError = error.message);
      }
    } finally {
      if (mounted) {
        setState(() => _identityBusy = false);
      }
    }
  }

  Future<void> _loadTrust() async {
    final DesktopTrust? trust = widget.trust;
    if (trust == null) {
      return;
    }
    try {
      final ResolvedTrustAndEndpoint resolved = await trust.load();
      if (!mounted) {
        return;
      }
      setState(() {
        _resolvedTrust = resolved.trust;
        _trustError = null;
        _trustFailure = null;
      });
    } on ManifestTrustException catch (error) {
      if (mounted) {
        setState(() {
          _resolvedTrust = null;
          _trustFailure = error.failure;
          _trustError = '${error.failure.label}：${error.detail}';
        });
      }
    } on EndpointConfigException catch (error) {
      if (mounted) {
        setState(() {
          _resolvedTrust = null;
          _trustFailure = null;
          _trustError = '端点配置不可用：${error.message}。'
              '处置：修好运维下发的 endpoint.json（%PROGRAMDATA% 下的 nycdesk 目录，或删除它改用随包默认），再重开本页。';
        });
      }
    }
  }

  /// 导入：先验签，验过才允许写入本机配置。
  Future<void> _inspectManifest() async {
    final DesktopTrust? trust = widget.trust;
    if (trust == null) {
      setState(
        () =>
            _inspection = const ManifestInspection(
              failure: ManifestFailure.malformed,
              detail: '当前入口没有验签能力（缺少 native DLL 或未注入信任来源）',
            ),
      );
      return;
    }
    setState(() {
      _inspectionBusy = true;
      _importMessage = null;
    });
    final Future<ManifestInspection> Function(String) inspect =
        widget.inspectManifest ??
        (String path) => inspectManifestFile(
          path: path,
          keys: builtinKeySet(),
          verifier: trust.verifier,
          now: DateTime.now(),
        );
    try {
      final ManifestInspection inspection = await inspect(_manifestPath.text);
      if (mounted) {
        setState(() => _inspection = inspection);
      }
    } finally {
      if (mounted) {
        setState(() => _inspectionBusy = false);
      }
    }
  }

  Future<void> _applyManifest() async {
    final ManifestInspection? inspection = _inspection;
    final DesktopTrust? trust = widget.trust;
    if (inspection == null || !inspection.ok || trust == null) {
      return;
    }
    setState(() => _trustBusy = true);
    // 目标路径：配置层的 endpoint.json（与信任层同一个路径来源）。
    final String destination = trust.paths.configPath;
    final String? error = await importVerifiedManifest(
      sourcePath: _manifestPath.text,
      destinationPath: destination,
    );
    if (!mounted) {
      return;
    }
    setState(() {
      _trustBusy = false;
      _importMessage = error ?? '已写入 $destination，重新读取生效';
    });
    if (error == null) {
      await _loadTrust();
      widget.onEndpointChanged?.call();
    }
  }

  Future<void> _loadUnlockService() async {
    final UnlockServiceControl? controller = widget.unlockService;
    if (controller == null) {
      return;
    }
    final UnlockServiceStatus status = await controller.query();
    if (mounted) {
      setState(() => _unlockStatus = status);
    }
  }

  Future<void> _loadAutoUnlock() async {
    final UnlockServiceControl? controller = widget.unlockService;
    if (controller == null) {
      return;
    }
    final AutoUnlockStatus status = await controller.queryAutoUnlock();
    if (mounted) {
      setState(() => _autoUnlock = status);
    }
  }

  Future<void> _setAutoUnlock(bool enable) async {
    final UnlockServiceControl? controller = widget.unlockService;
    if (controller == null) {
      return;
    }
    setState(() {
      _autoUnlockBusy = true;
      _autoUnlockMessage = null;
    });
    final AutoUnlockResult result = await controller.setAutoUnlock(enable);
    if (!mounted) {
      return;
    }
    setState(() {
      _autoUnlockBusy = false;
      _autoUnlock = result.status;
      _autoUnlockMessage = result.ok ? null : result.message;
    });
  }

  /// 清除已学密码（改过 Windows 口令之后用）。
  ///
  /// 为什么要确认：这一步删掉的是**唯一**一份能自动解锁的凭据，而且删完要重新打开开关、
  /// 再用主控端手动解锁一次才恢复。误点的代价是当次出差在酒店锁屏后进不了桌面。
  Future<void> _forgetAutoUnlock() async {
    final UnlockServiceControl? controller = widget.unlockService;
    if (controller == null) {
      return;
    }
    final bool? confirmed = await showDialog<bool>(
      context: context,
      builder:
          (BuildContext context) => AlertDialog(
            key: const Key('settingsAutoUnlockForgetDialog'),
            title: const Text('清除已学密码？'),
            content: const Text(
              '这台机器上存下来的那份口令会被删除，之后：\n\n'
              '· 自动解锁暂时不会生效（开关会变成「已关闭」）；\n'
              '· 需要重新打开开关，并用主控端手动解锁成功一次，才会重新学会。\n\n'
              '已经登录的会话不受影响。',
            ),
            actions: <Widget>[
              TextButton(
                onPressed: () => Navigator.of(context).pop(false),
                child: const Text('取消'),
              ),
              FilledButton(
                key: const Key('settingsAutoUnlockForgetConfirm'),
                onPressed: () => Navigator.of(context).pop(true),
                child: const Text('清除'),
              ),
            ],
          ),
    );
    if (confirmed != true || !mounted) {
      return;
    }
    setState(() {
      _autoUnlockForgetBusy = true;
      _autoUnlockMessage = null;
    });
    final AutoUnlockResult result = await controller.forgetAutoUnlock();
    if (!mounted) {
      return;
    }
    setState(() {
      _autoUnlockForgetBusy = false;
      // 失败时**不覆盖**状态：ctl 回的还是盘上那份凭据的真相（可能仍然 learned），
      // 把它当新状态会让状态行显示「已关闭」并把「清除已学密码」按钮藏掉 ——
      // 旧密文还在盘上，用户却失去了唯一的清除入口。
      if (result.ok) {
        _autoUnlock = result.status;
      }
      _autoUnlockMessage = result.ok ? null : result.message;
    });
  }

  Future<void> _setUnlockService(bool enable) async {
    final UnlockServiceControl? controller = widget.unlockService;
    if (controller == null) {
      return;
    }
    setState(() {
      _serviceBusy = true;
      _unlockMessage = null;
    });
    final UnlockServiceResult result =
        enable ? await controller.start() : await controller.stop();
    if (!mounted) {
      return;
    }
    setState(() {
      _serviceBusy = false;
      _unlockStatus = result.status;
      if (result.ok) {
        _unlockMessage = null;
      } else if (result.needsAdmin) {
        _unlockMessage =
            '${result.message}；点下面的「以管理员重新授权」，'
            '或用安装脚本的 sc sdset 授权。';
      } else {
        _unlockMessage = result.message;
      }
    });
    // 服务启停会改变「此刻能不能自动解锁」：状态行必须跟着变，不能停在旧值。
    await _loadAutoUnlock();
  }

  /// 安装/重新授权：弹一次 UAC，把「用户点了否」与真正的失败分别显示。
  ///
  /// 为什么不直接提权跑 `sc start`：权限不是 sc 能自己给的，安装脚本里那一步才是；
  /// 提权跑一个注定没权限的命令只会让用户白弹一次 UAC。
  Future<void> _installUnlockService() async {
    setState(() {
      _serviceBusy = true;
      _unlockMessage = null;
      _unlockInstallResult = null;
    });
    final UnlockInstallResult? result = await widget.unlockService?.install();
    if (!mounted) {
      return;
    }
    setState(() {
      _serviceBusy = false;
      _unlockInstallResult = result;
      if (result == null) {
        return;
      }
      if (result.status != null) {
        _unlockStatus = result.status;
      }
      _unlockMessage = result.ok ? null : result.message;
    });
    if (result != null && result.ok) {
      await _loadUnlockService();
    }
    await _loadAutoUnlock();
  }

  @override
  Widget build(BuildContext context) {
    final ThemeData theme = Theme.of(context);
    return AppPageBody(
      key: const Key('settingsPage'),
      children: <Widget>[
        PageHeader(
          title: '设置',
          badges: <Widget>[
            StatusBadge(label: 'v$kAppVersion', tone: StatusTone.neutral),
          ],
        ),
        if (_settingsWarning != null)
          AppNotice(
            key: const Key('settingsLoadWarning'),
            tone: StatusTone.warning,
            text: _settingsWarning!,
          ),
        _generalGroup(theme),
      ],
    );
  }

  // -------------------------------------------------------------------------
  // 通用（设备信息 / 安全与身份 / 远程解锁 / 界面预览 / 关于）——全局项
  // -------------------------------------------------------------------------

  Widget _generalGroup(ThemeData theme) {
    return AppCard(
      key: const Key('settingsGeneralGroup'),
      title: '通用',
      child: Column(
        crossAxisAlignment: CrossAxisAlignment.stretch,
        children: <Widget>[
          // 设备信息只在**这一张卡**里出现（2026-12-08 定）：被控端页与主控端页曾经各画一份，
          // 两张内容相同、位置不同，用户没法判断哪一份是权威。只读，可复制。
          _buildDeviceInfoCard(theme),
          // 画面质量紧跟在设备信息下方（用户 2026-12-18 定）：它也是"这台机器是什么样"的
          // 一部分，而被控端页现在只留「选方式 → 配对码 → 开启监听」三步。
          if (widget.settingsStore != null) ...<Widget>[
            const SizedBox(height: 12),
            ControlledQualityCard(
              settingsStore: widget.settingsStore!,
              onSettingsChanged: widget.onSettingsChanged,
              session: widget.controlled,
            ),
            // 「启动」跟在画面质量之后（用户 2026-12-18）：开机自启 + 监听自启回答的是
            // "这台机器没人时还该不该在"，与采集参数同属"这台机器怎么被用"，不是某个角色的动作。
            const SizedBox(height: 12),
            StartupCard(
              autostart: widget.autostart,
              settingsStore: widget.settingsStore!,
              onSettingsChanged: widget.onSettingsChanged,
            ),
          ],
          const Divider(height: 28),
          const SectionTitle(text: '安全与身份'),
          const SizedBox(height: 8),
          _buildIdentitySection(theme),
          const SizedBox(height: 16),
          _tipTitle(
            theme,
            '导入 manifest',
            const Key('settingsManifestTip'),
            '选择一份运维下发的 manifest，先验签再写入本机配置。',
          ),
          const SizedBox(height: 12),
          Row(
            children: <Widget>[
              Expanded(
                child: TextField(
                  key: const Key('settingsManifestPathField'),
                  controller: _manifestPath,
                  decoration: const InputDecoration(
                    labelText: 'manifest 文件路径',
                    hintText: r'D:\nycdesk\endpoint.json',
                    isDense: true,
                  ),
                ),
              ),
              const SizedBox(width: 12),
              FilledButton(
                key: const Key('settingsImportManifestButton'),
                onPressed: _inspectionBusy ? null : _inspectManifest,
                child: Text(_inspectionBusy ? '验签中…' : '导入并验签'),
              ),
            ],
          ),
          if (_inspection != null) ...<Widget>[
            const SizedBox(height: 12),
            _Banner(
              key: const Key('settingsManifestResult'),
              tone: _inspection!.ok ? _BannerTone.ok : _BannerTone.error,
              text:
                  _inspection!.ok
                      ? _inspection!.summary
                      : '验签失败 · ${_inspection!.summary}'
                          '${_inspection!.hint == null ? '' : '\n${_inspection!.hint}'}',
            ),
          ],
          if (_inspection != null && _inspection!.ok)
            Padding(
              padding: const EdgeInsets.only(top: 8),
              child: Align(
                alignment: Alignment.centerLeft,
                child: OutlinedButton(
                  key: const Key('settingsApplyManifestButton'),
                  onPressed: _trustBusy ? null : _applyManifest,
                  child: Text(_trustBusy ? '写入中…' : '验签通过，写入本机配置'),
                ),
              ),
            ),
          if (_importMessage != null)
            Padding(
              padding: const EdgeInsets.only(top: 8),
              child: Text(
                _importMessage!,
                key: const Key('settingsImportMessage'),
              ),
            ),
          const SizedBox(height: 8),
          _buildTrustSection(theme),
          const Divider(height: 28),
          _buildUnlockSection(theme),
          const Divider(height: 28),
          const SectionTitle(text: '关于'),
          const SizedBox(height: 6),
          ValueRow(label: '产品', value: kAppName, mono: false, copyable: false),
          ValueRow(
            label: '版本',
            value: 'v$kAppVersion',
            mono: false,
            copyable: false,
          ),
          const ValueRow(
            label: '平台',
            value: 'Windows / Linux 桌面端（Flutter）',
            mono: false,
            copyable: false,
          ),
          const SizedBox(height: 4),
          Text(
            '界面跟随系统缩放与字体；本版只有浅色主题（与 ycdesk 一致）。',
            style: theme.textTheme.bodySmall,
          ),
        ],
      ),
    );
  }

  /// 远程解锁服务一格：查 SCM 的真实状态，状态不对时给一次性提权入口。
  Widget _buildUnlockSection(ThemeData theme) {
    final UnlockServiceStatus? unlock = _unlockStatus;
    return Column(
      crossAxisAlignment: CrossAxisAlignment.stretch,
      children: <Widget>[
        const SectionTitle(text: '远程解锁服务'),
        if (widget.unlockService == null)
          Text(
            '当前入口没有接线远程解锁服务（测试/嵌入模式）。',
            key: const Key('settingsUnlockUnavailable'),
            style: theme.textTheme.bodySmall,
          )
        else ...<Widget>[
          SwitchListTile(
            key: const Key('settingsUnlockServiceSwitch'),
            contentPadding: EdgeInsets.zero,
            title: const Text('接受远程解锁请求'),
            subtitle: Text(
              unlock == null ? '查询中…' : '状态：${unlock.label} · 只影响解锁',
              key: const Key('settingsUnlockServiceStatus'),
            ),
            value: unlock?.running ?? false,
            onChanged:
                unlock == null || !unlock.manageable || _serviceBusy
                    ? null
                    : (bool value) => _setUnlockService(value),
          ),
          if (unlock != null && !unlock.manageable)
            Padding(
              padding: const EdgeInsets.only(top: 4),
              child: Text(
                unlock.state == UnlockServiceState.notInstalled
                    ? '这一版安装包里没有这个服务，或它还没被安装。'
                    : 'SCM 拒绝了查询；可尝试下面的「以管理员重新授权」。',
                style: theme.textTheme.bodySmall,
              ),
            ),
          _buildAutoUnlockRow(theme, unlock),
          if (_unlockMessage != null)
            Padding(
              padding: const EdgeInsets.symmetric(vertical: 4),
              child: Text(
                _unlockMessage!,
                key: const Key('settingsUnlockServiceMessage'),
                style: TextStyle(color: theme.colorScheme.error),
              ),
            ),
          // 两个按钮只在"状态不对"时出现：查询正常时它们都是噪音。
          if (unlock != null && (!unlock.manageable || _unlockMessage != null))
            Row(
              children: <Widget>[
                if (!unlock.manageable)
                  TextButton.icon(
                    key: const Key('settingsUnlockServiceElevate'),
                    onPressed:
                        _serviceBusy
                            ? null
                            : () => unawaited(_installUnlockService()),
                    icon: const Icon(
                      Icons.admin_panel_settings_outlined,
                      size: 18,
                    ),
                    // 「未安装」与「装了但没权限」是两件事：按钮必须说清现在要做哪一件。
                    // UAC 被拒之后这个按钮原地留着，就是重试入口（文案变成「重新安装」）。
                    label: Text(
                      unlock.state == UnlockServiceState.notInstalled
                          ? (_unlockInstallResult?.outcome ==
                                  UnlockInstallOutcome.cancelled
                              ? '重新安装'
                              : '安装远程解锁服务')
                          : '以管理员重新授权',
                    ),
                  ),
                IconButton(
                  key: const Key('settingsUnlockServiceRefresh'),
                  tooltip: '重新查询服务状态',
                  onPressed:
                      _serviceBusy
                          ? null
                          : () => unawaited(_loadUnlockService()),
                  icon: const Icon(Icons.refresh, size: 18),
                ),
              ],
            ),
        ],
      ],
    );
  }

  /// 自动解锁（功能 2）：只有开关 + 状态行，没有密码框。
  ///
  /// 为什么这算「功能本身」而不是授权开关（AGENTS.md「被控端授权默认值」的例外）：
  /// 它管的不是「让不让远端看/控」，而是「锁屏时要不要自动把已存的口令填进去」。
  /// 没有它这个功能就不存在；而它的风险（配对码持有人连上即可进桌面）写进了交付声明。
  Widget _buildAutoUnlockRow(ThemeData theme, UnlockServiceStatus? service) {
    final AutoUnlockStatus? status = _autoUnlock;
    final bool serviceUsable = service != null && service.manageable;
    return Column(
      crossAxisAlignment: CrossAxisAlignment.stretch,
      children: <Widget>[
        SwitchListTile(
          key: const Key('settingsAutoUnlockSwitch'),
          contentPadding: EdgeInsets.zero,
          title: const Text('锁屏时自动输入已存密码'),
          subtitle: Text(
            status == null
                ? '查询中…'
                : '状态：${status.label} · 默认关闭，开启后需先手动解锁一次',
            key: const Key('settingsAutoUnlockStatus'),
          ),
          value: status?.enabled ?? false,
          // 服务没装/不可控时置灰：开了也不会生效，但**不要**悄悄把它改回 false。
          onChanged: status == null || !serviceUsable || _autoUnlockBusy
              ? null
              : (bool value) => unawaited(_setAutoUnlock(value)),
        ),
        if (status != null && status.hint.isNotEmpty)
          Text(
            status.hint,
            key: const Key('settingsAutoUnlockHint'),
            style: theme.textTheme.bodySmall,
          ),
        if (status != null && !serviceUsable)
          Text(
            '自动解锁依赖远程解锁服务：先安装/启动上面的服务。',
            style: theme.textTheme.bodySmall,
          ),
        // 只有「真的学到过」才出现：没有密文时这个按钮无事可做，出现只会让人以为坏了。
        if (status != null && status.learned)
          Align(
            alignment: Alignment.centerLeft,
            child: TextButton.icon(
              key: const Key('settingsAutoUnlockForget'),
              onPressed: _autoUnlockBusy || _autoUnlockForgetBusy
                  ? null
                  : () => unawaited(_forgetAutoUnlock()),
              icon: const Icon(Icons.delete_outline, size: 18),
              label: const Text('清除已学密码'),
            ),
          ),
        if (_autoUnlockMessage != null)
          Padding(
            padding: const EdgeInsets.only(top: 4),
            child: Text(
              _autoUnlockMessage!,
              key: const Key('settingsAutoUnlockMessage'),
              style: TextStyle(color: theme.colorScheme.error),
            ),
          ),
      ],
    );
  }

  /// 小节标题 + 问号：标题保持直白，解释只影响理解，收进 tooltip（NYCD-176）。
  Widget _tipTitle(ThemeData theme, String text, Key tipKey, String tip) {
    return Padding(
      padding: const EdgeInsets.only(bottom: 4),
      child: Row(
        children: <Widget>[
          Flexible(child: Text(text, style: theme.textTheme.titleSmall)),
          InfoTip(key: tipKey, message: tip),
        ],
      ),
    );
  }

  /// 设备信息卡：这台机器"是谁"（被控端页与主控端页都不再显示这一份）。
  ///
  /// 为什么住在设置页的通用组：它是**这台机器的身份**，不属于任何一种角色，
  /// 也不因为切了连接方式而变；对方念出来、你对着看的还是这一串。
  Widget _buildDeviceInfoCard(ThemeData theme) {
    final IdentitySnapshot? identity = _identity;
    final bool ready = identity != null && identity.ready;
    final String deviceId = ready ? (identity.deviceId ?? '') : '';
    final String fingerprint = ready ? (identity.shortFingerprint ?? '') : '';
    return AppCard(
      key: const Key('settingsDeviceInfoCard'),
      title: '设备信息',
      titleTip: const InfoTip(
        key: Key('settingsDeviceInfoTip'),
        message:
            '对方核对"是不是这台机器"时念的就是这两串：设备 ID 与指纹。'
            '换机器或重新生成身份后它们会变。',
      ),
      child: Column(
        crossAxisAlignment: CrossAxisAlignment.stretch,
        children: <Widget>[
          if (_identityError != null)
            Text(
              _identityError!,
              key: const Key('settingsIdentityError'),
              style: theme.textTheme.bodySmall?.copyWith(
                color: theme.colorScheme.error,
              ),
            )
          else if (identity == null)
            Text(
              widget.identityProbe == null
                  ? '当前入口没有身份探针（测试/嵌入模式），无法读取本机身份'
                  : '读取中…',
              key: const Key('settingsIdentityPending'),
              style: theme.textTheme.bodySmall,
            )
          else if (!ready)
            Text(
              '身份不可用：${identity.error ?? '未知原因'}',
              key: const Key('settingsDeviceIdentityUnavailable'),
              style: theme.textTheme.bodySmall?.copyWith(
                color: theme.colorScheme.error,
              ),
            )
          else ...<Widget>[
            ValueRow(
              label: '设备 ID',
              value: deviceId,
              keyValue: const Key('settingsDeviceId'),
              copyKey: const Key('settingsDeviceIdCopy'),
              mono: true,
              labelWidth: 96,
            ),
            ValueRow(
              label: '指纹',
              value: fingerprint,
              keyValue: const Key('settingsDeviceFingerprint'),
              copyKey: const Key('settingsDeviceFingerprintCopy'),
              mono: true,
              labelWidth: 96,
            ),
            if (identity.containerName != null)
              ValueRow(
                label: '密钥容器',
                value: identity.containerName!,
                keyValue: const Key('settingsDeviceContainer'),
                mono: true,
                copyable: false,
                labelWidth: 96,
              ),
          ],
        ],
      ),
    );
  }

  /// 安全与身份：这里只留"重新生成身份"这类**动作**；读数是设备信息卡的事。
  Widget _buildIdentitySection(ThemeData theme) {
    return Column(
      key: const Key('settingsIdentitySection'),
      crossAxisAlignment: CrossAxisAlignment.stretch,
      children: <Widget>[
        Text(
          '重新生成会让本机换一个新身份：已配对的对端会看到"设备身份变了"，需要重新配对。',
          style: theme.textTheme.bodySmall,
        ),
        const SizedBox(height: 12),
        Align(
          alignment: Alignment.centerLeft,
          child: OutlinedButton.icon(
            key: const Key('settingsResetIdentityButton'),
            onPressed: _identityBusy ? null : _resetIdentity,
            icon: const Icon(Icons.badge_outlined, size: 18),
            label: Text(_identityBusy ? '正在重新生成…' : '重新生成身份'),
          ),
        ),
      ],
    );
  }

  Widget _factRow(ThemeData theme, String label, String value, {Key? key}) {
    return Padding(
      padding: const EdgeInsets.symmetric(vertical: 4),
      child: Row(
        crossAxisAlignment: CrossAxisAlignment.start,
        children: <Widget>[
          SizedBox(
            width: 112,
            child: Text(label, style: theme.textTheme.bodyMedium),
          ),
          Expanded(
            child: SelectableText(value, key: key, style: uiMono(size: 13)),
          ),
        ],
      ),
    );
  }

  /// 信任：只回答"当前用的是哪一份"。
  Widget _buildTrustSection(ThemeData theme) {
    final ResolvedTrust? trust = _resolvedTrust;
    return Column(
      key: const Key('settingsTrustSection'),
      crossAxisAlignment: CrossAxisAlignment.stretch,
      children: <Widget>[
        if (_trustError != null)
          _Banner(
            key: const Key('settingsTrustError'),
            tone: _BannerTone.error,
            // 只报问题不报处置，用户只能猜；分类不同，处置完全不同。
            text: '没有可用的身份：$_trustError'
                '${_trustFailure == null ? '' : '。${manifestRemedy(_trustFailure!)}'}',
          )
        else if (trust == null)
          Text('读取中…', style: theme.textTheme.bodySmall)
        else ...<Widget>[
          _factRow(
            theme,
            '身份来源',
            // label 自带"key_id=… · 版本=… · pin=N 条"：运维核对时不用再翻日志。
            trust.label,
            key: const Key('settingsTrustSource'),
          ),
          if (trust.rejected != null)
            _Banner(
              tone: _BannerTone.warning,
              text:
                  '候选 manifest 被拒，当前用的是${trust.source.label}：'
                  '${trust.rejected!.failure.label}（${trust.rejected!.detail}）',
            ),
        ],
      ],
    );
  }
}

enum _BannerTone { ok, warning, error }

class _Banner extends StatelessWidget {
  const _Banner({super.key, required this.tone, required this.text});

  final _BannerTone tone;
  final String text;

  @override
  Widget build(BuildContext context) {
    final ThemeData theme = Theme.of(context);
    final ColorScheme scheme = theme.colorScheme;
    final (Color background, Color foreground) = switch (tone) {
      _BannerTone.ok => (scheme.primaryContainer, scheme.onPrimaryContainer),
      _BannerTone.warning => (
        scheme.tertiaryContainer,
        scheme.onTertiaryContainer,
      ),
      _BannerTone.error => (scheme.errorContainer, scheme.onErrorContainer),
    };
    return Container(
      width: double.infinity,
      padding: const EdgeInsets.all(12),
      decoration: BoxDecoration(
        color: background,
        borderRadius: BorderRadius.circular(kRadiusSm),
      ),
      child: Text(
        text,
        style: theme.textTheme.bodySmall?.copyWith(color: foreground),
      ),
    );
  }
}
