// 日志面板：只读、最近 N 行、可复制、可打开目录。
//
// 为什么只读而不是"日志控制台"：用户来这里是**取证**，不是操作。任何筛选/搜索框
// 都会让"我看到的这 500 行是不是全部"变成一个需要解释的问题。
// 需要更细的检索就打开目录用编辑器——所以那两个按钮就是这里的全部交互。

import 'package:flutter/material.dart';
import 'package:flutter/services.dart';

import 'log_buffer.dart';

class LogsPage extends StatefulWidget {
  const LogsPage({super.key, this.buffer, this.directory});

  /// null = 用进程级缓冲（`main()` 装好的那个）。
  final LogBuffer? buffer;

  /// 打开日志目录用的路径；null = 从缓冲推导。
  final String? directory;

  @override
  State<LogsPage> createState() => _LogsPageState();
}

class _LogsPageState extends State<LogsPage> {
  final ScrollController _scroll = ScrollController();
  String? _openError;
  int _lastCount = -1;

  LogBuffer get _buffer => widget.buffer ?? appLog;

  @override
  void initState() {
    super.initState();
    _buffer.addListener(_onChanged);
    WidgetsBinding.instance.addPostFrameCallback((_) => _scrollToEnd());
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
    final int count = _buffer.lines.length;
    if (count == _lastCount) {
      return;
    }
    _lastCount = count;
    _scroll.jumpTo(_scroll.position.maxScrollExtent);
  }

  Future<void> _copy() async {
    await Clipboard.setData(ClipboardData(text: _buffer.text));
    if (!mounted) {
      return;
    }
    ScaffoldMessenger.maybeOf(context)?.showSnackBar(
      SnackBar(content: Text('已复制 ${_buffer.lines.length} 行')),
    );
  }

  Future<void> _openDirectory() async {
    final String? directory = widget.directory ?? _buffer.directory;
    if (directory == null) {
      setState(() => _openError = '没有配置日志目录（本次运行只保留在内存里）');
      return;
    }
    final String? error = await openLogDirectory(directory);
    if (mounted) {
      setState(() => _openError = error);
    }
  }

  @override
  Widget build(BuildContext context) {
    final ThemeData theme = Theme.of(context);
    final List<String> lines = _buffer.lines;
    return Padding(
      key: const Key('logsPage'),
      padding: const EdgeInsets.all(24),
      child: Column(
        crossAxisAlignment: CrossAxisAlignment.stretch,
        children: <Widget>[
          Row(
            children: <Widget>[
              Expanded(
                child: Column(
                  crossAxisAlignment: CrossAxisAlignment.start,
                  children: <Widget>[
                    Text('日志', style: theme.textTheme.headlineSmall),
                    const SizedBox(height: 4),
                    Text(
                      '最近 ${lines.length} 行（上限 ${_buffer.capacity}）'
                      '${_buffer.appendFailed ? ' · 写入日志文件失败，仅内存可见' : ''}',
                      key: const Key('logsCount'),
                      style: theme.textTheme.bodySmall,
                    ),
                  ],
                ),
              ),
              OutlinedButton.icon(
                key: const Key('logsCopyButton'),
                onPressed: lines.isEmpty ? null : _copy,
                icon: const Icon(Icons.copy_all_outlined),
                label: const Text('复制'),
              ),
              const SizedBox(width: 8),
              OutlinedButton.icon(
                key: const Key('logsOpenDirButton'),
                onPressed: _openDirectory,
                icon: const Icon(Icons.folder_open_outlined),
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
          const SizedBox(height: 12),
          Expanded(
            child: Container(
              decoration: BoxDecoration(
                color: theme.colorScheme.surfaceContainerHighest,
                borderRadius: BorderRadius.circular(8),
              ),
              child: lines.isEmpty
                  ? Center(
                      child: Text('还没有日志', style: theme.textTheme.bodyMedium),
                    )
                  : Scrollbar(
                      controller: _scroll,
                      child: ListView.builder(
                        key: const Key('logsList'),
                        controller: _scroll,
                        padding: const EdgeInsets.all(12),
                        itemCount: lines.length,
                        itemBuilder: (BuildContext context, int index) {
                          return SelectableText(
                            lines[index],
                            style: TextStyle(
                              fontFamily: 'monospace',
                              fontSize: 12,
                              color: theme.colorScheme.onSurfaceVariant,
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
