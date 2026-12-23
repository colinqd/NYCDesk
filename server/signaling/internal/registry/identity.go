package registry

// 持久 TOFU 的接线（NYCD-31）：注册时把 device_id 的公钥交给 identity.Store 判定。
//
// 为什么放在 register 而不是 connect：register 是设备**声明自己是谁**的唯一入口。
// connect 侧原来那条"与已注册值逐字节比对"只能覆盖一条连接内的自洽（记录 9 秒就过期），
// 换句话说它证明的是"这次连接上下半段说的是同一把钥匙"，而不是"这台设备一直是这台设备"。
// 真正的跨会话判定只能在 register，且必须在**覆盖内存记录之前**。

import (
	"bytes"
	"errors"

	"nycdesk/signaling/internal/identity"
	"nycdesk/signaling/internal/protocol"
)

// nonIdentityPubKeys 是被明确声明为「不是身份」的占位值。
//
// 为什么放行而不是绑定：register.pub_key 在 schema rev 8 里是必填，身份模块不可用的 host
// 只能写一个标记串（native/host/main.cpp）。把标记绑成信任记录，等于给这台设备钉死一个
// 假身份 —— 它下次真实身份就绪时必须先让运维 reset 才能注册，这是"降级导致的拒绝"，
// 比没有绑定更糟。放行不等于放水：这个值永远拿不到 connect 的比对机会（host 从不 connect，
// 主控端在身份不可用时根本不 register 自己）。
var nonIdentityPubKeys = [][]byte{
	[]byte("nycdesk-dev"),
}

// bindIdentity 对声明了公钥的注册做持久身份判定，返回 nil 表示放行。
//
// 之所以在**大锁之外**调用：它要做文件 IO，而 r.mu 的纪律是"锁内只做纯内存操作"。
// 调用顺序由 Register 的 registerMu 保证：先做内存预检（设备表满 / 码被占），
// 预检通过才落盘，最后再取大锁提交。被拒的注册不能留下磁盘上的身份绑定（S-02）。
func (r *registry) bindIdentity(deviceID string, pubKey []byte) error {
	if len(pubKey) == 0 {
		return nil // 兼容：不带公钥的老客户端不绑定、不校验
	}
	for _, placeholder := range nonIdentityPubKeys {
		if bytes.Equal(pubKey, placeholder) {
			r.logf("event=identity_skipped device=%s reason=placeholder", deviceID)
			return nil
		}
	}
	if r.opts.Identity == nil {
		return nil
	}

	outcome, err := r.opts.Identity.CheckAndBind(deviceID, pubKey, r.opts.Now())
	if err != nil {
		// 身份存储不可用（满 / IO 坏）时**拒绝注册**：静默放行等于在安全组件故障期间
		// 把所有设备降级成"没有身份"，而攻击者恰好可以制造故障。
		if errors.Is(err, identity.ErrStoreFull) {
			return newError(protocol.ErrorInternal, "身份存储已满，拒绝新绑定（device=%s）：%v", deviceID, err)
		}
		return newError(protocol.ErrorInternal, "身份存储不可用（device=%s）：%v", deviceID, err)
	}

	switch outcome {
	case identity.OutcomeBound:
		r.logf("event=identity_bound device=%s fingerprint=%s", deviceID, identity.Fingerprint(pubKey))
	case identity.OutcomeChanged:
		r.logf("event=identity_rejected device=%s reason=identity_changed fingerprint=%s",
			deviceID, identity.Fingerprint(pubKey))
		// 文案里保留 IDENTITY_CHANGED 标记：错误码已经是它，但日志/老客户端的 grep 都习惯
		// 找这个词（NYCD-29 的 host/client 侧就是这么判的）。
		return newError(protocol.ErrorIdentityChanged,
			"设备 %s 的公钥与首次信任记录不一致（IDENTITY_CHANGED：设备身份已变更）。"+
				"服务端不会自动重置：确认这台设备换过密钥后，由运维执行 `signtool identity reset %s` 再重新配对",
			deviceID, deviceID)
	}
	return nil
}

// logf 身份事件日志出口；未注入时是 no-op（单测与内存用例不关心日志）。
func (r *registry) logf(format string, args ...any) {
	if r.opts.Logf != nil {
		r.opts.Logf(format, args...)
	}
}
