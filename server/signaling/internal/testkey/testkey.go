// Package testkey 生成测试用的 P-256 私钥。
//
// 为什么单独成一个叶子包：pinmanifest、manifesttrust、upgradetest 三处测试都要
// 「每次调用一把新的 P-256 私钥」，各写一份 ecdsa.GenerateKey + Fatalf 的后果是
// 三份逐行相同的夹具（dup 门禁每次都点名这三处）。不能塞进 upgradetest —— 它 import
// pinmanifest，pinmanifest 自己的测试 import 回去就是 import cycle；本包不依赖任何
// 业务包，三方都能引。
package testkey

import (
	"crypto/ecdsa"
	"crypto/elliptic"
	"crypto/rand"
	"testing"
)

// Key 生成一把只活在本进程内存里的测试私钥（不落盘、不入库、不进日志）。
func Key(t *testing.T) *ecdsa.PrivateKey {
	t.Helper()
	key, err := ecdsa.GenerateKey(elliptic.P256(), rand.Reader)
	if err != nil {
		t.Fatalf("生成测试私钥失败：%v", err)
	}
	return key
}
