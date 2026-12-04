// 固定视口的公共夹具；
//
// dpr 固定成 1，逻辑像素就等于物理像素——尺寸断言（"不滚动就能看完"这类）才能直接与
// `Size` 字面量比。`addTearDown` 把视口恢复回来，用例之间不会互相污染。
//
// 为什么单独一个文件：这一段在设置页、控制面板、会话页的搭台里逐字重复，dup 门禁
// 盯的正是这种三行复制（CREW.md「新测试先找 support/ 里的夹具」）。

import 'package:flutter/widgets.dart';
import 'package:flutter_test/flutter_test.dart';

void useFixedWindow(WidgetTester tester, Size size) {
  tester.view.devicePixelRatio = 1.0;
  tester.view.physicalSize = size;
  addTearDown(tester.view.reset);
}
