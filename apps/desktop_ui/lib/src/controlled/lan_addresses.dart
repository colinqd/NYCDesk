import 'dart:io';

// 被控端要把「对方该连哪个地址」摆出来 —— 用户不该为了找本机 IP 去开 ipconfig。
//
// 只做一件事：从网卡列表里挑出**可能被同一个局域网的机器连到**的 IPv4，并按
// 「家用/办公网段优先」排序。判定与 native 的 `LanIPv4Candidates`（native/host/lan_address.hpp）
// 同一口径：回环、APIPA（169.254/16）、通配、组播/保留都不列。
//
// 2026-12-19（用户 04:59 真机截图）：列表里出现 `172.30.64.1`、`172.30.96.1`
// 两个"局域网"地址——它们是本机 WSL / Hyper-V 虚拟网卡，手机根本连不上，纯噪音。
// 根因不在地址段（172.16/12 本来就是合法私网），而在**枚举时没按适配器分类**：
// 只看了 IP，没看这块 IP 长在哪块网卡上。所以过滤放到这一层，按适配器名挡掉虚拟交换机，
// 而不是靠猜网段——猜网段会把真实的 172.16/12 办公网一起误杀。
//
// 不猜：探测不到就返回空表，界面写「未探测到」，而不是拿一个 127.0.0.1 顶上。

/// 一块网卡：名字 + 它的地址。
///
/// 为什么不用 [NetworkInterface] 直接传：它是 final 类、没有公开构造函数，测试造不出来。
/// 抽成这个两字段的值类型，用例能直接编"WSL / VMware / 物理网卡"的假数据。
class LanAdapter {
  const LanAdapter(this.name, this.addresses);

  /// 适配器名（Windows: `vEthernet (WSL)`、`以太网`、`WLAN`；Linux: `eth0`、`docker0`）。
  final String name;

  final List<InternetAddress> addresses;
}

/// 挑地址的结果。
class LanAddresses {
  const LanAddresses({required this.addresses, this.virtualOnly = false});

  static const LanAddresses none = LanAddresses(addresses: <String>[]);

  final List<String> addresses;

  /// true = 过滤之后一条不剩，这份是**兜底**列出来的虚拟网卡地址。
  ///
  /// 为什么兜底而不是显示「未探测到」：机器上只有虚拟网卡时（WSL-only、装了 Hyper-V 的
  /// 笔记本关掉了 Wi-Fi），空列表让用户完全无从下手；列出来并标明"虚拟"，他至少能判断
  /// 「该连的那块网卡没起来」。界面据此多一行说明。
  final bool virtualOnly;
}

/// 适配器名里出现这些片段的，一律当虚拟/回环口（小写比较）。
///
/// 只列**确定不是对端能连到的那块物理网卡**的家族：Windows 的 vEthernet（WSL / Hyper-V /
/// Docker Desktop 都挂在它上面）、VMware 的 VMnet、VirtualBox Host-Only、Linux 的 docker0 /
/// veth / br- / virbr / cni / flannel，以及回环伪接口。
/// **刻意不挡** tun / tap / utun / WireGuard / Tailscale：那是真实的 VPN 通路，主控端
/// 走了同一条 VPN 就能连上（用户口径"保留可用 VPN 路径"）。
const List<String> kVirtualAdapterMarkers = <String>[
  'vethernet',
  'wsl',
  'hyper-v',
  'hyperv',
  'vmware',
  'vmnet',
  'virtualbox',
  'docker',
  'veth',
  'virbr',
  'br-',
  'cni',
  'flannel',
  'loopback',
  'npcap',
  'teredo',
  'isatap',
];

/// 这块网卡是不是虚拟/回环口。
bool isVirtualAdapter(String name) {
  final String lower = name.toLowerCase();
  if (lower == 'lo' || lower == 'lo0') {
    return true;
  }
  for (final String marker in kVirtualAdapterMarkers) {
    if (lower.contains(marker)) {
      return true;
    }
  }
  return false;
}

/// 从网卡列表里挑出对端可能连到的 IPv4（按适配器分类 + 同址去重 + 网段排序）。
///
/// 分类先于地址判定：虚拟网卡上的 172.x 与物理网卡上的 172.x 长得一样，只有名字能分开。
/// 一块不剩时把被挡掉的地址**兜底**返回并标 `virtualOnly`（见 [LanAddresses.virtualOnly]）。
LanAddresses lanIpv4FromInterfaces(Iterable<LanAdapter> adapters, {int limit = 4}) {
  final List<InternetAddress> physical = <InternetAddress>[];
  final List<InternetAddress> virtual = <InternetAddress>[];
  for (final LanAdapter adapter in adapters) {
    final bool skip = isVirtualAdapter(adapter.name);
    (skip ? virtual : physical).addAll(adapter.addresses);
  }
  final List<String> real = lanIpv4(physical, limit: limit);
  if (real.isNotEmpty) {
    return LanAddresses(addresses: real);
  }
  final List<String> fallback = lanIpv4(virtual, limit: limit);
  // 兜底也是空的时候不能标 virtualOnly：界面会照着一份空列表写「只找到虚拟网卡」，
  // 而这句话的前提是"确实列出了几行"。（用例实例：一块网卡都没有、或只有回环。）
  return LanAddresses(addresses: fallback, virtualOnly: fallback.isNotEmpty);
}

/// 过滤并排序后的本机 IPv4（最多保留前 [limit] 条）。
///
/// 地址级判定只有这一份：回环 / APIPA / 通配 / 组播 / 保留都在 [_score] 里。
/// 适配器级判定在 [lanIpv4FromInterfaces]；两者分开是因为"哪块网卡"与"哪个网段"
/// 是两个问题，混在一处就没法单独为"WSL 的 172.x"写一条用例。
List<String> lanIpv4(Iterable<InternetAddress> addresses, {int limit = 4}) {
  final List<String> kept = <String>[];
  for (final InternetAddress address in addresses) {
    if (address.type != InternetAddressType.IPv4) {
      continue;
    }
    final String text = address.address;
    final List<int>? octets = _octets(text);
    if (octets == null || _score(octets) < 0) {
      continue;
    }
    if (!kept.contains(text)) {
      kept.add(text);
    }
  }
  kept.sort((String a, String b) {
    final int byScore = _score(_octets(b)!) - _score(_octets(a)!);
    return byScore != 0 ? byScore : a.compareTo(b);
  });
  return kept.take(limit).toList(growable: false);
}

List<int>? _octets(String text) {
  final List<String> parts = text.split('.');
  if (parts.length != 4) {
    return null;
  }
  final List<int> out = <int>[];
  for (final String part in parts) {
    final int? value = int.tryParse(part);
    if (value == null || value < 0 || value > 255) {
      return null;
    }
    out.add(value);
  }
  return out;
}

/// 分数越高越可能是「对方能连到的那个」；-1 = 不列出。
int _score(List<int> octets) {
  final int a = octets[0];
  if (a == 0 || a == 127 || a >= 224) {
    return -1;
  }
  if (a == 169 && octets[1] == 254) {
    return -1;
  }
  if (a == 192 && octets[1] == 168) {
    return 3;
  }
  if (a == 10) {
    return 2;
  }
  if (a == 172 && octets[1] >= 16 && octets[1] <= 31) {
    return 1;
  }
  return 0;
}
