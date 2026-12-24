package protocol

import (
	"encoding/json"
	"testing"
)

// schema_rev 35：required 只要求键存在；allow_empty 的列表允许空表。
func TestValidateRequiredEmptyLists(t *testing.T) {
	if err := (&FileCopyDone{CopyID: "c-1", Ok: true, Failures: []FileOpFailure{}}).Validate(); err != nil {
		t.Fatalf("file_copy_done failures=[] 应合法：%v", err)
	}
	if err := (&Clipboard{Seq: 1, Formats: []ClipboardFormat{}}).Validate(); err != nil {
		t.Fatalf("clipboard formats=[] 应合法：%v", err)
	}
	// 未标 allow_empty 的 required 列表仍拒空表（sources 至少 1 条）。
	start := &FileCopyStart{CopyID: "c-1", DestDir: "d", Recursive: true, Conflict: FileConflictPolicyFail}
	if err := start.Validate(); err == nil {
		t.Fatal("file_copy_start sources=[] 仍应被拒")
	}
}

// file_move.mode 在请求里可省略（schema_rev 35），零值不判非法。
func TestValidateFileMoveModeOptional(t *testing.T) {
	if err := (&FileMove{From: "a", To: "b"}).Validate(); err != nil {
		t.Fatalf("file_move 省略 mode 应合法：%v", err)
	}
	if err := (&FileMove{From: "a", To: "b", Mode: FileMoveModeCopyDelete}).Validate(); err != nil {
		t.Fatalf("file_move 合法 mode 应通过：%v", err)
	}
}

// S-13：lookup_reply.device 是 required 结构体，缺键（回落成零值 DeviceInfo）必须被 Validate 拒。
func TestValidateRequiredStructField(t *testing.T) {
	var missing SignalingLookupReply
	if err := json.Unmarshal([]byte(`{"candidates":[]}`), &missing); err != nil {
		t.Fatalf("缺 device 的 JSON 应能解成零值结构体：%v", err)
	}
	if err := missing.Validate(); err == nil {
		t.Fatal("lookup_reply 缺 device 必须被 Validate 拒")
	}
	valid := SignalingLookupReply{Device: DeviceInfo{DeviceID: "dev-1"}}
	if err := valid.Validate(); err != nil {
		t.Fatalf("带合法 device 的 lookup_reply 应通过：%v", err)
	}
	empty := SignalingLookupReply{Device: DeviceInfo{}}
	if err := empty.Validate(); err == nil {
		t.Fatal("device 为空结构体（缺 device_id）必须被拒")
	}
}
