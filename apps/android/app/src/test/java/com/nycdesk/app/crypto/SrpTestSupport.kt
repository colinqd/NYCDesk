package com.nycdesk.app.crypto

import com.nycdesk.app.protocol.Json
import java.math.BigInteger

/**
 * 握手线格式单测的公共夹具：固定 nonce 与固定客户端 A 构造 `session.hello` 并解析成 map。
 *
 * 为什么抽出来：`HelloCapabilityTest` 与 `Srp6aTest` 各抄了一份相同的 nonce 与 `encodeHello`
 * 解析；能力位断言与线格式断言必须看同一条 hello，否则一边改了参数另一边验的就不是同一个消息。
 */
internal val helloNonce = byteArrayOf(0, 0, 0, 0, 0, 0, 0, 7)

internal fun parseHello(
    srp: Srp6a = Srp6a(),
    nonce: ByteArray = helloNonce,
): Map<*, *> = Json.parse(srp.encodeHello(BigInteger.valueOf(9), nonce, Srp6a.DEVICE_ID)) as Map<*, *>
