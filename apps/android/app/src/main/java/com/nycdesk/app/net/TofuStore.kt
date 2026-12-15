package com.nycdesk.app.net

import com.nycdesk.app.protocol.Json

/**
 * 服务器身份的「首次信任」（TOFU），按 `host:port` 为键（方案 §2）。
 *
 * 为什么不是继续钉 pin：pin 是**运维才能给的东西**，而自建服务器的用户没有运维。
 * 方案 §5 如实写了取舍——首次连接可能被中间人引导，但中间人拿不到配对码：
 * 会话的身份与机密性由 SRP 负责，这一层只管「传输卫生 + 防误连」。
 *
 * 判定只有三种，且**身份变了不阻断**：返回 [Verdict.CHANGED] 交给界面出提示，
 * 用户点「继续」就覆盖记录。把它做成异常式拒绝（像 pin 那样硬失败）就等于把
 * 「自建服务器换了张自签证书」变成永远连不上——那正是这次要消掉的门槛。
 *
 * 纯 Kotlin + [Json]，JVM 单测直接跑；落盘（SharedPreferences）由调用方负责。
 */
object TofuStore {

    /** 记录上限：每条 64 位 hex，几十条也只是几百字节；有上限是为了防写坏的配置无限增长。 */
    const val MAX_RECORDS = 32

    /** 提示里展示的指纹前缀位数（方案 §2：新旧指纹各 8 位）。 */
    const val PREFIX_DIGITS = 8

    /** 一条记录。[pin] 是 64 位小写 hex（SPKI SHA-256），[firstSeenMs] 是第一次见到它的时刻。 */
    data class Record(val pin: String, val firstSeenMs: Long)

    enum class Verdict {
        /** 这个地址第一次见：记下来就完事（TOFU 的本义）。 */
        FIRST_USE,

        /** 与记录一致：正常连接。 */
        MATCH,

        /** 与记录不一致：**必须提示**，但允许用户一键继续。 */
        CHANGED,
    }

    /** 一次判定。[knownPin] 只在 [Verdict.CHANGED] 时非空（提示要显示新旧两个前缀）。 */
    data class Decision(val verdict: Verdict, val presentedPin: String, val knownPin: String?) {
        val oldPrefix: String? get() = knownPin?.let { prefix(it) }
        val newPrefix: String get() = prefix(presentedPin)
    }

    /**
     * 判定「这次出示的身份」与记录的关系。
     *
     * 用定长比较而不是 `==`：pin 是身份，比较方式不该引入可测的早退差异
     * （与 [TlsPin] 的 constantTimeEquals 同一条纪律，这里对它复用一个实现）。
     */
    fun decide(knownPin: String?, presentedPin: String): Decision {
        val presented = TlsPin.normalizePin(presentedPin)
        if (knownPin == null) return Decision(Verdict.FIRST_USE, presented, null)
        val known = TlsPin.normalizePin(knownPin)
        return if (TlsPin.samePin(known, presented)) {
            Decision(Verdict.MATCH, presented, known)
        } else {
            Decision(Verdict.CHANGED, presented, known)
        }
    }

    /** 指纹前缀（提示用）。长度不足 8 位时原文返回，不补位——补出来的位数会误导。 */
    fun prefix(pin: String, digits: Int = PREFIX_DIGITS): String =
        if (pin.length <= digits) pin else pin.substring(0, digits)

    /**
     * 解析磁盘形态：`{"records":[{"addr":"h:p","pin":"…","first_seen":123}]}`。
     *
     * 任何结构或条目损坏都抛异常：部分恢复同样危险，因为被跳过的地址会被误判为
     * [Verdict.FIRST_USE]。只有 null（从未写入）或明确的空 records 数组才代表没有记录；空白字符串属于损坏。
     */
    fun decode(text: String?): Map<String, Record> {
        if (text == null) return emptyMap()
        if (text.isBlank()) throw IllegalArgumentException("TOFU 记录内容为空")
        val root = Json.parse(text) as? Map<*, *>
            ?: throw IllegalArgumentException("TOFU 记录根节点必须是 JSON 对象")
        val raw = root["records"] as? List<*>
            ?: throw IllegalArgumentException("TOFU 记录缺少 records 数组")
        if (raw.size > MAX_RECORDS) {
            throw IllegalArgumentException("TOFU 记录数量超过上限")
        }
        val out = LinkedHashMap<String, Record>()
        for ((index, item) in raw.withIndex()) {
            val map = item as? Map<*, *>
                ?: throw IllegalArgumentException("TOFU 第 ${index + 1} 条记录不是对象")
            val addr = map["addr"] as? String
                ?: throw IllegalArgumentException("TOFU 第 ${index + 1} 条记录缺少地址")
            val pin = map["pin"] as? String
                ?: throw IllegalArgumentException("TOFU 第 ${index + 1} 条记录缺少指纹")
            val rawFirstSeen = map["first_seen"]
            if (rawFirstSeen != null && rawFirstSeen !is Number) {
                throw IllegalArgumentException("TOFU 第 ${index + 1} 条记录时间戳类型无效")
            }
            val firstSeen = (rawFirstSeen as? Number)?.toLong() ?: 0L
            require(addr.isNotBlank()) { "TOFU 第 ${index + 1} 条记录地址为空" }
            require(firstSeen >= 0L) { "TOFU 第 ${index + 1} 条记录时间戳无效" }
            require(!out.containsKey(addr)) { "TOFU 存在重复地址：$addr" }
            val normalized = try {
                TlsPin.normalizePin(pin)
            } catch (e: IllegalArgumentException) {
                throw IllegalArgumentException("TOFU 第 ${index + 1} 条记录指纹无效", e)
            }
            out[addr] = Record(normalized, firstSeen)
        }
        return out
    }

    fun encode(records: Map<String, Record>): String = Json.stringify(
        Json.obj(
            "records" to records.entries.take(MAX_RECORDS).map { (addr, record) ->
                Json.obj("addr" to addr, "pin" to record.pin, "first_seen" to record.firstSeenMs)
            },
        ),
    )
}
