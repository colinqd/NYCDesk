// 设置页：把原本散在启动参数与配置文件里的东西摆到界面上。
//
// 四个分区各自有明确的"什么时候生效"，而且必须**写在界面上**：
//   * 信令端点：保存即生效（下一次连接用它预填），写用户层 endpoint-user.json；
//   * 被控端参数：下一次点「允许被控」时生效（宿主进程按这些参数启动）；
//   * 身份：只能重新生成，不可编辑——它是一把密钥，不是一个名字；
//   * 信任：导入并验签后才落盘，失败必须给出原因。
//
// 这里刻意不做"改了但没作用"的开关：每一项都能指到具体读取它的代码
// （docs/desktop-settings.md 有逐项对照表）。

import 'dart:async';
import 'dart:io';

import 'package:flutter/material.dart';
import 'package:flutter/services.dart';

import '../controlled/autostart.dart';
import '../endpoint/endpoint_config.dart';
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
  /// 界面上分成两节，就是为了不让用户以为关掉这个就等于停止被控。
  final UnlockServiceControl? unlockService;

  @override
  State<SettingsPage> createState() => _SettingsPageState();
}

class _SettingsPageState extends State<SettingsPage> {
  // ---- 端点 ----
  final TextEditingController _host = TextEditingController();
  final TextEditingController _port = TextEditingController();
  late final List<TextEditingController> _pins =
      List<TextEditingController>.generate(kMaxPins, (_) => TextEditingController());
  ResolvedEndpoint? _resolved;
  ResolvedEndpoint? _base;
  String? _endpointError;
  String? _endpointMessage;
  bool _endpointAttempted = false;
  List<String> _initialPins = const <String>[];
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

  @override
  void dispose() {
    _host.dispose();
    _port.dispose();
    for (final TextEditingController controller in _pins) {
      controller.dispose();
    }
    _listenPort.dispose();
    _pairCode.dispose();
    _signalingHost.dispose();
    _signalingPort.dispose();
    _signalingPin.dispose();
    _manifestPath.dispose();
    super.dispose();
  }

  EndpointDraft get _draft => EndpointDraft(
        host: _host.text,
        port: _port.text,
        pins: _pins.map((TextEditingController controller) => controller.text).toList(),
      );

  bool get _pinsEdited {
    final List<String> current = _draft.effectivePins
        .map((String value) => value.trim().toLowerCase())
        .toList(growable: false);
    final List<String> initial = _initialPins
        .map((String value) => value.trim().toLowerCase())
        .toList(growable: false);
    return !_sameList(current, initial);
  }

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
        _initialPins = List<String>.unmodifiable(resolved.spec.pins);
        _host.text = resolved.spec.host;
        _port.text = resolved.spec.port.toString();
        for (int index = 0; index < _pins.length; index++) {
          _pins[index].text = index < resolved.spec.pins.length ? resolved.spec.pins[index] : '';
        }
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
    final EndpointSpec spec = draft.spec!;
    final ResolvedEndpoint? base = _base;
    final bool sameAsConfig = base != null &&
        base.spec.host == spec.host &&
        base.spec.port == spec.port &&
        !_pinsEdited;
    // 先判"是否等于配置默认"：填回配置层的地址时，pin 本来就该是配置层那份，
    // 这时提醒"pin 可能也要换"纯属噪音（它是同一个入口，不存在自相矛盾）。
    final ResolvedEndpoint? current = _resolved;
    if (!sameAsConfig &&
        current != null &&
        endpointPinsLikelyStale(current: current.spec, draft: draft)) {
      final bool confirmed = await _confirmPinStale(current.spec, draft) ?? false;
      if (!confirmed) {
        setState(() => _endpointMessage = '已取消保存');
        return;
      }
    }
    setState(() => _endpointBusy = true);
    try {
      if (sameAsConfig) {
        await store.clearUser();
      } else {
        await store.saveUser(
          EndpointSpec(
            host: spec.host,
            port: spec.port,
            // 只有用户真的改了 pin 才写进用户层（docs §4.2 的继承规则）。
            pins: _pinsEdited ? spec.pins : const <String>[],
          ),
        );
      }
      await _loadEndpoint();
      if (!mounted) {
        return;
      }
      setState(() => _endpointMessage = sameAsConfig
          ? '已恢复配置默认（用户层已删除）'
          : '已保存：下次连接使用 ${spec.host}:${spec.port}');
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

  /// 改地址而 pin 未动 → 保存前显式确认。
  ///
  /// 这条不是"多一步烦人"：endpoint_config 把 host/port/pins 绑成同一个对象，
  /// 换服务器必然换证书。静默保存的结果是握手时报 `TLS_PIN_MISMATCH`，
  /// 而用户看到的是"连不上"——他会去查网络，而不是回来看自己改过什么。
  Future<bool?> _confirmPinStale(EndpointSpec current, EndpointDraft draft) {
    return showDialog<bool>(
      context: context,
      builder: (BuildContext context) => AlertDialog(
        key: const Key('settingsPinStaleDialog'),
        title: const Text('地址改了，pin 没改'),
        content: Column(
          mainAxisSize: MainAxisSize.min,
          crossAxisAlignment: CrossAxisAlignment.start,
          children: <Widget>[
            Text('地址：${current.addr} → ${draft.trimmedHost}:${draft.parsedPort}'),
            const SizedBox(height: 12),
            const Text('pin 是服务端证书公钥的指纹，换服务器通常必须同时换 pin。'
                '只改地址会在握手时报 TLS_PIN_MISMATCH（表现为"连不上"）。'),
            const SizedBox(height: 12),
            const Text('如果这台服务器用的是同一张证书（例如只换了 IP），可以继续保存。'),
          ],
        ),
        actions: <Widget>[
          TextButton(
            key: const Key('settingsPinStaleCancel'),
            onPressed: () => Navigator.of(context).pop(false),
            child: const Text('取消'),
          ),
          FilledButton(
            key: const Key('settingsPinStaleConfirm'),
            onPressed: () => Navigator.of(context).pop(true),
            child: const Text('仍然保存'),
          ),
        ],
      ),
    );
  }

  Future<void> _resetEndpoint() async {
    final EndpointStore? store = widget.endpointStore;
    if (store == null) {
      return;
    }
    await store.clearUser();
    await _loadEndpoint();
    if (mounted) {
      setState(() => _endpointMessage = '已删除用户层，恢复配置默认');
    }
    widget.onEndpointChanged?.call();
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
    final int? port = int.tryParse(_listenPort.text.trim());
    if (port == null || port < 0 || port > 65535) {
      setState(() => _controlledError = '监听端口必须是 0–65535（0 = 自动分配）');
      return;
    }
    final String pairCode = _pairCode.text.trim();
    // 必填：服务端不再下发随机码，空码的注册会被 PAIR_CODE_REQUIRED 拒掉。
    // 与其让用户在「允许被控」上撞一个服务端错误，不如在这里当场拦住。
    if (!RegExp(r'^[0-9]{6}$').hasMatch(pairCode)) {
      setState(() => _controlledError = '配对码必填：6 位数字（长期有效，改码后旧码立即失效）');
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
    final DesktopSettings updated = DesktopSettings(
      controlled: _controlled.copyWith(
        listenPort: port,
        pairCode: pairCode,
        signalingHost: signalingHost,
        signalingPort: signalingPort ?? _controlled.signalingPort,
        signalingPin: signalingPin.toLowerCase(),
      ),
      diagnosticsOverlay: _diagnosticsOverlay,
      qualityMigrationApplied: _qualityMigrationApplied,
    );
    setState(() => _controlledBusy = true);
    try {
      final SettingsStore? store = widget.settingsStore;
      await store?.save(updated);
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

  /// 诊断叠加层是**本端界面**开关，立即生效（不经过宿主进程），所以单独保存。
  Future<void> _setDiagnosticsOverlay(bool value) async {
    final DesktopSettings updated = DesktopSettings(
      controlled: _controlled,
      diagnosticsOverlay: value,
      qualityMigrationApplied: _qualityMigrationApplied,
    );
    setState(() => _diagnosticsOverlay = value);
    try {
      await widget.settingsStore?.save(updated);
    } on FileSystemException catch (error) {
      if (mounted) {
        setState(() => _settingsWarning =
            '诊断叠加层未能保存：${error.osError?.message ?? error.message}');
      }
    }
    widget.onSettingsChanged?.call(updated);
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
              Text('这些值都保存在本机，不需要重新安装或改启动参数。',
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
                key: const Key('settingsEndpointSection'),
                title: '端点（高级）',
                subtitle: '平时不用改这里：连接页粘贴一次「配对码@主机:端口」就会记住服务器，'
                    '首次连接自动记下对端证书指纹。这里是运维下发的默认地址与身份（pin）。',
                child: _buildAdvancedEndpoint(theme),
              ),
              const SizedBox(height: 16),
              _section(
                theme,
                key: const Key('settingsControlledSection'),
                title: '被控端参数',
                subtitle: '下次点「允许被控」时生效（宿主进程按这些参数启动）。',
                child: _buildControlledSection(theme),
              ),
              const SizedBox(height: 16),
              _section(
                theme,
                key: const Key('settingsIdentitySection'),
                title: '身份',
                subtitle: '这台机器的设备身份（Windows CNG 密钥）。只显示，不可编辑。',
                child: _buildIdentitySection(theme),
              ),
              const SizedBox(height: 16),
              _section(
                theme,
                key: const Key('settingsTrustSection'),
                title: '信任',
                subtitle: '当前生效的 trust manifest，以及导入一份新的（导入前当场验签）。',
                child: _buildTrustSection(theme),
              ),
              const SizedBox(height: 16),
              _section(
                theme,
                key: const Key('settingsDiagnosticsSection'),
                title: '诊断',
                subtitle: '会话叠加层显示远端分辨率、传输方式与注入统计（本端显示，立即生效）。',
                child: SwitchListTile(
                  key: const Key('settingsDiagnosticsSwitch'),
                  contentPadding: EdgeInsets.zero,
                  title: const Text('显示诊断叠加层'),
                  subtitle: const Text('在会话画面上叠一层实时指标；关闭后恢复干净画面'),
                  value: _diagnosticsOverlay,
                  onChanged: _setDiagnosticsOverlay,
                ),
              ),
              if (widget.autostart != null || widget.unlockService != null) ...<Widget>[
                const SizedBox(height: 16),
                _section(
                  theme,
                  key: const Key('settingsStartupSection'),
                  title: '启动与远程服务',
                  subtitle: '登录自启让被控端重启后还会回来；远程解锁服务是独立的一个系统服务'
                      '（与「被控端参数」不是一回事）。两项都不弹 UAC：权限在安装时授予。',
                  child: _buildStartupSection(theme),
                ),
              ],
              const SizedBox(height: 24),
            ],
          ),
        ),
      ),
    );
  }

  /// 启动与远程服务：两行开关，值都**实查**（注册表 / SCM），不缓存、不假装。
  Widget _buildStartupSection(ThemeData theme) {
    final AutostartStatus? autostart = _autostartStatus;
    final UnlockServiceStatus? unlock = _unlockStatus;
    return Column(
      crossAxisAlignment: CrossAxisAlignment.stretch,
      children: <Widget>[
        if (widget.autostart != null) ...<Widget>[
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
          const Divider(height: 24),
        ],
        Row(
          children: <Widget>[
            Expanded(child: Text('远程解锁服务（SCM）', style: theme.textTheme.titleSmall)),
            IconButton(
              key: const Key('settingsUnlockServiceRefresh'),
              tooltip: '重新查询服务状态',
              onPressed: _serviceBusy ? null : () => unawaited(_loadUnlockService()),
              icon: const Icon(Icons.refresh, size: 18),
            ),
          ],
        ),
        Text(
          unlock == null ? '查询中…' : '状态：${unlock.label}',
          key: const Key('settingsUnlockServiceStatus'),
          style: theme.textTheme.bodyMedium,
        ),
        if (unlock != null && !unlock.manageable)
          Padding(
            padding: const EdgeInsets.only(top: 4),
            child: Text(
              unlock.state == UnlockServiceState.notInstalled
                  ? '这一版安装包里没有这个服务，或它还没被安装。'
                  : 'SCM 拒绝了查询；可尝试下面的「以管理员重新查询」。',
              style: theme.textTheme.bodySmall,
            ),
          ),
        SwitchListTile(
          key: const Key('settingsUnlockServiceSwitch'),
          contentPadding: EdgeInsets.zero,
          title: const Text('接受远程解锁请求'),
          subtitle: const Text('开启 = 启动服务；关闭 = 停止服务。只影响解锁，不影响被控端授权。'),
          value: unlock?.running ?? false,
          onChanged: unlock == null || !unlock.manageable || _serviceBusy
              ? null
              : (bool value) => _setUnlockService(value),
        ),
        if (_unlockMessage != null)
          Padding(
            padding: const EdgeInsets.only(bottom: 8),
            child: Text(
              _unlockMessage!,
              key: const Key('settingsUnlockServiceMessage'),
              style: TextStyle(color: theme.colorScheme.error),
            ),
          ),
        Align(
          alignment: Alignment.centerLeft,
          child: TextButton.icon(
            key: const Key('settingsUnlockServiceElevate'),
            onPressed: _serviceBusy ? null : () => unawaited(_elevateUnlockService()),
            icon: const Icon(Icons.admin_panel_settings_outlined, size: 18),
            label: const Text('以管理员重新授权（运行安装脚本，弹一次 UAC）'),
          ),
        ),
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
    required String subtitle,
    required Widget child,
  }) {
    return Card(
      key: key,
      child: Padding(
        padding: const EdgeInsets.all(20),
        child: Column(
          crossAxisAlignment: CrossAxisAlignment.stretch,
          children: <Widget>[
            Text(title, style: theme.textTheme.titleLarge),
            const SizedBox(height: 4),
            Text(subtitle, style: theme.textTheme.bodySmall),
            const SizedBox(height: 16),
            child,
          ],
        ),
      ),
    );
  }

  /// 端点表单收进「高级」，默认收起。
  ///
  /// 为什么折叠而不是删掉：默认路径是"粘贴连接串就完事"，把主机地址与 64 位 pin 摆在
  /// 第一屏只会让人以为必须先填它们；而运维下发与自建服务器仍然要用这两个字段。
  Widget _buildAdvancedEndpoint(ThemeData theme) {
    return ExpansionTile(
      key: const Key('settingsEndpointAdvanced'),
      title: const Text('地址与身份（pin）'),
      subtitle: const Text('换服务器或换证书时才需要改'),
      tilePadding: EdgeInsets.zero,
      childrenPadding: const EdgeInsets.only(top: 8),
      children: <Widget>[_buildEndpointSection(theme)],
    );
  }

  Widget _buildEndpointSection(ThemeData theme) {
    final ResolvedEndpoint? resolved = _resolved;
    final String? error = _endpointError;
    return Column(
      crossAxisAlignment: CrossAxisAlignment.stretch,
      children: <Widget>[
        Text(
          key: const Key('settingsEndpointSource'),
          error != null
              ? '端点配置不可用：$error'
              : resolved == null
                  ? '读取中…'
                  : '当前生效：${resolved.source.label} · 身份（pin）来源：${resolved.pinSource.label}'
                      ' · ${resolved.spec.addr}',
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
        const SizedBox(height: 16),
        Text('签发 CA 的 SPKI（可选，最多 $kMaxPins 条，64 位 hex）',
            style: theme.textTheme.titleSmall),
        const SizedBox(height: 4),
        Text(
          '留空 = 不固定服务器身份（推荐）：首次连接会按 TOFU 记下对端证书指纹，之后指纹变了会提示。'
          '填了就是显式固定——证书换了必须在这里一起改，否则连接被拒。\n'
          '留空时**继承配置层**；只有手改了才写进用户层，否则运维轮换 pin 时会被这条过期值压住。'
          '$kMaxPins 是容量上限（与服务端 pin.go 的 MaxPins 同值）：证书轮换时新旧 pin 并存用得上。',
          style: theme.textTheme.bodySmall,
        ),
        if (_draft.effectivePins.isEmpty) ...<Widget>[
          const SizedBox(height: 6),
          Text(
            '当前生效：0 条 pin —— 不固定身份，首次连接按 TOFU 记下对端证书指纹。',
            key: const Key('settingsPinsEmptyNotice'),
            style: theme.textTheme.bodySmall?.copyWith(color: theme.colorScheme.error),
          ),
        ],
        const SizedBox(height: 8),
        for (int index = 0; index < kMaxPins; index++) ...<Widget>[
          Padding(
            padding: const EdgeInsets.only(bottom: 8),
            child: TextField(
              key: Key('settingsPinField$index'),
              controller: _pins[index],
              style: const TextStyle(fontFamily: 'monospace', fontSize: 12),
              decoration: InputDecoration(
                labelText: 'pin ${index + 1}',
                border: const OutlineInputBorder(),
                isDense: true,
                errorText: _pins[index].text.trim().isEmpty
                    ? null
                    : pinEntryError(_pins[index].text),
              ),
              onChanged: (_) => setState(() {}),
            ),
          ),
        ],
        if (_draft.pinsError != null)
          Text(
            key: const Key('settingsPinsError'),
            _draft.pinsError!,
            style: theme.textTheme.bodySmall?.copyWith(color: theme.colorScheme.error),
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
            OutlinedButton(
              key: const Key('settingsResetEndpointButton'),
              onPressed: _endpointBusy ? null : _resetEndpoint,
              child: const Text('恢复配置默认'),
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
      crossAxisAlignment: CrossAxisAlignment.stretch,
      children: <Widget>[
        DropdownButtonFormField<CapturePreference>(
          key: const Key('settingsCaptureDropdown'),
          value: _controlled.capture,
          decoration: const InputDecoration(
            labelText: '捕获级别',
            border: OutlineInputBorder(),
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
        Text('画面质量', style: theme.textTheme.titleSmall),
        const SizedBox(height: 4),
        Text(
          '分辨率和码率各管一件事：宽度决定"糊不糊"，码率决定"动起来之后糊不糊"。'
          '两个都压低就是又糊又卡，只压一个是半吊子。所以下面一次给一档。',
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
                  setState(() {
                    _controlled = _controlled.withQualityPreset(preset);
                    _qualityMigrationNotice = null;
                  });
                },
              ),
          ],
        ),
        const SizedBox(height: 8),
        Text(
          '当前生效：${describeControlledQuality(_controlled)}',
          key: const Key('settingsQualityEffective'),
          style: theme.textTheme.bodySmall,
        ),
        ExpansionTile(
          key: const Key('settingsQualityAdvanced'),
          tilePadding: EdgeInsets.zero,
          initiallyExpanded: _controlled.qualityPreset == QualityPreset.custom,
          title: const Text('高级：单独调分辨率与码率'),
          subtitle: const Text('只在预设都不合适时用；两个值分开调很容易调出"又糊又卡"'),
          children: <Widget>[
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
              decoration: const InputDecoration(
                labelText: '目标码率',
                border: OutlineInputBorder(),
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
          ],
        ),
        const SizedBox(height: 16),
        Text('帧率', style: theme.textTheme.titleSmall),
        const SizedBox(height: 8),
        SegmentedButton<int>(
          key: const Key('settingsFpsSelector'),
          segments: <ButtonSegment<int>>[
            for (final int fps in kAllowedFps)
              ButtonSegment<int>(value: fps, label: Text('$fps fps')),
          ],
          selected: <int>{_controlled.fps},
          onSelectionChanged: (Set<int> selection) {
            setState(() => _controlled = _controlled.copyWith(fps: selection.first));
          },
        ),
        const SizedBox(height: 16),
        TextField(
          key: const Key('settingsListenPortField'),
          controller: _listenPort,
          keyboardType: TextInputType.number,
          inputFormatters: <TextInputFormatter>[FilteringTextInputFormatter.digitsOnly],
          decoration: const InputDecoration(
            labelText: '监听端口',
            helperText: '0 = 由系统分配（推荐）；固定端口在端口被占用时会让被控启动失败',
            border: OutlineInputBorder(),
          ),
        ),
        const SizedBox(height: 8),
        const SizedBox(height: 16),
        // 配对码是**唯一凭证**：服务端不再下发随机码，没有码就起不了被控端，
        // 所以它不能藏在折叠区里——服务端拒的是 "没带码的注册"，用户却会以为是网络问题。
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
            helperText: '长期有效，直到你修改；改码后旧码立即失效。没有码不能启动被控端。',
            errorText: _pairCode.text.trim().isEmpty || _pairCode.text.trim().length != 6
                ? "需要 6 位数字"
                : null,
            border: const OutlineInputBorder(),
          ),
          onChanged: (_) => setState(() {}),
        ),
        const SizedBox(height: 8),
        // 折叠起来：这两项是可选的高级项，展开会把「保存被控端参数」顶到屏幕外，
        // 而用户日常只改帧率/端口/开关。默认收起，需要时再展开。
        ExpansionTile(
          key: const Key('settingsAdvancedControlledTile'),
          tilePadding: EdgeInsets.zero,
          title: Text('高级：固定配对码与信令', style: theme.textTheme.titleSmall),
          children: <Widget>[
            Padding(
              padding: const EdgeInsets.only(top: 8, bottom: 8),
              child: Column(
                crossAxisAlignment: CrossAxisAlignment.start,
                children: <Widget>[
                  Text('信令（可选）', style: theme.textTheme.titleSmall),
                  const SizedBox(height: 4),
                  Text(
                    '给宿主挂 --via-signaling 后，被控端会注册到信令服务器，主控端凭配对码就能查到它。'
                    'pin 是信令中间 CA 的 SPKI（64 位 hex），按设计来自运维下发的签名 manifest——'
                    '不写进代码里。',
                    style: theme.textTheme.bodySmall,
                  ),
                  const SizedBox(height: 8),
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
                  const SizedBox(height: 8),
                ],
              ),
            ),
          ],
        ),
        SwitchListTile(
          key: const Key('settingsAllowInputSwitch'),
          contentPadding: EdgeInsets.zero,
          title: const Text('允许远程输入（键鼠）'),
          subtitle: const Text('关闭后只传画面：对方能看到屏幕，但点不动、也打不了字'),
          value: _controlled.allowRemoteInput,
          onChanged: (bool value) =>
              setState(() => _controlled = _controlled.copyWith(allowRemoteInput: value)),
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
                  style: theme.textTheme.bodySmall?.copyWith(color: theme.colorScheme.error)),
          ],
        ),
      ],
    );
  }

  Widget _buildIdentitySection(ThemeData theme) {
    final IdentitySnapshot? identity = _identity;
    return Column(
      crossAxisAlignment: CrossAxisAlignment.stretch,
      children: <Widget>[
        _factRow(theme, '设备指纹（短）', identity?.shortFingerprint ?? '—',
            key: const Key('settingsFingerprint')),
        _factRow(theme, '设备 ID', identity?.deviceId ?? '—'),
        _factRow(theme, '身份目录', identity?.directory ?? '—',
            key: const Key('settingsIdentityDir')),
        _factRow(theme, '密钥容器', identity?.containerName ?? '—',
            key: const Key('settingsContainerName')),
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

  Widget _buildTrustSection(ThemeData theme) {
    final ResolvedTrust? trust = _resolvedTrust;
    final VerifiedManifest? verified = trust?.verified;
    final ManifestInspection? inspection = _inspection;
    return Column(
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
          _factRow(theme, '内容版本', '${verified?.version ?? '—'}'),
          _factRow(theme, '签名 key_id', verified?.keyId ?? '—'),
          _factRow(
            theme,
            '有效期',
            '${_isoDate(verified?.document.validFrom)} → ${_isoDate(verified?.document.validUntil)}',
          ),
          _factRow(theme, '信令 pin', trust.pins.isEmpty ? '—' : trust.pins.join('\n'),
              key: const Key('settingsTrustPins')),
          _factRow(
            theme,
            '会话 pin',
            trust.sessionPins.isEmpty
                ? '未配置（会话通道连不上：没有身份证据）'
                : trust.sessionPins.join('\n'),
          ),
          if (trust.rejected != null)
            _Banner(
              tone: _BannerTone.warning,
              text: '候选 manifest 被拒，当前用的是${trust.source.label}：'
                  '${trust.rejected!.failure.label}（${trust.rejected!.detail}）',
            ),
        ],
        const SizedBox(height: 16),
        Text('导入 manifest', style: theme.textTheme.titleSmall),
        const SizedBox(height: 4),
        Text(
          '选择一份运维下发的 manifest 文件，先验签再写入 ${widget.endpointStore?.paths.configPath ?? '本机配置'}。',
          style: theme.textTheme.bodySmall,
        ),
        const SizedBox(height: 8),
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

String _isoDate(DateTime? value) {
  if (value == null) {
    return '—';
  }
  final DateTime utc = value.toUtc();
  return '${utc.year}-${utc.month.toString().padLeft(2, '0')}-'
      '${utc.day.toString().padLeft(2, '0')}';
}

bool _sameList(List<String> a, List<String> b) {
  if (a.length != b.length) {
    return false;
  }
  for (int index = 0; index < a.length; index++) {
    if (a[index] != b[index]) {
      return false;
    }
  }
  return true;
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
