package com.nycdesk.app.net

import java.io.ByteArrayOutputStream
import java.io.IOException
import java.io.InputStream
import java.net.InetSocketAddress
import java.net.Socket
import java.net.SocketTimeoutException
import java.nio.charset.StandardCharsets

/**
 * 中继前导协议：TCP 建起来之后，**先**说一行明文控制面，配上了才开始会话 TLS。
 *
 * ```
 * 客户端 → 中继 : "NYCDESK-RELAY/1 <role> <session_id> <token>\n"
 * 中继 → 客户端 : "OK <session_id>\n"   —— 鉴权通过，进入等待配对
 *                 "PAIRED\n"          —— 对端已到，下面就是纯字节
 *                 "ERR <reason>\n"    —— 任一失败，随后连接被关闭
 * ```
 *
 * 为什么"先明文后 TLS"不是降级：这一行里**没有会话内容**，只有一次性票据；票据只决定
 * "谁能跟谁配对"，真正的媒体与键鼠仍然在两端之间做端到端 TLS 1.3 首选、1.2 回退 + pin 校验，中继只搬
 * 密文。反过来（先 TLS 再说票据）做不到：中继不持有任何一端的证书私钥，它无法终止 TLS。
 *
 * 为什么按字节读而不是 `BufferedReader`：`PAIRED` 之后的字节属于 TLS 握手。`BufferedReader`
 * 会预读到内部缓冲里，把对端的 TLS 记录吞掉——表现是"中继配对了，但 TLS 永远等不到对端"。
 * 这里逐字节读到换行为止，交出去的 socket 位置恰好是 TLS 的起点。
 *
 * 与 native 侧逐字节对齐：`native/common/src/transport/relay_prelude.cpp`（格式化/解析）
 * 与 `relay.cpp`（拨号）是同一份契约，两边的单测互相独立地钉住同一个字符串。
 */
object RelayPrelude {

    const val MAGIC = "NYCDESK-RELAY/1"

    /** 主控端角色。被控端是 "host"；角色必须与票据里的一致，否则中继回 ERR role_mismatch。 */
    const val ROLE_VIEWER = "viewer"

    /** 中继的应答行最长也就几十字节；长过这个数说明对面不是中继（与 native 的 4096 同口径）。 */
    private const val MAX_LINE_BYTES = 4 * 1024

    /**
     * 等 `PAIRED` 的预算。必须**长于**中继自己的配对窗口（`relaycmd` 的 `-pair-timeout`
     * 默认 10s），否则客户端会在中继还在等对端的时候先判"对端没出现"——那是一个错误的
     * 结论，而且会把"被控端晚到 8 秒"变成一次假的失败。12s = 10s + 2s 网络余量。
     */
    private const val PAIR_BUDGET_MS = 12_000

    /** 前导行：`NYCDESK-RELAY/1 <role> <session_id> <token>\n`（字段顺序与中继解析一致）。 */
    fun format(endpoint: RelayEndpoint): String =
        "$MAGIC ${endpoint.role} ${endpoint.sessionId} ${endpoint.token}\n"

    /** 中继应答行（控制面，一行一消息）。 */
    sealed class Reply {
        /** `OK <session_id>`：鉴权通过，正在等对端。 */
        data class Ok(val sessionId: String) : Reply()

        /** `PAIRED`：对端已到，之后这条流就是纯字节。 */
        object Paired : Reply()

        /** `ERR <reason>`：拒绝原因（bad_token / expired / replay / superseded / role_taken …）。 */
        data class Rejected(val reason: String) : Reply()

        /** 不认识的行：丢弃并继续读（与 native 的 Unknown 同口径，小幅演进不该变成硬中断）。 */
        object Unknown : Reply()
    }

    fun parseReply(line: String): Reply {
        val text = line.trim()
        if (text.isEmpty()) return Reply.Unknown
        val space = text.indexOf(' ')
        val head = if (space < 0) text else text.substring(0, space)
        val detail = if (space < 0) "" else text.substring(space + 1).trim()
        return when (head) {
            "OK" -> Reply.Ok(detail)
            "PAIRED" -> Reply.Paired
            "ERR" -> Reply.Rejected(detail)
            else -> Reply.Unknown
        }
    }

    /**
     * 拨中继并跑完前导，返回一条**已配对、尚未加密**的流；调用方在这条流上做会话 TLS。
     *
     * 失败一律抛 [RelayException]，且分得清三种结局：
     *   * 本地已过期 / `ERR expired` → [RelayException.GrantExpired]（不重试）；
     *   * 拨号不通（拒绝/超时/DNS） → [RelayException.Unavailable]（可换网络重试）；
     *   * 其余拒绝 → [RelayException.Rejected]（同票重试无意义）。
     *
     * @param nowMs 只用于判过期，注入是为了单测能在不睡 60 秒的前提下钉住"过期就不拨号"。
     */
    fun dial(
        endpoint: RelayEndpoint,
        timeoutMs: Int,
        nowMs: Long = System.currentTimeMillis(),
        opener: (String, Int, Int) -> Socket = ::connectTcp,
    ): Socket {
        endpoint.requireComplete()
        if (endpoint.isExpired(nowMs)) {
            throw RelayException.GrantExpired(endpoint.addr, endpoint.port)
        }
        val socket = try {
            opener(endpoint.addr, endpoint.port, timeoutMs)
        } catch (e: IOException) {
            throw RelayException.Unavailable(endpoint.addr, endpoint.port, e)
        }
        try {
            socket.soTimeout = timeoutMs
            socket.tcpNoDelay = true
            socket.getOutputStream().apply {
                write(format(endpoint).toByteArray(StandardCharsets.US_ASCII))
                flush()
            }
            val input = socket.getInputStream()
            // 鉴权之后的等待用中继自己的窗口（见 PAIR_BUDGET_MS）：这一段是"等对端出现"，
            // 不是"等一条应答"，用会话握手那 6 秒会抢在中继之前下结论。
            val pairBudgetMs = maxOf(timeoutMs, PAIR_BUDGET_MS)
            socket.soTimeout = pairBudgetMs
            val deadline = System.currentTimeMillis() + pairBudgetMs
            var authenticated = false
            while (true) {
                if (System.currentTimeMillis() > deadline) {
                    throw RelayException.Rejected("pair_timeout", endpoint.addr, endpoint.port)
                }
                val line = try {
                    readLine(input, endpoint)
                } catch (e: SocketTimeoutException) {
                    throw RelayException.Rejected("pair_timeout", endpoint.addr, endpoint.port)
                } ?: throw RelayException.Rejected("eof_before_paired", endpoint.addr, endpoint.port)
                when (val reply = parseReply(line)) {
                    is Reply.Ok -> authenticated = true
                    Reply.Paired -> {
                        // 没先收到 OK 就 PAIRED，说明对面不是中继（或协议版本差得离谱）：
                        // 在这种流上做 TLS 等于把会话交给一个没鉴权过的中间人。
                        if (!authenticated) {
                            throw RelayException.Rejected("paired_before_ok", endpoint.addr, endpoint.port)
                        }
                        socket.soTimeout = timeoutMs
                        return socket
                    }
                    is Reply.Rejected -> {
                        if (reply.reason == "expired") {
                            throw RelayException.GrantExpired(endpoint.addr, endpoint.port)
                        }
                        throw RelayException.Rejected(reply.reason, endpoint.addr, endpoint.port)
                    }
                    Reply.Unknown -> Unit
                }
            }
        } catch (e: Throwable) {
            try { socket.close() } catch (_: Exception) { }
            throw e
        }
    }

    /**
     * 沿候选链拨中继：**广告地址只是其中一个**，两个都不通才报不可用。
     *
     * 为什么不能只信广告地址（2026-12-07 现场）：服务端把自己的全局 IPv6 当成中继地址广告
     * 出来，用户在 5G 上没有到它的路由，而**同一次会话的信令**刚刚经 `<信令主机>:<入口端口>`
     * 连通过 —— 中继与信令共享入口，那条路在同一秒里是好的。只拨广告地址等于把一条已知
     * 可用的路扔掉。
     *
     * 失败处理的口径：
     *   * 连不上（拒绝/超时/无路由/DNS）→ 记一条 attempt，换下一个候选；
     *   * 对面不是中继（`bad_prelude` / `eof_before_paired`）→ 同样换下一个（一个字节的会话都没建立）；
     *   * 票据类拒绝（replay/superseded/bad_token/role_taken/pair_timeout）→ **立刻失败**，
     *     换地址重投同一张票只会再被拒一次；过期同样立刻失败。
     */
    fun dialAll(
        endpoint: RelayEndpoint,
        candidates: List<RelayTargets.Candidate>,
        timeoutMs: Int,
        nowMs: Long = System.currentTimeMillis(),
        opener: (String, Int, Int) -> Socket = ::connectTcp,
        /** 每失败一跳回调一次：调用方据此把"换过目标"写进日志与面板（不许静默换）。 */
        onFailed: (RelayTargets.Attempt) -> Unit = {},
    ): Socket {
        val targets = candidates.ifEmpty { listOf(RelayTargets.Candidate(endpoint.addr, endpoint.port)) }
        val attempts = mutableListOf<RelayTargets.Attempt>()
        for (target in targets) {
            val one = endpoint.copy(addr = target.addr, port = target.port)
            val budget = RelayTargets.connectBudgetMs(target, timeoutMs)
            try {
                return dial(one, budget, nowMs, opener)
            } catch (e: RelayException.GrantExpired) {
                throw e
            } catch (e: RelayException.Unavailable) {
                val attempt = RelayTargets.Attempt(target, RelayTargets.classify(e.cause ?: e))
                attempts += attempt
                onFailed(attempt)
            } catch (e: RelayException.Rejected) {
                if (!RelayTargets.isAddressMismatch(e.reason)) throw e
                val attempt = RelayTargets.Attempt(target, RelayTargets.FAIL_NOT_RELAY)
                attempts += attempt
                onFailed(attempt)
            }
        }
        throw RelayException.Unavailable(
            addr = targets.first().addr,
            port = targets.first().port,
            cause = null,
            tried = attempts,
        )
    }

    /**
     * 真拨一条 TCP（生产路径）。缓冲在 connect **之前**设：中继这条路上就这么一段 TCP
     * （前导与 TLS 都走它），一颗 120 KB 的 IDR 要一个窗口装得下（见 [LinkTuning]）。
     */
    private fun connectTcp(addr: String, port: Int, timeoutMs: Int): Socket {
        val socket = Socket()
        LinkTuning.apply(socket)
        socket.connect(InetSocketAddress(addr, port), timeoutMs)
        return socket
    }

    /** 读到换行（不含）为止；EOF 返回 null。逐字节读，理由见文件头。 */
    private fun readLine(input: InputStream, endpoint: RelayEndpoint): String? {
        val buffer = ByteArrayOutputStream(64)
        while (true) {
            val byte = input.read()
            if (byte < 0) return null
            if (byte == '\n'.code) break
            if (buffer.size() >= MAX_LINE_BYTES) {
                throw RelayException.Rejected("bad_prelude", endpoint.addr, endpoint.port)
            }
            buffer.write(byte)
        }
        return String(buffer.toByteArray(), StandardCharsets.US_ASCII).trimEnd('\r')
    }
}
