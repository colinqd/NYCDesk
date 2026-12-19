library;

import 'device_history.dart';
import '../net/tcp_probe.dart';

/// 一条记录此刻的在线结论。
///
/// `unknown` 是**第三种答案**，不是"离线"：信令条目本机查不到（见 [probeDeviceOnline]），
/// 而把"没查"画成"离线"就是 2026-12-18 那次「未知渲染成否定」的同一种错。
enum DeviceOnlineState { unknown, online, offline }

/// 探测一条记录：直连条目连一下那个地址，信令条目一律 `unknown`。
///
/// 为什么信令条目查不到：被控端经服务器在线这件事只有服务器知道，而客户端侧
/// 唯一能问它的通道是**凭配对码 lookup**（`signaling.n`），它住在原生会话客户端里，
/// 没有独立的 ABI 出口。为了一个状态徽标改信令协议或加 ABI 导出，代价与风险都超过
/// 这条信息本身——所以界面显示「最近在线：<时刻>」，并在报告里写明这个缺口。
///
/// 超时用短口径（默认 1.2s，与实际连接预算无关）：这是一条每 15 秒跑一次的探针，
/// 慢过它只会让"在线"比事实晚一大截，且会在弱网下堆起一串排队的连接。
Future<DeviceOnlineState> probeDeviceOnline(
  DeviceHistoryEntry entry, {
  Duration timeout = const Duration(milliseconds: 1200),
  Future<bool> Function(String host, int port, {Duration? timeout})? reachable,
}) async {
  if (entry.viaSignaling) {
    return DeviceOnlineState.unknown;
  }
  final bool reachableNow = await (reachable ?? tcpReachable)(entry.host, entry.port, timeout: timeout);
  return reachableNow ? DeviceOnlineState.online : DeviceOnlineState.offline;
}

/// 一次探测的结论与时刻。
class DeviceProbeResult {
  const DeviceProbeResult({required this.state, required this.checkedAt});

  final DeviceOnlineState state;
  final DateTime checkedAt;
}

/// 轮询的默认周期：落在用户给的 10–30 秒区间里。
///
/// 为什么不是更快：「在不在线」是按分钟变化的事实，而每次探测都是一条真实的 TCP
/// 连接——每秒一次等于把用户的设备列表变成一台扫描器。15 秒也刚好让"连上之后
/// 状态变了"在两次呼吸之内自证。
const Duration kDeviceProbeInterval = Duration(seconds: 15);

/// 一条记录的探测结果表（键是 [DeviceHistoryEntry.dedupeKey]）。
///
/// 抽成值对象而不是散在 State 里：哪些条目该有结论、结论怎么过期，是纯逻辑，
/// 可以脱开 widget 断言；而 widget 那一层只剩"什么时候探一次"。
class DeviceOnlineTable {
  DeviceOnlineTable([Map<String, DeviceProbeResult> results = const <String, DeviceProbeResult>{}])
      : _results = Map<String, DeviceProbeResult>.of(results);

  final Map<String, DeviceProbeResult> _results;

  DeviceProbeResult? operator [](String dedupeKey) => _results[dedupeKey];

  void put(String dedupeKey, DeviceProbeResult result) => _results[dedupeKey] = result;

  /// 丢掉已经不存在的记录（删了 / 清空了），免得先前的结论挂在别人的行上。
  void retainOnly(Iterable<DeviceHistoryEntry> entries) {
    final Set<String> keys = <String>{for (final DeviceHistoryEntry entry in entries) entry.dedupeKey};
    _results.removeWhere((String key, DeviceProbeResult _) => !keys.contains(key));
  }

  int get length => _results.length;
}
