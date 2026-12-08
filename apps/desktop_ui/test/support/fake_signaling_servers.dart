// 信令服务器列表的测试夹具：内存版 store + 一台"有 pin"的服务器。
//
// 为什么必须有内存版：widget 测试跑在 FakeAsync 里，真实文件 IO 的 await 永远不会完成
// （`pumpAndSettle` 只推进 timer，不推进磁盘）。这与 FakeServerBookStore 同一条理由。
//
// 为什么把 kPinnedServer 放这里：被控页、配对页、控制器三份测试都要造"一台能用的服务器"，
// 各写一份 hex 字面量时，改一个字段就要改三处（dup 门禁也会算成复制）。

import 'package:nycdesk_desktop_ui/src/connect/signaling_servers.dart';
import 'package:nycdesk_desktop_ui/src/connect/signaling_servers_controller.dart';
import 'package:nycdesk_desktop_ui/src/controlled/controlled_session_controller.dart';

import 'controlled_fakes.dart';
import 'fixtures.dart';

/// 一台**有** pin 的服务器：能被选中、能挂宿主。
final SignalingServerEntry kPinnedServer = SignalingServerEntry(
  name: '生产',
  addr: '100.27.204.28:8443',
  pin: hexPin('ab'),
  lastUsed: '2026-12-08T05:00:00.000Z',
);

/// 一台**没有** pin 的服务器：能保存、不能选中（规格 §1）。
const SignalingServerEntry kPinlessServer = SignalingServerEntry(
  addr: 'signal.example.com:9443',
  name: '备用',
);

/// 内存版列表存储：load/save 都不碰磁盘，`importLegacyAddress` 默认不导入。
class FakeSignalingServerListStore extends SignalingServerListStore {
  FakeSignalingServerListStore([
    SignalingServerList list = SignalingServerList.empty,
    this.loadWarning,
    this.legacyAddress,
  ])  : _list = list,
        super(paths: const SignalingServerListPaths(path: 'unused'));

  SignalingServerList _list;

  /// 模拟"坏文件：按空表读 + 一条警告"。
  final String? loadWarning;

  /// 模拟"旧 signaling-last.json 里有一个地址"。
  final String? legacyAddress;

  int saves = 0;

  SignalingServerList get stored => _list;

  @override
  Future<SignalingServerList> load() async {
    lastWarning = loadWarning;
    return _list;
  }

  @override
  Future<void> save(SignalingServerList list) async {
    saves++;
    _list = list;
  }

  /// 真实实现要读同目录的 signaling-last.json；替身只回放预设结论。
  ///
  /// `pinned` 照真实现的判据算：旧地址 == 建议值那台才算带上 pin。
  @override
  Future<SignalingLegacyImport?> importLegacyAddress({SignalingSuggestion? suggestion}) async {
    final String? address = legacyAddress;
    if (address == null) {
      return null;
    }
    final bool pinned =
        suggestion != null && suggestion.usable && suggestion.addr == address;
    return SignalingLegacyImport(address: address, pinned: pinned, selected: pinned);
  }
}

/// 造一个**已经 load 过**的控制器：页面本身不负责加载（真实进程入口在 main 里加载）。
Future<SignalingServersController> loadedSignalingServers({
  SignalingServerList list = SignalingServerList.empty,
  SignalingSuggestion? suggestion,
  String? loadWarning,
  String? legacyAddress,
}) async {
  final SignalingServersController controller = SignalingServersController(
    store: FakeSignalingServerListStore(list, loadWarning, legacyAddress),
    suggestion: suggestion,
  );
  await controller.load();
  return controller;
}


/// 被控页的信令用例共用的搭台：一份已加载的列表 + 一台待授权的控制器。
///
/// 四个列表用例的这八行一字不差；抄四遍正是 dup 门禁盯的那种复制（CREW.md：
/// 新测试先找 support/ 里的夹具）。
class SignalingPageHarness {
  SignalingPageHarness({required this.servers, required this.launcher, required this.controller});

  final SignalingServersController servers;
  final FakeLauncher launcher;
  final ControlledSessionController controller;

  void dispose() {
    controller.dispose();
    servers.dispose();
  }
}

Future<SignalingPageHarness> signalingPageHarness({
  SignalingServerList list = SignalingServerList.empty,
  SignalingSuggestion? suggestion,
}) async {
  final SignalingServersController servers =
      await loadedSignalingServers(list: list, suggestion: suggestion);
  final FakeLauncher launcher = FakeLauncher();
  final ControlledSessionController controller = ControlledSessionController(
    hostInstances: FakeHostInstanceService(),
    launcher: launcher,
    fixedPairCode: () => '246810',
    adoptedProbeInterval: null,
    signalingTickerInterval: null,
  );
  return SignalingPageHarness(servers: servers, launcher: launcher, controller: controller);
}
