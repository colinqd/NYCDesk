import 'dart:io';

// 被控端要把「对方该连哪个地址」摆出来 —— 用户不该为了找本机 IP 去开 ipconfig。
//
// 只做一件事：从网卡列表里挑出**可能被同一个局域网的机器连到**的 IPv4，并按
// 「家用/办公网段优先」排序。判定与 native 的 `LanIPv4Candidates`（native/host/lan_address.hpp）
// 同一口径：回环、APIPA（169.254/16）、通配、组播/保留都不列。
//
// 不猜：探测不到就返回空表，界面写「未探测到」，而不是拿一个 127.0.0.1 顶上。

/// 过滤并排序后的本机 IPv4（最多保留前 [limit] 条）。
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
