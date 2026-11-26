// NYCDesk CI 违规夹具：PEM 形式的证书直接写在源码里（本文件不参与构建）。
// 用途：python tools/ci/runall.py --selftest / trust_pin_check.py --selftest 必须打印 DETECTED。
// 命中形态：`-----BEGIN CERTIFICATE-----`（有人会把 ca.pem 整个贴进代码）。

const String kTrustedCaPem = '''
-----BEGIN CERTIFICATE-----
MIIBozCCAUigAwIBAgIRAJkuvemxjwP9q7C4RySe8IYwCgYIKoZIzj0EAwIwLzEU
MBIGA1UEChMLTllDRGVzayBEZXYxFzAVBgNVBAMTDk5ZQ0Rlc2sgRGV2IENBMB4X
DTI2MTEyMzA0MTY1NFoXDTM2MTEyMDA1MTY1NFowLzEUMBIGA1UEChMLTllDRGVz
-----END CERTIFICATE-----
''';

/// 把它当信任锚用，就是 W1.5 之前的做法：换证书 = 改源码。
String trustAnchor() => kTrustedCaPem;
