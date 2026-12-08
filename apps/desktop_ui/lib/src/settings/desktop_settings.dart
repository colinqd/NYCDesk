// 桌面端本地设置：被控宿主启动参数 + 本端界面偏好。
//
// 为什么单独一个文件、单独一份 JSON：这些值**只属于这一台机器的这个用户**，
// 与 `endpoint.json`（运维下发的地址与身份）是两种东西——混在一份文件里，运维下发
// 新配置时会把用户改过的帧率/捕获档一起冲掉，反过来用户改设置也会污染签名范围。
//
// 读写策略刻意与 endpoint 配置不同：endpoint 配置坏了必须**报错并拒绝连接**（它是安全输入），
// 而这里是本机偏好，坏值只影响体验，所以解析一律「回落到默认值 + 留一条可见的警告」，
// 不让一个手滑编辑把用户挡在设置页外面。

import 'dart:convert';
import 'dart:io';

import '../controlled/listen_port.dart' show isValidListenPort, kListenPortDefault;
import 'signaling_file.dart';

import 'package:flutter/foundation.dart' show debugPrint;

import '../endpoint/endpoint_config.dart';

/// 本文件认识的 schema。不认识的版本整体回落到默认值（见 [DesktopSettings.decode]）。
const int kDesktopSettingsSchema = 1;

/// 帧率候选：与 `host_runner` 的 `video_fps` 语义一致，只开放三档。
///
/// 为什么不给自由输入：帧率不是越大越好（上行带宽与编码器负载都随它涨），
/// 三档覆盖"省带宽 / 常规 / 顺滑"，而任意值只会让用户在 47 和 53 之间纠结。
const List<int> kAllowedFps = <int>[10, 15, 20, 30, 60];

/// 画面宽度上限候选（0 = 不缩放）。弱网下 1080p 关键帧 121.8 KB，640 宽只要 19.6 KB。
const List<int> kAllowedMaxWidths = <int>[0, 1280, 960, 640];

/// 目标码率候选（0 = 不限制 = 不传 --bitrate）。
const List<int> kAllowedBitrates = <int>[0, 4000, 3000, 2000, 1500, 800, 300];

/// 画质预设：**分辨率和码率合起来才是"清晰度"**，所以一次给两个值。
///
/// 为什么不是两个下拉框：用户看到「分辨率上限 / 目标码率」两个独立控件时，
/// 只会改其中一个，然后得到"640 宽 + 4000 kbps"（糊）或"不缩放 + 300 kbps"（一动就花）。
/// 实测就是这么被困在糊画质里的：设置里留着 640 / 300，他自己并不知道这两个数合起来做了什么。
enum QualityPreset {
  sharp('清晰（推荐）', 0, 4000),
  balanced('均衡', 1280, 2000),
  economy('流畅 / 省流', 960, 800),
  custom('自定义（高级）', null, null);

  const QualityPreset(this.label, this.maxWidth, this.bitrateKbps);

  final String label;

  /// null 只出现在 [custom]：那两个值由高级区自己决定。
  final int? maxWidth;
  final int? bitrateKbps;

  bool get isPreset => this != custom;
}

/// 当前设置落在哪一档；两个值都不等于任何预设时是 [QualityPreset.custom]。
QualityPreset qualityPresetFor(ControlledSettings settings) {
  for (final QualityPreset preset in QualityPreset.values) {
    if (preset.isPreset &&
        preset.maxWidth == settings.maxWidth &&
        preset.bitrateKbps == settings.bitrateKbps) {
      return preset;
    }
  }
  return QualityPreset.custom;
}

/// 每个分辨率档位的**码率地板**（kbps）。数值、分界与宿主
/// `ResolutionBitrateFloor`（`native/common/src/media/adaptive_rate.cpp`）逐行对应。
///
/// 为什么要两张表：设置层必须在用户按下保存**之前**就说"这组值会糊"，
/// 宿主要兜住绕过设置层的启动参数。两处各写一份数值必然漂移，所以这组常数只有一份来源
/// （Captain 2026-11-30 现场定的三个数），Dart 这边是它的镜像；
/// `quality_preset_test.dart` 钉住的边界值与 `tests/native/adaptive_rate_test.cpp` 相同。
int qualityFloorKbps(int maxWidth) {
  // 不缩放 = 宽度未知，按最高档算。判据是"猜错哪边代价大"：猜成 1080p 只在小屏会话里
  // 多留一点码率（还有上限夹着），猜成 540p 就是用户现场看到的"1080p 被压到 300 kbps"。
  if (maxWidth == 0) return 1200;
  if (maxWidth >= 1600) return 1200; // 1080p 档
  if (maxWidth >= 1100) return 700; // 720p 档
  return 400; // 540p 及更小的 --max-width
}

/// 配 [maxWidth] 的最小**可选**码率：码率下拉框里 ≥ 地板的下一档。
int minBitrateForWidth(int maxWidth) {
  final int floor = qualityFloorKbps(maxWidth);
  int? best;
  for (final int kbps in kAllowedBitrates) {
    if (kbps <= 0 || kbps < floor) {
      continue;
    }
    if (best == null || kbps < best) {
      best = kbps;
    }
  }
  // 4000 恒在上表里，所以 best 不会为 null；回落成地板是为了万一改表时不留一个 0。
  return best ?? floor;
}

/// 「分辨率 × 码率」违规时的纠正结论；null = 这组值合法。
///
/// 纠正方向固定为**保分辨率、抬码率**，与宿主启动时的兜底同一条规则：
/// 降分辨率会静默改掉用户看到的画面尺寸，而抬码率只可能更清楚——方向是安全的。
/// 真想省流量，该降的是分辨率（「流畅 / 省流」= ≤960 宽 · 800 kbps），不是把码率压到地板下。
class QualityFloorFix {
  const QualityFloorFix({
    required this.floorKbps,
    required this.bitrateKbps,
    required this.message,
  });

  /// 该分辨率档位的地板。
  final int floorKbps;

  /// 纠正后的码率（[floorKbps] 在码率候选里的最近一档）。
  final int bitrateKbps;

  /// 给用户看的原文：说清"为什么糊 + 改成了什么 + 想省流量该选哪一档"。
  final String message;
}

/// 判定并给出纠正结论；合法（含 0 = 不限制）时返回 null。
QualityFloorFix? fixQualityFloor(int maxWidth, int bitrateKbps) {
  if (bitrateKbps <= 0) {
    return null;
  }
  final int floor = qualityFloorKbps(maxWidth);
  if (bitrateKbps >= floor) {
    return null;
  }
  final int fixed = minBitrateForWidth(maxWidth);
  final String width = maxWidth == 0 ? '不缩放（按源分辨率发）' : '≤ $maxWidth 宽';
  return QualityFloorFix(
    floorKbps: floor,
    bitrateKbps: fixed,
    message: '$width 配 $bitrateKbps kbps 撑不起画面：这一档至少要 $floor kbps，'
        '低于它就是「码率稳定、字一直是糊的」。已改成 $fixed kbps。'
        '如果链路真的窄，请选「流畅 / 省流」（≤ 960 宽 · 800 kbps）——省流量靠降分辨率，不是压码率。',
  );
}

/// 「低于均衡」的旧值：码率 500 及以下，且宽度压到 640 及以下**或干脆不缩放**。
///
/// 这批值只会来自两类人：早期的省流默认值，或者被"分辨率/码率各调一半"绕进去的人。
/// 两种情况都该被纠正一次并告知——但只纠正**一次**（见 `qualityMigrationApplied`）。
///
/// `maxWidth <= 640` 这一侧**包含 0**，而且必须包含：0 是"不缩放"，语义上是最**大**的
/// 宽度，也就是"最贵的画面 + 最省的码率"这个最坏组合。2026-12-01 用户现场就是 `0 / 300`，
/// 旧条件里多写的 `maxWidth > 0` 把它整条漏掉了——最坏的那个恰好从网眼里过去。
bool isLegacyLowQuality(int maxWidth, int bitrateKbps) =>
    bitrateKbps > 0 && bitrateKbps <= 500 && maxWidth <= 640;

/// 捕获档位。`auto` 不带 `--capture`，交给宿主的平台档位表决定（Windows: WGC→DXGI→GDI）。
enum CapturePreference {
  auto('自动（平台首选档位）', null),
  wgc('WGC（Windows Graphics Capture）', 'wgc'),
  dxgi('DXGI 桌面复制', 'dxgi'),
  gdi('GDI（兼容兜底）', 'gdi');

  const CapturePreference(this.label, this.hostFlag);

  final String label;

  /// 传给 `nycdesk_host.exe` 的 `--capture` 值；null = 不传，用宿主默认。
  final String? hostFlag;

  static CapturePreference parse(Object? raw) {
    for (final CapturePreference value in CapturePreference.values) {
      if (value.name == raw) {
        return value;
      }
    }
    return CapturePreference.auto;
  }
}

/// 会话通道是否加密。
///
/// 默认 [tls]；[plaintext] 是**显式的开发选项**，不是"兼容模式"——它让媒体与键鼠
/// 在局域网上裸奔，所以界面上必须带红字警告，而且它只在本次授权里生效、不会被静默选中。
enum SessionTlsMode {
  tls('TLS 1.3（默认）'),
  plaintext('明文（仅开发/联调）');

  const SessionTlsMode(this.label);

  final String label;

  static SessionTlsMode parse(Object? raw) {
    for (final SessionTlsMode value in SessionTlsMode.values) {
      if (value.name == raw) {
        return value;
      }
    }
    return SessionTlsMode.tls;
  }
}

/// 被控端参数：全部映射到 `nycdesk_host.exe` 的启动参数，下次「允许被控」时生效。
class ControlledSettings {
  const ControlledSettings({
    this.capture = CapturePreference.auto,
    this.fps = 30,
    this.listenPort = kListenPortDefault,
    this.allowRemoteInput = true,
    this.allowRemoteCamera = false,
    this.allowRemoteAudio = false,
    this.tls = SessionTlsMode.tls,
    this.pairCode = '',
    this.signalingHost = '',
    this.signalingPort = 0,
    this.signalingPin = '',
    this.maxWidth = 0,
    this.bitrateKbps = 0,
  });

  final CapturePreference capture;
  final int fps;

  QualityPreset get qualityPreset => qualityPresetFor(this);

  /// 选一个预设 = 同时改分辨率与码率（自定义档不动现值）。
  ControlledSettings withQualityPreset(QualityPreset preset) {
    if (!preset.isPreset) {
      return this;
    }
    return copyWith(maxWidth: preset.maxWidth, bitrateKbps: preset.bitrateKbps);
  }

  /// 画面宽度上限（0 = 不缩放），映射到 --max-width。弱网下这是唯一能让 1080p 出画的旋钮。
  final int maxWidth;

  /// 目标码率（0 = 不限制），映射到 --bitrate。
  ///
  /// 0 时**不传这个参数**：宿主的 --bitrate 是目标值，传 0 既不是不限也没有明确语义，
  /// 与其赌实现，不如不传（宿主默认 8000）。
  final int bitrateKbps;

  /// 监听端口：`1–65535`。默认 [kListenPortDefault]（7812）——首次安装、设置里留空、
  /// 清空后都是这个值。`0` 不再是合法输入（宿主 `--serve` 拒绝端口 0，见 `listen_port.dart`），
  /// 但**旧设置文件里遗留的 0** 读出来会落到默认端口，不会让宿主拿到一个非法 `--listen`。
  ///
  /// 端口在"允许被控"时才会被真正绑定：改了要重新允许一次，而不是期待正在跑的宿主搬家。
  final int listenPort;

  /// 是否允许远端注入键鼠。false = 只传画面（看屏/演示场景）。
  final bool allowRemoteInput;

  /// 是否允许对端打开本机摄像头，映射到宿主的 `--allow-camera`。
  ///
  /// 默认**关**：长驻被控不等于默认把摄像头交给对方。宿主自己的默认也是拒绝
  /// （收到 camera_start 回 denied），这里的开关只是把"用户显式同意"这件事搬到界面上，
  /// 不是给它开一个新的默认值。
  final bool allowRemoteCamera;

  /// 是否允许对端打开本机麦克风，映射到宿主的 `--allow-audio`。
  ///
  /// 与 [allowRemoteCamera] **互不牵连**（宿主侧也是两个独立参数）：只开其中一个都是
  /// 合法配置。默认关，理由与摄像头相同 —— 长驻被控不等于默认把隐私设备交出去；
  /// 关闭时宿主连设备都不创建，请求得到的是 `audio_state(Denied)`。
  final bool allowRemoteAudio;

  final SessionTlsMode tls;

  /// 配对码：空 = 每次启动由本机生成（默认）；非空 = 用这一个，方便"固定码"场景。
  ///
  /// 码不是秘密，但它是**进门凭证**：所以只存在本机设置里，不写日志、不进报告。
  final String pairCode;

  /// 信令地址与 pin：三者齐备才会给宿主加 `--via-signaling`/`--tls-pin`。
  ///
  /// **默认全空，值来自产物目录的 `signaling.json`**（见 `signaling_file.dart`）：换服务器
  /// 就换那个文件，不必重新发版；写进源码会被 trustpin 门禁判成硬编码 pin。
  /// 高级设置里手填的值优先级更高，用于临时指向别处。
  final String signalingHost;
  final int signalingPort;
  final String signalingPin;

  /// 是否给宿主挂信令（宿主会 `--via-signaling` 注册，拿到配对码后由信令回传设备信息）。
  bool get signalingEnabled =>
      signalingHost.isNotEmpty && signalingPort > 0 && signalingPin.isNotEmpty;

  /// 用产物目录里的 `signaling.json` 补齐空字段：手填值优先，文件只补空位。
  ControlledSettings withSignalingDefaults(SignalingConfig? config) {
    if (config == null) {
      return this;
    }
    return copyWith(
      signalingHost: signalingHost.isEmpty ? config.host : signalingHost,
      signalingPort: signalingPort > 0 ? signalingPort : config.port,
      signalingPin: signalingPin.isEmpty ? config.caPin : signalingPin,
    );
  }

  ControlledSettings copyWith({
    CapturePreference? capture,
    int? fps,
    int? listenPort,
    bool? allowRemoteInput,
    bool? allowRemoteCamera,
    bool? allowRemoteAudio,
    SessionTlsMode? tls,
    String? pairCode,
    String? signalingHost,
    int? signalingPort,
    String? signalingPin,
    int? maxWidth,
    int? bitrateKbps,
  }) =>
      ControlledSettings(
        capture: capture ?? this.capture,
        fps: fps ?? this.fps,
        listenPort: listenPort ?? this.listenPort,
        allowRemoteInput: allowRemoteInput ?? this.allowRemoteInput,
        allowRemoteCamera: allowRemoteCamera ?? this.allowRemoteCamera,
        allowRemoteAudio: allowRemoteAudio ?? this.allowRemoteAudio,
        tls: tls ?? this.tls,
        pairCode: pairCode ?? this.pairCode,
        signalingHost: signalingHost ?? this.signalingHost,
        signalingPort: signalingPort ?? this.signalingPort,
        signalingPin: signalingPin ?? this.signalingPin,
        maxWidth: maxWidth ?? this.maxWidth,
        bitrateKbps: bitrateKbps ?? this.bitrateKbps,
      );

  Map<String, Object?> toJson() => <String, Object?>{
        'capture': capture.name,
        'fps': fps,
        'listen_port': listenPort,
        'allow_remote_input': allowRemoteInput,
        'allow_remote_camera': allowRemoteCamera,
        'allow_remote_audio': allowRemoteAudio,
        'tls': tls.name,
        'pair_code': pairCode,
        'signaling_host': signalingHost,
        'signaling_port': signalingPort,
        'signaling_pin': signalingPin,
        'max_width': maxWidth,
        'bitrate_kbps': bitrateKbps,
      };

  /// 逐字段宽松解析：缺字段 / 类型不对 / 取值越界都回落到默认值。
  factory ControlledSettings.fromJson(Map<String, Object?> raw) {
    const ControlledSettings defaults = ControlledSettings();
    final Object? fps = raw['fps'];
    final Object? port = raw['listen_port'];
    final Object? input = raw['allow_remote_input'];
    final Object? cameraAllowed = raw['allow_remote_camera'];
    final Object? audioAllowed = raw['allow_remote_audio'];
    final Object? pairCode = raw['pair_code'];
    final Object? signalingHost = raw['signaling_host'];
    final Object? signalingPort = raw['signaling_port'];
    final Object? signalingPin = raw['signaling_pin'];
    final Object? maxWidth = raw['max_width'];
    final Object? bitrate = raw['bitrate_kbps'];
    return ControlledSettings(
      capture: CapturePreference.parse(raw['capture']),
      fps: fps is int && kAllowedFps.contains(fps) ? fps : defaults.fps,
      listenPort: port is int && isValidListenPort(port) ? port : defaults.listenPort,
      allowRemoteInput: input is bool ? input : defaults.allowRemoteInput,
      allowRemoteCamera:
          cameraAllowed is bool ? cameraAllowed : defaults.allowRemoteCamera,
      // 旧设置文件没有这个键：读不出来时按 false（fail-closed），绝不把"读不懂"当成"同意"。
      allowRemoteAudio:
          audioAllowed is bool ? audioAllowed : defaults.allowRemoteAudio,
      tls: SessionTlsMode.parse(raw['tls']),
      // 配对码只认 6 位数字：别的形态宿主会拒（--require-code 的解析），
      // 与其在这里"清洗"成看似合法的串，不如回落默认让用户重新输。
      pairCode: pairCode is String && RegExp(r'^[0-9]{6}$').hasMatch(pairCode)
          ? pairCode
          : defaults.pairCode,
      signalingHost: signalingHost is String ? signalingHost : defaults.signalingHost,
      signalingPort: signalingPort is int && signalingPort > 0 && signalingPort <= 65535
          ? signalingPort
          : defaults.signalingPort,
      signalingPin: signalingPin is String && RegExp(r'^[0-9a-fA-F]{64}$').hasMatch(signalingPin)
          ? signalingPin.toLowerCase()
          : defaults.signalingPin,
      // 只认候选值：界面给的是固定档位，手改文件塞进来的怪值不该变成宿主的未知参数。
      maxWidth: maxWidth is int && kAllowedMaxWidths.contains(maxWidth)
          ? maxWidth
          : defaults.maxWidth,
      bitrateKbps: bitrate is int && kAllowedBitrates.contains(bitrate)
          ? bitrate
          : defaults.bitrateKbps,
    );
  }

  @override
  bool operator ==(Object other) =>
      other is ControlledSettings &&
      other.capture == capture &&
      other.fps == fps &&
      other.listenPort == listenPort &&
      other.allowRemoteInput == allowRemoteInput &&
      other.allowRemoteCamera == allowRemoteCamera &&
      other.allowRemoteAudio == allowRemoteAudio &&
      other.tls == tls;

  @override
  int get hashCode =>
      Object.hash(capture, fps, listenPort, allowRemoteInput, allowRemoteCamera,
          allowRemoteAudio, tls);
}

/// 媒体授权那两行的标题与说明：被控页与设置页共用同一份。
///
/// 为什么必须是共享常量：两处各写一遍时，一处说「摄像头」另一处说「相机」、一处说清
/// 后果另一处只说开关 —— 用户在两页看到两套规则，就不知道该信哪一套。
///
/// 为什么说明只剩一句：开关下面原本各压着 2–3 行长句，两行加起来把整张卡片撑成半屏。
/// 现在**标题下面那行只说后果与默认值**（它决定用户拨不拨这个开关）；
/// 「开启等于允许什么」「对方看到什么而不是一直转圈」「改完何时生效」进标题旁问号
/// （[kAllowRemoteCameraHelp] / [kAllowRemoteAudioHelp]）。判据见 docs/ui-ia.md §8。
const String kAllowRemoteCameraTitle = '允许主控端查看本机摄像头';
const String kAllowRemoteCameraSubtitle = '默认关闭；关闭时对方的摄像头请求会被明确拒绝。';
const String kAllowRemoteCameraHelp =
    '开启等于允许对方打开并看你这台电脑的摄像头。关闭时对方看到「被控端尚未允许打开摄像头」'
    '并被明确拒绝，而不是一直转圈（那会让他以为是网络问题）。改完要重启被控才生效。';
const String kAllowRemoteAudioTitle = '允许主控端听本机麦克风';
const String kAllowRemoteAudioSubtitle = '默认关闭；关闭时对方的麦克风请求会被明确拒绝。';
const String kAllowRemoteAudioHelp =
    '开启等于允许对方打开你这台电脑的麦克风并实时收听。关闭时对方看到「被控端尚未允许打开麦克风」'
    '并被明确拒绝，而不是一直转圈（那会让他以为是网络问题）。改完要重启被控才生效。';

/// 被控端页上那一行「画质：…」的文案（纯函数，便于单测）。
String describeControlledQuality(ControlledSettings settings) {
  final List<String> parts = <String>[
    settings.maxWidth > 0 ? '≤ ${settings.maxWidth} 宽' : '不缩放',
    settings.bitrateKbps > 0 ? '≤ ${settings.bitrateKbps} kbps' : '码率不限',
    '${settings.fps} fps',
  ];
  return parts.join(' · ');
}

/// 一份完整的桌面端设置。
class DesktopSettings {
  const DesktopSettings({
    this.schema = kDesktopSettingsSchema,
    this.controlled = const ControlledSettings(),
    this.diagnosticsOverlay = false,
    this.closeToTrayNoticeDisabled = false,
    this.loadWarning,
    this.qualityMigrationNotice,
    this.qualityMigrationApplied = false,
  });

  final int schema;
  final ControlledSettings controlled;

  /// 会话中的诊断叠加层（本端显示远端分辨率 / 传输 / 注入统计）。
  final bool diagnosticsOverlay;

  /// 用户勾过"关闭＝最小化到托盘，不再提示"。
  ///
  /// 为什么不默认静默最小化：点了关闭按钮的程序在用户眼里就该退出，
  /// 改成最小化而不说一声，第二天他会以为程序坏了，或者根本不知道自己还在被远处找得到。
  final bool closeToTrayNoticeDisabled;

  /// 解析时留下的可见警告（坏文件 / 未知 schema）；null = 正常。
  ///
  /// 不抛异常是刻意的：设置文件坏掉不该让用户连设置页都进不去——那正是他要去修它的地方。
  final String? loadWarning;

  /// 本次启动改了用户的画质设置（旧值迁移，或违规组合按地板纠正）；null = 没改。
  ///
  /// 为什么要留一句：用户以为"我是这么设的"，程序却改了。不说一声，下次他会以为是 bug；
  /// 更糟的是他会在高级区把值调回那个糊组合，然后每个启动都被改一次、也不知道为什么。
  final String? qualityMigrationNotice;

  /// 旧值迁移是否已经做过。**迁移只做一次**：用户后来自己把宽度调回 640（高级区允许，
  /// 只要码率撑得起这一档），不该每次启动都被改回去。
  ///
  /// 反过来说，**违规组合不受这面旗子保护**：那是硬约束，见 [fixQualityFloor]。
  final bool qualityMigrationApplied;

  DesktopSettings copyWith({
    ControlledSettings? controlled,
    bool? diagnosticsOverlay,
    bool? closeToTrayNoticeDisabled,
    bool? qualityMigrationApplied,
  }) =>
      DesktopSettings(
        schema: schema,
        controlled: controlled ?? this.controlled,
        diagnosticsOverlay: diagnosticsOverlay ?? this.diagnosticsOverlay,
        closeToTrayNoticeDisabled: closeToTrayNoticeDisabled ?? this.closeToTrayNoticeDisabled,
        qualityMigrationApplied: qualityMigrationApplied ?? this.qualityMigrationApplied,
      );

  Map<String, Object?> toJson() => <String, Object?>{
        'schema': kDesktopSettingsSchema,
        'controlled': controlled.toJson(),
        'diagnostics_overlay': diagnosticsOverlay,
        'close_to_tray_notice_disabled': closeToTrayNoticeDisabled,
        'quality_migration': qualityMigrationApplied,
      };

  String encode() => const JsonEncoder.withIndent('  ').convert(toJson());

  /// 解析一份设置文本。任何结构问题都回落默认值并带一条 [loadWarning]。
  factory DesktopSettings.decode(String text) {
    Object? raw;
    try {
      raw = jsonDecode(text);
    } on FormatException catch (error) {
      return DesktopSettings(loadWarning: '设置文件不是合法 JSON（${error.message}），已使用默认值');
    }
    if (raw is! Map<String, Object?>) {
      return const DesktopSettings(loadWarning: '设置文件根节点必须是 JSON 对象，已使用默认值');
    }
    final Object? schema = raw['schema'];
    if (schema is! int || schema != kDesktopSettingsSchema) {
      return DesktopSettings(
        loadWarning: '设置文件 schema=$schema 不受支持（只认 $kDesktopSettingsSchema），已使用默认值',
      );
    }
    final Object? controlled = raw['controlled'];
    final Object? overlay = raw['diagnostics_overlay'];
    final Object? notice = raw['close_to_tray_notice_disabled'];
    final Object? migrated = raw['quality_migration'];
    ControlledSettings settings = controlled is Map<String, Object?>
        ? ControlledSettings.fromJson(controlled)
        : const ControlledSettings();
    final bool alreadyMigrated = migrated is bool && migrated;
    bool qualityMigrated = alreadyMigrated;
    String? qualityNotice;
    if (!alreadyMigrated && isLegacyLowQuality(settings.maxWidth, settings.bitrateKbps)) {
      final int oldWidth = settings.maxWidth;
      final int oldKbps = settings.bitrateKbps;
      settings = settings.withQualityPreset(QualityPreset.balanced);
      qualityMigrated = true;
      qualityNotice = '检测到旧的省流设置'
          '（${oldWidth == 0 ? '不缩放' : '≤ $oldWidth 宽'} · $oldKbps kbps），'
          '已切到「均衡」（≤ ${QualityPreset.balanced.maxWidth} 宽 · '
          '${QualityPreset.balanced.bitrateKbps} kbps）。想在弱网下省流量可到设置里改回「流畅 / 省流」。';
    }
    // 迁移那面旗子只保护"历史遗留值"，这里管的是"这组值本身表达不出来"：
    // 它是硬约束，所以**不看** `qualityMigrationApplied`——手改文件塞进来的违规组合
    // 每次读到都该被纠正，否则下一次启动又是一屏幕糊字。
    final QualityFloorFix? floorFix = fixQualityFloor(settings.maxWidth, settings.bitrateKbps);
    if (floorFix != null) {
      settings = settings.copyWith(bitrateKbps: floorFix.bitrateKbps);
      qualityNotice = qualityNotice == null ? floorFix.message : '$qualityNotice\n${floorFix.message}';
    }
    return DesktopSettings(
      controlled: settings,
      diagnosticsOverlay: overlay is bool ? overlay : false,
      closeToTrayNoticeDisabled: notice is bool ? notice : false,
      qualityMigrationApplied: qualityMigrated,
      qualityMigrationNotice: qualityNotice,
    );
  }
}

/// 设置文件位置：`%APPDATA%\nycdesk\desktop-settings.json`（每个用户一份）。
///
/// 与 endpoint 用户层同目录，但**不是同一份文件**：那份是安全输入（pin/地址），
/// 这份是体验偏好。运维换地址时不该顺手把用户的帧率设置也一起冲掉。
class SettingsPaths {
  const SettingsPaths({required this.path});

  final String path;

  factory SettingsPaths.forCurrentPlatform([Map<String, String>? environment]) {
    final Map<String, String> env = environment ?? Platform.environment;
    final String appData = env['APPDATA'] ?? '';
    if (Platform.isWindows && appData.isNotEmpty) {
      return SettingsPaths(path: '$appData\\nycdesk\\desktop-settings.json');
    }
    final String home = env['HOME'] ?? '';
    final String xdg = env['XDG_CONFIG_HOME'] ?? '$home/.config';
    return SettingsPaths(path: '$xdg/nycdesk/desktop-settings.json');
  }
}

/// 设置文件的读写。解析永不抛异常（见 [DesktopSettings.decode]）；写入失败才抛。
/// 历史默认值：这些值曾经写死在源码里当默认，用户设置里出现它们**不代表**他真选过。
const Set<String> kLegacySignalingHosts = <String>{
  '100.27.204.28',
  'signal.aisvr.asia',
  '127.0.0.1',
};

/// 一次性迁移：把"当年默认值"从设置里清掉，让产物目录的 `signaling.json` 生效。
///
/// 为什么只清这三个值：它们是发布版默认填进去的，用户从没编辑过；而换过服务器、
/// 主动填过别的地址的人必须保留——把"我配过的东西"清掉，比不迁移更糟。
/// 返回 (迁移后的设置, 被清掉的旧值)；第二项为 null 表示没动。
(ControlledSettings, String?) migrateLegacySignalingHost(ControlledSettings settings) {
  final String host = settings.signalingHost.trim();
  if (!kLegacySignalingHosts.contains(host)) {
    return (settings, null);
  }
  return (settings.copyWith(signalingHost: '', signalingPort: 0, signalingPin: ''), host);
}

class SettingsStore {
  SettingsStore({required this.paths});

  final SettingsPaths paths;

  DesktopSettings? _cached;

  /// 最近一次 load/save 的结果。被控宿主启动时读它（null = 还没读，按默认值起）。
  DesktopSettings? get current => _cached;

  Future<DesktopSettings> load() async {
    final File file = File(paths.path);
    if (!await file.exists()) {
      return _cached = const DesktopSettings();
    }
    final String text;
    try {
      text = await file.readAsString();
    } on FileSystemException catch (error) {
      return _cached = DesktopSettings(
        loadWarning: '设置文件读取失败（${error.osError?.message ?? error.message}），已使用默认值',
      );
    }
    final DesktopSettings decoded = DesktopSettings.decode(text);
    final (ControlledSettings migrated, String? cleared) =
        migrateLegacySignalingHost(decoded.controlled);
    final DesktopSettings result =
        cleared == null ? decoded : decoded.copyWith(controlled: migrated);
    if (cleared != null) {
      debugPrint('[nycdesk] settings.migrate cleared signaling_host=$cleared');
    }
    if (result.qualityMigrationNotice != null) {
      // 画质迁移必须**落盘**：只在内存里改，下次启动又会读到旧值并再提示一次；
      // 而且用户随后在高级区把值调回 640/300 时，没有这面旗子就会被再次覆盖。
      debugPrint('[nycdesk] settings.migrate quality='
          '${result.controlled.maxWidth}/${result.controlled.bitrateKbps}');
      await save(result);
      return result;
    }
    return _cached = result;
  }

  Future<void> save(DesktopSettings settings) async {
    final File file = File(paths.path);
    await file.parent.create(recursive: true);
    await file.writeAsString(settings.encode(), flush: true);
    _cached = settings;
  }
}

/// 信令端点表单的草稿：两个字段各自的就地错误，以及"能不能存"。
///
/// 校验一律**委托给 endpoint_config 的既有判定**（[validateEndpoint]），这里只负责把异常
/// 拆成字段级提示。另写一套规则必然与解析层走样，而走样的表现是"界面说合法、存盘后连不上"。
///
/// 为什么没有 pin：端点 pin 的读取方是信任层，而信任层永远用 manifest 的 pin 覆盖端点层
/// （`desktop_trust.dart` 的 `merged`），所以设置页写进用户层的 pins 在生产路径上没有任何
/// 消费者。编辑入口已删除，校验（`endpoint_config.dart` 的 `validateEndpoint`）原样保留，
/// 手改 endpoint-user.json 塞进来的非法 pin 仍然会被拒。
class EndpointDraft {
  const EndpointDraft({required this.host, required this.port});

  final String host;

  /// 端口保持字符串形态：用户正在输入时 "3" / "" 都是中间态，先 parse 再判会丢掉这个信息。
  final String port;

  String get trimmedHost => host.trim();

  int? get parsedPort => int.tryParse(port.trim());

  String? get hostError {
    try {
      validateEndpoint(EndpointSpec(host: trimmedHost, port: 1));
      return null;
    } on EndpointConfigException catch (error) {
      return error.message;
    }
  }

  String? get portError {
    final int? value = parsedPort;
    if (value == null) {
      return '端口必须是数字';
    }
    try {
      validateEndpoint(EndpointSpec(host: 'nycdesk.local', port: value));
      return null;
    } on EndpointConfigException catch (error) {
      return error.message;
    }
  }

  bool get isValid => hostError == null && portError == null;
}
