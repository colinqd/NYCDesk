// 桌面端的信任取值入口：把「端点配置路径 → 验签 → pins」接成一处。
//
// 为什么单独一层：地址解析（endpoint_config.dart）与信任取值（manifest_trust.dart）
// 回答的是两个不同问题——"连哪台"与"凭什么相信它是那台"。混在一起写就会出现
// "地址改了、pin 忘了换"的中间态，而它的表现只是 `NYCDESK_ERR_TLS_PIN_MISMATCH`。
//
// 信任值只来自签名 manifest（运维下发 → 上次已验证副本 → 随包内置）。
// 没有任何一条可用时**明确失败**：开发信任值只在开发构建 + 显式开关下才存在（dev_trust.dart）。

import 'dart:io';

import 'package:flutter/foundation.dart';

import '../endpoint/endpoint_config.dart';
import 'dev_trust.dart';
import 'manifest_trust.dart';
import 'trust_keys.dart';

/// 验签原语的可注入形态。
///
/// 生产实现是 native DLL 的 `nycdesk_verify_ecdsa_p256`（见 [NycdeskFfi.verifyEcdsaP256]），
/// 测试注入假的实现。为什么做成回调而不是直接 implement [EcdsaVerifier]：
/// 这一层不该把 `native/ffi.dart` 的依赖带进每个 widget 测试（那些测试不加载 DLL）。
typedef VerifySignature = bool? Function(
    Uint8List signatureDer, Uint8List digest32, Uint8List publicKeySpki);

/// 把回调适配成 [EcdsaVerifier]。
class CallbackEcdsaVerifier implements EcdsaVerifier {
  const CallbackEcdsaVerifier(this._verify);

  final VerifySignature _verify;

  @override
  bool? verify(Uint8List signatureDer, Uint8List digest32, Uint8List publicKeySpki) =>
      _verify(signatureDer, digest32, publicKeySpki);
}

/// 一次取值的结果，连同「地址来自哪一层、身份来自哪一层」一起带回界面。
class ResolvedTrustAndEndpoint {
  const ResolvedTrustAndEndpoint({
    required this.endpoint,
    this.trust,
  });

  /// 地址（内置默认 < 本地配置 < 用户填写），与 W1.5 之前一致。
  final ResolvedEndpoint endpoint;

  /// 身份（pins / session_pins）与它的来源；null = 该调用点没有信任来源（widget 测试）。
  final ResolvedTrust? trust;

  /// 把身份叠到地址上：用户层只覆盖 host/port，**pins 永远来自当前生效的那份 manifest**
  /// （docs/endpoint-config.md §4.2、pin-manifest.md §8.1）。
  EndpointSpec get merged {
    final ResolvedTrust? resolved = trust;
    if (resolved == null) {
      return endpoint.spec;
    }
    return endpoint.spec.copyWith(pins: resolved.pins, sessionPins: resolved.sessionPins);
  }

  /// 身份来源标签（界面「身份（pin）来源」那一栏）。
  String get pinSourceLabel => trust?.source.label ?? endpoint.sessionPinSource.label;
}

/// 桌面端的信任 + 端点取值。
class DesktopTrust {
  DesktopTrust({
    required this.paths,
    required this.verifier,
    this.devTrust = false,
    this.bundled,
    DateTime Function()? clock,
  }) : _clock = clock ?? DateTime.now;

  final EndpointPaths paths;
  final EcdsaVerifier verifier;

  /// 显式开发模式（默认关；只有开发构建里才可能被打开）。
  final bool devTrust;

  /// 随包内置的签名 manifest（本仓库暂时没有生产签名密钥，因此为 null）。
  final String? bundled;

  final DateTime Function() _clock;

  /// 取一次。失败时抛 [ManifestTrustException]，界面必须原样显示原因而不是"连不上"。
  Future<ResolvedTrustAndEndpoint> load() async {
    final String? configText = await _readOptional(paths.configPath);
    final String? userText = await _readOptional(paths.userPath);
    EndpointSpec? user;
    if (userText != null) {
      user = parseEndpointSpec(userText);
    }
    final ResolvedEndpoint endpoint = resolveEndpoint(
      now: _clock(),
      configText: configText,
      configPath: paths.configPath,
      user: user,
    );
    final ResolvedTrust trust = resolveTrust(
      _clock(),
      TrustOptions(
        manifestPath: paths.configPath,
        storePath: _lastGoodPath(),
        keys: builtinKeySet(),
        verifier: verifier,
        bundled: bundled,
        devTrust: devTrust,
        // 开发身份的来源：显式文件覆盖（联调/验收用）优先，其次随包的开发身份。
        // release 构建里 devTrust 恒为 false（见 dev_trust.dart），这条分支根本走不到。
        devDocument: devTrust ? (devTrustDocumentOverride() ?? kDevDocument) : null,
      ),
    );
    if (trust.source == TrustSource.devTrust) {
      debugPrint('!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!');
      debugPrint('!! devtrust=on：正在使用未签名的开发身份（仅限本地开发/联调）');
      debugPrint('!! 这次连接的 pin 不来自任何签名 manifest，任何人都能冒充服务端');
      debugPrint('!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!');
    }
    debugPrint('[nycdesk] trust ${trust.label}');
    final String? persistWarning = trust.persistWarning;
    if (persistWarning != null) {
      debugPrint('[nycdesk] trust 副本未更新：$persistWarning');
    }
    return ResolvedTrustAndEndpoint(endpoint: endpoint, trust: trust);
  }

  /// 副本与 manifest 同目录（docs/pin-manifest.md §8.4）。
  ///
  /// 目录走平台路径 API，不切字符串：手切分隔符遇上另一侧的斜杠（Windows 上给 `/`
  /// 的路径）会退回 `.`，副本就落到进程工作目录而不是 manifest 旁边——同 NYCD-179 的形状。
  String _lastGoodPath() {
    final String dir = File(paths.configPath).parent.path;
    return dir == '.' ? kLastGoodFileName : '$dir${Platform.pathSeparator}$kLastGoodFileName';
  }

  Future<String?> _readOptional(String path) async {
    final File file = File(path);
    return await file.exists() ? file.readAsString() : null;
  }
}
