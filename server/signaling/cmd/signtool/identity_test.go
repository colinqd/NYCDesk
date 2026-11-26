package main

// identity 子命令的参数拆分（运维命令行形态）必须两种顺序都对：
// `identity reset dev-a -store X` 与 `identity reset -store X dev-a`。
//
// 为什么值得单独测：Go 的 flag 包遇到第一个位置参数就停止解析，先写 device_id 的习惯
// 写法会让 -store 静默失效 —— 命令照样"成功"，但操作的是默认路径里的另一个文件。
// 这种错误在运维手里等于删错了信任记录，必须先红后绿钉住。

import (
	"reflect"
	"testing"
)

func TestSplitIdentityArgsKeepsStoreAfterPositional(t *testing.T) {
	flagArgs, positional := splitIdentityArgs([]string{"dev-a", "-store", "C:/tmp/ids.json"})
	if !reflect.DeepEqual(positional, []string{"dev-a"}) {
		t.Fatalf("位置参数 = %v，期望 [dev-a]", positional)
	}
	if !reflect.DeepEqual(flagArgs, []string{"-store", "C:/tmp/ids.json"}) {
		t.Fatalf("flag 参数 = %v，期望 [-store C:/tmp/ids.json]", flagArgs)
	}
}

func TestSplitIdentityArgsKeepsStoreBeforePositional(t *testing.T) {
	flagArgs, positional := splitIdentityArgs([]string{"-store", "C:/tmp/ids.json", "-all"})
	if !reflect.DeepEqual(positional, []string(nil)) && len(positional) != 0 {
		t.Fatalf("位置参数 = %v，期望空", positional)
	}
	if !reflect.DeepEqual(flagArgs, []string{"-store", "C:/tmp/ids.json", "-all"}) {
		t.Fatalf("flag 参数 = %v", flagArgs)
	}
}

func TestSplitIdentityArgsHandlesEqualsForm(t *testing.T) {
	flagArgs, positional := splitIdentityArgs([]string{"-store=C:/tmp/ids.json", "dev-a"})
	if len(positional) != 1 || positional[0] != "dev-a" {
		t.Fatalf("位置参数 = %v", positional)
	}
	if len(flagArgs) != 1 || flagArgs[0] != "-store=C:/tmp/ids.json" {
		t.Fatalf("flag 参数 = %v", flagArgs)
	}
}
