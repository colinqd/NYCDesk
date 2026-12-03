library;

import 'dart:io';

import 'package:crypto/crypto.dart' as crypto;

/// 对端身份的一次观测：叶子证书公钥（SPKI DER）的 SHA-256。
class PeerIdentity {
  const PeerIdentity({required this.spkiSha256, this.subject});

  /// 64 位小写 hex，与 Schannel 那条路（`SpkiSha256`）及 Go 的 `secure.FingerprintSPKI` 同口径。
  final String spkiSha256;

  /// 证书 subject（DN 原文），只用于让用户能核对"这是哪台机器的证书"。
  final String? subject;
}

/// 取对端身份失败。文案直接给用户看。
class PeerIdentityException implements Exception {
  PeerIdentityException(this.message);

  final String message;

  @override
  String toString() => message;
}

/// 取得对端身份指纹。生产实现是真的 TLS 握手（[TlsPeerIdentityProbe]），测试注入假实现。
///
/// 为什么要在**连接之前**单独取一次，而不是让会话握手顺手告诉我们：
/// 会话通道的 pin 契约是「必须给 pin，握手内部比对」（`native/common/src/transport/session_tls.cpp`
/// 与 `native/ffi/nycdesk_ffi.cpp` 都在空 pin 时直接拒绝），而 `TlsSocket::PeerPin()`
/// 没有任何 FFI 出口——所以在只动客户端的前提下，UI 能拿到对端身份的唯一入口
/// 就是自己握一次手。这样做的性质是安全的：**会话本身仍用学到的指纹严格校验**，
/// 首次连接可被中间人引导这一点与方案 §5 记下的 TOFU 取舍完全相同。
abstract class PeerIdentityProbe {
  Future<PeerIdentity> observe(String host, int port, {Duration? timeout});
}

/// 真实现：做一次只握手的 TLS 连接，读对端叶子证书，取 SPKI 的 SHA-256，然后立刻断开。
///
/// 几点刻意的选择：
///   * `onBadCertificate` 返回 true —— 我们不信任**任何**链，只记指纹；链校验在这里没有信息量
///     （被控端证书是自签的，链必然"失败"），真正的判定在会话握手的 pin 比对里。
///   * 握手完立刻 `destroy()` —— 这条连接**不**发任何协议字节，不是一条会话。
///   * 代价：宿主会把这条连接记成一次 `auth.failed`（会话没走完认证）。只在"首次连接"与
///     "身份变了"时各一次，不会把认证限流吃满。
class TlsPeerIdentityProbe implements PeerIdentityProbe {
  const TlsPeerIdentityProbe({this.timeout = const Duration(seconds: 5)});

  final Duration timeout;

  @override
  Future<PeerIdentity> observe(String host, int port, {Duration? timeout}) async {
    final Duration limit = timeout ?? this.timeout;
    final SecureSocket socket;
    try {
      socket = await SecureSocket.connect(
        host,
        port,
        timeout: limit,
        onBadCertificate: (X509Certificate certificate) => true,
      );
    } on HandshakeException catch (error) {
      throw PeerIdentityException('对端没有完成 TLS 握手（不是 TLS 服务端，或证书握手失败）：${error.message}');
    } on SocketException catch (error) {
      throw PeerIdentityException('连不上 $host:$port（${error.osError?.message ?? error.message}）');
    }
    try {
      final X509Certificate? certificate = socket.peerCertificate;
      if (certificate == null) {
        throw PeerIdentityException('对端没有出示证书');
      }
      return PeerIdentity(
        spkiSha256: spkiSha256FromCertificateDer(certificate.der),
        subject: certificate.subject,
      );
    } on FormatException catch (error) {
      throw PeerIdentityException('对端证书解析失败：${error.message}');
    } finally {
      socket.destroy();
    }
  }
}

/// 从一张 X.509 证书的 DER 里取出 SubjectPublicKeyInfo，算它的 SHA-256。
///
/// 只做"定位到一个子结构"，不做完整 ASN.1 解析：Certificate 的结构是固定的
/// （tbsCertificate 里 6 个定长前缀字段，之后就是 SPKI），逐层读 TLV 头即可。
/// 与 Schannel 的 `CryptEncodeObjectEx(X509_PUBLIC_KEY_INFO)` 重新编码出来的字节
/// **逐字节相同**——那条路径的实测证据见报告（对端自报的 `spki_pin=` 与本函数一致）。
String spkiSha256FromCertificateDer(List<int> der) {
  final _Tlv certificate = _readTlv(der, 0, der.length);
  if (certificate.tag != 0x30) {
    throw const FormatException('证书不是 SEQUENCE');
  }
  final _Tlv tbs = _readTlv(der, certificate.contentStart, certificate.end);
  if (tbs.tag != 0x30) {
    throw const FormatException('tbsCertificate 不是 SEQUENCE');
  }
  int offset = tbs.contentStart;
  // version [0] EXPLICIT 是可选的（v1 证书没有它）。
  final int first = der[offset];
  if (first == 0xA0) {
    offset = _readTlv(der, offset, tbs.end).end;
  }
  // serialNumber / signature / issuer / validity / subject 固定五段，跳过。
  for (int skipped = 0; skipped < 5; skipped++) {
    offset = _readTlv(der, offset, tbs.end).end;
  }
  final _Tlv spki = _readTlv(der, offset, tbs.end);
  if (spki.tag != 0x30) {
    throw const FormatException('SubjectPublicKeyInfo 不是 SEQUENCE');
  }
  return crypto.sha256.convert(der.sublist(spki.start, spki.end)).toString();
}

/// 给人核对的短形态：`ebb5dd08…8187`。
///
/// 只给前缀/后缀是刻意的：完整 64 位 hex 在界面上没人能肉眼比对，
/// 而"头 8 + 尾 4"足以让用户发现自己面对的是另一张证书。
String fingerprintPrefix(String spkiSha256) => spkiSha256.length <= 14
    ? spkiSha256
    : '${spkiSha256.substring(0, 8)}…${spkiSha256.substring(spkiSha256.length - 4)}';

class _Tlv {
  const _Tlv(this.tag, this.start, this.contentStart, this.end);

  final int tag;
  final int start;
  final int contentStart;
  final int end;
}

_Tlv _readTlv(List<int> der, int offset, int limit) {
  if (offset + 2 > limit) {
    throw const FormatException('DER 截断');
  }
  final int tag = der[offset];
  int cursor = offset + 1;
  int length = der[cursor++];
  if (length & 0x80 != 0) {
    final int count = length & 0x7F;
    if (count == 0 || count > 4 || cursor + count > limit) {
      throw const FormatException('DER 长度非法（不支持不定长或超长编码）');
    }
    length = 0;
    for (int index = 0; index < count; index++) {
      length = (length << 8) | der[cursor++];
    }
  }
  final int end = cursor + length;
  if (end > limit) {
    throw const FormatException('DER 越界（长度字段比实际数据长）');
  }
  return _Tlv(tag, offset, cursor, end);
}
