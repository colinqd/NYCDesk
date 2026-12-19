// 日志页（规格 §4.5）：整页日志、等宽、按级别过滤、可导出、可打开目录。
//
// 与旧版的分工变化：旧版刻意"只读、不筛选"，理由是"任何筛选都会让'我看到的是不是全部'
// 变成需要解释的问题"。改成整页之后这条理由不成立了——整页本来就是"全部"，筛选是**视图**
// 不是裁剪：行数徽标一直写着总数，筛掉的行一眼可见（"最近 128 行 · 显示 12 行"）。
// 用户排障时真正想要的是"只看错误"，让他逐行翻 128 行才是更贵的成本。
//
// 为什么只按级别过滤、不做搜索：搜索要处理"匹配高亮/上一个下一个/大小写"，那是一个输入框
// 配三个按钮的活；而级别是日志本来就有的维度，按它筛不需要用户学任何新东西。
//
// 「清空」按钮清的是**这一页**（内存缓冲），磁盘上的 `desktop-ui.log` 与宿主日志一行不动：
// 页面上的操作不该悄悄删掉用户报问题时唯一的证据，删文件是另一个动作、要另一个入口
// 与确认（目前没有做，也不在这条路径上顺手扩权）。
//
// 过滤**只影响显示与导出**：`LogBuffer` 无论选哪一档都收全部行、落全部盘。这条不能反：
// 把过滤做进采集层，症状是"用户复现完才切到错误，前面那几条已经没了"——他为了找回
// 证据只能再复现一次，而那一次未必复现得出来。页面上的小字与 `docs/desktop-settings.md`
// §5 都把这条写成用户能读到的话。
// 上次选的档位落进桌面设置（`logs_filter`）：重启后接着看，不用每次重新点。

import 'dart:async';
import 'dart:io';

import 'package:flutter/foundation.dart';
import 'package:flutter/material.dart';
import 'package:flutter/services.dart';

import '../theme/components.dart';
import '../theme/desktop_theme.dart';
import 'desktop_settings.dart';
import 'log_buffer.dart';

/// 截图用的编译期步骤（`--dart-define=NYCDESK_LOGS_STEP=clear`）。
///
/// 与 `main.dart` 的 `NYCDESK_INITIAL_TAB` 同一约定：值在发布包里恒为空的常量，
/// 行为与没有这段代码时完全一致，也改不了已发布二进制。之所以需要它：验收要在真实
/// 窗口里截「清空前 / 清空后」两张图，而点那颗按钮意味着往用户桌面投递输入
/// （2026-11-30 事故之后一律禁止）。
const String kLogsStepDefine = String.fromEnvironment('NYCDESK_LOGS_STEP');

/// `clear` → 启动后走一次「清空」；认不出的写法返回 false（不做任何事）。
bool logsClearFromStep(String step) => step.trim() == 'clear';

class LogsPage extends StatefulWidget {
  const LogsPage({
    super.key,
    this.buffer,
    this.directory,
    this.hostLogDirectory,
    this.settingsStore,
  });

  /// null = 用进程级缓冲（`main()` 装好的那个）。
  final LogBuffer? buffer;

  /// 打开/导出日志用的目录；null = 从缓冲推导。
  final String? directory;

  /// 宿主日志目录（`%LOCALAPPDATA%\NYCDesk`）：打开页面时从这里补读宿主的历史。
  ///
  /// null = 不补读（widget 测试的默认值）。刻意不在这里读 `Platform.environment`：
  /// 页面拿的是 `main()` 算好的路径，测试也能注入临时目录，不会翻到开发机真实的日志。
  final String? hostLogDirectory;

  /// 桌面设置：记住上次选的级别过滤（`logs_filter`）。null = 不读也不写（测试默认）。
  final SettingsStore? settingsStore;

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
    // 上次选的是「错误」，这次打开就还是「错误」：用户重开程序是为了接着查，
    // 不是为了重新点一遍分段控件。
    _filter = widget.settingsStore?.current?.logsFilter;
    _buffer.addListener(_onChanged);
    // 打开就有历史：缓冲只收本进程启动之后的行，不补读的话用户看到的是
    // 「我什么都没做，日志是空的」——而这正是他打开这一页时唯一的疑问。
    unawaited(_loadHistory());
    WidgetsBinding.instance.addPostFrameCallback((_) {
      _scrollToEnd();
      // 截图夹具：走的是**同一颗**按钮的处理函数（[LogsPageState._clear]），
      // 不是另写一条"看起来像清空"的路径。
      if (kDebugMode && logsClearFromStep(kLogsStepDefine)) {
        _clear();
      }
    });
  }

  Future<void> _loadHistory() async {
    try {
      await _buffer.preloadHistory(hostLogDirectory: widget.hostLogDirectory);
    } on Object {
      // 读不到历史不该让页面报错：本次运行的行照旧在，面板不退化成一片错误文案。
    }
  }

  /// 上一次写盘，串行化用（见 [_rememberFilter]）。
  Future<void> _saveChain = Future<void>.value();

  /// 把这一档写进桌面设置；写不进去只影响"下次还记得"，不把页面变成错误页。
  ///
  /// 读一次 `current` 再改一个字段（而不是另存一份整设置）：这份文件同时装着画质、
  /// 端口与上次停留的页，拿默认值整份覆盖会把用户别的设置一起冲掉。
  ///
  /// 串行化是必须的：两次快速切换各自 read-modify-write，若落盘顺序反过来，文件里留下的
  /// 会是先点的那一档，而界面显示的是后点的那一档——重启后"明明刚才选的不是这个"。
  void _rememberFilter(LogLevel? level) {
    final SettingsStore? store = widget.settingsStore;
    if (store == null) {
      return;
    }
    _saveChain = _saveChain.then((_) async {
      try {
        final DesktopSettings current = store.current ?? await store.load();
        await store.save(current.withLogsFilter(level));
      } on Object {
        // 设置目录只读、磁盘满……都在这里：过滤在本次运行里照常生效。
      }
    });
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

  /// 清空这一页：内存缓冲清掉，磁盘文件不动（[LogBuffer.clear] 的契约就是这句）。
  ///
  /// 不走二次确认对话框，但把「磁盘没动」写在清空之后的说明行里 —— 用户点了之后
  /// 最想知道的是「证据还在不在」，答案必须当场可见，而不是去文档里找。
  void _clear() {
    _buffer.clear();
    if (!mounted) {
      return;
    }
    setState(() {
      _openError = null;
      _lastCount = -1;
      _message = '已清空这一页；磁盘上的 desktop-ui.log 与宿主日志未动（重开页面会补读回来）。';
    });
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
            // 清空的是**这一页看到的**那份缓冲；磁盘上的 desktop-ui.log 与宿主日志
            // 一行都不动（用户 2026-12-19：页面上找不到清除入口）。
            //
            // 为什么不做二次确认：它只清内存，磁盘里还有同一批行，误点的代价是
            // 「重新打开页面就补读回来」，不是丢证据；反过来对排障的人来说，
            // 每次清屏都要点两下才是真的碍事。
            trailing: IconButton(
              key: const Key('logsClearButton'),
              tooltip: '清空这一页（磁盘上的日志文件不动）',
              icon: const Icon(Icons.delete_sweep_outlined, size: 18),
              onPressed: all.isEmpty ? null : _clear,
            ),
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
                    _rememberFilter(level);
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
          // 语义写在页面上而不是只写在文档里：用户看到「只剩 1 行」时，必须能当场确认
          // 采集没有被他这一步关掉——否则他会以为证据丢了，转头去重跑一次的代价更高。
          Padding(
            padding: const EdgeInsets.only(top: 8),
            child: Text(
              '过滤只影响这一页显示的行与「复制 / 导出」的内容；日志缓冲与 desktop-ui.log 始终记录全部行。'
              '「清空」只清这一页，磁盘上的 desktop-ui.log 与宿主日志都不动。',
              key: const Key('logsFilterNote'),
              style: theme.textTheme.bodySmall?.copyWith(
                color: theme.colorScheme.onSurfaceVariant,
              ),
            ),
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
