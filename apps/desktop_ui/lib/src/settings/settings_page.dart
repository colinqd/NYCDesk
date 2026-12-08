// 设置页：首屏只放日常真的要调的，运维与排障用的折进一层「高级」。
//
// 为什么这么分（用户 2026-12-03 反馈"设置页太长，不需要的内容可以删"）：
// 普通用户只关心三件事——画面清不清晰、配对码是多少、开机/远程解锁开没开。
// 端点地址、捕获级别、单独的分辨率与码率、设备身份、信任 manifest 是运维下发或排障才碰的：
// 折叠一次点击就能到，删掉会让运维没路走，所以折而不删。
// 「为什么不像以前那样每段都展开」：六段默认展开等于没有优先级，用户在第一屏看到的
// 一半是 pin 与 manifest 明细，而他要找的帧率在第二屏。
//
// 每一项仍然必须能指到读取它的代码（docs/desktop-settings.md §3 是逐项对照表）：
// 首屏的画质/帧率/配对码**改完立刻写盘**——它们的值全部来自固定候选，不存在"改了一半"的
// 中间态，所以不需要一个"保存"按钮；高级里的监听端口与信令仍然是显式保存，那两项有
// 跨字段校验（端口范围、pin 必须与地址端口三样齐备）。

import 'dart:async';
import 'dart:io';

import 'package:flutter/material.dart';
import 'package:flutter/services.dart';

import '../controlled/autostart.dart';
import '../controlled/listen_port.dart';
import '../endpoint/endpoint_config.dart';
import '../shell/info_tip.dart';
import '../trust/desktop_trust.dart';
import '../trust/manifest_trust.dart';
import '../trust/trust_keys.dart';
import 'desktop_settings.dart';
import 'identity_probe.dart';
import 'manifest_import.dart';
import 'media_permission_title.dart';
import 'unlock_service_control.dart';

/// 设置页。所有 IO 都是注入的（测试用临时目录 + 假验签器）。
class SettingsPage extends StatefulWidget {
  const SettingsPage({
    super.key,
    this.endpointStore,
    this.settingsStore,
    this.trust,
    this.identityProbe,
    this.initialSettings = const DesktopSettings(),
    this.onSettingsChanged,
    this.onEndpointChanged,
    this.inspectManifest,
    this.autostart,
    this.unlockService,
  });

  final EndpointStore? endpointStore;
  final SettingsStore? settingsStore;
  final DesktopTrust? trust;
  final IdentityProbe? identityProbe;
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
  // ---- 端点（高级） ----
  final TextEditingController _host = TextEditingController();
  final TextEditingController _port = TextEditingController();
  ResolvedEndpoint? _resolved;
  ResolvedEndpoint? _base;
  String? _endpointError;
  String? _endpointMessage;
  bool _endpointAttempted = false;
  bool _endpointBusy = false;

  // ---- 被控端参数 ----
  late ControlledSettings _controlled = widget.initialSettings.controlled;
  late final TextEditingController _pairCode =
      TextEditingController(text: _controlled.pairCode);
  late final TextEditingController _signalingHost =
      TextEditingController(text: _controlled.signalingHost);
  late final TextEditingController _signalingPort =
      TextEditingController(text: _controlled.signalingPort.toString());
  late final TextEditingController _signalingPin =
      TextEditingController(text: _controlled.signalingPin);
  late final TextEditingController _listenPort =
      TextEditingController(text: widget.initialSettings.controlled.listenPort.toString());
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

  // ---- 启动与远程服务 ----
  AutostartStatus? _autostartStatus;
  UnlockServiceStatus? _unlockStatus;
  String? _unlockMessage;
  bool _serviceBusy = false;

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
    unawaited(_loadEndpoint());
    unawaited(_loadTrust());
    unawaited(_loadIdentity());
    unawaited(_loadAutostart());
    unawaited(_loadUnlockService());
  }

  /// 别的页面（被控端）也写这几个字段：它写完会通过壳把新设置传进来。
  /// 不跟上的话，这一页下一次保存（哪怕只是改配对码）就会拿旧值把刚写的冲回去。
  @override
  void didUpdateWidget(SettingsPage oldWidget) {
    super.didUpdateWidget(oldWidget);
    final ControlledSettings oldControlled = oldWidget.initialSettings.controlled;
    final ControlledSettings newControlled = widget.initialSettings.controlled;
    // 被控页现在也能写这几个字段（端口 / 摄像头 / 麦克风）：不同步的话，本页副本还是旧值，
    // 下一次保存会把那边刚打开的授权写回 false —— 用户看到的是"开了又自己关"。
    if (newControlled.listenPort != oldControlled.listenPort) {
      _learnControlledField(listenPort: newControlled.listenPort);
      _listenPort.text = '${newControlled.listenPort}';
    }
    if (newControlled.allowRemoteCamera != oldControlled.allowRemoteCamera) {
      _learnControlledField(allowCamera: newControlled.allowRemoteCamera);
    }
    if (newControlled.allowRemoteAudio != oldControlled.allowRemoteAudio) {
      _learnControlledField(allowAudio: newControlled.allowRemoteAudio);
    }
  }

  /// 只更新从别处学到的那几位，其余保持本页正在编辑的值（用户可能刚改了一半）。
  void _learnControlledField({int? listenPort, bool? allowCamera, bool? allowAudio}) {
    _controlled = _controlled.copyWith(
      listenPort: listenPort,
      allowRemoteCamera: allowCamera,
      allowRemoteAudio: allowAudio,
    );
  }

  @override
  void dispose() {
    _host.dispose();
    _port.dispose();
    _listenPort.dispose();
    _pairCode.dispose();
    _signalingHost.dispose();
    _signalingPort.dispose();
    _signalingPin.dispose();
    _manifestPath.dispose();
    super.dispose();
  }

  EndpointDraft get _draft => EndpointDraft(host: _host.text, port: _port.text);

  Future<void> _loadEndpoint() async {
    final EndpointStore? store = widget.endpointStore;
    if (store == null) {
      return;
    }
    try {
      final ResolvedEndpoint resolved = await store.load();
      final ResolvedEndpoint? base = await _loadBase(store);
      if (!mounted) {
        return;
      }
      setState(() {
        _resolved = resolved;
        _base = base;
        _endpointError = null;
        _host.text = resolved.spec.host;
        _port.text = resolved.spec.port.toString();
      });
    } on EndpointConfigException catch (error) {
      if (!mounted) {
        return;
      }
      setState(() => _endpointError = error.message);
    }
  }

  Future<ResolvedEndpoint?> _loadBase(EndpointStore store) async {
    try {
      return await store.loadBase();
    } on EndpointConfigException {
      // 配置层坏掉时仍然允许保存用户层：用户可能正是在修一个坏掉的配置层之外的地址。
      return null;
    }
  }

  Future<void> _saveEndpoint() async {
    final EndpointStore? store = widget.endpointStore;
    setState(() {
      _endpointAttempted = true;
      _endpointMessage = null;
    });
    final EndpointDraft draft = _draft;
    if (!draft.isValid) {
      setState(() => _endpointMessage = '有字段不合法，未保存');
      return;
    }
    if (store == null) {
      setState(() => _endpointMessage = '当前没有配置来源，无法保存');
      return;
    }
    final EndpointSpec spec = EndpointSpec(host: draft.trimmedHost, port: draft.parsedPort!);
    final ResolvedEndpoint? base = _base;
    // 填回配置层的地址 = 删掉用户层（回到配置默认）。这也是「恢复配置默认」唯一要做的事，
    // 所以它不再单独占一个按钮：配对页「高级」里已经有一个干同样事的入口。
    final bool sameAsConfig = base != null && base.spec.addr == spec.addr;
    setState(() => _endpointBusy = true);
    try {
      if (sameAsConfig) {
        await store.clearUser();
      } else {
        await store.saveUser(spec);
      }
      await _loadEndpoint();
      if (!mounted) {
        return;
      }
      setState(() => _endpointMessage = sameAsConfig
          ? '已恢复配置默认（用户层已删除）'
          : '已保存：下次连接使用 ${spec.addr}');
      widget.onEndpointChanged?.call();
    } on FileSystemException catch (error) {
      if (mounted) {
        setState(() => _endpointMessage =
            '保存失败：${error.osError?.message ?? error.message}（本次改动不会被记住）');
      }
    } finally {
      if (mounted) {
        setState(() => _endpointBusy = false);
      }
    }
  }

  /// 落一次「分辨率 × 码率」的改动，并保证结果合法。
  ///
  /// 为什么改下拉框时就纠正、而不是等到保存：非法组合一旦留在表单里，下一个下拉框的
  /// value 就不在候选列表里，界面先崩；而且"改完能看"比"保存时被拒"更早、更清楚。
  /// 纠正方向与宿主启动兜底一致：保分辨率、抬码率（见 [fixQualityFloor]）。
  void _setQuality({int? maxWidth, int? bitrateKbps}) {
    ControlledSettings next = _controlled.copyWith(maxWidth: maxWidth, bitrateKbps: bitrateKbps);
    final QualityFloorFix? fix = fixQualityFloor(next.maxWidth, next.bitrateKbps);
    if (fix != null) {
      next = next.copyWith(bitrateKbps: fix.bitrateKbps);
      _qualityMigrationNotice = fix.message;
    } else {
      // 用户自己把组合调回合法值：之前那条迁移/纠正说明不再适用。
      _qualityMigrationNotice = null;
    }
    _controlled = next;
  }

  /// 首屏的画质/帧率：值只可能来自固定候选，改完立刻写盘。
  ///
  /// 为什么不要「保存」按钮：这两项没有跨字段校验，一个按钮只能换来一个"忘了按"的坑。
  Future<void> _applyQuality(ControlledSettings next) async {
    setState(() {
      _controlled = next;
      _qualityMigrationNotice = null;
    });
    await _persist();
  }

  /// 本机偏好的当前快照：以盘上那份为底，只覆盖这一页管的三个字段。
  ///
  /// 为什么不是 new 一份：`DesktopSettings` 还有页面不显示的字段（`close_to_tray_notice_disabled`
  /// 是托盘那边写的）。整份重建会把它们静默冲回默认值——用户勾过"关窗不再提示"，
  /// 来这一页调一下帧率就又会被问一次。
  DesktopSettings get _snapshot {
    final DesktopSettings base = widget.settingsStore?.current ?? widget.initialSettings;
    return base.copyWith(
      controlled: _controlled,
      diagnosticsOverlay: _diagnosticsOverlay,
      qualityMigrationApplied: _qualityMigrationApplied,
    );
  }

  /// 写一份本机偏好；失败只留一条可见警告（这是体验偏好，不该把用户挡在外面）。
  ///
  /// 写盘一律取调用当下的整份 `_controlled`：分字段写盘会出现"改了 A 顺手把 B 写回旧值"。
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
    final int? port = parseListenPort(_listenPort.text);
    if (port == null) {
      setState(() => _controlledError = kListenPortErrorText);
      return;
    }
    final String pairCode = _pairCode.text.trim();
    // 必填：服务端不再下发随机码，空码的注册会被 PAIR_CODE_REQUIRED 拒掉。
    // 与其让用户在「允许被控」上撞一个服务端错误，不如在这里当场拦住。
    if (!RegExp(r'^[0-9]{6}$').hasMatch(pairCode)) {
      setState(() => _controlledError = '配对码必填：6 位数字');
      return;
    }
    final String signalingHost = _signalingHost.text.trim();
    final int? signalingPort = int.tryParse(_signalingPort.text.trim());
    final String signalingPin = _signalingPin.text.trim();
    if (signalingPin.isNotEmpty && !RegExp(r'^[0-9a-fA-F]{64}$').hasMatch(signalingPin)) {
      setState(() => _controlledError = '信令 pin 必须是 64 位十六进制（留空 = 不挂信令）');
      return;
    }
    if (signalingPin.isNotEmpty &&
        (signalingHost.isEmpty || signalingPort == null || signalingPort <= 0 ||
            signalingPort > 65535)) {
      setState(() => _controlledError = '挂了信令 pin 就必须同时给信令地址与端口');
      return;
    }
    final DesktopSettings updated = _snapshot.copyWith(
      controlled: _controlled.copyWith(
        listenPort: port,
        pairCode: pairCode,
        signalingHost: signalingHost,
        signalingPort: signalingPort ?? _controlled.signalingPort,
        signalingPin: signalingPin.toLowerCase(),
      ),
    );
    setState(() => _controlledBusy = true);
    try {
      await widget.settingsStore?.save(updated);
      if (!mounted) {
        return;
      }
      setState(() {
        _controlled = updated.controlled;
        // 留空保存时存下的是默认端口：框里要显示它真正存下的值，否则下次看到空框
        // 会以为"没保存成功"，再点一次又覆盖一遍。
        _listenPort.text = '${updated.controlled.listenPort}';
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
    final EndpointStore? store = widget.endpointStore;
    if (inspection == null || !inspection.ok || store == null) {
      return;
    }
    setState(() => _trustBusy = true);
    final String? error = await importVerifiedManifest(
      sourcePath: _manifestPath.text,
      destinationPath: store.paths.configPath,
    );
    if (!mounted) {
      return;
    }
    setState(() {
      _trustBusy = false;
      _importMessage = error ?? '已写入 ${store.paths.configPath}，重新读取生效';
    });
    if (error == null) {
      await _loadTrust();
      widget.onEndpointChanged?.call();
    }
  }

  @override
  Widget build(BuildContext context) {
    final ThemeData theme = Theme.of(context);
    return SingleChildScrollView(
      key: const Key('settingsPage'),
      padding: const EdgeInsets.all(24),
      child: Center(
        child: ConstrainedBox(
          constraints: const BoxConstraints(maxWidth: 880),
          child: Column(
            crossAxisAlignment: CrossAxisAlignment.stretch,
            children: <Widget>[
              Text('设置', style: theme.textTheme.headlineSmall),
              const SizedBox(height: 4),
              Text('保存在本机；改完下次点「允许被控」时生效。',
                  style: theme.textTheme.bodySmall),
              if (_settingsWarning != null) ...<Widget>[
                const SizedBox(height: 12),
                _Banner(
                  key: const Key('settingsLoadWarning'),
                  tone: _BannerTone.warning,
                  text: _settingsWarning!,
                ),
              ],
              const SizedBox(height: 20),
              _section(
                theme,
                key: const Key('settingsCommonSection'),
                title: '常用',
                child: _buildCommonSection(theme),
              ),
              if (widget.autostart != null || widget.unlockService != null) ...<Widget>[
                const SizedBox(height: 16),
                _section(
                  theme,
                  key: const Key('settingsStartupSection'),
                  title: '启动与远程服务',
                  child: _buildStartupSection(theme),
                ),
              ],
              const SizedBox(height: 16),
              _advancedCard(theme),
              const SizedBox(height: 24),
            ],
          ),
        ),
      ),
    );
  }

  /// 首屏：画面质量（含帧率）与配对码。
  Widget _buildCommonSection(ThemeData theme) {
    return Column(
      crossAxisAlignment: CrossAxisAlignment.stretch,
      children: <Widget>[
        Column(
          key: const Key('settingsQualityGroup'),
          crossAxisAlignment: CrossAxisAlignment.stretch,
          children: <Widget>[
            Text('画面质量', style: theme.textTheme.titleSmall),
            const SizedBox(height: 8),
            Wrap(
              spacing: 8,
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
            const SizedBox(height: 4),
            Text(
              '当前生效：${describeControlledQuality(_controlled)}',
              key: const Key('settingsQualityEffective'),
              style: theme.textTheme.bodySmall,
            ),
            if (_qualityMigrationNotice != null) ...<Widget>[
              const SizedBox(height: 8),
              Container(
                key: const Key('settingsQualityMigrationNotice'),
                padding: const EdgeInsets.all(12),
                decoration: BoxDecoration(
                  color: theme.colorScheme.surfaceContainerHighest,
                  borderRadius: BorderRadius.circular(8),
                ),
                child: Text(_qualityMigrationNotice!, style: theme.textTheme.bodySmall),
              ),
            ],
            const SizedBox(height: 12),
            Row(
              children: <Widget>[
                Text('帧率', style: theme.textTheme.titleSmall),
                const SizedBox(width: 12),
                Expanded(
                  child: SegmentedButton<int>(
                    key: const Key('settingsFpsSelector'),
                    segments: <ButtonSegment<int>>[
                      for (final int fps in kAllowedFps)
                        ButtonSegment<int>(value: fps, label: Text('$fps fps')),
                    ],
                    selected: <int>{_controlled.fps},
                    onSelectionChanged: (Set<int> selection) => unawaited(
                        _applyQuality(_controlled.copyWith(fps: selection.first))),
                  ),
                ),
              ],
            ),
          ],
        ),
        const Divider(height: 32),
        // 配对码是**唯一凭证**：没有码就起不了被控端，而服务端拒的是"没带码的注册"，
        // 用户会以为是网络问题。它必须留在首屏，不能折进高级。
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
            errorText: _pairCode.text.trim().length == 6 ? null : '需要 6 位数字',
            suffixIcon: const Padding(
              padding: EdgeInsets.only(right: 8),
              child: InfoTip(
                key: Key('settingsPairCodeTip'),
                message: '长期有效，直到你修改；改码后旧码立即失效。',
              ),
            ),
            suffixIconConstraints: const BoxConstraints(minWidth: 40, minHeight: 40),
            border: const OutlineInputBorder(),
          ),
          onChanged: (String value) => unawaited(_onPairCodeChanged(value)),
        ),
      ],
    );
  }

  /// 启动与远程服务：两行开关，值都**实查**（注册表 / SCM），不缓存、不假装。
  Widget _buildStartupSection(ThemeData theme) {
    final AutostartStatus? autostart = _autostartStatus;
    final UnlockServiceStatus? unlock = _unlockStatus;
    return Column(
      crossAxisAlignment: CrossAxisAlignment.stretch,
      children: <Widget>[
        if (widget.autostart != null)
          SwitchListTile(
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
          ),
        if (widget.unlockService != null) ...<Widget>[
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
          // 两个按钮只在"状态不对"时出现：查询正常时它们都是噪音，而它们正好占掉
          // 首屏 48 px——首屏放不下「高级」入口就是从这类常驻按钮里丢的。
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

  Widget _section(
    ThemeData theme, {
    required Key key,
    required String title,
    String? subtitle,
    required Widget child,
  }) {
    return Card(
      key: key,
      child: Padding(
        padding: const EdgeInsets.all(16),
        child: Column(
          crossAxisAlignment: CrossAxisAlignment.stretch,
          children: <Widget>[
            Text(title, style: theme.textTheme.titleLarge),
            if (subtitle != null) ...<Widget>[
              const SizedBox(height: 4),
              Text(subtitle, style: theme.textTheme.bodySmall),
            ],
            const SizedBox(height: 16),
            child,
          ],
        ),
      ),
    );
  }

  /// 「高级」：一个折叠区装下运维下发与排障要的全部，默认收起。
  ///
  /// 为什么只折一层：以前是六段各自展开，用户在第一屏看到的是 pin 与 manifest 明细。
  /// 折成一层之后，"到底哪些是高级的"只需要记一件事——不在这里面的都是日常的。
  Widget _advancedCard(ThemeData theme) {
    return Card(
      child: ExpansionTile(
        key: const Key('settingsAdvancedSection'),
        title: const Text('高级', style: TextStyle(fontSize: 20)),
        subtitle: const Text('端点地址、被控端参数、设备身份、信任清单、诊断叠加层：运维下发或排障时才改'),
        tilePadding: const EdgeInsets.symmetric(horizontal: 20),
        childrenPadding: const EdgeInsets.fromLTRB(20, 0, 20, 20),
        expandedCrossAxisAlignment: CrossAxisAlignment.stretch,
        children: <Widget>[
          _groupTitle(
            theme,
            '端点地址',
            tipKey: const Key('settingsEndpointTip'),
            tip: '连接页粘贴「配对码@主机:端口」就会记下服务器；这里只是运维下发的默认地址。',
          ),
          _buildEndpointSection(theme),
          const Divider(height: 32),
          _groupTitle(theme, '被控端参数'),
          _buildControlledSection(theme),
          const Divider(height: 32),
          _groupTitle(theme, '设备身份'),
          _buildIdentitySection(theme),
          const Divider(height: 32),
          _groupTitle(theme, '信任清单'),
          _buildTrustSection(theme),
          const Divider(height: 32),
          SwitchListTile(
            key: const Key('settingsDiagnosticsSwitch'),
            contentPadding: EdgeInsets.zero,
            title: const Text('显示诊断叠加层'),
            subtitle: const Text('会话画面上叠一层实时指标（本端显示，立即生效）'),
            value: _diagnosticsOverlay,
            onChanged: _setDiagnosticsOverlay,
          ),
        ],
      ),
    );
  }

  Widget _groupTitle(ThemeData theme, String text, {Key? tipKey, String? tip}) {
    return Padding(
      padding: const EdgeInsets.only(bottom: 12),
      child: tip == null
          ? Text(text, style: theme.textTheme.titleMedium)
          : Row(
              children: <Widget>[
                Flexible(child: Text(text, style: theme.textTheme.titleMedium)),
                InfoTip(key: tipKey, message: tip),
              ],
            ),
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

  Widget _buildEndpointSection(ThemeData theme) {
    final ResolvedEndpoint? resolved = _resolved;
    final String? error = _endpointError;
    return Column(
      key: const Key('settingsEndpointSection'),
      crossAxisAlignment: CrossAxisAlignment.stretch,
      children: <Widget>[
        Text(
          key: const Key('settingsEndpointSource'),
          error != null
              ? '端点配置不可用：$error'
              : resolved == null
                  ? '读取中…'
                  : '当前生效：${resolved.source.label} · ${resolved.spec.addr}',
          style: theme.textTheme.bodyMedium?.copyWith(
            color: error != null ? theme.colorScheme.error : null,
          ),
        ),
        const SizedBox(height: 12),
        Row(
          crossAxisAlignment: CrossAxisAlignment.start,
          children: <Widget>[
            Expanded(
              flex: 3,
              child: TextField(
                key: const Key('settingsHostField'),
                controller: _host,
                decoration: InputDecoration(
                  labelText: '主机地址（host）',
                  hintText: 'signal.example.com 或 203.0.113.10',
                  border: const OutlineInputBorder(),
                  errorText: (_endpointAttempted || _host.text.isNotEmpty)
                      ? _draft.hostError
                      : null,
                ),
                onChanged: (_) => setState(() {}),
              ),
            ),
            const SizedBox(width: 12),
            Expanded(
              child: TextField(
                key: const Key('settingsPortField'),
                controller: _port,
                keyboardType: TextInputType.number,
                inputFormatters: <TextInputFormatter>[FilteringTextInputFormatter.digitsOnly],
                decoration: InputDecoration(
                  labelText: '端口',
                  border: const OutlineInputBorder(),
                  errorText: (_endpointAttempted || _port.text.isNotEmpty)
                      ? _draft.portError
                      : null,
                ),
                onChanged: (_) => setState(() {}),
              ),
            ),
          ],
        ),
        const SizedBox(height: 12),
        Wrap(
          spacing: 12,
          runSpacing: 8,
          crossAxisAlignment: WrapCrossAlignment.center,
          children: <Widget>[
            FilledButton(
              key: const Key('settingsSaveEndpointButton'),
              onPressed: _endpointBusy ? null : _saveEndpoint,
              child: Text(_endpointBusy ? '保存中…' : '保存端点'),
            ),
            if (_endpointMessage != null)
              Text(
                _endpointMessage!,
                key: const Key('settingsEndpointMessage'),
                style: theme.textTheme.bodySmall,
              ),
          ],
        ),
      ],
    );
  }

  Widget _buildControlledSection(ThemeData theme) {
    // 码率候选里低于本档地板的那几项要当场标注：点了它们会立刻被改成合法组合，
    // 不标的话用户会以为"点了没反应"。
    final int floorKbps = qualityFloorKbps(_controlled.maxWidth);
    return Column(
      key: const Key('settingsControlledSection'),
      crossAxisAlignment: CrossAxisAlignment.stretch,
      children: <Widget>[
        DropdownButtonFormField<CapturePreference>(
          key: const Key('settingsCaptureDropdown'),
          value: _controlled.capture,
          decoration: InputDecoration(
            labelText: '捕获级别',
            helper: _helperTip(
              theme,
              const Key('settingsCaptureTip'),
              null,
              '默认「自动」；画不出画面时才逐级换。',
            ),
            border: const OutlineInputBorder(),
          ),
          items: <DropdownMenuItem<CapturePreference>>[
            for (final CapturePreference value in CapturePreference.values)
              DropdownMenuItem<CapturePreference>(value: value, child: Text(value.label)),
          ],
          onChanged: (CapturePreference? value) {
            if (value != null) {
              setState(() => _controlled = _controlled.copyWith(capture: value));
            }
          },
        ),
        const SizedBox(height: 16),
        Text('单独调分辨率与码率', style: theme.textTheme.titleSmall),
        const SizedBox(height: 8),
        DropdownButtonFormField<int>(
          key: const Key('settingsMaxWidthDropdown'),
          value: _controlled.maxWidth,
          decoration: const InputDecoration(
            labelText: '分辨率上限',
            border: OutlineInputBorder(),
          ),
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
        ),
        const SizedBox(height: 16),
        DropdownButtonFormField<int>(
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
            border: const OutlineInputBorder(),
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
        ),
        const SizedBox(height: 16),
        TextField(
          key: const Key('settingsListenPortField'),
          controller: _listenPort,
          keyboardType: TextInputType.number,
          inputFormatters: <TextInputFormatter>[FilteringTextInputFormatter.digitsOnly],
          decoration: InputDecoration(
            labelText: '监听端口',
            // 留空＝默认端口是"动作"；为什么不能随机、改完何时生效，收进问号。
            // 两句与被控页共用同一份常量（kListenPortHelperText / kListenPortExplanation）。
            helperText: kListenPortHelperText,
            suffixIcon: const Padding(
              padding: EdgeInsets.only(right: 8),
              child: InfoTip(
                key: Key('settingsListenPortTip'),
                message: kListenPortExplanation,
              ),
            ),
            suffixIconConstraints: const BoxConstraints(minWidth: 40, minHeight: 40),
            border: const OutlineInputBorder(),
          ),
        ),
        const SizedBox(height: 8),
        SwitchListTile(
          key: const Key('settingsAllowInputSwitch'),
          contentPadding: EdgeInsets.zero,
          title: const Text('允许远程输入（键鼠）'),
          subtitle: const Text('关闭后只传画面：对方能看到屏幕，但点不动、也打不了字'),
          value: _controlled.allowRemoteInput,
          onChanged: (bool value) =>
              setState(() => _controlled = _controlled.copyWith(allowRemoteInput: value)),
        ),
        // 标题、说明与问号与被控页共用常量与同一个标题行组件：两处各写一套时，
        // 用户会看到两套规则，或者只在一页找得到「开启到底等于允许什么」。
        SwitchListTile(
          key: const Key('settingsAllowCameraSwitch'),
          contentPadding: EdgeInsets.zero,
          title: const MediaPermissionTitle(
            title: kAllowRemoteCameraTitle,
            help: kAllowRemoteCameraHelp,
            tipKey: Key('settingsAllowCameraTip'),
          ),
          subtitle: const Text(kAllowRemoteCameraSubtitle),
          value: _controlled.allowRemoteCamera,
          onChanged: (bool value) =>
              setState(() => _controlled = _controlled.copyWith(allowRemoteCamera: value)),
        ),
        SwitchListTile(
          key: const Key('settingsAllowAudioSwitch'),
          contentPadding: EdgeInsets.zero,
          title: const MediaPermissionTitle(
            title: kAllowRemoteAudioTitle,
            help: kAllowRemoteAudioHelp,
            tipKey: Key('settingsAllowAudioTip'),
          ),
          subtitle: const Text(kAllowRemoteAudioSubtitle),
          value: _controlled.allowRemoteAudio,
          onChanged: (bool value) =>
              setState(() => _controlled = _controlled.copyWith(allowRemoteAudio: value)),
        ),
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
        const SizedBox(height: 16),
        _tipTitle(
          theme,
          '信令（可选）',
          const Key('settingsSignalingTip'),
          '给宿主挂 --via-signaling 后，被控端注册到信令服务器，主控端凭配对码查到它。'
          'pin 来自运维下发的 manifest；三项不齐就不挂信令。',
        ),
        const SizedBox(height: 12),
        Row(
          children: <Widget>[
            Expanded(
              flex: 3,
              child: TextField(
                key: const Key('settingsSignalingHostField'),
                controller: _signalingHost,
                decoration: const InputDecoration(
                  labelText: '信令地址',
                  border: OutlineInputBorder(),
                ),
              ),
            ),
            const SizedBox(width: 12),
            SizedBox(
              width: 120,
              child: TextField(
                key: const Key('settingsSignalingPortField'),
                controller: _signalingPort,
                keyboardType: TextInputType.number,
                inputFormatters: <TextInputFormatter>[
                  FilteringTextInputFormatter.digitsOnly,
                  LengthLimitingTextInputFormatter(5),
                ],
                decoration: const InputDecoration(
                  labelText: '端口',
                  border: OutlineInputBorder(),
                ),
              ),
            ),
          ],
        ),
        const SizedBox(height: 12),
        TextField(
          key: const Key('settingsSignalingPinField'),
          controller: _signalingPin,
          decoration: const InputDecoration(
            labelText: '签发 CA 的 SPKI（可选；留空 = 不挂信令）',
            border: OutlineInputBorder(),
          ),
        ),
        const SizedBox(height: 16),
        Wrap(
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
        ),
      ],
    );
  }

  /// 身份：只显示"对方会看到的那一台"是谁，以及重新生成。
  ///
  /// 身份目录、CNG 容器名与设备 ID 都去掉了：前两个用户无从操作，设备 ID 就是
  /// 「nycdesk-host-」加短指纹（见 `identity_probe.dart` 的输出形状），摆着只是噪音。
  Widget _buildIdentitySection(ThemeData theme) {
    final IdentitySnapshot? identity = _identity;
    return Column(
      key: const Key('settingsIdentitySection'),
      crossAxisAlignment: CrossAxisAlignment.stretch,
      children: <Widget>[
        _factRow(theme, '设备指纹（短）', identity?.shortFingerprint ?? '—',
            key: const Key('settingsFingerprint')),
        if (_identityError != null)
          Text(
            _identityError!,
            key: const Key('settingsIdentityError'),
            style: theme.textTheme.bodySmall?.copyWith(color: theme.colorScheme.error),
          ),
        if (identity == null && _identityError == null)
          Text(
            widget.identityProbe == null
                ? '当前入口没有身份探针（测试/嵌入模式），无法读取本机身份'
                : '读取中…',
            key: const Key('settingsIdentityPending'),
            style: theme.textTheme.bodySmall,
          ),
        const SizedBox(height: 12),
        Align(
          alignment: Alignment.centerLeft,
          child: OutlinedButton.icon(
            key: const Key('settingsResetIdentityButton'),
            onPressed: _identityBusy ? null : _resetIdentity,
            icon: const Icon(Icons.badge_outlined),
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
              style: const TextStyle(fontFamily: 'monospace', fontSize: 13),
            ),
          ),
        ],
      ),
    );
  }

  /// 信任：只回答"当前用的是哪一份"，以及导入入口。
  ///
  /// 版本 / key_id / 有效期 / 两条 pin 明细都删了：它们是排障时看日志的东西，
  /// 摆在设置页只会让"我现在到底信谁"更难回答。候选被拒仍然要说，那是"用的不是你以为的那份"。
  Widget _buildTrustSection(ThemeData theme) {
    final ResolvedTrust? trust = _resolvedTrust;
    final ManifestInspection? inspection = _inspection;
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
          _factRow(theme, '来源', trust.source.label,
              key: const Key('settingsTrustSource')),
          if (trust.rejected != null)
            _Banner(
              tone: _BannerTone.warning,
              text: '候选 manifest 被拒，当前用的是${trust.source.label}：'
                  '${trust.rejected!.failure.label}（${trust.rejected!.detail}）',
            ),
        ],
        const SizedBox(height: 16),
        _tipTitle(
          theme,
          '导入 manifest',
          const Key('settingsManifestTip'),
          '选择一份运维下发的 manifest，先验签再写入 '
          '${widget.endpointStore?.paths.configPath ?? '本机配置'}。',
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
                  border: OutlineInputBorder(),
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
        if (inspection != null) ...<Widget>[
          const SizedBox(height: 12),
          _Banner(
            key: const Key('settingsManifestResult'),
            tone: inspection.ok ? _BannerTone.ok : _BannerTone.error,
            text: inspection.ok
                ? inspection.summary
                : '验签失败 · ${inspection.summary}${inspection.hint == null ? '' : '\n${inspection.hint}'}',
          ),
          if (inspection.ok)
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
        ],
        if (_importMessage != null)
          Padding(
            padding: const EdgeInsets.only(top: 8),
            child: Text(_importMessage!, key: const Key('settingsImportMessage')),
          ),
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
      decoration: BoxDecoration(color: background, borderRadius: BorderRadius.circular(8)),
      child: Text(text, style: theme.textTheme.bodySmall?.copyWith(color: foreground)),
    );
  }
}
