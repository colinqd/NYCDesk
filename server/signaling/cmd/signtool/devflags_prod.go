//go:build !dev

// 生产构建：开发信任值与额外验签公钥这两条路径**不存在**。
//
// 空实现而不是"注册了但运行期拒绝"是刻意的：注册一个 `--dev-trust` 再在运行期判断
// 环境变量/日期/构建号，留下的是"忘了关就开"的开关；不注册则连试都试不到
// （`flag` 会对未知开关直接报错退出）。开发构建用 `-tags dev`（见 devflags_dev.go）。
package main

import "flag"

func registerDevManifestFlags(_ *flag.FlagSet, _ *manifestFlags) {}

func devTrustDocument() []byte { return nil }
