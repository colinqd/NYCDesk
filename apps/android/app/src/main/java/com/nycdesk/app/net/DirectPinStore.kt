package com.nycdesk.app.net

/**
 * 直连身份的落盘：**每 `host:port` 一条 pin**。
 *
 * 存在哪：Android 侧是应用私有 SharedPreferences（文件 `nycdesk`，键 `direct_pins`），
 * 与信令侧的 TOFU（键 `tofu`）分开。分开存不是洁癖：两类记录回答的是两个问题
 * ——「这台信令服务器是谁」与「这台被控端是谁」——而它们的处置相反（前者可「继续」，
 * 后者必须拒绝）。存在同一个键里，某天一个「清空信令身份」的按钮会把直连身份一起抹掉。
 *
 * 怎么清：设置页「通用 → 安全与身份 → 清除直连身份」（[CLEAR_ENTRY]）清掉全部；
 * 单台的身份在 pin 变化的错误文案里指路。清完之后下一次连接重新走「首次确认」，
 * 不是静默重新信任。
 *
 * 格式复用 [TofuStore]（`{"records":[{"addr":…,"pin":…,"first_seen":…}]}`）：
 * 同一份记录形状，读坏了的表现也一致（整份 JSON 坏 ⇒ 抛异常，由调用方决定怎么处置）。
 *
 * 纯 Kotlin（存储通过 [PinStorage] 注入），JVM 单测用内存实现直接跑。
 */
class DirectPinStore(private val storage: PinStorage) {

    /** 落盘的最小接口：读一串、写一串。Activity 用 SharedPreferences，测试用内存 Map。 */
    interface PinStorage {
        fun read(): String?
        fun write(text: String)
    }

    private var records: Map<String, TofuStore.Record>? = null

    /** 这个地址记下的 pin；没有记录返回 null（= 首次连接）。 */
    fun pinFor(addrKey: String): String? = loaded()[addrKey]?.pin

    /**
     * 记下这个地址的身份。
     *
     * @return true = 写入了一条新记录；false = 与已有记录相同（不动时间戳：
     *   `first_seen` 回答的是「第一次见到它是什么时候」，刷新它等于把这个问题抹掉）。
     */
    fun remember(addrKey: String, pin: String): Boolean {
        val normalized = TlsPin.normalizePin(pin)
        val current = loaded()
        val existing = current[addrKey]
        if (existing != null && TlsPin.samePin(existing.pin, normalized)) return false
        put(current + (addrKey to TofuStore.Record(normalized, System.currentTimeMillis())))
        return true
    }

    /** 忘掉一个地址（pin 变化后用户确认「确实是我换的」时用）。 */
    fun forget(addrKey: String): Boolean {
        val current = loaded()
        if (!current.containsKey(addrKey)) return false
        put(current - addrKey)
        return true
    }

    /** 清掉全部直连身份（设置页「清除直连身份」，见 [CLEAR_ENTRY]）。 */
    fun clear() {
        if (loaded().isEmpty()) return
        put(emptyMap())
    }

    fun size(): Int = loaded().size

    /** 已记下的地址（详情里展示「记住 N 台」，按地址列出）。 */
    fun addresses(): List<String> = loaded().keys.toList()

    private fun loaded(): Map<String, TofuStore.Record> {
        records?.let { return it }
        val decoded = try {
            TofuStore.decode(storage.read())
        } catch (e: IllegalArgumentException) {
            // 读不出来与「一台都没记过」是两件事：前者下一次连接会重新走首次确认
            // （用户看得见、也拦得住），但必须留痕，否则「为什么又让我确认」无从回答。
            // 这里不带地址与指纹进日志（与信令侧同一条纪律）。
            android.util.Log.w("nycdesk", "direct_pins unreadable: ${e.message}")
            emptyMap()
        }
        records = decoded
        return decoded
    }

    private fun put(next: Map<String, TofuStore.Record>) {
        records = next
        storage.write(TofuStore.encode(next))
    }

    companion object {
        /**
         * 清除入口的**真实路径**：Android 设置页「通用 → 安全与身份 → 清除直连身份」。
         *
         * 为什么写成常量：这段路以前在五处文案里各写一遍「在『详情』里清除」，而主控页那张
         * 「详情」卡早就删了（NYCD-263 之后 pin 状态在下拉行、会话 pin 在设置页）—— 用户照着
         * 找，找不到任何清除入口。入口只有一处，文案也只该有一份。
         *
         * 还有一件必须说清的事：它清的是**全部**直连身份（[clear]），不是某一台。旧文案写
         * 「清除这台机器的直连身份」，用户会以为只丢一台，实际连着的另外几台也要重新确认。
         */
        const val CLEAR_ENTRY = "设置 → 通用 → 安全与身份 → 清除直连身份"
    }
}
