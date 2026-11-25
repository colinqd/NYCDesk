package app

import (
	"fmt"
	"io"
	"log"
	"strings"
	"sync/atomic"
)

// Logger 是 app 内部使用的日志出口。
//
// 用接口而不是直接 *log.Logger：Run 要按 --log-level 过滤，单测要注入 bytes.Buffer，
// 而 *log.Logger 天然满足 Printf，所以既有调用点（含测试）不需要改。
type Logger interface {
	Printf(format string, args ...any)
}

// 日志级别。数字越小越啰嗦：debug < info < warn < error。
const (
	levelDebug = iota
	levelInfo
	levelWarn
	levelError
)

// parseLogLevel 只接受显式值；未知级别**拒绝启动**。
//
// 静默回落到 info 会让「我明明设了 error，怎么还在刷注册日志」变成排查黑洞，
// 与 --tls-min/--transport 的处理保持一致：参数错就是参数错。
func parseLogLevel(name string) (int, error) {
	switch strings.ToLower(strings.TrimSpace(name)) {
	case "", "info":
		return levelInfo, nil
	case "debug":
		return levelDebug, nil
	case "warn", "warning":
		return levelWarn, nil
	case "error":
		return levelError, nil
	default:
		return 0, fmt.Errorf("app: 未知日志级别 %q（只支持 debug/info/warn/error）", name)
	}
}

// leveledLogger 把 log.Logger 包一层级别闸门。
//
// Printf 视为 info（既有输出行的语义不变）；warn/error 走各自的入口。
type leveledLogger struct {
	base  *log.Logger
	level int32
}

func newLeveledLogger(base *log.Logger, level int) *leveledLogger {
	if base == nil {
		base = log.New(io.Discard, "", 0)
	}
	return &leveledLogger{base: base, level: int32(level)}
}

func (l *leveledLogger) enabled(level int) bool {
	return level >= int(atomic.LoadInt32(&l.level))
}

func (l *leveledLogger) Printf(format string, args ...any) { l.Infof(format, args...) }

func (l *leveledLogger) Debugf(format string, args ...any) {
	if l.enabled(levelDebug) {
		l.base.Printf("[debug] "+format, args...)
	}
}

func (l *leveledLogger) Infof(format string, args ...any) {
	if l.enabled(levelInfo) {
		l.base.Printf(format, args...)
	}
}

func (l *leveledLogger) Warnf(format string, args ...any) {
	if l.enabled(levelWarn) {
		l.base.Printf("[warn] "+format, args...)
	}
}

func (l *leveledLogger) Errorf(format string, args ...any) {
	if l.enabled(levelError) {
		l.base.Printf("[error] "+format, args...)
	}
}

// 下面的 helper 让 Serve 既能接受 *log.Logger（测试），又能利用级别过滤（Run）：
// 支持级别的实现走对应入口，其余实现保持 Printf，绝不会因为类型不匹配而丢日志。

type debugLogger interface{ Debugf(string, ...any) }
type warnLogger interface{ Warnf(string, ...any) }
type errorLogger interface{ Errorf(string, ...any) }

func debugf(logger Logger, format string, args ...any) {
	if l, ok := logger.(debugLogger); ok {
		l.Debugf(format, args...)
		return
	}
	logger.Printf(format, args...)
}

func warnf(logger Logger, format string, args ...any) {
	if l, ok := logger.(warnLogger); ok {
		l.Warnf(format, args...)
		return
	}
	logger.Printf(format, args...)
}

func errorf(logger Logger, format string, args ...any) {
	if l, ok := logger.(errorLogger); ok {
		l.Errorf(format, args...)
		return
	}
	logger.Printf(format, args...)
}
