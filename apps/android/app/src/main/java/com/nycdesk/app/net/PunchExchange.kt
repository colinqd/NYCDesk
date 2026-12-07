package com.nycdesk.app.net

import com.nycdesk.app.protocol.PunchEndpoint
import com.nycdesk.app.protocol.Reply

/**
 * 打洞端点交换（`punch_offer` 113 / `punch_reply` 114，schema_rev 23）。
 *
 * 为什么要在打洞**之前**单独走一趟信令：服务器只撮合、不解包 UDP，所以两端必须先互相告诉
 * 对方"我从公网看是哪个 ip:port"。本端的那一半只有 STUN 探测之后才知道 —— 这正是本类
 * 的输入必须是 [PunchEndpoint]（而不是"猜一个"）的原因。
 *
 * 时序（三端同一条）：
 *   1. 本端把自己的 endpoint 作为 `punch_offer` 发出去；
 *   2. 服务器回 `punch_reply`：`matched=true` 时顺带**对端的** endpoint（省一个来回）；
 *   3. `matched=false` = 服务器手上还没有对端的 offer → 等它对 113 的转推；
 *   4. 拿到对端 endpoint 就开始打洞；等不到就是"对方没报端点"，如实报出来。
 *
 * 收发抽成两个函数（[send] / [receive]）是为了能在单测里用假信令往返钉住这三条分支；
 * 生产由 [SignalingClient] 提供这两件事（它拥有那条已 pin 的 TLS 连接）。
 */
class PunchExchange(
    private val send: (String) -> Unit,
    private val receive: () -> Reply?,
    private val nowMs: () -> Long = { System.nanoTime() / 1_000_000L },
) {

    sealed class Result {
        data class Peer(val endpoint: PunchEndpoint, val via: String) : Result()

        /** [reason] 直接进 `path=udp_fallback …`（例如"对端没报端点"/"对端不支持打洞"）。 */
        data class Failure(val reason: String) : Result()
    }

    /**
     * 只发不收（NYCD-166）：把本端端点作为 `punch_offer` 发出去，不等回复。
     * 用于 STUN **之前**先让对端开始探测（见 `P2pChannel.Offer.onLocalReady`）。
     */
    fun submit(sessionId: String, local: PunchEndpoint) {
        send(com.nycdesk.app.protocol.Msg.punchOffer(sessionId, local))
    }

    /**
     * 发起交换并等对端端点，最多等 [waitMs]。
     *
     * 对端声明 `supports=false` 也是**结论**（不是"再等等"）：它明确说打不了，继续等只是
     * 把一次必然的失败拖长给用户看。
     */
    fun exchange(sessionId: String, local: PunchEndpoint, waitMs: Long = 2000): Result {
        send(com.nycdesk.app.protocol.Msg.punchOffer(sessionId, local))
        val deadline = nowMs() + waitMs
        while (nowMs() < deadline) {
            val reply = receive() ?: continue
            when (reply) {
                is Reply.PunchReply -> {
                    if (!reply.matched) continue
                    val peer = reply.peer ?: continue
                    if (!peer.supports) return Result.Failure("对端声明不支持 UDP 打洞（supports=false）")
                    return Result.Peer(peer, "punch_reply")
                }
                is Reply.Punch -> {
                    val peer = reply.endpoint ?: continue
                    if (!peer.supports) return Result.Failure("对端声明不支持 UDP 打洞（supports=false）")
                    return Result.Peer(peer, "punch_offer")
                }
                is Reply.Error -> return Result.Failure("信令拒绝打洞交换：${reply.code} ${reply.message}")
                else -> continue
            }
        }
        return Result.Failure("等对端打洞端点超时（${waitMs}ms）：对端没有报 endpoint")
    }
}
