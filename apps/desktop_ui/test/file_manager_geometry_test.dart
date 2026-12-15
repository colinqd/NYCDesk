// 文件管理窗口的几何：落盘往返 + 越界拉回。
//
// 为什么这些用例值得写：「上次在副屏上关的窗口，这次副屏拔了」是最常见的形态，
// 而它的症状是**点「文件」之后桌面上什么都不出现**（窗口在屏幕外，任务栏那一格
// 也点不到）。单靠人肉在真机上试，试一次要拔一次显示器 —— 这层算术必须能在测试里跑。

import 'dart:ui' show Rect;

import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/file_manager/window_geometry.dart';

/// 一台 1920×1080、任务栏占了下面 40px 的主屏工作区。
const Rect kMainWorkArea = Rect.fromLTWH(0, 0, 1920, 1040);

/// 主屏右边挂一块屏（Win32 坐标从 1920 开始）。
const Rect kRightWorkArea = Rect.fromLTWH(1920, 0, 1280, 1000);

void main() {
  test('没有记录时落在主屏正中，整块在工作区里', () {
    final WindowFrame frame = defaultWindowFrame(kMainWorkArea);
    expect(frame.width, kFileManagerDefaultWindowSize.width);
    expect(frame.height, kFileManagerDefaultWindowSize.height);
    expect(frame.left, (1920 - frame.width) / 2);
    expect(frame.top, (1040 - frame.height) / 2);
    expect(kMainWorkArea.contains(frame.rect.topLeft), isTrue);
  });

  test('换小屏之后：越界的右下角被拉回，尺寸不超过工作区', () {
    // 上次在 1920×1040 上摆了个 1600×1000 的窗，靠右下角；
    // 这次只有 1280×720 的工作区（笔记本 + 任务栏）。
    const Rect small = Rect.fromLTWH(0, 0, 1280, 720);
    final WindowFrame frame = clampWindowFrame(
      const WindowFrame(left: 1200, top: 900, width: 1600, height: 1000),
      workArea: small,
    );
    expect(frame.width, 1280);
    expect(frame.height, 720);
    expect(frame.left, 0, reason: '宽度已经顶满，位置只能是 0');
    expect(frame.top, 0);
    // 「拉回了」的判据是整块都看得见，不是坐标等于某个数。
    // （Rect.contains 不含右/下边界，所以右下角按 <= 比。）
    expect(small.contains(frame.rect.topLeft), isTrue);
    expect(frame.rect.right, lessThanOrEqualTo(small.right));
    expect(frame.rect.bottom, lessThanOrEqualTo(small.bottom));
  });

  test('副屏拔掉：记在副屏上的窗口被拉回主屏可见范围', () {
    final WindowFrame frame = clampWindowFrame(
      const WindowFrame(left: 2400, top: 300, width: 900, height: 600),
      workArea: kMainWorkArea,
    );
    expect(kMainWorkArea.contains(frame.rect.topLeft), isTrue,
        reason: 'left=2400 在主屏外面：不夹回来，用户点「文件」什么都看不到');
    expect(frame.left, lessThanOrEqualTo(kMainWorkArea.right - frame.width));
    expect(frame.width, 900, reason: '尺寸够放就不该缩');
    expect(frame.height, 600);
  });

  test('副屏还在的时候不动它：负坐标是合法位置（副屏挂在主屏左边）', () {
    const Rect leftScreen = Rect.fromLTWH(-1600, 0, 1600, 1000);
    final WindowFrame frame = clampWindowFrame(
      const WindowFrame(left: -1500, top: 40, width: 800, height: 600),
      workArea: leftScreen,
    );
    expect(frame, const WindowFrame(left: -1500, top: 40, width: 800, height: 600),
        reason: '「负数就是越界」是错的，越界只能对着工作区判');
  });

  test('手改设置文件写成一块很小的窗：按最小尺寸开', () {
    final WindowFrame frame = clampWindowFrame(
      const WindowFrame(left: 100, top: 100, width: 40, height: 40),
      workArea: kMainWorkArea,
    );
    expect(frame.width, kFileManagerMinWindowSize.width);
    expect(frame.height, kFileManagerMinWindowSize.height);
  });

  test('工作区比最小尺寸还小：以工作区为准（宁可小一点，也不要伸到屏幕外）', () {
    const Rect tiny = Rect.fromLTWH(0, 0, 640, 400);
    final WindowFrame frame = clampWindowFrame(
      const WindowFrame(left: 0, top: 0, width: 1120, height: 720),
      workArea: tiny,
    );
    expect(frame.width, 640);
    expect(frame.height, 400);
  });

  test('落盘往返：四个数原样回来', () {
    const WindowFrame frame = WindowFrame(left: 120.5, top: 60, width: 1120, height: 720);
    final List<double>? raw = encodeWindowFrame(frame);
    expect(raw, <double>[120.5, 60, 1120, 720]);
    expect(decodeWindowFrame(raw), frame);
  });

  test('没有记录 = null（首次打开走默认位置）', () {
    expect(encodeWindowFrame(null), isNull);
    expect(decodeWindowFrame(null), isNull);
    expect(decodeWindowFrame(<Object?>[]), isNull);
  });

  test('坏数据一律当没有记录：长度不对 / 非数字 / 非正尺寸', () {
    expect(decodeWindowFrame(<Object?>[1, 2, 3]), isNull);
    expect(decodeWindowFrame(<Object?>[1, 2, 3, 4, 5]), isNull);
    expect(decodeWindowFrame(<Object?>['a', 2, 3, 4]), isNull);
    expect(decodeWindowFrame(<Object?>[1, 2, 0, 4]), isNull, reason: '零宽窗口在 Win32 上是非法矩形');
    expect(decodeWindowFrame(<Object?>[1, 2, 300, -40]), isNull);
    expect(decodeWindowFrame('1120x720'), isNull);
  });

}
