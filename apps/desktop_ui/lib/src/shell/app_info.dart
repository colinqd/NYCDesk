// 产品名与版本号：顶栏品牌、状态栏右侧、关于卡都读这一份。
//
// 为什么单列一个文件：状态栏与设置页的「关于」各写一次版本号，第一次发版就会出现
// 两处不一样（状态栏 1.0.0、关于 1.0.1）。与 `pubspec.yaml` 的 version 同值，
// `test/app_info_test.dart` 钉住这两处一致。

const String kAppName = 'NYCDesk';

/// 品牌方块里的字（顶栏左上角那块 28×28 的圆角方块）。
const String kAppMark = 'NY';

const String kAppVersion = '0.5.10';

const String kAppTagline = '安全、高效的远程桌面控制工具';
