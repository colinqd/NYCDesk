// 评审用渲染图的公共夹具：把系统中的中文字体装进测试引擎，并把 RepaintBoundary 写成 PNG。
//
// 不装字体的话，PNG 里的中文全是方框——出一张看不懂的图比不出图更误导。

import 'dart:io';
import 'dart:ui' as ui;

import 'package:flutter/rendering.dart';
import 'package:flutter/services.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_test/flutter_test.dart';

const String kSimHeiPath = r'C:\Windows\Fonts\simhei.ttf';

/// 载入 SimHei；本机没有这个字体时返回 false（调用方应当直接跳过出图）。
Future<bool> loadSimHeiFont() async {
  if (!File(kSimHeiPath).existsSync()) {
    return false;
  }
  final ByteData font = ByteData.sublistView(File(kSimHeiPath).readAsBytesSync());
  final FontLoader loader = FontLoader('SimHei')..addFont(Future<ByteData>.value(font));
  await loader.load();
  return true;
}

/// 把 [key] 指向的 RepaintBoundary 编成 PNG 写盘，返回字节数（0 = 编码失败）。
///
/// 必须在 `tester.runAsync` 里调用：`toImage` 是真异步，假时钟会把它挂到测试超时。
Future<int> capturePng(
  WidgetTester tester,
  GlobalKey key,
  String path, {
  double pixelRatio = 2,
}) async {
  final int? written = await tester.runAsync<int?>(() async {
    final RenderRepaintBoundary boundary =
        key.currentContext!.findRenderObject()! as RenderRepaintBoundary;
    final ui.Image image = await boundary.toImage(pixelRatio: pixelRatio);
    final ByteData? png = await image.toByteData(format: ui.ImageByteFormat.png);
    if (png == null) {
      return null;
    }
    final File file = File(path);
    file.parent.createSync(recursive: true);
    file.writeAsBytesSync(png.buffer.asUint8List());
    return file.lengthSync();
  });
  return written ?? 0;
}
