package e2e

import (
	"strings"
	"testing"

	"nycdesk/signaling/internal/protocol"
	"nycdesk/signaling/test/harness"
)

// 本文件在真子进程上验收 rev 19 的硬约束：**服务端不生成、也不下发配对码**。
//
// 为什么必须走子进程：这条约束的另一半（"没有开关能让它重新发码"）只有用真实 argv
// 起一次才算数。进程内直接构造 Options 证明不了"没有任何 flag 能回到老行为"。

const wantPresetOnlyLogLine = "pair_code_source=preset (server does not generate codes)"

// TestRealProcessRejectsRegistrationWithoutCode 覆盖无码注册被拒、带码注册成功、码可重复查询。
func TestRealProcessRejectsRegistrationWithoutCode(t *testing.T) {
	server := startRealServer(t)
	if !strings.Contains(serverLog(t, server), wantPresetOnlyLogLine) {
		t.Fatalf("启动日志必须说明服务端不再生成码，实际：\n%s", serverLog(t, server))
	}

	// 无码注册：必须是明确的 PAIR_CODE_REQUIRED，而不是一个"服务器编的"码。
	client := harness.Dial(t, server.addr)
	bare := harness.RegisterRequest("e2e-bare-host")
	bare.PairCode = ""
	client.Send(protocol.MsgSignalingRegister, bare)
	rejected := harness.Decode[protocol.SignalingError](t, client.Recv())
	if rejected.Code != string(protocol.ErrorPairCodeRequired) {
		t.Fatalf("无码注册应返回 PAIR_CODE_REQUIRED，实际 %q", rejected.Code)
	}

	// 带自设码：成功，且回执里没有码（服务端不下发）。
	request := harness.RegisterRequest("e2e-preset-host")
	client.Send(protocol.MsgSignalingRegister, request)
	envelope := client.Recv()
	if envelope.ID != protocol.MsgSignalingRegisterReply {
		t.Fatalf("带码注册应成功（期望 register_reply），实际 id=%d", envelope.ID)
	}
	if _, leaked := harness.AssertWireKeys(t, envelope, &protocol.SignalingRegisterReply{})["pair_code"]; leaked {
		t.Fatal("register_reply 不得携带 pair_code")
	}

	// 自设码可重复查询：两次都必须成功（一次性语义已随随机码一起删除）。
	viewer := harness.Dial(t, server.addr)
	for attempt := 0; attempt < 2; attempt++ {
		viewer.Send(protocol.MsgSignalingLookup, protocol.SignalingLookup{Code: request.PairCode})
		lookup := viewer.Recv()
		if lookup.ID != protocol.MsgSignalingLookupReply {
			t.Fatalf("第 %d 次查询自设码应成功，实际 id=%d", attempt+1, lookup.ID)
		}
		found := harness.Decode[protocol.SignalingLookupReply](t, lookup)
		if found.Device.DeviceID != "e2e-preset-host" {
			t.Fatalf("查到的设备不对：%q", found.Device.DeviceID)
		}
	}
}

// TestRealProcessStillAcceptsPresetCodeAfterRestart 证明码不是内存里的一次性产物。
//
// 为什么单独起一条：主机重启（换一次进程）之后码仍然有效，才是"用户设一次一直用"。
// 这条同时钉住"码不写进任何服务端状态文件"这个隐含前提 —— 它活在宿主自己那边。
func TestRealProcessStillAcceptsPresetCodeAfterRestart(t *testing.T) {
	const code = "864209"
	first := startRealServer(t)
	client := harness.Dial(t, first.addr)
	request := harness.RegisterRequest("e2e-restart-host")
	request.PairCode = code
	client.Send(protocol.MsgSignalingRegister, request)
	harness.Decode[protocol.SignalingRegisterReply](t, client.Recv())

	// 新的服务端进程（新的内存表、新的端口），宿主重新注册自己的码。
	second := startRealServer(t)
	reconnect := harness.Dial(t, second.addr)
	reconnect.Send(protocol.MsgSignalingRegister, request)
	if envelope := reconnect.Recv(); envelope.ID != protocol.MsgSignalingRegisterReply {
		t.Fatalf("重启后重连应成功（期望 register_reply），实际 id=%d", envelope.ID)
	}

	viewer := harness.Dial(t, second.addr)
	viewer.Send(protocol.MsgSignalingLookup, protocol.SignalingLookup{Code: code})
	if envelope := viewer.Recv(); envelope.ID != protocol.MsgSignalingLookupReply {
		t.Fatalf("重启后自设码应仍可查，实际 id=%d", envelope.ID)
	}
}
