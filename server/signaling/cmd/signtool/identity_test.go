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

	"nycdesk/signaling/internal/secure"
	"nycdesk/signaling/internal/wire"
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

// TestTLSFailureExitCodesPutBothSecurityRejectionsInOneBucket 钉住退出码分类：
// pin 不符与链不完整都是「被安全策略拒」= 3，但 code= 各自保留（脚本据此区分处置动作）。
//
// 为什么值得一条断言：按退出码分支的脚本，只要其中一类落到 exitTransport(1)，
// 就会把它当网络故障重试到超时——用户看到的是"连不上/请重试"，而真因是服务端 cert.pem
// 少配了中间证书。这类错误必须在**退出码**上就能和网络故障分开。
func TestTLSFailureExitCodesPutBothSecurityRejectionsInOneBucket(t *testing.T) {
	cases := []struct {
		name   string
		err    error
		wanted string
	}{
		{"pin-mismatch", secure.ErrPinMismatch, wire.FailurePinMismatch},
		{"chain-incomplete", secure.ErrChainIncomplete, wire.FailureChainIncomplete},
	}
	for _, testCase := range cases {
		failure := wire.StatusFromTLSError(testCase.err)
		if failure.Code != testCase.wanted {
			t.Fatalf("%s 的分类码 = %q，期望 %q", testCase.name, failure.Code, testCase.wanted)
		}
		if !isTLSRejection(failure.Code) {
			t.Fatalf("%s（%s）必须算「被安全策略拒」", testCase.name, failure.Code)
		}
	}
	// code= 必须不同：运维看到 TLS_CHAIN_INCOMPLETE 该去补服务端的链，
	// 看到 TLS_PIN_MISMATCH 该去换客户端的 pin，两件事不能混成一个字符串。
	if wire.FailurePinMismatch == wire.FailureChainIncomplete {
		t.Fatal("两个分类码不能是同一个字符串")
	}
	// 反证：普通的握手/连接失败不能被算进这一档（否则网络故障会失去"可重试"的语义）。
	for _, code := range []string{wire.FailureHandshake, wire.FailureVersionRejected, ""} {
		if isTLSRejection(code) {
			t.Fatalf("%q 不应算「被安全策略拒」", code)
		}
	}
}
