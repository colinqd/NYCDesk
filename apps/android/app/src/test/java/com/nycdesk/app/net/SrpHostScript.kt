package com.nycdesk.app.net

import com.nycdesk.app.crypto.Srp6a
import com.nycdesk.app.net.host.HostSrp
import com.nycdesk.app.protocol.Base64
import com.nycdesk.app.protocol.Json
import java.io.InputStream
import java.net.Socket

/**
 * 假被控端的线材：读一帧、写一帧、跑完真 SRP-6a。
 *
 * 为什么会话层这条判据必须用真 socket：它的输入是「握手完成前先到的是哪一帧」，纯函数测不出来。
 * 而同一套脚本要在明文（[SessionSrpNegotiationTest]）与 TLS（[SessionChannelTest]）两种承载上
 * 各跑一遍 —— 帧格式只留一份定义，两边才不会各漂各的（CREW 的 NYCD-18：夹具与实现错在同一个
 * 假设上，用例会永远绿）。
 */
internal object SrpHostScript {

    /** 读一条完整帧（跳过心跳的空帧），返回 UTF-8 文本；对端关闭或读失败返回 null。 */
    fun readText(input: InputStream): String? {
        while (true) {
            val header = ByteArray(Framing.HEADER_BYTES)
            var read = 0
            while (read < header.size) {
                val n = try { input.read(header, read, header.size - read) } catch (_: Exception) { -1 }
                if (n <= 0) return null
                read += n
            }
            val length = Framing.readLength(header)
            if (length == 0L) continue // 心跳空帧
            val payload = ByteArray(length.toInt())
            var got = 0
            while (got < payload.size) {
                val n = try { input.read(payload, got, payload.size - got) } catch (_: Exception) { -1 }
                if (n <= 0) return null
                got += n
            }
            return String(payload, Charsets.UTF_8)
        }
    }

    fun write(socket: Socket, text: String) {
        socket.getOutputStream().write(Framing.appendFrame(text.toByteArray(Charsets.UTF_8)))
        socket.getOutputStream().flush()
    }

    /**
     * 等对端自己关链：返回 true = 读到 EOF（真的断了），false = 只是安静（还没断）。
     *
     * 为什么要和 [readText] 分开：「客户端没再发话」既可能是它关了链，也可能是它卡住了；
     * 而 R-12 的判据是**断开**，不是沉默。
     */
    fun awaitEof(socket: Socket, timeoutMs: Int): Boolean {
        socket.soTimeout = timeoutMs
        val probe = ByteArray(1)
        return try {
            var eof = false
            while (!eof) {
                val n = socket.getInputStream().read(probe)
                if (n < 0) {
                    eof = true
                } else if (n > 0 && probe[0] != 0.toByte()) {
                    // 空心跳帧是 4 字节 [0,0,0,0]；第一个非零字节说明对面还在发帧（比如输入帧）。
                    return false
                }
            }
            eof
        } catch (_: java.net.SocketTimeoutException) {
            false
        } catch (_: Exception) {
            true
        }
    }

    /**
     * 扮演一个**真的**被控端：HostSrp 出挑战、验 M1、回 M2。
     *
     * 为什么要真 SRP 而不是回一段写死的 JSON：用假挑战糊过去的话，测到的只是"我们会不会拼字符串"。
     */
    fun serve(socket: Socket, code: String) {
        val hello = Json.parse(requireNotNull(readText(socket.getInputStream()))) as Map<*, *>
        val clientA = Base64.decode(hello["srp_client_A"] as String)
        val host = HostSrp(code)
        val challenge = host.start()
        write(
            socket,
            Json.stringify(
                Json.obj(
                    "method" to Srp6a.SRP_METHOD,
                    "group" to Srp6a.SRP_GROUP,
                    "salt" to Base64.encode(challenge.salt),
                    "server_B" to Base64.encode(challenge.serverB),
                    "iterations" to 0,
                ),
            ),
        )
        val response = Json.parse(requireNotNull(readText(socket.getInputStream()))) as Map<*, *>
        val verdict = host.verify(clientA, Base64.decode(response["proof"] as String))
        if (!verdict.authenticated) {
            write(socket, """{"code":"AUTH_FAILED"}""")
            return
        }
        write(socket, Json.stringify(Json.obj("proof_m2" to Base64.encode(verdict.proofM2))))
    }
}
