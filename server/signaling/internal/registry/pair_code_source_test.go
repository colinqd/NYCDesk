package registry

import (
	"context"
	"errors"
	"path/filepath"
	"testing"

	"nycdesk/signaling/internal/identity"
	"nycdesk/signaling/internal/protocol"
)

// 本文件覆盖 rev 19 的硬约束：**服务端不生成任何配对码**。
//
// 这条约束只有一个失败面值得反复钉：无码注册被悄悄放行（服务端替它编一个码）。
// 那种失败在用户侧的表现是"码看着对、就是连不上"，比直接报错难查一个量级。

func TestRegisterWithoutPairCodeIsRejected(t *testing.T) {
	reg, _ := newTestRegistry(t, nil)

	_, regErr := reg.Register(context.Background(), RegisterRequest{
		DeviceID: "dev-no-code",
		PubKey:   []byte{0x01},
	})
	if !errors.Is(regErr, protocol.ErrorPairCodeRequired) {
		t.Fatalf("无码注册应返回 PAIR_CODE_REQUIRED，实际 %v", regErr)
	}

	// 不留半条注册：设备维度与码维度都不能有痕迹。
	if err := reg.Heartbeat(context.Background(), "dev-no-code"); err == nil {
		t.Fatal("被拒的注册不该在设备表里留下记录（心跳居然成功）")
	}
	if _, err := reg.Lookup(context.Background(), LookupRequest{
		Code:       "000000",
		RemoteAddr: "203.0.113.60:9000",
	}); !errors.Is(err, protocol.ErrorPairCodeInvalid) {
		t.Fatalf("被拒的注册不该占用任何码，实际 %v", err)
	}
}

// TestRejectedRegistrationLeavesNoTOFURecord 证明拒绝发生在 bindIdentity 之前。
//
// 为什么单独一条：身份绑定是**磁盘上**的持久副作用。一次从未成功的注册如果留下绑定，
// 用户下次带码注册反而会被 IDENTITY_CHANGED 拒掉，而他什么都没改过。
func TestRejectedRegistrationLeavesNoTOFURecord(t *testing.T) {
	store, err := identity.Open(filepath.Join(t.TempDir(), "device_identities.json"), 0)
	if err != nil {
		t.Fatalf("打开身份存储失败：%v", err)
	}
	reg, _ := newTestRegistry(t, func(options *Options) {
		options.Identity = store
	})

	if _, err := reg.Register(context.Background(), RegisterRequest{
		DeviceID: "dev-tofu",
		PubKey:   []byte{0xAA},
	}); !errors.Is(err, protocol.ErrorPairCodeRequired) {
		t.Fatalf("无码注册应被拒，实际 %v", err)
	}
	if store.Len() != 0 {
		t.Fatalf("被拒的注册不该写入 TOFU 库，实际 entries=%d", store.Len())
	}

	// 带码注册才绑定身份。
	if _, err := reg.Register(context.Background(), RegisterRequest{
		DeviceID: "dev-tofu",
		PubKey:   []byte{0xAA},
		PairCode: "246801",
	}); err != nil {
		t.Fatalf("带码注册应成功：%v", err)
	}
	if store.Len() != 1 {
		t.Fatalf("成功注册应写入 TOFU 库，实际 entries=%d", store.Len())
	}
}
