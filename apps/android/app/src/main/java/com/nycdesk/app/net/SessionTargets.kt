package com.nycdesk.app.net

/**
 * 被控端回报的自适应目标（`session.stats` 的 `target_*` 四字段，schema_rev 18）。
 *
 * 为什么主控端要专门解析这四个字段：目标码率/目标分辨率是**被控端**的状态，主控端从收到的
 * 码流里推不出来（它只知道"收到了多少"，不知道"对方打算发多少"）。用户在弱网里看到画面变糊时，
 * 唯一能区分「系统在按设计降档」与「链路坏了」的证据就是这几个数字。
 *
 * 口径纪律（与 schema 一致）：
 *   - 全 0 = **未启用自适应**（老被控端不发、或被控端还没收到反馈），界面必须写「未启用」，
 *     不能写 0 kbps ——那是"目标就是零"，是完全不同的意思；
 *   - `target_width/height` 为 0 = 未缩放，按源分辨率发；高度由被控端按源宽高比算出并抹平到偶数。
 */
data class SessionTargets(
    val kbps: Int = 0,
    val fps: Int = 0,
    val width: Int = 0,
    val height: Int = 0,
    /**
     * 当前分辨率档位的**码率地板**（schema_rev 20 追加的 `adaptive_floor_kbps`）。
     *
     * 为什么要在面板上说这件事：目标码率停在 1200 时用户分不清"链路好了"还是"被地板挡着"，
     * 而这两者的处置完全不同（前者不用管，后者要降分辨率或换 --max-width）。
     * 0 = 老被控端没报这个字段。
     */
    val floorKbps: Int = 0,
) {
    /** 有任何一个维度非 0 就说明被控端真的在做自适应（全 0 = 未启用）。 */
    val active: Boolean get() = kbps > 0 || fps > 0 || width > 0 || height > 0

    companion object {
        /**
         * 从 `session.stats` 的 body 取目标字段。
         *
         * 宽容取值而不是 `as Long`：wire 上数字可能被任意 JSON 实现写成 Int/Long/Double，
         * 一个 `ClassCastException` 就会把整条控制消息丢掉；而这里丢一条的后果是面板永远
         * 停在"未启用"，用户以为自适应没生效。
         */
        fun fromStatsBody(body: Map<String, Any?>): SessionTargets = SessionTargets(
            kbps = clampU32(body["target_kbps"]),
            fps = clampU16(body["target_fps"]),
            width = clampU16(body["target_width"]),
            height = clampU16(body["target_height"]),
            floorKbps = clampU32(body["adaptive_floor_kbps"]),
        )

        private fun clampU16(value: Any?): Int = clampStatNumber(value, 65_535)

        private fun clampU32(value: Any?): Int = clampStatNumber(value, Int.MAX_VALUE)

        /**
         * 把 wire 上任意 JSON 数字收敛到 [0, max]。
         *
         * 刻意宽容：一个 `ClassCastException` 会让整条 stats 丢掉，面板就永远停在旧值。
         * 放在这里而不是各字段类里各写一份 —— 两个类各抄一遍就是 dup 门禁的净增负担。
         */
        internal fun clampStatNumber(value: Any?, max: Int): Int {
            val n = when (value) {
                is Int -> value.toLong()
                is Long -> value
                is Short -> value.toLong()
                is Byte -> value.toLong()
                is Double -> if (value.isFinite()) value.toLong() else 0L
                is Float -> if (value.isFinite()) value.toLong() else 0L
                is String -> value.toLongOrNull() ?: 0L
                else -> 0L
            }
            return when {
                n <= 0L -> 0
                n >= max.toLong() -> max
                else -> n.toInt()
            }
        }
    }
}
