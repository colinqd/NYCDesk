// 设置页：按「角色 × 模式」分组，每个设置只有**一个**可编辑的地方（NYCD-184 第二批）。
//
// 结构（`D:/CapyData/work/briefs/nycd-settings-ia-spec.md` §1，顺序固定）：
//   被控端 · 主控端 · 信令服务器 · 通用
//
// 为什么这么分：原来同一件事散在两处（端口在被控页与设置页、摄像头授权在被控页与设置页、
// 信令地址在设置页又有一个列表），用户在两处看到不同的值时会以为"改了没生效"。
// 现在的判据只有一条——**能改变下一步动作的授权必须紧挨着那个动作**：
//   * 监听端口、允许远程输入/摄像头/麦克风 → 只在被控端页（改了要重启宿主，就地提示）；
//   * 配对码、TLS、画面质量、登录自启、身份与信任 → 只在设置页；
//   * 信令服务器列表 → 只在「信令服务器」这一张卡里管理，另两处只放**选择器**（同一份数据）。
//
// 写入策略不变：画质/配对码/诊断这些固定候选或单值字段改完立刻写盘；
// 监听端口不再在这里，所以本页没有"端口还没保存"这种中间态。

import 'dart:async';
import 'dart:io';

import 'package:flutter/material.dart';
import 'package:flutter/services.dart';

import '../connect/server_book.dart';
import '../connect/signaling_servers.dart';
import '../connect/signaling_servers_controller.dart';
import '../connect/signaling_servers_ui.dart';
import '../controlled/autostart.dart';
import '../controlled/controlled_session_controller.dart';
import '../controlled/signaling_line.dart';
import '../endpoint/endpoint_config.dart';
import '../shell/app_info.dart';
import '../shell/info_tip.dart';
import '../theme/components.dart';
import '../theme/desktop_theme.dart';
import '../trust/desktop_trust.dart';
import '../trust/manifest_trust.dart';
import '../trust/trust_keys.dart';
import 'desktop_settings.dart';
import 'identity_probe.dart';
import 'manifest_import.dart';
import 'unlock_service_control.dart';

/// 设置页。所有 IO 都是注入的（测试用临时目录 + 假验签器）。
class SettingsPage extends StatefulWidget {
  const SettingsPage({
    super.key,
    this.settingsStore,
    this.trust,
    this.identityProbe,
    this.serverBookStore,
    this.signalingServers,
    this.controlled,
    this.initialSettings = const DesktopSettings(),
    this.onSettingsChanged,
    this.onEndpointChanged,
    this.inspectManifest,
    this.autostart,
    this.unlockService,
  });

  final SettingsStore? settingsStore;
  final DesktopTrust? trust;
  final IdentityProbe? identityProbe;

  /// 主控端「历史连接」用的服务器簿；null = 不显示这一节（测试默认）。
  final ServerBookStore? serverBookStore;

  /// 信令服务器列表：本页只在这里**管理**，另两处是同一个控制器的选择器。
  final SignalingServersController? signalingServers;

  /// 被控状态机：只读地显示"当前选中哪台服务器 / 是否已注册"。
  final ControlledSessionController? controlled;

  final DesktopSettings initialSettings;

  /// 设置保存后通知壳（壳把它交给被控宿主启动器）。
  final ValueChanged<DesktopSettings>? onSettingsChanged;

  /// 端点保存后通知壳（配对页要重新读一次，否则表单还停在上一个地址）。
  final VoidCallback? onEndpointChanged;

  /// 导入验签的注入点：默认读文件并验签（真实 IO）；测试注入一个纯函数结果。
  /// 抽成回调是为了让"验签失败要显示原因"这条能在 widget 测试里断言，
  /// 而真实的验签数学仍由 `manifest_trust.dart` 的实现负责（见 manifest_import_test）。
  final Future<ManifestInspection> Function(String path)? inspectManifest;

  /// 登录自启的查询/开关；null = 不显示这一格（widget 测试默认）。
  final AutostartController? autostart;

  /// 远程解锁服务（SCM）的查询/启停；null = 不显示这一格。
  ///
  /// 与「被控端参数」是**两件事**：这里管的是系统服务，被控端授权管的是本机键鼠注入。
  final UnlockServiceControl? unlockService;

  @override
  State<SettingsPage> createState() => _SettingsPageState();
}

class _SettingsPageState extends State<SettingsPage> {
  // ---- 被控端参数 ----
  late ControlledSettings _controlled = widget.initialSettings.controlled;
  late final TextEditingController _pairCode =
      TextEditingController(text: _controlled.pairCode);
  String? _controlledError;
  String? _controlledMessage;
  bool _controlledBusy = false;

  // ---- 身份 ----
  IdentitySnapshot? _identity;
  String? _identityError;
  bool _identityBusy = false;

  // ---- 信任 ----
  ResolvedTrust? _resolvedTrust;
  String? _trustError;
  bool _trustBusy = false;
  final TextEditingController _manifestPath = TextEditingController();
  ManifestInspection? _inspection;
  bool _inspectionBusy = false;
  String? _importMessage;

  // ---- 诊断 ----
  late bool _diagnosticsOverlay = widget.initialSettings.diagnosticsOverlay;
  String? _settingsWarning;

  /// 本次启动把旧的低画质设置挪到均衡档了；用户改一下档位就撤掉这句。
  late String? _qualityMigrationNotice = widget.initialSettings.qualityMigrationNotice;
  late final bool _qualityMigrationApplied = widget.initialSettings.qualityMigrationApplied;

  /// 「画面质量」里的高级四项默认收起：首屏只给预设（规格 §3）。
  bool _qualityAdvancedOpen = false;

  // ---- 启动与远程服务 ----
  AutostartStatus? _autostartStatus;
  UnlockServiceStatus? _unlockStatus;
  String? _unlockMessage;
  bool _serviceBusy = false;

  // ---- 主控端历史连接 ----
  ServerBook _book = const ServerBook();

  /// 「管理服务器…」要滚到的那张卡（唯一管理面板）。
  final GlobalKey _serversKey = GlobalKey();

  @override
  void initState() {
    super.initState();
    _settingsWarning = widget.initialSettings.loadWarning;
    // 设置层（decode）已经纠正过违规组合，这里再兜一次是因为 SettingsPage 也会被测试/嵌入方
    // 直接构造，传进来的 initialSettings 不经过 decode。必须纠正：两个下拉框的 value
    // 只有在候选列表里才成立，非法值留在 _controlled 里等于把界面挂掉。
    final QualityFloorFix? initialFix =
        fixQualityFloor(_controlled.maxWidth, _controlled.bitrateKbps);
    if (initialFix != null) {
      _controlled = _controlled.copyWith(bitrateKbps: initialFix.bitrateKbps);
      _qualityMigrationNotice ??= initialFix.message;
    }
    unawaited(_loadTrust());
    unawaited(_loadIdentity());
    unawaited(_loadAutostart());
    unawaited(_loadUnlockService());
    unawaited(_loadServerBook());
  }

  /// 别的页面（被控端）也写这几个字段：它写完会通过壳把新设置传进来。
  /// 不跟上的话，这一页下一次保存（哪怕只是改配对码）就会拿旧值把刚写的冲回去。
  @override
  void didUpdateWidget(SettingsPage oldWidget) {
    super.didUpdateWidget(oldWidget);
    final ControlledSettings oldControlled = oldWidget.initialSettings.controlled;
    final ControlledSettings newControlled = widget.initialSettings.controlled;
    if (newControlled.allowRemoteInput != oldControlled.allowRemoteInput) {
      _learnControlledField(allowInput: newControlled.allowRemoteInput);
    }
    if (newControlled.allowRemoteCamera != oldControlled.allowRemoteCamera) {
      _learnControlledField(allowCamera: newControlled.allowRemoteCamera);
    }
    if (newControlled.allowRemoteAudio != oldControlled.allowRemoteAudio) {
      _learnControlledField(allowAudio: newControlled.allowRemoteAudio);
    }
  }

  /// 只更新从别处学到的那几位，其余保持本页正在编辑的值（用户可能刚改了一半）。
  void _learnControlledField({bool? allowInput, bool? allowCamera, bool? allowAudio}) {
    _controlled = _controlled.copyWith(
      allowRemoteInput: allowInput,
      allowRemoteCamera: allowCamera,
      allowRemoteAudio: allowAudio,
    );
  }

  @override
  void dispose() {
    _pairCode.dispose();
    _manifestPath.dispose();
    super.dispose();
  }

  /// 落一次「分辨率 × 码率」的改动，并保证结果合法。
  ///
  /// 为什么改下拉框时就纠正、而不是等到保存：非法组合一旦留在表单里，下一个下拉框的
  /// value 就不在候选列表里，界面先崩；而且"改完能看"比"保存时被拒"更早、更清楚。
  /// 纠正方向与宿主启动兜底一致：保分辨率、抬码率（见 [fixQualityFloor]）。
  void _setQuality({int? maxWidth, int? bitrateKbps, int? fps, CapturePreference? capture}) {
    ControlledSettings next = _controlled.copyWith(
      maxWidth: maxWidth,
      bitrateKbps: bitrateKbps,
      fps: fps,
      capture: capture,
    );
    final QualityFloorFix? fix = fixQualityFloor(next.maxWidth, next.bitrateKbps);
    if (fix != null) {
      next = next.copyWith(bitrateKbps: fix.bitrateKbps);
      _qualityMigrationNotice = fix.message;
    } else if (maxWidth != null || bitrateKbps != null) {
      // 用户自己把组合调回合法值：之前那条迁移/纠正说明不再适用。
      _qualityMigrationNotice = null;
    }
    _controlled = next;
  }

  /// 画面质量：值只可能来自固定候选，改完立刻写盘。
  ///
  /// 为什么不要「保存」按钮：这几项没有跨字段校验以外的状态，一个按钮只能换来
  /// 一个"忘了按"的坑。配对码同理（填满 6 位即写盘）。
  Future<void> _applyQuality(ControlledSettings next) async {
    setState(() {
      _controlled = next;
      if (next.qualityPreset != QualityPreset.custom) {
        _qualityMigrationNotice = null;
      }
    });
    await _persist();
  }

  /// 本机偏好的当前快照：以盘上那份为底，只覆盖这一页管的字段。
  ///
  /// 为什么不是 new 一份：`DesktopSettings` 还有页面不显示的字段（`close_to_tray_notice_disabled`
  /// 是托盘那边写的、`last_tab` 是壳写的）。整份重建会把它们静默冲回默认值。
  DesktopSettings get _snapshot {
    final DesktopSettings base = widget.settingsStore?.current ?? widget.initialSettings;
    return base.copyWith(
      controlled: _controlled,
      diagnosticsOverlay: _diagnosticsOverlay,
      qualityMigrationApplied: _qualityMigrationApplied,
    );
  }

  /// 写一份本机偏好；失败只留一条可见警告（这是体验偏好，不该把用户挡在外面）。
  Future<void> _persist() async {
    final DesktopSettings updated = _snapshot;
    try {
      await widget.settingsStore?.save(updated);
      if (mounted) {
        setState(() => _settingsWarning = null);
      }
    } on FileSystemException catch (error) {
      if (mounted) {
        setState(() => _settingsWarning =
            '设置未能保存：${error.osError?.message ?? error.message}');
      }
    }
    widget.onSettingsChanged?.call(updated);
  }

  /// 配对码：够 6 位数字就落盘（它是唯一凭证，改完就该生效，不该等一个保存按钮）。
  Future<void> _onPairCodeChanged(String raw) async {
    final String code = raw.trim();
    setState(() {});
    if (!RegExp(r'^[0-9]{6}$').hasMatch(code) || code == _controlled.pairCode) {
      return;
    }
    _controlled = _controlled.copyWith(pairCode: code);
    await _persist();
  }

  Future<void> _saveControlled() async {
    setState(() {
      _controlledError = null;
      _controlledMessage = null;
    });
    // 硬约束的最后一层：_setQuality 已经让表单不可能停在违规组合上，但保存是唯一写盘的口子，
    // 这里必须自己再判一次——判不过就不写盘，把表单改成合法值并当面说清改成了什么。
    final QualityFloorFix? floorFix =
        fixQualityFloor(_controlled.maxWidth, _controlled.bitrateKbps);
    if (floorFix != null) {
      setState(() {
        _controlled = _controlled.copyWith(bitrateKbps: floorFix.bitrateKbps);
        _qualityMigrationNotice = floorFix.message;
        _controlledError = '这组值没有保存（见「画面质量」里的说明）；已改成合法组合，请确认后再点保存';
      });
      return;
    }
    final String pairCode = _pairCode.text.trim();
    // 必填：服务端不再下发随机码，空码的注册会被 PAIR_CODE_REQUIRED 拒掉。
    // 与其让用户在「允许被控」上撞一个服务端错误，不如在这里当场拦住。
    if (!RegExp(r'^[0-9]{6}$').hasMatch(pairCode)) {
      setState(() => _controlledError = '配对码必填：6 位数字');
      return;
    }
    final DesktopSettings updated = _snapshot.copyWith(
      controlled: _controlled.copyWith(pairCode: pairCode),
    );
    setState(() => _controlledBusy = true);
    try {
      await widget.settingsStore?.save(updated);
      if (!mounted) {
        return;
      }
      setState(() {
        _controlled = updated.controlled;
        _settingsWarning = null;
        _controlledMessage = '已保存：下次点「允许被控」时生效';
      });
      widget.onSettingsChanged?.call(updated);
    } on FileSystemException catch (error) {
      if (mounted) {
        setState(() => _controlledError =
            '保存失败：${error.osError?.message ?? error.message}');
      }
    } finally {
      if (mounted) {
        setState(() => _controlledBusy = false);
      }
    }
  }

  /// 诊断叠加层是**本端界面**开关，立即生效（不经过宿主进程），所以立即写盘。
  Future<void> _setDiagnosticsOverlay(bool value) async {
    setState(() => _diagnosticsOverlay = value);
    await _persist();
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
      builder: (BuildContext context) => AlertDialog(
        key: const Key('settingsIdentityResetDialog1'),
        title: const Text('重新生成设备身份？'),
        content: const Text('身份是这台机器的密钥对。重新生成后：\n\n'
            '· 本机在服务端眼里是一台**新设备**；\n'
            '· 之前配对的设备会因身份变化被拒绝，需要重新配对；\n'
            '· 旧身份对应的密钥容器会被删除，无法恢复。'),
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
      builder: (BuildContext context) => AlertDialog(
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
      });
    } on ManifestTrustException catch (error) {
      if (mounted) {
        setState(() {
          _resolvedTrust = null;
          _trustError = '${error.failure.label}：${error.detail}';
        });
      }
    } on EndpointConfigException catch (error) {
      if (mounted) {
        setState(() {
          _resolvedTrust = null;
          _trustError = '端点配置不可用：${error.message}';
        });
      }
    }
  }

  /// 导入：先验签，验过才允许写入本机配置。
  Future<void> _inspectManifest() async {
    final DesktopTrust? trust = widget.trust;
    if (trust == null) {
      setState(() => _inspection = const ManifestInspection(
            failure: ManifestFailure.malformed,
            detail: '当前入口没有验签能力（缺少 native DLL 或未注入信任来源）',
          ));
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

  Future<void> _loadAutostart() async {
    final AutostartController? controller = widget.autostart;
    if (controller == null) {
      return;
    }
    final AutostartStatus status = await controller.query();
    if (mounted) {
      setState(() => _autostartStatus = status);
    }
  }

  Future<void> _setAutostart(bool enable) async {
    final AutostartController? controller = widget.autostart;
    if (controller == null) {
      return;
    }
    setState(() => _autostartStatus = null);
    final AutostartStatus status = enable ? await controller.enable() : await controller.disable();
    if (mounted) {
      setState(() => _autostartStatus = status);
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

  Future<void> _setUnlockService(bool enable) async {
    final UnlockServiceControl? controller = widget.unlockService;
    if (controller == null) {
      return;
    }
    setState(() {
      _serviceBusy = true;
      _unlockMessage = null;
    });
    final UnlockServiceResult result = enable ? await controller.start() : await controller.stop();
    if (!mounted) {
      return;
    }
    setState(() {
      _serviceBusy = false;
      _unlockStatus = result.status;
      if (result.ok) {
        _unlockMessage = null;
      } else if (result.needsAdmin) {
        _unlockMessage = '${result.message}；点下面的「以管理员重新授权」，'
            '或用安装脚本的 sc sdset 授权。';
      } else {
        _unlockMessage = result.message;
      }
    });
  }

  /// 一次性提权：以管理员运行安装脚本补上服务控制权限（会弹一次 UAC）。
  ///
  /// 为什么不直接提权跑 `sc start`：权限不是 sc 能自己给的，安装脚本里那一步才是；
  /// 提权跑一个注定没权限的命令只会让用户白弹一次 UAC。
  Future<void> _elevateUnlockService() async {
    setState(() {
      _serviceBusy = true;
      _unlockMessage = null;
    });
    final String? error = await widget.unlockService?.elevateAndGrant();
    if (!mounted) {
      return;
    }
    setState(() {
      _serviceBusy = false;
      if (error != null) {
        _unlockMessage = error;
      }
    });
    await _loadUnlockService();
  }

  Future<void> _loadServerBook() async {
    final ServerBookStore? store = widget.serverBookStore;
    if (store == null) {
      return;
    }
    final ServerBook book = await store.load();
    if (mounted) {
      setState(() => _book = book);
    }
  }

  /// 清空历史连接：只清"连过哪些机器"，不动身份与 pin（那些在信任清单里）。
  Future<void> _clearHistory() async {
    final ServerBookStore? store = widget.serverBookStore;
    if (store == null) {
      return;
    }
    await store.save(const ServerBook());
    if (mounted) {
      setState(() => _book = const ServerBook());
    }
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
        _controlledGroup(theme),
        _controllerGroup(theme),
        KeyedSubtree(key: _serversKey, child: _serversGroup(theme)),
        _generalGroup(theme),
      ],
    );
  }

  // -------------------------------------------------------------------------
  // 被控端（配对码 / 直连模式 / 信令服务器模式）
  // -------------------------------------------------------------------------

  Widget _controlledGroup(ThemeData theme) {
    return AppCard(
      key: const Key('settingsControlledGroup'),
      title: '被控端',
      child: Column(
        crossAxisAlignment: CrossAxisAlignment.stretch,
        children: <Widget>[
          // 这句只在被控端组里出现一次（规格 §3）。
          Text(
            '保存在本机；改完下次点「允许被控」时生效。',
            style: theme.textTheme.bodySmall,
          ),
          const SizedBox(height: 12),
          // 配对码是**唯一凭证**：没有码就起不了被控端，而服务端拒的是"没带码的注册"，
          // 用户会以为是网络问题。它是被控端组的第一个字段，也是全应用唯一可编辑处。
          TextField(
            key: const Key('settingsPairCodeField'),
            controller: _pairCode,
            keyboardType: TextInputType.number,
            inputFormatters: <TextInputFormatter>[
              FilteringTextInputFormatter.digitsOnly,
              LengthLimitingTextInputFormatter(6),
            ],
            decoration: InputDecoration(
              labelText: '配对码（必填，6 位数字）',
              // 能改变下一步动作的只有"填满就保存"；有效期这种解释收进问号（NYCD-176）。
              helperText: '填满 6 位即保存。',
              // 空 = 还没开始填，不是错误：一进设置页就红字，用户会以为配对码坏了。
              // 只有"开始填了但不够 6 位"才报。
              errorText: _pairCode.text.trim().isEmpty ||
                      _pairCode.text.trim().length == 6
                  ? null
                  : '需要 6 位数字',
              suffixIcon: const Padding(
                padding: EdgeInsets.only(right: 8),
                child: InfoTip(
                  key: Key('settingsPairCodeTip'),
                  message: '长期有效，直到你修改；改码后旧码立即失效。',
                ),
              ),
              suffixIconConstraints: const BoxConstraints(minWidth: 40, minHeight: 40),
            ),
            onChanged: (String value) => unawaited(_onPairCodeChanged(value)),
          ),
          const Divider(height: 28),
          const SectionTitle(text: '直连模式'),
          const SizedBox(height: 4),
          _listenPortFact(theme),
          const SizedBox(height: 8),
          SwitchListTile(
            key: const Key('settingsTlsSwitch'),
            contentPadding: EdgeInsets.zero,
            title: const Text('会话通道使用 TLS'),
            subtitle: const Text('默认开启。关闭意味着媒体与键鼠在网络上明文传输'),
            value: _controlled.tls == SessionTlsMode.tls,
            onChanged: (bool value) => setState(() => _controlled = _controlled.copyWith(
                  tls: value ? SessionTlsMode.tls : SessionTlsMode.plaintext,
                )),
          ),
          if (_controlled.tls == SessionTlsMode.plaintext)
            _Banner(
              key: const Key('settingsPlaintextWarning'),
              tone: _BannerTone.error,
              text: '警告：明文模式没有任何加密与身份校验，同一网络里的任何人都能看到画面并注入输入。'
                  '仅限开发/联调，用完请改回 TLS。',
            ),
          // 远程输入/摄像头/麦克风不挂在这一组：它们在这张页面下方的「媒体支持」卡里
          // （通用组），被控端页只读显示。提示语不再需要——同一页就能改到。
          const SizedBox(height: 12),
          _qualityCard(theme),
          const SizedBox(height: 12),
          _buildControlledSave(theme),
          const Divider(height: 28),
          const SectionTitle(text: '信令服务器模式'),
          const SizedBox(height: 8),
          _signalingSelector(theme, keyPrefix: 'settingsControlled'),
          const SizedBox(height: 8),
          _signalingRegistrationStatus(theme),
        ],
      ),
    );
  }

  /// 监听端口：**只读**一格 + 去哪改。可编辑的那一处在被控端页（规格 §2）。
  Widget _listenPortFact(ThemeData theme) {
    final int port = widget.settingsStore?.current?.controlled.listenPort ??
        widget.initialSettings.controlled.listenPort;
    return Row(
      children: <Widget>[
        SizedBox(
          width: 88,
          child: Text('监听端口', style: theme.textTheme.bodyMedium),
        ),
        Expanded(
          child: Text(
            '$port',
            key: const Key('settingsListenPortFact'),
            style: uiMono(size: 13),
          ),
        ),
        Text(
          '在被控端页修改（改完要重启被控）',
          key: const Key('settingsListenPortHint'),
          style: theme.textTheme.labelSmall,
        ),
      ],
    );
  }

  /// 画面质量：预设 + 「高级」折叠（帧率 / 码率 / 最大宽度 / 捕获源）合成一张卡。
  Widget _qualityCard(ThemeData theme) {
    return Container(
      key: const Key('settingsQualityGroup'),
      padding: const EdgeInsets.all(12),
      decoration: BoxDecoration(
        color: theme.colorScheme.surfaceContainer,
        borderRadius: BorderRadius.circular(kRadius),
        border: Border.all(color: theme.colorScheme.outline),
      ),
      child: Column(
        crossAxisAlignment: CrossAxisAlignment.stretch,
        children: <Widget>[
          const SectionTitle(text: '画面质量'),
          const SizedBox(height: 8),
          Wrap(
            spacing: 8,
            runSpacing: 8,
            children: <Widget>[
              for (final QualityPreset preset in QualityPreset.values)
                ChoiceChip(
                  key: Key('settingsQualityPreset_${preset.name}'),
                  label: Text(preset.label),
                  selected: _controlled.qualityPreset == preset,
                  onSelected: (bool selected) {
                    if (!selected) {
                      return;
                    }
                    unawaited(_applyQuality(_controlled.withQualityPreset(preset)));
                  },
                ),
            ],
          ),
          const SizedBox(height: 6),
          Text(
            '当前生效：${describeControlledQuality(_controlled)}',
            key: const Key('settingsQualityEffective'),
            style: theme.textTheme.bodySmall,
          ),
          if (_qualityMigrationNotice != null) ...<Widget>[
            const SizedBox(height: 8),
            AppNotice(
              key: const Key('settingsQualityMigrationNotice'),
              tone: StatusTone.warning,
              text: _qualityMigrationNotice!,
            ),
          ],
          const SizedBox(height: 8),
          CollapsibleSection(
            key: const Key('settingsQualityAdvanced'),
            title: '高级：帧率 / 码率 / 最大宽度 / 捕获源',
            icon: Icons.tune,
            expanded: _qualityAdvancedOpen,
            onToggle: () => setState(() => _qualityAdvancedOpen = !_qualityAdvancedOpen),
            bodyKey: const Key('settingsQualityAdvancedBody'),
            child: Column(
              crossAxisAlignment: CrossAxisAlignment.stretch,
              children: <Widget>[
                const SectionTitle(text: '帧率'),
                const SizedBox(height: 6),
                AppSegmentedControl<int>(
                  key: const Key('settingsFpsSelector'),
                  value: _controlled.fps,
                  height: 34,
                  segments: <AppSegment<int>>[
                    for (final int fps in kAllowedFps)
                      AppSegment<int>(
                        value: fps,
                        label: '$fps fps',
                        key: Key('settingsFps-$fps'),
                      ),
                  ],
                  onChanged: (int fps) => unawaited(
                      _applyQuality(_controlled.copyWith(fps: fps))),
                ),
                const SizedBox(height: 12),
                _bitrateDropdown(theme),
                const SizedBox(height: 12),
                _maxWidthDropdown(),
                const SizedBox(height: 12),
                _captureDropdown(theme),
              ],
            ),
          ),
        ],
      ),
    );
  }

  Widget _bitrateDropdown(ThemeData theme) {
    final int floorKbps = qualityFloorKbps(_controlled.maxWidth);
    return DropdownButtonFormField<int>(
      key: const Key('settingsBitrateDropdown'),
      value: _controlled.bitrateKbps,
      decoration: InputDecoration(
        labelText: '目标码率',
        helper: _helperTip(
          theme,
          const Key('settingsBitrateTip'),
          null,
          '比地板低会被当场抬到地板；省流量请降分辨率。',
        ),
      ),
      items: <DropdownMenuItem<int>>[
        for (final int kbps in kAllowedBitrates)
          DropdownMenuItem<int>(
            value: kbps,
            child: Text(kbps == 0
                ? '不限制'
                : (kbps < floorKbps ? '$kbps kbps（这一档会糊）' : '$kbps kbps')),
          ),
      ],
      onChanged: (int? value) {
        if (value != null) {
          setState(() => _setQuality(bitrateKbps: value));
        }
      },
    );
  }

  Widget _maxWidthDropdown() {
    return DropdownButtonFormField<int>(
      key: const Key('settingsMaxWidthDropdown'),
      value: _controlled.maxWidth,
      decoration: const InputDecoration(labelText: '分辨率上限'),
      items: <DropdownMenuItem<int>>[
        for (final int width in kAllowedMaxWidths)
          DropdownMenuItem<int>(
            value: width,
            child: Text(width == 0 ? '不缩放（原分辨率）' : '≤ $width 宽'),
          ),
      ],
      onChanged: (int? value) {
        if (value != null) {
          setState(() => _setQuality(maxWidth: value));
        }
      },
    );
  }

  Widget _captureDropdown(ThemeData theme) {
    return DropdownButtonFormField<CapturePreference>(
      key: const Key('settingsCaptureDropdown'),
      value: _controlled.capture,
      decoration: InputDecoration(
        labelText: '捕获源',
        helper: _helperTip(
          theme,
          const Key('settingsCaptureTip'),
          null,
          '默认「自动」；画不出画面时才逐级换。',
        ),
      ),
      items: <DropdownMenuItem<CapturePreference>>[
        for (final CapturePreference value in CapturePreference.values)
          DropdownMenuItem<CapturePreference>(value: value, child: Text(value.label)),
      ],
      onChanged: (CapturePreference? value) {
        if (value != null) {
          setState(() => _setQuality(capture: value));
        }
      },
    );
  }

  /// 保存按钮：配对码有格式校验、画质组合有跨字段校验，所以走显式保存。
  Widget _buildControlledSave(ThemeData theme) {
    return Wrap(
      spacing: 12,
      runSpacing: 8,
      crossAxisAlignment: WrapCrossAlignment.center,
      children: <Widget>[
        FilledButton(
          key: const Key('settingsSaveControlledButton'),
          onPressed: _controlledBusy ? null : _saveControlled,
          child: Text(_controlledBusy ? '保存中…' : '保存被控端参数'),
        ),
        if (_controlledMessage != null)
          Text(_controlledMessage!,
              key: const Key('settingsControlledMessage'), style: theme.textTheme.bodySmall),
        if (_controlledError != null)
          Text(_controlledError!,
              key: const Key('settingsControlledError'),
              style: theme.textTheme.bodySmall?.copyWith(color: theme.colorScheme.error)),
      ],
    );
  }

  /// 只读的注册状态：当前选中哪台、宿主报的注册状态、最近一次失败原因。
  ///
  /// 跟着服务器控制器重建：选中项变了，"当前服务器"这一行必须当场跟着变。
  Widget _signalingRegistrationStatus(ThemeData theme) {
    final SignalingServersController? servers = widget.signalingServers;
    if (servers == null) {
      return _registrationLine(theme);
    }
    return ListenableBuilder(
      listenable: servers,
      builder: (BuildContext context, Widget? _) => _registrationLine(theme),
    );
  }

  Widget _registrationLine(ThemeData theme) {
    final ControlledSessionController? controlled = widget.controlled;
    final SignalingServerEntry? selected = widget.signalingServers?.selectedEntry;
    final String line = controlled == null
        ? '注册状态见被控端页'
        : controlledSignalingLine(
            address: controlled.signalingAddress,
            state: controlled.signalingLinkState,
            attempt: controlled.signalingAttempt,
            retryRemaining: controlled.signalingRetryRemaining,
            reason: controlled.signalingLinkReason,
          );
    return Column(
      crossAxisAlignment: CrossAxisAlignment.start,
      children: <Widget>[
        Text(
          '当前服务器：${selected?.title ?? '未选择'}',
          key: const Key('settingsSignalingSelected'),
          style: theme.textTheme.bodySmall,
        ),
        const SizedBox(height: 2),
        Text(
          line,
          key: const Key('settingsSignalingRegistration'),
          style: theme.textTheme.bodySmall,
        ),
      ],
    );
  }

  // -------------------------------------------------------------------------
  // 主控端（直连模式 / 信令服务器模式）
  // -------------------------------------------------------------------------

  Widget _controllerGroup(ThemeData theme) {
    return AppCard(
      key: const Key('settingsControllerGroup'),
      title: '主控端',
      child: Column(
        crossAxisAlignment: CrossAxisAlignment.stretch,
        children: <Widget>[
          const SectionTitle(text: '直连模式'),
          const SizedBox(height: 6),
          Text(
            '默认端口：连接串里带端口（配对码@主机:端口），这里不单独存一个默认值。',
            key: const Key('settingsControllerDefaultPort'),
            style: theme.textTheme.bodySmall,
          ),
          const SizedBox(height: 10),
          SectionTitle(
            text: '历史连接',
            trailing: TextButton(
              key: const Key('settingsClearHistoryButton'),
              onPressed: _book.servers.isEmpty ? null : () => unawaited(_clearHistory()),
              child: const Text('清空'),
            ),
          ),
          const SizedBox(height: 4),
          if (_book.servers.isEmpty)
            Text(
              '还没有被控端记录：在主控端页连上一台之后，它会出现在这里。',
              key: const Key('settingsHistoryEmpty'),
              style: theme.textTheme.bodySmall,
            )
          else
            for (final ServerEntry entry in _book.servers)
              Padding(
                padding: const EdgeInsets.symmetric(vertical: 3),
                child: Row(
                  key: Key('settingsHistoryRow-${entry.address}'),
                  children: <Widget>[
                    Icon(Icons.history, size: 15, color: theme.colorScheme.onSurfaceVariant),
                    const SizedBox(width: 8),
                    Expanded(child: Text(entry.address, style: uiMono(size: 13))),
                    Text(
                      entry.hasIdentity ? '身份已记录' : '首次连接后记住证书',
                      style: theme.textTheme.labelSmall,
                    ),
                  ],
                ),
              ),
          const Divider(height: 28),
          const SectionTitle(text: '信令服务器模式'),
          const SizedBox(height: 8),
          _signalingSelector(theme, keyPrefix: 'settingsController'),
          const SizedBox(height: 6),
          Text(
            '配对码在连接时填（主控端页），不在这里预设。',
            style: theme.textTheme.bodySmall,
          ),
        ],
      ),
    );
  }

  // -------------------------------------------------------------------------
  // 信令服务器（唯一的管理面板）
  // -------------------------------------------------------------------------

  Widget _serversGroup(ThemeData theme) {
    return AppCard(
      key: const Key('settingsServersGroup'),
      title: '信令服务器',
      titleTip: const InfoTip(
        key: Key('settingsServersTip'),
        message: '这是唯一的管理面板：添加、编辑、删除、设为当前都只在这里。'
            '被控端 / 主控端里的选择器用的是同一份数据，不复制这一张卡。'
            '没有 pin 的服务器不能被选中：不校验服务端身份时任何人都能冒充它。',
      ),
      child: widget.signalingServers == null
          ? Text(
              '当前入口没有接线信令服务器列表（测试/嵌入模式）。',
              key: const Key('settingsServersUnavailable'),
              style: theme.textTheme.bodySmall,
            )
          : SignalingServerListCard(
              controller: widget.signalingServers!,
              keyPrefix: 'settings',
            ),
    );
  }

  /// 选择器（被控端 / 主控端各一个，同一份数据）：只能选，不能增删改。
  Widget _signalingSelector(ThemeData theme, {required String keyPrefix}) {
    final SignalingServersController? servers = widget.signalingServers;
    if (servers == null) {
      return Text(
        '当前入口没有接线信令服务器列表（测试/嵌入模式）。',
        key: Key('${keyPrefix}SignalingUnavailable'),
        style: theme.textTheme.bodySmall,
      );
    }
    return ListenableBuilder(
      listenable: servers,
      builder: (BuildContext context, Widget? _) {
        final SignalingServerEntry? selected = servers.selectedEntry;
        return Column(
          key: Key('${keyPrefix}SignalingSelector'),
          crossAxisAlignment: CrossAxisAlignment.stretch,
          children: <Widget>[
            if (servers.list.isEmpty)
              Text(
                '还没有保存的信令服务器。去「信令服务器」那一张卡里添加。',
                key: Key('${keyPrefix}SignalingEmpty'),
                style: theme.textTheme.bodySmall,
              )
            else
              Wrap(
                spacing: 8,
                runSpacing: 8,
                children: <Widget>[
                  for (final SignalingServerEntry entry in servers.list.servers)
                    ChoiceChip(
                      key: Key('${keyPrefix}SignalingChip-${entry.addr}'),
                      label: Text(entry.title),
                      selected: selected?.addr == entry.addr,
                      onSelected: (bool value) {
                        if (!value) {
                          return;
                        }
                        final String? refusal = servers.refusalFor(entry.addr);
                        if (refusal != null) {
                          ScaffoldMessenger.of(context).showSnackBar(
                            SnackBar(
                              key: const Key('signalingServerRefusal'),
                              content: Text(refusal),
                            ),
                          );
                          return;
                        }
                        unawaited(servers.select(entry.addr));
                      },
                    ),
                ],
              ),
            const SizedBox(height: 6),
            Align(
              alignment: Alignment.centerLeft,
              child: TextButton.icon(
                key: Key('${keyPrefix}ManageServers'),
                onPressed: () => _scrollToServers(),
                icon: const Icon(Icons.settings_outlined, size: 16),
                label: const Text('管理服务器…'),
              ),
            ),
          ],
        );
      },
    );
  }

  void _scrollToServers() {
    final BuildContext? target = _serversKey.currentContext;
    if (target != null) {
      Scrollable.ensureVisible(target, duration: const Duration(milliseconds: 150));
    }
  }

  // -------------------------------------------------------------------------
  // 通用（启动 / 安全与身份 / 远程解锁 / 诊断 / 关于）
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
          const Divider(height: 28),
          // 摄像头/麦克风/远程输入的**唯一可编辑处**（2026-12-08 定）：它们原来在被控端页的
          // 媒体授权卡里，而那一页现在只读（显示已允许 / 未允许 + 去哪改）。
          _buildMediaSupportCard(theme),
          const Divider(height: 28),
          const SectionTitle(text: '启动'),
          if (widget.autostart != null)
            KeyedSubtree(
              key: const Key('settingsStartupSection'),
              child: _buildAutostartSwitch(),
            )
          else
            Text(
              '当前入口没有接线登录自启（测试/嵌入模式）。',
              key: const Key('settingsStartupUnavailable'),
              style: theme.textTheme.bodySmall,
            ),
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
              text: _inspection!.ok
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
              child: Text(_importMessage!, key: const Key('settingsImportMessage')),
            ),
          const SizedBox(height: 8),
          _buildTrustSection(theme),
          const Divider(height: 28),
          _buildUnlockSection(theme),
          const Divider(height: 28),
          const SectionTitle(text: '诊断'),
          SwitchListTile(
            key: const Key('settingsDiagnosticsSwitch'),
            contentPadding: EdgeInsets.zero,
            title: const Text('显示诊断叠加层'),
            subtitle: const Text('会话画面上叠一层实时指标（本端显示，立即生效）'),
            value: _diagnosticsOverlay,
            onChanged: _setDiagnosticsOverlay,
          ),
          Text(
            '日志与导出在左侧「日志」页（可打开日志目录）。',
            style: theme.textTheme.bodySmall,
          ),
          const Divider(height: 28),
          const SectionTitle(text: '关于'),
          const SizedBox(height: 6),
          ValueRow(label: '产品', value: kAppName, mono: false, copyable: false),
          ValueRow(label: '版本', value: 'v$kAppVersion', mono: false, copyable: false),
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

  /// 登录自启一格：值实查（注册表 / 计划任务），不缓存、不假装。
  Widget _buildAutostartSwitch() {
    final AutostartStatus? autostart = _autostartStatus;
    return SwitchListTile(
      key: const Key('settingsAutostartSwitch'),
      contentPadding: EdgeInsets.zero,
      title: const Text('登录时自动启动'),
      subtitle: Text(
        autostart == null
            ? '查询中…'
            : (autostart.owner == AutostartOwner.scheduledTask
                ? '${autostart.owner.label}：由安装脚本注册，改它需要管理员'
                : '${autostart.owner.label}${autostart.detail == null ? '' : ' · ${autostart.detail}'}'),
        key: const Key('settingsAutostartStatus'),
      ),
      value: autostart?.enabled ?? false,
      // 计划任务在管时禁用：从这里写 Run 键会变成"登录起两份进程"。
      onChanged: autostart == null || autostart.owner == AutostartOwner.scheduledTask
          ? null
          : (bool value) => _setAutostart(value),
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
            onChanged: unlock == null || !unlock.manageable || _serviceBusy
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
                    onPressed: _serviceBusy ? null : () => unawaited(_elevateUnlockService()),
                    icon: const Icon(Icons.admin_panel_settings_outlined, size: 18),
                    label: const Text('以管理员重新授权'),
                  ),
                IconButton(
                  key: const Key('settingsUnlockServiceRefresh'),
                  tooltip: '重新查询服务状态',
                  onPressed: _serviceBusy ? null : () => unawaited(_loadUnlockService()),
                  icon: const Icon(Icons.refresh, size: 18),
                ),
              ],
            ),
        ],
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

  /// 输入框下面的「短句 + 问号」。短句是动作/后果，tooltip 是参数含义。
  Widget _helperTip(ThemeData theme, Key tipKey, String? text, String tip) {
    return Row(
      children: <Widget>[
        if (text != null) Flexible(child: Text(text, style: theme.textTheme.bodySmall)),
        InfoTip(key: tipKey, message: tip),
      ],
    );
  }

  /// 媒体支持卡：允许主控端看摄像头 / 听麦克风 / 操作键鼠。
  ///
  /// 为什么放在通用组而不是被控端页：这三项是**这台机器的**能力开关，与"这一次授权"
  /// 无关；被控端页只该显示这次会话"允许了什么"，不该同时提供第二个改它的地方。
  Widget _buildMediaSupportCard(ThemeData theme) {
    return AppCard(
      key: const Key('settingsMediaSupportCard'),
      title: '媒体支持',
      titleTip: const InfoTip(
        key: Key('settingsMediaSupportTip'),
        message: '关闭时对方的请求会被明确拒绝：对方看到「被控端尚未允许…」，而不是一直转圈等下去。'
            '改完在下一次「允许被控」时生效：正在运行的宿主按启动时的授权执行。',
      ),
      child: Column(
        crossAxisAlignment: CrossAxisAlignment.stretch,
        children: <Widget>[
          SwitchListTile(
            key: const Key('settingsAllowInputSwitch'),
            contentPadding: EdgeInsets.zero,
            title: const Text('允许主控端操作本机键鼠'),
            subtitle: const Text('关闭后只传画面：对方能看到屏幕，但点不动、也打不了字'),
            value: _controlled.allowRemoteInput,
            onChanged: (bool value) =>
                unawaited(_applyMediaSupport(allowInput: value)),
          ),
          SwitchListTile(
            key: const Key('settingsAllowCameraSwitch'),
            contentPadding: EdgeInsets.zero,
            title: const Text(kAllowRemoteCameraTitle),
            subtitle: const Text(kAllowRemoteCameraSubtitle),
            value: _controlled.allowRemoteCamera,
            onChanged: (bool value) =>
                unawaited(_applyMediaSupport(allowCamera: value)),
          ),
          SwitchListTile(
            key: const Key('settingsAllowAudioSwitch'),
            contentPadding: EdgeInsets.zero,
            title: const Text(kAllowRemoteAudioTitle),
            subtitle: const Text(kAllowRemoteAudioSubtitle),
            value: _controlled.allowRemoteAudio,
            onChanged: (bool value) =>
                unawaited(_applyMediaSupport(allowAudio: value)),
          ),
          Text(
            '改完在下一次「允许被控」时生效；正在运行的宿主按启动时的授权执行。',
            key: const Key('settingsMediaRestartHint'),
            style: theme.textTheme.bodySmall,
          ),
        ],
      ),
    );
  }

  /// 媒体支持写盘：与其它开关同一条路（同一个 store、同一个回调），不用按保存。
  Future<void> _applyMediaSupport({
    bool? allowInput,
    bool? allowCamera,
    bool? allowAudio,
  }) async {
    setState(() {
      _controlled = _controlled.copyWith(
        allowRemoteInput: allowInput,
        allowRemoteCamera: allowCamera,
        allowRemoteAudio: allowAudio,
      );
    });
    await _persist();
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
        message: '对方核对"是不是这台机器"时念的就是这两串：设备 ID 与指纹。'
            '换机器或重新生成身份后它们会变。',
      ),
      child: Column(
        crossAxisAlignment: CrossAxisAlignment.stretch,
        children: <Widget>[
          if (_identityError != null)
            Text(
              _identityError!,
              key: const Key('settingsIdentityError'),
              style: theme.textTheme.bodySmall?.copyWith(color: theme.colorScheme.error),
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
              style: theme.textTheme.bodySmall?.copyWith(color: theme.colorScheme.error),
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
          SizedBox(width: 112, child: Text(label, style: theme.textTheme.bodyMedium)),
          Expanded(
            child: SelectableText(
              value,
              key: key,
              style: uiMono(size: 13),
            ),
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
            text: '没有可用的身份：$_trustError',
          )
        else if (trust == null)
          Text('读取中…', style: theme.textTheme.bodySmall)
        else ...<Widget>[
          _factRow(theme, '身份来源', trust.source.label,
              key: const Key('settingsTrustSource')),
          if (trust.rejected != null)
            _Banner(
              tone: _BannerTone.warning,
              text: '候选 manifest 被拒，当前用的是${trust.source.label}：'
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
      _BannerTone.warning => (scheme.tertiaryContainer, scheme.onTertiaryContainer),
      _BannerTone.error => (scheme.errorContainer, scheme.onErrorContainer),
    };
    return Container(
      width: double.infinity,
      padding: const EdgeInsets.all(12),
      decoration: BoxDecoration(color: background, borderRadius: BorderRadius.circular(kRadiusSm)),
      child: Text(text, style: theme.textTheme.bodySmall?.copyWith(color: foreground)),
    );
  }
}
