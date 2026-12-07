package com.nycdesk.app.net

import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue

/**
 * 直连用例的共享夹具（NYCD-163）。
 *
 * 为什么抽出来：`DirectLinkTest` 用假工厂、`DirectLinkRealTlsTest` 用真 TLS 服务端，
 * 但两边的「pin 变了该怎样」是同一条断言。各写一份的结果是两份夹具迟早各说各话
 * （2026-11-26 那条硬教训），而且每份都推高 dup 门禁的重复 token。
 */
internal class MemoryPinStorage(var text: String? = null) : DirectPinStore.PinStorage {
    override fun read(): String? = text
    override fun write(text: String) { this.text = text }
}

/**
 * 「这个地址的记录是 [stored]，对端现在出示的是别的 → 必须拒绝，且一次会话都没建」。
 *
 * 三条一起判：用户看到的话对不对、会话有没有被建、记录有没有被悄悄覆盖。
 * 最后一条是这条用例的重点 —— 覆盖掉记录就等于把 TOFU 重置成了「下次再信任一次」。
 */
internal fun assertPinChangeRefused(
    outcome: DirectLink.Outcome,
    store: DirectPinStore,
    target: DirectAddress.Target,
    stored: String,
    sessionCalls: Int,
    signalingCalls: Int,
) {
    val refused = outcome as DirectLink.Outcome.Refused
    assertTrue(refused.message, refused.message.contains("变了"))
    assertTrue(refused.message, refused.message.contains("已拒绝"))
    assertEquals("拒绝必须发生在建会话之前", 0, sessionCalls)
    assertEquals("旧记录不许被覆盖", stored, store.pinFor(target.key))
    assertEquals("直连不许碰信令", 0, signalingCalls)
}
