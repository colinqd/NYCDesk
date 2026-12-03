/// 对端证书指纹的**显示**口径。
///
/// 2026-12-03（方案 §P1 / NYCD-120 的产品接线）：取对端指纹不再由本端"先握一次手"完成。
/// 那条路要自己开一条 TCP、把同一件事做两遍，而且**只在成功时**才拿得到指纹——错 pin
/// 的时候恰恰拿不到，而那才是用户最需要知道"对面是谁"的时刻。现在改由 v1.19 的
/// `nycdesk_peer_pin`（native `on_peer_pin`）在会话握手里交出，成功与失败都有值，
/// 于是 `PeerIdentityProbe` / `TlsPeerIdentityProbe` 与那段 DER 解析一并删除。
///
String fingerprintPrefix(String spkiSha256) => spkiSha256.length <= 14
    ? spkiSha256
    : '${spkiSha256.substring(0, 8)}…${spkiSha256.substring(spkiSha256.length - 4)}';
