// 文件管理窗口：双栏（本机 / 被控端）+ 排序表头 + 批量动作 + 进度 / 冲突。
//
// 为什么是「独立窗口」而不是会话页里再嵌一块：用户在会话里点「文件」之后，
// 想在**不离开画面**的前提下翻目录、挑文件、跨机搬东西；把两栏塞进控制面板
// 会把视频区挤掉一块，而且翻着目录就看不到远端画面了。
//
// 承载方式（2026-12-15 改）：这扇界面住在**一个真的 OS 顶层窗口**里 —— 第二个
// Flutter 引擎 + 原生 Win32 窗口（`desktop_multi_window`）。会话、DLL、事件流留在
// 主引擎，两个引擎之间只有一条方法通道（`file_proxy.dart`）。承载、几何与生命周期
// 在 `file_manager_window_host.dart`（主窗口侧）与 `file_manager_main.dart`（子窗口侧）。
//
// 上一版用「独立路由 + 遮罩 + 自绘标题栏」冒充窗口，用户 2026-12-15 的原话是
// 「点文件不是独立窗口」：那样的面板在任务栏里没有自己的一格、拖不到另一块屏、
// 也不能被 Alt+Tab 单独切到 —— 而「一边等传输、一边看远端画面」正是要独立窗口的理由。
//
// 界面本身不认识承载方式：`framed: true` 自己画窗口（widget 测试与没有第二引擎的
// 场合仍走这一支），`framed: false` 只画内容（系统提供标题栏与缩放）。

import 'dart:math' as math;

import 'package:flutter/material.dart';
import 'package:flutter/services.dart' show HardwareKeyboard;

import 'file_breadcrumb.dart';
import 'file_entry.dart';
import 'file_job.dart';
import 'file_ops.dart';
import 'file_pane.dart';
import 'file_sort.dart';
import 'file_source.dart';
import 'file_manager_controller.dart';
import 'file_manager_dialogs.dart';

class FileManagerWindow extends StatefulWidget {
  const FileManagerWindow({
    super.key,
    required this.controller,
    this.onClose,
    this.framed = true,
  });

  final FileManagerController controller;

  /// 关窗动作。null = 直接出栈。
  final VoidCallback? onClose;

  /// true = 自己画窗口（标题栏、缩放手柄、遮罩）；false = 已经住在一扇真的
  /// OS 顶层窗口里，标题栏与缩放由系统提供（见 `file_manager_main.dart`）。
  ///
  /// 为什么保留 true 这一支：会话页在没有第二引擎的平台上（widget 测试、Linux
  /// 无插件时）仍然要能用；但**生产路径**走 false —— 真窗口里再画一条自绘标题栏
  /// 就是窗口套窗口，而且那条标题栏拖动的是面板而不是窗口，用户会以为窗口卡住了。
  final bool framed;

  @override
  State<FileManagerWindow> createState() => _FileManagerWindowState();
}

class _FileManagerWindowState extends State<FileManagerWindow> {
  static const Size _wantSize = Size(1120, 720);

  Size _size = _wantSize;
  Offset? _origin;
  String? _actionError;

  @override
  void initState() {
    super.initState();
    // 冲突询问只能由界面提供：controller 自己不知道有没有对话框可弹。
    widget.controller.conflictResolver = _askConflict;
  }

  @override
  void dispose() {
    widget.controller.conflictResolver = null;
    super.dispose();
  }

  Future<ConflictDecision?> _askConflict(ConflictPrompt prompt) {
    if (!mounted) {
      return Future<ConflictDecision?>.value();
    }
    return showFileConflictDialog(context, prompt);
  }

  void _close() {
    final VoidCallback? onClose = widget.onClose;
    if (onClose != null) {
      onClose();
      return;
    }
    Navigator.of(context).maybePop();
  }

  Future<void> _confirmDelete() async {
    final FileManagerController controller = widget.controller;
    final FilePane pane = controller.activePane;
    final List<FileItem> items = pane.selectedItems;
    if (items.isEmpty) {
      return;
    }
    final bool confirmed = await confirmFileDelete(
      context,
      count: items.length,
      directoryCount: items.where((FileItem item) => item.isDirectory).length,
      names: items.map((FileItem item) => item.name).toList(),
    );
    if (!confirmed || !mounted) {
      return;
    }
    await controller.deleteSelection();
  }

  Future<void> _newFolder() async {
    final FileManagerController controller = widget.controller;
    final String? name = await showFileNameDialog(
      context,
      title: '新建文件夹',
      label: '名字',
      initialValue: '新建文件夹',
      confirmLabel: '创建',
    );
    if (name == null || !mounted) {
      return;
    }
    final String? error = await controller.createDirectory(name);
    if (!mounted) {
      return;
    }
    setState(() => _actionError = error);
  }

  Future<void> _rename() async {
    final FileManagerController controller = widget.controller;
    final List<FileItem> items = controller.activePane.selectedItems;
    if (items.length != 1) {
      return;
    }
    final String? name = await showFileNameDialog(
      context,
      title: '重命名',
      label: '新名字',
      initialValue: items.single.name,
      confirmLabel: '改名',
    );
    if (name == null || !mounted) {
      return;
    }
    final String? error = await controller.renameSelection(name);
    if (!mounted) {
      return;
    }
    setState(() => _actionError = error);
  }

  @override
  Widget build(BuildContext context) {
    final ThemeData theme = Theme.of(context);
    if (!widget.framed) {
      return Material(
        key: const Key('fileManagerWindow'),
        color: theme.colorScheme.surface,
        child: Column(
          children: <Widget>[
            _titleBar(theme, draggable: false),
            const Divider(height: 1),
            Expanded(
              child: ListenableBuilder(
                listenable: widget.controller,
                builder: (BuildContext context, Widget? _) => _body(theme),
              ),
            ),
          ],
        ),
      );
    }
    return Material(
      type: MaterialType.transparency,
      child: LayoutBuilder(
        builder: (BuildContext context, BoxConstraints constraints) {
          final Size available = constraints.biggest;
          final Size size = _boundedSize(available);
          final Offset origin = _boundedOrigin(available, size);
          return Stack(
            children: <Widget>[
              // 遮罩只用来挡住下层会话页的点击（误点在远端画面上会真的点下去），
              // 点它不关窗：窗口里有正在跑的传输，关掉就丢了进度。
              Positioned.fill(
                child: GestureDetector(
                  behavior: HitTestBehavior.opaque,
                  onTap: () {},
                  child: const SizedBox.expand(),
                ),
              ),
              Positioned(
                left: origin.dx,
                top: origin.dy,
                width: size.width,
                height: size.height,
                child: Stack(
                  children: <Widget>[
                    Positioned.fill(
                      child: Material(
                        key: const Key('fileManagerWindow'),
                        elevation: 24,
                        borderRadius: BorderRadius.circular(12),
                        clipBehavior: Clip.antiAlias,
                        color: theme.colorScheme.surface,
                        child: Column(
                          children: <Widget>[
                            _titleBar(theme),
                            const Divider(height: 1),
                            Expanded(
                              child: ListenableBuilder(
                                listenable: widget.controller,
                                builder: (BuildContext context, Widget? _) =>
                                    _body(theme),
                              ),
                            ),
                          ],
                        ),
                      ),
                    ),
                    Positioned(
                      right: 0,
                      bottom: 0,
                      child: _resizeHandle(theme),
                    ),
                  ],
                ),
              ),
            ],
          );
        },
      ),
    );
  }

  Size _boundedSize(Size available) {
    final double maxWidth = math.max(360, available.width - 16);
    final double maxHeight = math.max(260, available.height - 16);
    return Size(
      _size.width.clamp(math.min(720, maxWidth), maxWidth),
      _size.height.clamp(math.min(460, maxHeight), maxHeight),
    );
  }

  Offset _boundedOrigin(Size available, Size size) {
    final Offset wanted = _origin ??
        Offset(
          (available.width - size.width) / 2,
          (available.height - size.height) / 2,
        );
    final double maxLeft = math.max(0, available.width - size.width);
    final double maxTop = math.max(0, available.height - size.height);
    return Offset(wanted.dx.clamp(0, maxLeft), wanted.dy.clamp(0, maxTop));
  }

  Widget _titleBar(ThemeData theme, {bool draggable = true}) {
    final Widget bar = Container(
      height: 40,
      padding: const EdgeInsets.only(left: 12, right: 4),
      color: theme.colorScheme.surfaceContainerHigh,
      child: Row(
        children: <Widget>[
          Icon(Icons.folder_copy_outlined, size: 18, color: theme.colorScheme.primary),
          const SizedBox(width: 8),
          Text('文件管理', style: theme.textTheme.titleSmall),
          const SizedBox(width: 10),
          Text(
            '本机 ⇄ 被控端',
            key: const Key('fileManagerWindowSubtitle'),
            style: theme.textTheme.labelSmall?.copyWith(
              color: theme.colorScheme.onSurfaceVariant,
            ),
          ),
          const Spacer(),
          IconButton(
            key: const Key('fileManagerClose'),
            tooltip: '关闭文件管理窗口',
            iconSize: 18,
            onPressed: _close,
            icon: const Icon(Icons.close),
          ),
        ],
      ),
    );
    if (!draggable) {
      return bar;
    }
    return GestureDetector(
      behavior: HitTestBehavior.opaque,
      onPanUpdate: (DragUpdateDetails details) {
        final Size available = MediaQuery.sizeOf(context);
        final Size size = _boundedSize(available);
        setState(() => _origin = _boundedOrigin(available, size) + details.delta);
      },
      child: bar,
    );
  }

  Widget _resizeHandle(ThemeData theme) {
    return MouseRegion(
      cursor: SystemMouseCursors.resizeDownRight,
      child: GestureDetector(
        key: const Key('fileManagerResizeHandle'),
        behavior: HitTestBehavior.opaque,
        onPanUpdate: (DragUpdateDetails details) {
          setState(() {
            _size = Size(
              _size.width + details.delta.dx,
              _size.height + details.delta.dy,
            );
          });
        },
        child: SizedBox(
          width: 18,
          height: 18,
          child: CustomPaint(painter: _ResizeGripPainter(theme.colorScheme.outline)),
        ),
      ),
    );
  }

  Widget _body(ThemeData theme) {
    final FileManagerController controller = widget.controller;
    return Column(
      children: <Widget>[
        _toolbar(theme, controller),
        if (_actionError != null) _actionErrorBar(theme),
        const Divider(height: 1),
        Expanded(
          child: Row(
            children: <Widget>[
              Expanded(
                child: _FilePaneView(controller: controller, side: FileSide.local),
              ),
              const VerticalDivider(width: 1),
              Expanded(
                child: _FilePaneView(controller: controller, side: FileSide.remote),
              ),
            ],
          ),
        ),
        if (controller.job != null) _JobPanel(controller: controller),
      ],
    );
  }

  Widget _actionErrorBar(ThemeData theme) {
    return Container(
      key: const Key('fmActionError'),
      width: double.infinity,
      color: theme.colorScheme.errorContainer,
      padding: const EdgeInsets.symmetric(horizontal: 12, vertical: 6),
      child: Row(
        children: <Widget>[
          Icon(Icons.error_outline, size: 16, color: theme.colorScheme.onErrorContainer),
          const SizedBox(width: 8),
          Expanded(
            child: Text(
              _actionError!,
              style: theme.textTheme.bodySmall?.copyWith(
                color: theme.colorScheme.onErrorContainer,
              ),
            ),
          ),
          IconButton(
            key: const Key('fmActionErrorDismiss'),
            iconSize: 16,
            tooltip: '收起',
            onPressed: () => setState(() => _actionError = null),
            icon: const Icon(Icons.close),
          ),
        ],
      ),
    );
  }

  Widget _toolbar(ThemeData theme, FileManagerController controller) {
    final FilePane active = controller.activePane;
    final FilePane target = controller.targetPane;
    final int selected = active.selection.count;
    final bool idle = !controller.busy;
    final bool canMoveAcross = idle &&
        selected > 0 &&
        active.available &&
        target.available &&
        controller.remoteOps.available &&
        controller.remoteOps.transferAvailable;
    final bool canLocalAction = idle && active.available && active.ops.available;
    return Padding(
      padding: const EdgeInsets.symmetric(horizontal: 10, vertical: 6),
      child: Row(
        key: const Key('fileManagerToolbar'),
        children: <Widget>[
          Expanded(
            child: SingleChildScrollView(
              scrollDirection: Axis.horizontal,
              child: Row(
                children: <Widget>[
                  FilledButton.icon(
                    key: const Key('fmCopyToOpposite'),
                    onPressed: canMoveAcross
                        ? () => controller.copySelectionToOtherSide(move: false)
                        : null,
                    icon: const Icon(Icons.content_copy, size: 16),
                    label: const Text('复制到对侧'),
                  ),
                  const SizedBox(width: 6),
                  OutlinedButton.icon(
                    key: const Key('fmMoveToOpposite'),
                    onPressed: canMoveAcross
                        ? () => controller.copySelectionToOtherSide(move: true)
                        : null,
                    icon: const Icon(Icons.drive_file_move_outline, size: 16),
                    label: const Text('移动到对侧'),
                  ),
                  const SizedBox(width: 6),
                  OutlinedButton.icon(
                    key: const Key('fmDelete'),
                    onPressed: canLocalAction && selected > 0 ? _confirmDelete : null,
                    icon: const Icon(Icons.delete_outline, size: 16),
                    label: const Text('删除'),
                  ),
                  const SizedBox(width: 6),
                  OutlinedButton.icon(
                    key: const Key('fmNewFolder'),
                    onPressed: canLocalAction ? _newFolder : null,
                    icon: const Icon(Icons.create_new_folder_outlined, size: 16),
                    label: const Text('新建文件夹'),
                  ),
                  const SizedBox(width: 6),
                  OutlinedButton.icon(
                    key: const Key('fmRename'),
                    onPressed: canLocalAction && selected == 1 ? _rename : null,
                    icon: const Icon(Icons.drive_file_rename_outline, size: 16),
                    label: const Text('重命名'),
                  ),
                ],
              ),
            ),
          ),
          const SizedBox(width: 12),
          Text(
            '操作对象：${fileSideLabel(controller.activeSide)}',
            key: const Key('fmActiveSide'),
            style: theme.textTheme.labelSmall,
          ),
          const SizedBox(width: 12),
          Text(
            '已选 $selected 项',
            key: const Key('fmSelectionCount'),
            style: theme.textTheme.labelSmall,
          ),
        ],
      ),
    );
  }
}

class _ResizeGripPainter extends CustomPainter {
  const _ResizeGripPainter(this.color);

  final Color color;

  @override
  void paint(Canvas canvas, Size size) {
    final Paint paint = Paint()
      ..color = color.withValues(alpha: 0.6)
      ..strokeWidth = 1.2;
    for (int step = 1; step <= 3; step++) {
      final double offset = size.width - step * 5.0;
      canvas.drawLine(
        Offset(offset, size.height),
        Offset(size.width, offset),
        paint,
      );
    }
  }

  @override
  bool shouldRepaint(_ResizeGripPainter oldDelegate) => oldDelegate.color != color;
}

class _FilePaneView extends StatelessWidget {
  const _FilePaneView({required this.controller, required this.side});

  final FileManagerController controller;
  final FileSide side;

  @override
  Widget build(BuildContext context) {
    final ThemeData theme = Theme.of(context);
    final FilePane pane = controller.paneOf(side);
    final bool active = controller.activeSide == side;
    return Container(
      key: Key('fmPane-${side.name}'),
      color: active
          ? theme.colorScheme.surface
          : theme.colorScheme.surfaceContainerLow,
      child: Column(
        crossAxisAlignment: CrossAxisAlignment.stretch,
        children: <Widget>[
          _paneHeader(theme, pane),
          _pathBar(theme, pane),
          if (pane.error != null && pane.available) _errorBar(theme, pane),
          if (!pane.available)
            Expanded(child: _unavailable(theme, pane))
          else if (pane.loading && pane.items.isEmpty)
            const Expanded(
              child: Center(
                child: SizedBox(
                  width: 22,
                  height: 22,
                  child: CircularProgressIndicator(strokeWidth: 2),
                ),
              ),
            )
          else ...<Widget>[
            _tableHeader(theme, pane),
            Expanded(
              child: pane.view.isEmpty
                  ? Center(
                      child: Text(
                        '这个目录是空的',
                        key: Key('fmEmpty-${side.name}'),
                        style: theme.textTheme.bodySmall?.copyWith(
                          color: theme.colorScheme.onSurfaceVariant,
                        ),
                      ),
                    )
                  : NotificationListener<ScrollNotification>(
                      onNotification: (ScrollNotification notification) =>
                          _maybeLoadMore(notification, pane),
                      child: ListView.builder(
                        key: Key('fmList-${side.name}'),
                        itemCount: pane.view.length,
                        itemBuilder: (BuildContext context, int index) =>
                            _row(theme, pane, pane.view[index]),
                      ),
                    ),
            ),
            if (pane.hasMore) _loadMoreBar(theme, pane),
          ],
        ],
      ),
    );
  }

  /// 距底部还剩这么多像素就开始取下一页：约三四行，滚到底之前就发出请求，
  /// 用户不用先看到「到底了」再等一次往返。
  static const double _loadMoreExtent = 160;

  bool _maybeLoadMore(ScrollNotification notification, FilePane pane) {
    if (notification.depth != 0 || notification.metrics.axis != Axis.vertical) {
      return false;
    }
    if (notification.metrics.extentAfter <= _loadMoreExtent &&
        pane.hasMore &&
        !pane.loading) {
      controller.loadMore(side);
    }
    return false;
  }

  /// 被控端一页 200 项：还有下一页时在底部常驻状态与兜底按钮。
  /// 自动加载只在滚动时触发；第一页不足一屏时没有滚动事件，按钮是唯一入口。
  Widget _loadMoreBar(ThemeData theme, FilePane pane) {
    final bool loadingMore = pane.loadingMore;
    return Container(
      key: Key('fmLoadMoreBar-${side.name}'),
      padding: const EdgeInsets.fromLTRB(8, 4, 4, 4),
      decoration: BoxDecoration(
        color: theme.colorScheme.surfaceContainerLow,
        border: Border(top: BorderSide(color: theme.colorScheme.outlineVariant)),
      ),
      child: Row(
        children: <Widget>[
          Expanded(
            child: Text(
              loadingMore
                  ? '正在加载更多…'
                  : '已加载 ${pane.items.length} 项，还有更多',
              key: Key('fmLoadMoreStatus-${side.name}'),
              style: theme.textTheme.labelSmall?.copyWith(
                color: theme.colorScheme.onSurfaceVariant,
              ),
            ),
          ),
          const SizedBox(width: 8),
          TextButton(
            key: Key('fmLoadMore-${side.name}'),
            onPressed: pane.loading ? null : () => controller.loadMore(side),
            child: Text(loadingMore ? '加载中…' : '加载更多'),
          ),
        ],
      ),
    );
  }

  Widget _paneHeader(ThemeData theme, FilePane pane) {
    final bool canUp = pane.available && !pane.source.atRoot(pane.path);
    return Padding(
      padding: const EdgeInsets.fromLTRB(8, 6, 4, 2),
      child: Row(
        children: <Widget>[
          Icon(
            side == FileSide.local ? Icons.computer : Icons.desktop_windows,
            size: 15,
            color: theme.colorScheme.primary,
          ),
          const SizedBox(width: 6),
          Expanded(
            child: Text(
              pane.source.displayName,
              key: Key('fmPaneTitle-${side.name}'),
              style: theme.textTheme.titleSmall,
              overflow: TextOverflow.ellipsis,
            ),
          ),
          IconButton(
            key: Key('fmUp-${side.name}'),
            tooltip: '上一级',
            iconSize: 16,
            visualDensity: VisualDensity.compact,
            onPressed: canUp ? () => controller.up(side) : null,
            icon: const Icon(Icons.arrow_upward),
          ),
          IconButton(
            key: Key('fmRefresh-${side.name}'),
            tooltip: '刷新',
            iconSize: 16,
            visualDensity: VisualDensity.compact,
            onPressed: pane.available ? () => controller.refresh(side) : null,
            icon: const Icon(Icons.refresh),
          ),
        ],
      ),
    );
  }

  Widget _pathBar(ThemeData theme, FilePane pane) {
    final List<BreadcrumbSegment> segments = breadcrumbSegments(side, pane.path);
    return Padding(
      padding: const EdgeInsets.fromLTRB(8, 0, 8, 4),
      child: Column(
        crossAxisAlignment: CrossAxisAlignment.stretch,
        children: <Widget>[
          SizedBox(
            height: 30,
            child: _PathField(
              key: Key('fmPathField-${side.name}'),
              side: side,
              path: pane.path,
              enabled: pane.available,
              onSubmitted: (String value) => controller.goTo(side, value),
            ),
          ),
          const SizedBox(height: 2),
          SingleChildScrollView(
            key: Key('fmBreadcrumb-${side.name}'),
            scrollDirection: Axis.horizontal,
            child: Row(
              children: <Widget>[
                for (int index = 0; index < segments.length; index++) ...<Widget>[
                  if (index > 0)
                    Icon(
                      Icons.chevron_right,
                      size: 14,
                      color: theme.colorScheme.outline,
                    ),
                  InkWell(
                    onTap: pane.available
                        ? () => controller.goTo(side, segments[index].path)
                        : null,
                    child: Padding(
                      padding: const EdgeInsets.symmetric(horizontal: 3, vertical: 2),
                      child: Text(
                        segments[index].label,
                        style: theme.textTheme.labelSmall?.copyWith(
                          color: index == segments.length - 1
                              ? theme.colorScheme.onSurface
                              : theme.colorScheme.primary,
                        ),
                      ),
                    ),
                  ),
                ],
              ],
            ),
          ),
        ],
      ),
    );
  }

  Widget _errorBar(ThemeData theme, FilePane pane) {
    return Container(
      key: Key('fmPaneError-${side.name}'),
      color: theme.colorScheme.errorContainer,
      padding: const EdgeInsets.fromLTRB(8, 4, 0, 4),
      child: Row(
        children: <Widget>[
          Icon(Icons.error_outline, size: 14, color: theme.colorScheme.onErrorContainer),
          const SizedBox(width: 6),
          Expanded(
            child: Text(
              pane.error!,
              style: theme.textTheme.labelSmall?.copyWith(
                color: theme.colorScheme.onErrorContainer,
              ),
            ),
          ),
          IconButton(
            iconSize: 14,
            visualDensity: VisualDensity.compact,
            tooltip: '收起',
            onPressed: () => controller.clearError(side),
            icon: const Icon(Icons.close),
          ),
        ],
      ),
    );
  }

  Widget _unavailable(ThemeData theme, FilePane pane) {
    return Center(
      child: Padding(
        padding: const EdgeInsets.all(20),
        child: Column(
          mainAxisSize: MainAxisSize.min,
          children: <Widget>[
            Icon(Icons.cloud_off, size: 28, color: theme.colorScheme.outline),
            const SizedBox(height: 10),
            Text(
              pane.source.unavailableReason ?? '这一侧还不可用',
              key: Key('fmPaneUnavailable-${side.name}'),
              textAlign: TextAlign.center,
              style: theme.textTheme.bodySmall?.copyWith(
                color: theme.colorScheme.onSurfaceVariant,
              ),
            ),
          ],
        ),
      ),
    );
  }

  Widget _tableHeader(ThemeData theme, FilePane pane) {
    return Container(
      color: theme.colorScheme.surfaceContainerHigh,
      padding: const EdgeInsets.symmetric(vertical: 2),
      child: Row(
        children: <Widget>[
          SizedBox(
            width: 34,
            child: Checkbox(
              key: Key('fmSelectAll-${side.name}'),
              value: pane.allSelected,
              visualDensity: VisualDensity.compact,
              onChanged: pane.available
                  ? (bool? _) => controller.toggleSelectAll(side)
                  : null,
            ),
          ),
          Expanded(flex: 4, child: _sortCell(theme, pane, '名称', FileSortKey.name)),
          SizedBox(
            width: 78,
            child: Align(
              alignment: Alignment.centerRight,
              child: _sortCell(theme, pane, '大小', FileSortKey.size, alignRight: true),
            ),
          ),
          SizedBox(width: 118, child: _sortCell(theme, pane, '修改时间', FileSortKey.modified)),
          SizedBox(width: 76, child: _sortCell(theme, pane, '类型', FileSortKey.type)),
        ],
      ),
    );
  }

  Widget _sortCell(
    ThemeData theme,
    FilePane pane,
    String label,
    FileSortKey key, {
    bool alignRight = false,
  }) {
    final bool active = pane.sort.key == key;
    final String arrow = !active ? '' : (pane.sort.ascending ? ' ▲' : ' ▼');
    return InkWell(
      key: Key('fmSort-${key.name}-${side.name}'),
      onTap: () => controller.sortBy(side, key),
      child: Padding(
        padding: const EdgeInsets.symmetric(horizontal: 4, vertical: 4),
        child: Text(
          '$label$arrow',
          textAlign: alignRight ? TextAlign.right : TextAlign.left,
          style: theme.textTheme.labelSmall?.copyWith(
            color: active
                ? theme.colorScheme.primary
                : theme.colorScheme.onSurfaceVariant,
            fontWeight: active ? FontWeight.w600 : FontWeight.w500,
          ),
        ),
      ),
    );
  }

  Widget _row(ThemeData theme, FilePane pane, FileItem item) {
    final bool selected = pane.selection.contains(item.name);
    return InkWell(
      key: Key('fmRow-${side.name}-${item.name}'),
      onTap: () => controller.tapItem(
        side,
        item.name,
        ctrl: HardwareKeyboard.instance.isControlPressed,
        shift: HardwareKeyboard.instance.isShiftPressed,
      ),
      onDoubleTap: item.isDirectory ? () => controller.enter(side, item.name) : null,
      child: Container(
        color: selected
            ? theme.colorScheme.primary.withValues(alpha: 0.16)
            : Colors.transparent,
        padding: const EdgeInsets.symmetric(vertical: 1),
        child: Row(
          children: <Widget>[
            SizedBox(
              width: 34,
              child: Checkbox(
                key: Key('fmRowCheckbox-${side.name}-${item.name}'),
                value: selected,
                visualDensity: VisualDensity.compact,
                onChanged: pane.available
                    ? (bool? _) => controller.tapItem(side, item.name, ctrl: true)
                    : null,
              ),
            ),
            Expanded(
              flex: 4,
              child: Row(
                children: <Widget>[
                  Icon(
                    item.isDirectory ? Icons.folder : Icons.insert_drive_file_outlined,
                    size: 16,
                    color: item.isDirectory
                        ? theme.colorScheme.primary
                        : theme.colorScheme.outline,
                  ),
                  const SizedBox(width: 6),
                  Expanded(
                    child: Text(
                      item.name,
                      overflow: TextOverflow.ellipsis,
                      style: theme.textTheme.bodySmall,
                    ),
                  ),
                  const SizedBox(width: 4),
                ],
              ),
            ),
            SizedBox(
              width: 78,
              child: Text(
                item.sizeLabel,
                key: Key('fmSize-${side.name}-${item.name}'),
                textAlign: TextAlign.right,
                style: theme.textTheme.labelSmall,
              ),
            ),
            SizedBox(
              width: 118,
              child: Padding(
                padding: const EdgeInsets.only(left: 8),
                child: Text(
                  item.modifiedLabel,
                  style: theme.textTheme.labelSmall,
                  overflow: TextOverflow.ellipsis,
                ),
              ),
            ),
            SizedBox(
              width: 76,
              child: Padding(
                padding: const EdgeInsets.only(left: 4),
                child: Text(
                  item.typeLabel,
                  style: theme.textTheme.labelSmall,
                  overflow: TextOverflow.ellipsis,
                ),
              ),
            ),
          ],
        ),
      ),
    );
  }
}

class _PathField extends StatefulWidget {
  const _PathField({
    super.key,
    required this.side,
    required this.path,
    required this.enabled,
    required this.onSubmitted,
  });

  final FileSide side;
  final String path;
  final bool enabled;
  final ValueChanged<String> onSubmitted;

  @override
  State<_PathField> createState() => _PathFieldState();
}

class _PathFieldState extends State<_PathField> {
  late final TextEditingController _controller =
      TextEditingController(text: widget.path);

  @override
  void didUpdateWidget(_PathField oldWidget) {
    super.didUpdateWidget(oldWidget);
    // 路径变了（进目录 / 上一级）就把输入框同步到新路径；用户正在输入时不动它
    // （只在「值和当前路径不同」时覆盖，避免每帧重置光标）。
    if (widget.path != oldWidget.path && _controller.text != widget.path) {
      _controller.text = widget.path;
    }
  }

  @override
  void dispose() {
    _controller.dispose();
    super.dispose();
  }

  @override
  Widget build(BuildContext context) {
    final ThemeData theme = Theme.of(context);
    return TextField(
      key: Key('fmPathInput-${widget.side.name}'),
      controller: _controller,
      enabled: widget.enabled,
      style: theme.textTheme.bodySmall,
      decoration: InputDecoration(
        isDense: true,
        contentPadding: const EdgeInsets.symmetric(horizontal: 8, vertical: 6),
        border: const OutlineInputBorder(),
        hintText: widget.side == FileSide.local ? '输入目录路径后回车' : '相对被控端根目录的路径',
      ),
      onSubmitted: widget.onSubmitted,
    );
  }
}

class _JobPanel extends StatelessWidget {
  const _JobPanel({required this.controller});

  final FileManagerController controller;

  @override
  Widget build(BuildContext context) {
    final ThemeData theme = Theme.of(context);
    final JobProgress job = controller.job!;
    final JobSummary? summary = job.summary;
    return Container(
      key: const Key('fmJobPanel'),
      color: theme.colorScheme.surfaceContainerHigh,
      padding: const EdgeInsets.fromLTRB(12, 6, 8, 6),
      child: Column(
        crossAxisAlignment: CrossAxisAlignment.stretch,
        children: <Widget>[
          Row(
            children: <Widget>[
              Icon(
                job.kind == FileOpKind.delete
                    ? Icons.delete_outline
                    : Icons.swap_horiz,
                size: 16,
                color: theme.colorScheme.primary,
              ),
              const SizedBox(width: 8),
              Expanded(
                child: Text(
                  job.label,
                  key: job.running
                      ? const Key('fmJobProgressText')
                      : const Key('fmJobSummary'),
                  style: theme.textTheme.bodySmall,
                  overflow: TextOverflow.ellipsis,
                ),
              ),
              if (job.running)
                TextButton(
                  key: const Key('fmJobCancel'),
                  onPressed: controller.cancelJob,
                  child: const Text('取消'),
                )
              else
                TextButton(
                  key: const Key('fmJobDismiss'),
                  onPressed: controller.clearJob,
                  child: const Text('关闭'),
                ),
            ],
          ),
          if (job.running) ...<Widget>[
            const SizedBox(height: 4),
            LinearProgressIndicator(
              key: const Key('fmJobBar'),
              value: job.fraction,
              minHeight: 4,
            ),
          ],
          if (summary != null && summary.hasFailures) ...<Widget>[
            const SizedBox(height: 2),
            Theme(
              data: theme.copyWith(dividerColor: Colors.transparent),
              child: ExpansionTile(
                key: const Key('fmJobFailures'),
                tilePadding: EdgeInsets.zero,
                childrenPadding: EdgeInsets.zero,
                leading: Icon(
                  Icons.error_outline,
                  size: 16,
                  color: theme.colorScheme.error,
                ),
                title: Text(
                  '失败 ${summary.failures.length} 项（展开看原因）',
                  style: theme.textTheme.labelSmall?.copyWith(
                    color: theme.colorScheme.error,
                  ),
                ),
                children: <Widget>[
                  for (FileOpFailure failure in summary.failures)
                    Align(
                      alignment: Alignment.centerLeft,
                      child: Padding(
                        padding: const EdgeInsets.only(left: 24, bottom: 2),
                        child: Text(
                          failure.label,
                          style: theme.textTheme.labelSmall,
                        ),
                      ),
                    ),
                ],
              ),
            ),
          ],
        ],
      ),
    );
  }
}
