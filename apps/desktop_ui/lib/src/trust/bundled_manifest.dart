// 随包内置的签名 manifest（客户端内置身份，契约 `docs/pin-manifest.md` §8.1）。
//
// **它是公开物**：与 Android 的 `assets/endpoint.manifest.json` 同源，都来自仓库
// `pki/manifest.json`（`pki/README.md` 记着当前 key_id 与版本）。签名私钥永不进仓库。
//
// 为什么用 asset 而不是 Dart 常量：manifest 里必然出现 pin（64 位 hex），
// 把它写成 Dart 常量等于在生产源码里留一条"可信身份"，会（正确地）被 `trustpin` 门禁拦下。
// asset 是运维产物，不是源码里的信任值。
//
// 读不到时返回 null（= 本构建没有内置 manifest），让信任链回落到运维下发/上次已验证副本；
// 绝不在这种情况下把任何 pin 当成默认值——那正是 W1.5 之前的病。

import 'package:flutter/foundation.dart';
import 'package:flutter/services.dart';

/// 随包内置 manifest 的 asset 路径。
const String kBundledManifestAsset = 'assets/manifest/endpoint.manifest.json';

/// 读一次内置 manifest。失败返回 null 并打印原因（打包漏了 asset 要能在日志里看见）。
Future<String?> loadBundledManifest() async {
  try {
    return await rootBundle.loadString(kBundledManifestAsset);
  } catch (error) {
    debugPrint('[nycdesk] 随包内置 manifest 不可用（$kBundledManifestAsset）：$error');
    return null;
  }
}
