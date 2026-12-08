import 'dart:io';

import 'package:flutter/foundation.dart';

import 'signaling_servers.dart';

/// 内存里的那一份列表 + 落盘 + 通知界面。
///
/// 为什么需要一个共享的控制器：被控页、配对页与宿主启动参数读的是**同一份表**。
/// 三处各拿一份副本时，「页面 A 添加、页面 B 还是旧表」「界面选了 A、宿主注册到 B」
/// 是必现的——而后者正是 NYCD-91 那种「界面说在线，实际谁都找不到我」的成因。
class SignalingServersController extends ChangeNotifier {
  SignalingServersController({required this.store, this.suggestion});

  final SignalingServerListStore store;

  /// 产物目录 `signaling.json` 给的建议值；null = 没有（或读不懂）。
  final SignalingSuggestion? suggestion;

  SignalingServerList _list = SignalingServerList.empty;
  String? _warning;
  bool _loaded = false;

  SignalingServerList get list => _list;

  bool get loaded => _loaded;

  SignalingServerEntry? get selectedEntry => _list.selectedEntry;

  String? get selectedAddress => _list.selectedEntry?.addr;

  /// 最近一次读写的警告（坏文件 / 保存失败 / 迁移提示），给界面显示一句话。
  String? get warning => _warning;

  /// 建议值还没被保存进表里（→ 界面显示「建议值 · 还没保存」那一行）。
  bool get hasUnsavedSuggestion {
    final SignalingSuggestion? current = suggestion;
    return current != null && current.usable && !_list.contains(current.addr);
  }

  Future<void> load() async {
    _list = await store.load();
    final String? imported = await store.importLegacyAddress();
    _warning = imported == null
        ? store.lastWarning
        : '已从旧的「上次用的信令服务器」导入 $imported：它没有 pin，补上之后才能使用';
    _loaded = true;
    notifyListeners();
  }

  String? refusalFor(String addr) => _list.refusalFor(addr);

  bool canSelect(String addr) => _list.canSelect(addr);

  /// 选中一台并落盘。返回 false = 拒绝（[refusalFor] 有理由），此时表不动。
  Future<bool> select(String addr) async {
    if (!_list.canSelect(addr)) {
      return false;
    }
    await _persist(_list.select(addr));
    return true;
  }

  Future<void> upsert(SignalingServerEntry entry) async => _persist(_list.upsert(entry));

  Future<void> remove(String addr) async => _persist(_list.remove(addr));

  /// 「保存这台」：把建议值存成一条普通记录。
  ///
  /// 存完它就不再是"建议"，后续换发布包的 `signaling.json` 也不会覆盖用户保存的那条。
  Future<void> saveSuggestion() async {
    final SignalingSuggestion? current = suggestion;
    if (current == null || !current.usable) {
      return;
    }
    await upsert(current.toEntry());
  }

  Future<void> _persist(SignalingServerList next) async {
    try {
      await store.save(next);
      _list = next;
      _warning = null;
    } on FileSystemException catch (error) {
      // 落盘失败仍然让界面看到这次改动（用户刚点的），但要说清"只有本次运行有效"。
      _list = next;
      _warning = '信令服务器列表没能保存（${error.osError?.message ?? error.message}）：'
          '本次修改只在本次运行有效';
    }
    notifyListeners();
  }
}
