package main

import (
	"os"
	"path/filepath"
	"strings"
	"testing"
)

// fixtures 映射必须与 tests/contract/fixtures/*.json 一一对应。
//
// 漏登记会让 emit 在目录扫描阶段直接失败（tools/test/interop-codec.sh 第 1 步必红），
// 而多登记一个目录里不存在的样本会让 check 读不到基准文件。两边都钉住，
// 新增 fixture 时才会被迫同步 Go 侧映射。
func TestFixturesCoverContractFixtures(t *testing.T) {
	dir := filepath.Join("..", "..", "..", "..", "tests", "contract", "fixtures")
	entries, err := os.ReadDir(dir)
	if err != nil {
		t.Fatalf("读 fixture 目录失败: %v", err)
	}
	onDisk := make(map[string]bool)
	for _, entry := range entries {
		if entry.IsDir() || filepath.Ext(entry.Name()) != ".json" {
			continue
		}
		stem := strings.TrimSuffix(entry.Name(), ".json")
		onDisk[stem] = true
		if _, ok := fixtures[stem]; !ok {
			t.Errorf("fixture %s 未在 fixtures 映射登记", entry.Name())
		}
	}
	if len(onDisk) == 0 {
		t.Fatal("fixture 目录里没有 .json 样本（路径算错了？）")
	}
	for name := range fixtures {
		if !onDisk[name] {
			t.Errorf("fixtures 映射登记了 %q，但目录里没有 %s.json", name, name)
		}
	}
}
