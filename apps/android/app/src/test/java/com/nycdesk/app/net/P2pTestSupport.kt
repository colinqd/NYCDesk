package com.nycdesk.app.net

import java.io.IOException

/**
 * P2P 三段（映射探测 / 打洞 / 可靠流）共用的测试夹具（NYCD-158）。
 *
 * 为什么要抽出来而不是各写一份：三段测的是同一种东西 —— 一个按时间脚本应答的 UDP 对端。
 * 每段各贴一份既推高 dup 门禁（实测余量只有两位数），也会让"假对端的行为"在三处慢慢分叉，
 * 于是同一类 bug 只在其中一处被逮到。
 */

/** 假时钟：`nowMs` 由脚本推进，用例不必真等 500ms。 */
class FakeClock(var now: Long = 0L) {
    operator fun invoke(): Long = now
}

/**
 * 脚本化的 UDP 收发口。
 *
 * [receive] 在没有可交付的回包时**推进假时钟**（推进量 = 本次等待窗口）：这样"超时"这件事
 * 由用例的时间轴决定，而不是靠真 sleep。
 */
class ScriptedIo(private val clock: FakeClock) : UdpIo {
    class Sent(val host: String, val port: Int, val bytes: ByteArray)

    private class Pending(val atMs: Long, val payload: ByteArray, val host: String, val port: Int)

    val sent = mutableListOf<Sent>()
    var sendFailure: IOException? = null

    /** 每发出一条就回调一次：用例据此扮演对端（收到 probe 就回 probe/ack）。 */
    var onSend: ((Sent) -> Unit)? = null
    private val pending = mutableListOf<Pending>()

    /** 让下一次 [receive] 在 [delayMs] 之后拿到 [payload]。 */
    fun replyAfter(delayMs: Long, payload: ByteArray, host: String = "198.51.100.1", port: Int = 3478) {
        pending += Pending(clock.now + delayMs, payload, host, port)
    }

    override fun send(datagram: ByteArray, host: String, port: Int) {
        sendFailure?.let { throw it }
        val record = Sent(host, port, datagram)
        sent += record
        onSend?.invoke(record)
    }

    override fun receive(timeoutMs: Int): UdpIo.Datagram? {
        val next = pending.minByOrNull { it.atMs }
        if (next == null || next.atMs > clock.now + timeoutMs) {
            clock.now += timeoutMs
            return null
        }
        clock.now = next.atMs
        pending.remove(next)
        return UdpIo.Datagram(next.payload, next.payload.size, next.host, next.port)
    }
}

/**
 * 让假传输扮演 STUN 服务器：第一个目标（3478）带 OTHER-ADDRESS，第二个目标回同一个映射。
 *
 * [onOther] 接非 STUN 的包（打洞/流）：同一张 io 上既有 STUN 又有对端行为时用它，
 * 免得每个用例都把这段 if/else 再抄一遍（dup 是比例制，抄的越多余量越少）。
 */
fun answerStun(io: ScriptedIo, mappedPort: Int = 62000, onOther: ((ScriptedIo.Sent) -> Unit)? = null) {
    io.onSend = { sent ->
        val bytes = sent.bytes
        if (bytes.size == Stun.HEADER_BYTES && bytes[0] == 0x00.toByte() && bytes[1] == 0x01.toByte()) {
            val txid = bytes.copyOfRange(8, 20)
            if (sent.port == 3478) {
                io.replyAfter(10, stunSuccess(txid, "198.51.100.5", mappedPort, other = "203.0.113.200:3479"))
            } else {
                io.replyAfter(10, stunSuccess(txid, "198.51.100.5", mappedPort))
            }
        } else {
            onOther?.invoke(sent)
        }
    }
}

/** 用例里固定的事务 ID（01..0C）。 */
fun txidBytes(): ByteArray = ByteArray(Stun.TXID_BYTES) { index -> (index + 1).toByte() }

/**
 * 一条 STUN Binding Success，**独立编码**（不复用生产代码）。
 *
 * 生产侧只有解析器：如果这里借生产的编码路径，解析器的偏移量写错也照样绿。
 */
fun stunSuccess(
    txid: ByteArray,
    mappedHost: String = "203.0.113.5",
    mappedPort: Int = 50000,
    other: String? = null,
): ByteArray {
    var body = xorAddress(Stun.ATTR_XOR_MAPPED_ADDRESS, mappedHost, mappedPort)
    if (other != null) {
        body += xorAddress(Stun.ATTR_OTHER_ADDRESS, other.substringBefore(':'), other.substringAfter(':').toInt())
    }
    val out = ByteArray(Stun.HEADER_BYTES) { 0 }
    out[0] = 0x01
    out[1] = 0x01
    out[2] = ((body.size ushr 8) and 0xFF).toByte()
    out[3] = (body.size and 0xFF).toByte()
    out[4] = 0x21
    out[5] = 0x12
    out[6] = 0xA4.toByte()
    out[7] = 0x42
    System.arraycopy(txid, 0, out, 8, Stun.TXID_BYTES)
    return out + body
}

/** XOR-*-ADDRESS 属性（TLV + IPv4 + XOR 端口/IP，按 magic cookie 异或）。 */
fun xorAddress(type: Int, host: String, port: Int): ByteArray {
    val octets = host.split('.').map { it.toInt() }
    val out = ByteArray(12)
    out[0] = ((type ushr 8) and 0xFF).toByte()
    out[1] = (type and 0xFF).toByte()
    out[2] = 0
    out[3] = 8
    out[4] = 0
    out[5] = 0x01
    out[6] = (((port ushr 8) and 0xFF) xor 0x21).toByte()
    out[7] = ((port and 0xFF) xor 0x12).toByte()
    out[8] = (octets[0] xor 0x21).toByte()
    out[9] = (octets[1] xor 0x12).toByte()
    out[10] = (octets[2] xor 0xA4).toByte()
    out[11] = (octets[3] xor 0x42).toByte()
    return out
}
