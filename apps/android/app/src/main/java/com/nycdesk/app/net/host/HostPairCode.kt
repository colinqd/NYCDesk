package com.nycdesk.app.net.host

import com.nycdesk.app.net.ConnectCode
import java.security.SecureRandom
import java.util.Random

/**
 * 被控端的配对码：生成、规范化、展示。
 *
 * 三件事都委托给 [ConnectCode]——主控端解析用户手抄的码用的也是它。这里再写一遍
 * "去掉连字符、转大写"就会出现两份判定，而症状是"码明明正确、配对失败"。
 *
 * 生成用 31 个字符的 [ConnectCode.ALPHABET]（去掉 0/O/1/I/L），8 位 = 约 2^39.6，
 * 配合 SRP + 在线限速，在线猜码不可行。**只在被控端内存里**：不落盘、不进日志、不进通知。
 */
object HostPairCode {

    fun generate(random: Random = SecureRandom()): String {
        val out = StringBuilder(ConnectCode.CODE_LENGTH)
        repeat(ConnectCode.CODE_LENGTH) {
            out.append(ConnectCode.ALPHABET[random.nextInt(ConnectCode.ALPHABET.length)])
        }
        return out.toString()
    }

    /** 规范形式；非法输入返回空串（"不能当码用"，不是"一个空码"）。 */
    fun normalize(raw: String): String = ConnectCode.normalize(raw).let {
        if (ConnectCode.isValid(it)) it else ""
    }

    fun isValid(raw: String): Boolean = normalize(raw).isNotEmpty()

    /** 展示形态 `ABCD-2345`（8 位码 4-4 分组；6 位旧码原样）。 */
    fun display(raw: String): String = ConnectCode.display(normalize(raw))
}
