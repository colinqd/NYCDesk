import 'dart:ui';

import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/file_manager/window_geometry.dart';

void main() {
  const Rect primary = Rect.fromLTWH(0, 0, 1920, 1040);
  const Rect secondary = Rect.fromLTWH(1920, 0, 2560, 1400);

  test('saved window center on secondary display restores to that display', () {
    const WindowFrame saved = WindowFrame(left: 2200, top: 200, width: 900, height: 600);
    expect(workAreaForSavedFrame(saved, <Rect>[primary, secondary], primary), secondary);
  });

  test('unplugged saved display falls back to primary work area', () {
    const WindowFrame saved = WindowFrame(left: 2500, top: 100, width: 900, height: 600);
    expect(workAreaForSavedFrame(saved, <Rect>[primary], primary), primary);
  });

  test('first launch uses primary work area', () {
    expect(workAreaForSavedFrame(null, <Rect>[primary, secondary], primary), primary);
  });
}
