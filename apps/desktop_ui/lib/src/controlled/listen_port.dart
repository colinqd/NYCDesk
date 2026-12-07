// 监听端口与「对方怎么连我」的拼装规则：设置页输入框、被控页的地址行、主控端的连接串
// 三处说的是同一件事，所以口径只能有一份。
//
// 为什么单拎一层：`0` 在这里不是"由系统挑"而是"用默认端口 7812"（宿主的 `--serve` 拒绝
// 端口 0，会直接 `exit code=2`）。文案若跟着旧语义写"自动分配"，用户会以为换个端口就能
// 避免冲突，实际两次启动都在抢 7812。

import '../connect/connect_string.dart' show formatPairCode;
import 'controlled_host.dart' show kControlledServeListenPort;

/// 设置里的端口值 `0` 落到哪个端口。设置页、被控页、启动参数三处都从这里取。
int effectiveListenPort(int configured) =>
    configured > 0 && configured <= 65535 ? configured : kControlledServeListenPort;

/// 输入框下面那句话：把「留 0 会发生什么」写在输入框旁边，而不是写在文档里。
const String kListenPortHelperText =
    '留 0 = 用默认端口 $kControlledServeListenPort；宿主不接受随机端口（端口每次变，'
    '对方记不住地址）。固定端口被占用时被控会启动失败。改完要重新「允许被控」才换端口';

/// 保存被拦时的原因。与 [kListenPortHelperText] 同一套说法，不另起一句"自动分配"。
const String kListenPortErrorText = '监听端口必须是 0–65535：'
    '0 = 用默认端口 $kControlledServeListenPort，或 1–65535 之间的固定端口';

/// 解析输入框；null = 不合法（空串、负数、超范围、非数字）。
int? parseListenPort(String raw) {
  final int? value = int.tryParse(raw.trim());
  if (value == null || value < 0 || value > 65535) {
    return null;
  }
  return value;
}

/// 一个端口值的一句话结论（设置页回显、被控页端口行）。
String listenPortSummary(int port) =>
    port == 0 ? '默认端口 $kControlledServeListenPort' : '$port';

/// 改端口后必须重启宿主：正在跑的进程还占着老端口，设置里改了也不会自己搬。
///
/// 返回 null = 一致，不用打扰用户。比较的是**实际生效值**（0 → 7812），
/// 否则"把 7812 改成 0"会被当成区间改动。
String? listenPortRestartNotice({required int configured, required int actual}) {
  final int wanted = effectiveListenPort(configured);
  if (wanted == actual) {
    return null;
  }
  return '设置里的端口是 $wanted，但当前宿主还在听 $actual：'
      '端口只在下一次「允许被控」时生效。请先「$kRestartHostLabel」再重新允许。';
}

/// 重启动作在界面上的名字（提示文案引用它，改了这里两处一起变）。
const String kRestartHostLabel = '断开被控';

/// 裸 IPv6 字面量：主机名/域名不会有冒号，所以"含冒号"就够判。
bool isIpv6Literal(String host) => host.trim().contains(':');

/// `主机:端口`。IPv6 字面量必须加方括号，否则最后一个冒号会被当成端口分隔符。
String formatHostPort(String host, int port) {
  final String trimmed = host.trim();
  if (trimmed.startsWith('[') && trimmed.endsWith(']')) {
    return '$trimmed:$port';
  }
  return isIpv6Literal(trimmed) ? '[$trimmed]:$port' : '$trimmed:$port';
}

/// 主控端的「连接与配对」能不能收这个 host。
///
/// 不能：`parseServerAddress` 明确拒绝 `[` 开头的 IPv6 字面量（端点层的 host 校验不接受
/// 带冒号的值）。这里是**同一判据的下游**，不是新规则——给一个粘过去必然报错的地址，
/// 比不给更糟。
bool controllerAcceptsHost(String host) => !isIpv6Literal(host);

/// 「配对码@主机:端口」——主控端能整条粘进输入框的唯一形态。
///
/// 缺码、缺地址、端口越界一律返回 null：拼一条半成品粘过去只会得到一句错误文案，
/// 用户分不清是地址错还是码错。
String? connectString({
  required String? pairCode,
  required String host,
  required int port,
}) {
  final String code = (pairCode ?? '').trim();
  if (code.isEmpty || host.trim().isEmpty || port <= 0 || port > 65535) {
    return null;
  }
  // IPv6 字面量不拼：主控端的解析器收不了，拼出来就是一条"粘过去必然报错"的串。
  if (!controllerAcceptsHost(host)) {
    return null;
  }
  // 大写与分组交给 connect_string 的同一份格式化：粘到主控端后它还会被规范化一次，
  // 所以这里只负责"看起来和别处一样"。
  return '${formatPairCode(code.toUpperCase())}@${formatHostPort(host, port)}';
}

/// 多网卡时一次复制全部候选，一行一条（主控端那边一条不对还有下一条）。
String? connectStrings({
  required String? pairCode,
  required Iterable<String> hosts,
  required int port,
}) {
  final List<String> lines = <String>[
    for (final String host in hosts)
      if (controllerAcceptsHost(host))
        if (connectString(pairCode: pairCode, host: host, port: port) case final String line)
          line,
  ];
  return lines.isEmpty ? null : lines.join('\n');
}

/// 没有可被局域网访问的地址时，界面要说的话（不给一个拨不通的地址）。
const String kNoLanAddressNotice =
    '本机没有可被局域网访问的地址（只有回环或虚拟网卡时不列），请检查网络连接后重试';
