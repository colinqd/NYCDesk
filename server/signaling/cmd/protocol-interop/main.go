// 三端协议互通的 Go 侧（P1-2 互通用例，团队 2026-11-23 要求）。
//
// 为什么需要它：C++ 与 Go 各自 round-trip 只能证明「自己和自己一致」，
// 证明不了「Go 编的 C++ 能解、C++ 编的 Go 能解」。跨语言互通只有一条真判据：
// **同一份 fixture 走完对方一次 encode/decode 后，回来必须与出发时逐字节相同**（fixpoint）。
//
// 流程（由 tools/test/interop-codec.sh 驱动）：
//  1. `emit <fixtureDir> <aDir>`  —— 读 tests/contract/fixtures/*.json（三端共享样本），
//     反序列化进生成的 Go 结构体，再序列化，写成 `<name>.bin`（2 字节小端 MsgID + JSON 体）。
//     「读进来再写出去」不是多余动作：它把 Go 侧的规范化（omitempty、数字格式）先固化下来，
//     后面比较才有确定的基准。
//  2. C++ 侧读 aDir、解码、重新编码，写 bDir（同一个文件名）。
//  3. `check <aDir> <bDir>` —— 读 bDir 反序列化再序列化，与 aDir 的字节逐字节比较。
//     相等 ⇒ C++ 既**认得出** Go 的编码（步骤 2 没报错），又**写得出** Go 认的编码（步骤 3 解析成功），
//     且字段既没丢也没改序（字节相同）。
//
// 为什么 .bin 里带 MsgID：Go 的 MessageID() 与 C++ 的 DecodeMessage(id, ...) 都以 id 分发，
// 而 JSON 体本身不含 id（信封层单独携带）。不写进去就得在测试里再维护一份「文件名 → id」映射，
// 那就是第二份事实源。
package main

import (
	"encoding/binary"
	"encoding/json"
	"fmt"
	"os"
	"path/filepath"
	"sort"

	"nycdesk/signaling/internal/protocol"
)

// fixture 是「共享样本文件名 → 具体消息类型」的映射。
// 覆盖 tests/contract/fixtures/ 下已入库的 7 份样本；新增样本时两边（Go/C++）都要在这里登记，
// 漏登记的表现是「样本存在但没被互通测试覆盖」——所以下面会断言目录里没有未登记的 .json。
var fixtures = map[string]func() protocol.Message{
	"file_copy_done":       func() protocol.Message { return &protocol.FileCopyDone{} },
	"hello":                func() protocol.Message { return &protocol.Hello{} },
	"input_scan_code_left": func() protocol.Message { return &protocol.Input{} },
	"input_mouse_left":     func() protocol.Message { return &protocol.Input{} },
	"lookup_reply":         func() protocol.Message { return &protocol.SignalingLookupReply{} },
	"ping_reply":           func() protocol.Message { return &protocol.SignalingPingReply{} },
	"register":             func() protocol.Message { return &protocol.SignalingRegister{} },
}

func main() {
	if len(os.Args) < 2 {
		fail("用法: protocol-interop emit <fixtureDir> <outDir> | check <aDir> <bDir>")
	}
	switch os.Args[1] {
	case "emit":
		if len(os.Args) != 4 {
			fail("emit 需要两个目录参数")
		}
		emit(os.Args[2], os.Args[3])
	case "check":
		if len(os.Args) != 4 {
			fail("check 需要两个目录参数")
		}
		check(os.Args[2], os.Args[3])
	default:
		fail("未知子命令: " + os.Args[1])
	}
}

func fail(format string, args ...any) {
	fmt.Fprintf(os.Stderr, "FAIL "+format+"\n", args...)
	os.Exit(1)
}

// emit 把每份 fixture 规范化后写成 .bin。
func emit(fixtureDir, outDir string) {
	if err := os.MkdirAll(outDir, 0o755); err != nil {
		fail("创建输出目录失败: %v", err)
	}
	names := sortedNames()
	for _, name := range names {
		raw, err := os.ReadFile(filepath.Join(fixtureDir, name+".json"))
		if err != nil {
			fail("读 fixture 失败 %s: %v", name, err)
		}
		message := fixtures[name]()
		if err := json.Unmarshal(raw, message); err != nil {
			fail("Go 反序列化 %s 失败: %v", name, err)
		}
		body, err := json.Marshal(message)
		if err != nil {
			fail("Go 序列化 %s 失败: %v", name, err)
		}
		writeBin(filepath.Join(outDir, name+".bin"), message.MessageID(), body)
		fmt.Printf("emit   %-22s id=%-3d %d bytes\n", name, message.MessageID(), len(body))
	}
	// 目录里出现未登记的样本 = 新样本没被互通覆盖，这比「少测一条」更危险（悄无声息），所以直接失败。
	entries, err := os.ReadDir(fixtureDir)
	if err != nil {
		fail("读 fixture 目录失败: %v", err)
	}
	for _, entry := range entries {
		if filepath.Ext(entry.Name()) != ".json" {
			continue
		}
		stem := entry.Name()[:len(entry.Name())-len(".json")]
		if _, ok := fixtures[stem]; !ok {
			fail("fixture %s 未在互通清单登记（新增样本必须同时登记 Go 侧 fixtures 映射）", entry.Name())
		}
	}
}

// check 读 C++ 写出的 .bin，反序列化再序列化，与 Go 侧基准逐字节比较。
func check(aDir, bDir string) {
	names := sortedNames()
	failures := 0
	for _, name := range names {
		beforeID, beforeBody, err := readBin(filepath.Join(aDir, name+".bin"))
		if err != nil {
			fail("读基准失败 %s: %v", name, err)
		}
		afterID, afterBody, err := readBin(filepath.Join(bDir, name+".bin"))
		if err != nil {
			// 缺失 = C++ 没写出来（解码失败），是硬失败。
			fmt.Printf("FAIL   %-22s C++ 未产出（解码失败？）: %v\n", name, err)
			failures++
			continue
		}
		if afterID != beforeID {
			fmt.Printf("FAIL   %-22s MsgID 变了: %d -> %d\n", name, beforeID, afterID)
			failures++
			continue
		}
		message := fixtures[name]()
		if err := json.Unmarshal(afterBody, message); err != nil {
			// C++ 写出的 JSON Go 解不动 = 编码不互通（这是本用例存在的理由）。
			fmt.Printf("FAIL   %-22s Go 解不开 C++ 的输出: %v\n", name, err)
			failures++
			continue
		}
		final, err := json.Marshal(message)
		if err != nil {
			fmt.Printf("FAIL   %-22s Go 再序列化失败: %v\n", name, err)
			failures++
			continue
		}
		if string(final) != string(beforeBody) {
			fmt.Printf("FAIL   %-22s fixpoint 不成立（字段丢失/改名/改序/数字重格式化）\n", name)
			fmt.Printf("        基准: %s\n", beforeBody)
			fmt.Printf("        回来: %s\n", final)
			failures++
			continue
		}
		fmt.Printf("check  %-22s id=%-3d %d bytes  fixpoint OK\n", name, afterID, len(final))
	}
	if failures != 0 {
		fail("互通检查失败 %d 条", failures)
	}
	fmt.Printf("PASS：%d 条消息 Go→C++→Go 逐字节 fixpoint\n", len(names))
}

func sortedNames() []string {
	names := make([]string, 0, len(fixtures))
	for name := range fixtures {
		names = append(names, name)
	}
	sort.Strings(names)
	return names
}

// writeBin 写 `<msgid:2 LE><body>`：信封只带 id，不带长度（长度由文件系统给）。
func writeBin(path string, id protocol.MsgID, body []byte) {
	buffer := make([]byte, 2+len(body))
	binary.LittleEndian.PutUint16(buffer[:2], uint16(id))
	copy(buffer[2:], body)
	if err := os.WriteFile(path, buffer, 0o644); err != nil {
		fail("写 %s 失败: %v", path, err)
	}
}

func readBin(path string) (protocol.MsgID, []byte, error) {
	buffer, err := os.ReadFile(path)
	if err != nil {
		return 0, nil, err
	}
	if len(buffer) < 2 {
		return 0, nil, fmt.Errorf("文件不足 2 字节，读不出 MsgID")
	}
	return protocol.MsgID(binary.LittleEndian.Uint16(buffer[:2])), buffer[2:], nil
}
