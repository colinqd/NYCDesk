// 日志页（规格 §4.5）：整页日志、等宽、按级别过滤、可导出、可打开目录。
//
// 与旧版的分工变化：旧版刻意"只读、不筛选"，理由是"任何筛选都会让'我看到的是不是全部'
// 变成需要解释的问题"。改成整页之后这条理由不成立了——整页本来就是"全部"，筛选是**视图**
// 不是裁剪：行数徽标一直写着总数，筛掉的行一眼可见（"最近 128 行 · 显示 12 行"）。
// 用户排障时真正想要的是"只看错误"，让他逐行翻 128 行才是更贵的成本。
//
// 为什么只按级别过滤、不做搜索：搜索要处理"匹配高亮/上一个下一个/大小写"，那是一个输入框
// 配三个按钮的活；而级别是日志本来就有的维度，按它筛不需要用户学任何新东西。

import 'dart:async';
import 'dart:io';

import 'package:flutter/material.dart';
import 'package:flutter/services.dart';

import '../theme/components.dart';
import '../theme/desktop_theme.dart';
import 'log_buffer.dart';

class LogsPage extends StatefulWidget {
  const LogsPage({super.key, this.buffer, this.directory, this.hostLogDirectory});

  /// null = 用进程级缓冲（`main()` 装好的那个）。
  final LogBuffer? buffer;

  /// 打开/导出日志用的目录；null = 从缓冲推导。
  final String? directory;

  /// 宿主日志目录（`%LOCALAPPDATA%\NYCDesk`）：打开页面时从这里补读宿主的历史。
  ///
  /// null = 不补读（widget 测试的默认值）。刻意不在这里读 `Platform.environment`：
  /// 页面拿的是 `main()` 算好的路径，测试也能注入临时目录，不会翻到开发机真实的日志。
  final String? hostLogDirectory;

  @override
  State<LogsPage> createState() => _LogsPageState();
}

class _LogsPageState extends State<LogsPage> {
  final ScrollController _scroll = ScrollController();
  String? _openError;
  String? _message;
  int _lastCount = -1;

  /// null = 不过滤（全部）。
  LogLevel? _filter;

  LogBuffer get _buffer => widget.buffer ?? appLog;

  List<String> get _all => _buffer.lines;

  List<String> get _visible {
    final LogLevel? filter = _filter;
    if (filter == null) {
      return _all;
    }
    return _all.where((String line) => logLevelOf(line) == filter).toList();
  }

  @override
  void initState() {
    super.initState();
    _buffer.addListener(_onChanged);
    // 打开就有历史：缓冲只收本进程启动之后的行，不补读的话用户看到的是
    // 「我什么都没做，日志是空的」——而这正是他打开这一页时唯一的疑问。
    unawaited(_loadHistory());
    WidgetsBinding.instance.addPostFrameCallback((_) => _scrollToEnd());
  }

  Future<void> _loadHistory() async {
    try {
      await _buffer.preloadHistory(hostLogDirectory: widget.hostLogDirectory);
    } on Object {
      // 读不到历史不该让页面报错：本次运行的行照旧在，面板不退化成一片错误文案。
    }
  }

  @override
  void dispose() {
    _buffer.removeListener(_onChanged);
    _scroll.dispose();
    super.dispose();
  }

  void _onChanged() {
    if (!mounted) {
      return;
    }
    setState(() {});
    WidgetsBinding.instance.addPostFrameCallback((_) => _scrollToEnd());
  }

  /// 跟随最新一行：排障时用户刚复现完问题，最需要的正是最后几行。
  void _scrollToEnd() {
    if (!_scroll.hasClients) {
      return;
    }
    final int count = _visible.length;
    if (count == _lastCount) {
      return;
    }
    _lastCount = count;
    _scroll.jumpTo(_scroll.position.maxScrollExtent);
  }

  String get _joined => _visible.join('\n');

  Future<void> _copy() async {
    await Clipboard.setData(ClipboardData(text: _joined));
    if (!mounted) {
      return;
    }
    ScaffoldMessenger.maybeOf(context)?.showSnackBar(
      SnackBar(content: Text('已复制 ${_visible.length} 行')),
    );
  }

  String? get _directory => widget.directory ?? _buffer.directory;

  Future<void> _openDirectory() async {
    final String? directory = _directory;
    if (directory == null) {
      setState(() => _openError = '没有配置日志目录（本次运行只保留在内存里）');
      return;
    }
    final String? error = await openLogDirectory(directory);
    if (mounted) {
      setState(() => _openError = error);
    }
  }

  /// 导出当前**筛选结果**：排障时贴给别人的往往正是"那几条错误"，不是全部。
  Future<void> _export() async {
    final String? directory = _directory;
    if (directory == null) {
      setState(() => _openError = '没有配置日志目录，无法导出（本次运行只保留在内存里）');
      return;
    }
    final String path =
        '$directory${Platform.pathSeparator}nycdesk-logs-${DateTime.now().millisecondsSinceEpoch}.txt';
    try {
      final File file = File(path);
      await file.parent.create(recursive: true);
      await file.writeAsString(_joined, flush: true);
      if (mounted) {
        setState(() {
          _openError = null;
          _message = '已导出 ${_visible.length} 行：$path';
        });
      }
    } on FileSystemException catch (error) {
      if (mounted) {
        setState(() => _openError = '导出失败：${error.osError?.message ?? error.message}');
      }
    }
  }

  @override
  Widget build(BuildContext context) {
    final ThemeData theme = Theme.of(context);
    final List<String> all = _all;
    final List<String> visible = _visible;
    return Padding(
      key: const Key('logsPage'),
      padding: const EdgeInsets.all(kPagePadding),
      child: Column(
        crossAxisAlignment: CrossAxisAlignment.stretch,
        children: <Widget>[
          PageHeader(
            title: '日志',
            badges: <Widget>[
              StatusBadge(
                key: const Key('logsCountBadge'),
                // 行数口径写在这里而不是藏在一段小字里：过滤之后"总数 / 显示"必须同时可读。
                label: _filter == null
                    ? '最近 ${all.length} 行'
                    : '最近 ${all.length} 行 · 显示 ${visible.length} 行',
                labelKey: const Key('logsCount'),
                tone: _buffer.appendFailed ? StatusTone.warning : StatusTone.neutral,
              ),
            ],
          ),
          const SizedBox(height: 12),
          Row(
            crossAxisAlignment: CrossAxisAlignment.center,
            children: <Widget>[
              Expanded(
                child: AppSegmentedControl<LogLevel?>(
                  key: const Key('logsFilter'),
                  height: 34,
                  value: _filter,
                  segments: const <AppSegment<LogLevel?>>[
                    AppSegment<LogLevel?>(
                      value: null,
                      label: '全部',
                      key: Key('logsFilterAll'),
                    ),
                    AppSegment<LogLevel?>(
                      value: LogLevel.info,
                      label: '信息',
                      key: Key('logsFilterInfo'),
                    ),
                    AppSegment<LogLevel?>(
                      value: LogLevel.warning,
                      label: '警告',
                      key: Key('logsFilterWarning'),
                    ),
                    AppSegment<LogLevel?>(
                      value: LogLevel.error,
                      label: '错误',
                      key: Key('logsFilterError'),
                    ),
                  ],
                  onChanged: (LogLevel? level) {
                    setState(() => _filter = level);
                    _lastCount = -1;
                    _scrollToEnd();
                  },
                ),
              ),
              const SizedBox(width: 12),
              OutlinedButton.icon(
                key: const Key('logsCopyButton'),
                onPressed: visible.isEmpty ? null : _copy,
                icon: const Icon(Icons.copy_all_outlined, size: 16),
                label: const Text('复制'),
              ),
              const SizedBox(width: 8),
              OutlinedButton.icon(
                key: const Key('logsExportButton'),
                onPressed: visible.isEmpty ? null : _export,
                icon: const Icon(Icons.download_outlined, size: 16),
                label: const Text('导出'),
              ),
              const SizedBox(width: 8),
              OutlinedButton.icon(
                key: const Key('logsOpenDirButton'),
                onPressed: _openDirectory,
                icon: const Icon(Icons.folder_open_outlined, size: 16),
                label: const Text('打开日志目录'),
              ),
            ],
          ),
          if (_openError != null)
            Padding(
              padding: const EdgeInsets.only(top: 8),
              child: Text(
                _openError!,
                key: const Key('logsOpenError'),
                style: theme.textTheme.bodySmall?.copyWith(color: theme.colorScheme.error),
              ),
            ),
          if (_message != null)
            Padding(
              padding: const EdgeInsets.only(top: 8),
              child: SelectableText(
                _message!,
                key: const Key('logsExportMessage'),
                style: theme.textTheme.bodySmall,
              ),
            ),
          const SizedBox(height: 12),
          Expanded(
            child: Container(
              decoration: BoxDecoration(
                color: theme.colorScheme.surfaceContainerLow,
                borderRadius: BorderRadius.circular(kRadius),
                border: Border.all(color: theme.colorScheme.outline),
              ),
              child: visible.isEmpty
                  ? Center(
                      child: Text(
                        all.isEmpty ? '还没有日志' : '没有${_filter!.label}级别的日志',
                        key: const Key('logsEmpty'),
                        style: theme.textTheme.bodyMedium,
                      ),
                    )
                  : Scrollbar(
                      controller: _scroll,
                      child: ListView.builder(
                        key: const Key('logsList'),
                        controller: _scroll,
                        padding: const EdgeInsets.all(12),
                        itemCount: visible.length,
                        itemBuilder: (BuildContext context, int index) {
                          final String line = visible[index];
                          return SelectableText(
                            line,
                            style: uiMono(
                              size: 12,
                              height: 1.6,
                              color: _levelColor(theme, logLevelOf(line)),
                            ),
                          );
                        },
                      ),
                    ),
            ),
          ),
        ],
      ),
    );
  }
}

Color _levelColor(ThemeData theme, LogLevel level) {
  switch (level) {
    case LogLevel.error:
      return theme.colorScheme.error;
    case LogLevel.warning:
      return kWarningText;
    case LogLevel.info:
      return theme.colorScheme.onSurfaceVariant;
  }
}

extension on LogLevel {
  String get label {
    switch (this) {
      case LogLevel.info:
        return '信息';
      case LogLevel.warning:
        return '警告';
      case LogLevel.error:
        return '错误';
    }
  }
}
