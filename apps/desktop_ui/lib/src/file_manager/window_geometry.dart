// 文件管理窗口的几何：落盘格式，以及「存下来的矩形还看得见吗」。
//
// 为什么要单独一层：窗口位置/大小属于「这台机器的使用习惯」，必须落盘；而
// 「上次在副屏上关的窗口，这次副屏拔了，还能不能看见」是纯算术。把算术留在这里，
// 不接真显示器、不接真 Win32 也能测 —— 窗口宿主只调一次 [clampWindowFrame]。
//
// 坐标系与 `window_manager` / Win32 一致：**逻辑像素**的屏幕坐标，左上角是主屏的 (0,0)，
// 副屏在主屏左边时可以是负数。所以「负数 = 非法」是错的，越界判定只能对着工作区做。

import 'dart:ui' show Offset, Rect, Size;

/// 窗口能缩到多小：再小两栏表格就开始互相挤压（与主窗口同一个理由）。
const Size kFileManagerMinWindowSize = Size(720, 460);

/// 第一次打开时的大小。宽到两栏各放得下一列文件名，高到看得见进度条。
const Size kFileManagerDefaultWindowSize = Size(1120, 720);

/// 一扇窗口的矩形（左、上、宽、高，逻辑像素）。
///
/// 不用 [Rect] 直接落盘：JSON 里存 `[left, top, width, height]` 四个数，比
/// `{"left":…,"right":…}` 少一半键，也不会出现「left > right 也解析得出来」的半坏数据。
class WindowFrame {
  const WindowFrame({
    required this.left,
    required this.top,
    required this.width,
    required this.height,
  });

  factory WindowFrame.fromRect(Rect rect) => WindowFrame(
        left: rect.left,
        top: rect.top,
        width: rect.width,
        height: rect.height,
      );

  final double left;
  final double top;
  final double width;
  final double height;

  Rect get rect => Rect.fromLTWH(left, top, width, height);

  @override
  bool operator ==(Object other) =>
      other is WindowFrame &&
      other.left == left &&
      other.top == top &&
      other.width == width &&
      other.height == height;

  @override
  int get hashCode => Object.hash(left, top, width, height);

  @override
  String toString() => 'WindowFrame($left, $top, ${width}x$height)';
}

/// 把 [frame] 夹进 [workArea]，返回一块一定能看见的矩形。
///
/// 三条规则，对应三种真实场景：
///   * 尺寸不小于 [kFileManagerMinWindowSize]（有人手改设置文件写了个 40×40）；
///   * 尺寸不超过工作区（上次最大化时关的窗，这次换了小屏）；
///   * 位置整块落进工作区（副屏拔掉之后，记下来的 left=2500 会是一块看不见的窗口）。
///
/// 工作区比最小尺寸还小时以工作区为准：宁可窗口比「最小尺寸」小，也不要伸到屏幕外。
WindowFrame clampWindowFrame(WindowFrame frame, {required Rect workArea}) {
  final double width = frame.width.clamp(
    workArea.width < kFileManagerMinWindowSize.width ? workArea.width : kFileManagerMinWindowSize.width,
    workArea.width,
  );
  final double height = frame.height.clamp(
    workArea.height < kFileManagerMinWindowSize.height ? workArea.height : kFileManagerMinWindowSize.height,
    workArea.height,
  );
  final double maxLeft = workArea.left + workArea.width - width;
  final double maxTop = workArea.top + workArea.height - height;
  return WindowFrame(
    left: frame.left.clamp(workArea.left, maxLeft < workArea.left ? workArea.left : maxLeft),
    top: frame.top.clamp(workArea.top, maxTop < workArea.top ? workArea.top : maxTop),
    width: width,
    height: height,
  );
}

/// 第一次打开（或设置文件里没有记录）时的矩形：居中、不超出工作区。
WindowFrame defaultWindowFrame(Rect workArea) => clampWindowFrame(
      WindowFrame(
        left: workArea.left + (workArea.width - kFileManagerDefaultWindowSize.width) / 2,
        top: workArea.top + (workArea.height - kFileManagerDefaultWindowSize.height) / 2,
        width: kFileManagerDefaultWindowSize.width,
        height: kFileManagerDefaultWindowSize.height,
      ),
      workArea: workArea,
    );

/// 落盘格式：`[left, top, width, height]`。null = 没有记录（首次打开）。
List<double>? encodeWindowFrame(WindowFrame? frame) =>
    frame == null ? null : <double>[frame.left, frame.top, frame.width, frame.height];

/// 读回落盘的几何。任何结构问题都当「没有记录」：手改坏一行不该让窗口开不出来。
///
/// 宽度/高度必须是正数才认 —— 负尺寸不是「有一点问题」，而是会让 Win32 收到一个
/// 非法矩形。宁可回到默认位置，也不要让用户点「文件」时什么都不出现。
WindowFrame? decodeWindowFrame(Object? raw) {
  if (raw is! List<Object?> || raw.length != 4) {
    return null;
  }
  final List<double> values = <double>[];
  for (final Object? item in raw) {
    if (item is! num) {
      return null;
    }
    values.add(item.toDouble());
  }
  if (values[2] <= 0 || values[3] <= 0) {
    return null;
  }
  return WindowFrame(
    left: values[0],
    top: values[1],
    width: values[2],
    height: values[3],
  );
}


/// 优先把已保存窗口放回其中心点所在的显示器；原显示器已拔除时回退主屏。
/// 传入的区域是各显示器可见工作区（已排除任务栏）。
Rect workAreaForSavedFrame(
  WindowFrame? saved,
  List<Rect> displayAreas,
  Rect primaryArea,
) {
  if (saved == null) {
    return primaryArea;
  }
  final Offset center = Offset(saved.left + saved.width / 2, saved.top + saved.height / 2);
  for (final Rect area in displayAreas) {
    if (area.contains(center)) {
      return area;
    }
  }
  return primaryArea;
}
