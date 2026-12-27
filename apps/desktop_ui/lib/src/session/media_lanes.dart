// 会话媒体/功能开关（摄像头 / 远程桌面）的唯一状态源。
//
// 为什么单独一个纯 Dart 文件，而不是把几个 bool 挂在会话页 State 里：
//   1. 界面只允许从 lane 状态判断按钮灰/亮，不允许再存一份布尔——两份状态迟早会
//      不一致，用户看到「远程桌面」亮着而键盘发不出去，或者反过来；
//   2. 迁移规则要能被穷举测试，不能受 widget 生命周期影响（异步结果落在断线之后
//      的那一刻，正是两份状态最容易分叉的时候）。
//
// 不依赖 Flutter 组件：这个文件只回答「这一路现在是什么状态」，重建由控制器/页面负责。

import 'package:flutter/foundation.dart' show visibleForTesting;

import '../../protocol/gen/errors_gen.dart';

/// 两路开关。每路只表达一件事（硬约束：界面上不许有两个按钮表达同一件事）：
///   * camera  = 看对端摄像头（协议 camera_start / camera_stop）；
///   * desktop = 看对端桌面画面。开关走 video_enable（schema_rev 36，NYCD-433
///     任务 B）：关 = 被控端**全链路停采**（采屏/编码/发送全停；锁屏共享也不起
///     助手、不 Init 共享段——443 拍板），**键鼠照常**——「不开画面也能控制」
///     是任务 B 的验收项，输入是会话的常驻能力，不跟着画面走。会话建立/重连
///     时页面按当前 lane 状态补发一次（默认 off → 连接即发 off，443 medium 1）。
///
/// 声音与静音不走这里（NYCD-433 批 1 起：它们的真入口在常驻工具条，面板只留读数；
/// AudioController / HostAudioController 是同一套真相），lane 状态机里也没有空实现。
enum MediaLane { camera, desktop }

enum MediaLanePhase { off, starting, on, failed }

/// 一路的当前状态。`reason` 只在 [MediaLanePhase.failed] 时有意义，且必须是
/// 用户能据此决定下一步的文案（协议错误码取 errors.toml 生成的中文）。
class MediaLaneStatus {
  const MediaLaneStatus(this.phase, {this.reason})
    : assert(
        phase == MediaLanePhase.failed || reason == null,
        'reason 只对 failed 有意义：其它状态下用户看不到它，留着只会让两份状态不一致',
      );

  static const MediaLaneStatus off = MediaLaneStatus(MediaLanePhase.off);

  final MediaLanePhase phase;
  final String? reason;

  bool get isOff => phase == MediaLanePhase.off;
  bool get isStarting => phase == MediaLanePhase.starting;
  bool get isOn => phase == MediaLanePhase.on;
  bool get isFailed => phase == MediaLanePhase.failed;

  @override
  bool operator ==(Object other) =>
      other is MediaLaneStatus && other.phase == phase && other.reason == reason;

  @override
  int get hashCode => Object.hash(phase, reason);

  @override
  String toString() =>
      reason == null ? 'MediaLaneStatus($phase)' : 'MediaLaneStatus($phase, $reason)';
}

/// 四路状态的持有者。迁移规则集中在这里，调用方只能通过下面的方法改状态：
///
///   off      → starting
///   failed   → starting（重试）
///   starting → on / failed / off（用户取消或断线）
///   on       → off
///
/// 其它迁移一律被拒绝（返回 false 且状态不变）。**on 不能直接回 starting**：
/// 那等于「边开着边重开」，摄像头会重复下发 camera_start；要重开就先 off。
class MediaLanes {
  MediaLanes({void Function()? onChanged}) {
    if (onChanged != null) {
      _listeners.add(onChanged);
    }
  }

  final List<void Function()> _listeners = <void Function()>[];

  /// 观察者（控制器接到 notifyListeners 上，会话页接到 setState 上）。
  void addListener(void Function() listener) => _listeners.add(listener);

  void removeListener(void Function() listener) => _listeners.remove(listener);

  void _notify() {
    for (final void Function() listener in List<void Function()>.of(_listeners)) {
      listener();
    }
  }

  final Map<MediaLane, MediaLaneStatus> _lanes = <MediaLane, MediaLaneStatus>{
    for (final MediaLane lane in MediaLane.values) lane: MediaLaneStatus.off,
  };

  MediaLaneStatus statusOf(MediaLane lane) => _lanes[lane]!;

  int _generation = 0;

  /// 会话代次：每次 [resetAll]（断开/新会话/终态失败）加一。
  ///
  /// 为什么状态机需要代次：lane 归控制器所有、**跨会话复用**（PairingPage 一直用同一个
  /// controller），而摄像头起流可能悬着 12 秒。旧会话的回调回来时，它手里那份 `MediaLanes`
  /// 仍是同一对象，仅凭"当前状态"分不出自己属于哪一代——只有代次能。
  int get generation => _generation;

  /// [generation] 还是不是当前这一代（旧代的异步结果必须整个丢弃）。
  bool isCurrent(int generation) => generation == _generation;

  /// off/failed → starting。正在启动或已经开着时返回 false（不允许的迁移）。
  bool begin(MediaLane lane) {
    final MediaLanePhase phase = statusOf(lane).phase;
    if (phase != MediaLanePhase.off && phase != MediaLanePhase.failed) {
      return false;
    }
    _set(lane, const MediaLaneStatus(MediaLanePhase.starting));
    return true;
  }

  /// 只有 starting 能成功。迟到的成功结果（用户已取消/已断线）一律丢弃。
  bool succeed(MediaLane lane) {
    if (!statusOf(lane).isStarting) {
      return false;
    }
    _set(lane, const MediaLaneStatus(MediaLanePhase.on));
    return true;
  }

  /// 只有 starting 能失败。[reason] 会原样出现在按钮的原因气泡里。
  bool fail(MediaLane lane, String reason) {
    if (!statusOf(lane).isStarting) {
      return false;
    }
    _set(lane, MediaLaneStatus(MediaLanePhase.failed, reason: reason));
    return true;
  }

  /// 任意非 off → off。
  bool turnOff(MediaLane lane) {
    if (statusOf(lane).isOff) {
      return false;
    }
    _set(lane, MediaLaneStatus.off);
    return true;
  }

  /// 会话断开：无条件全部回 off。
  ///
  /// 为什么不走迁移表：异步结果可能落在断开之后（camera_start 还没回话），那时
  /// 「合法的下一步」是对一条已经不存在的会话而言的。会话没了，任何 lane 都只能
  /// 是 off——留着 on 会让下一次会话一进来就"已经在看"。
  void resetAll() {
    // 换代必须**先于**状态归零：即使四路本来都是 off，旧会话的悬置回调也已经被作废。
    _generation++;
    bool changed = false;
    for (final MediaLane lane in MediaLane.values) {
      if (!_lanes[lane]!.isOff) {
        _lanes[lane] = MediaLaneStatus.off;
        changed = true;
      }
    }
    if (changed) {
      _notify();
    }
  }

  /// 有没有任意一路开着（断线清理时用来看"是不是还有东西要收"）。
  @visibleForTesting
  bool get anyOn => _lanes.values.any((MediaLaneStatus status) => status.isOn);

  void _set(MediaLane lane, MediaLaneStatus status) {
    if (_lanes[lane] == status) {
      return;
    }
    _lanes[lane] = status;
    _notify();
  }
}

/// 摄像头起流参数。
///
/// 默认值固定成被控端 Media Foundation 的保守档（640×480 / 15 fps / 800 kbps），
/// 由会话页在按下「摄像头」时从会话上下文取值——不在网关构造函数里写死，那样
/// 同一进程里的每一路会话都只能有一套参数。
class CameraStreamParams {
  const CameraStreamParams({
    this.cameraId = '',
    this.width = 640,
    this.height = 480,
    this.fps = 15,
    this.kbps = 800,
  });

  /// 空 = 让被控端选第一台设备：主控端不知道对面有几台摄像头，猜一台更坏。
  final String cameraId;
  final int width;
  final int height;
  final int fps;
  final int kbps;
}

/// 协议错误码 → 用户看的一句话（取 errors.toml 生成的 `description`，不自造）。
///
/// `新增：` 是 errors.toml 里给维护者看的变更标记，不该出现在界面上；去掉前缀之后
/// 剩下的仍是源文件原话。
String mediaErrorText(ProtocolErrorCode code) {
  const String marker = '新增：';
  final String text = code.description;
  return text.startsWith(marker) ? text.substring(marker.length) : text;
}
