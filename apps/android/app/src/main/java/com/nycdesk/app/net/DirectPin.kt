package com.nycdesk.app.net

/**
 * 直连（无信令）时的身份判定：**首次信任 + 变了就拒绝**。
 *
 * 与信令侧的 [TofuStore] 是两条不同的处置，共用同一套判定：
 *   - 信令服务器换证书，用户的处置是「继续」（方案 §P0：自建服务器续期很常见）；
 *   - 直连被控端换身份，用户的处置是「停下来查清」（本轮 Captain 口径：pin 变化必须拦截，
 *     不给「继续」按钮）。理由是直连的那一端就在用户手边 —— 换了证书要么是他自己重装
 *     （那就该重新配对），要么是有人在中间。让一次点击把「谁在这条链上」这个问题抹掉，
 *     等于把 TOFU 变成「一次说服自己的机会」。
 *
 * 判定本身不在这里重写：三种情形（无记录 / 一致 / 不一致）由 [TofuStore.decide] 给，
 * 这一层只把结论翻成本轮要求的两句话与一个确认门槛。
 */
object DirectPin {

    /** 指纹前缀显示 **8 组 × 每组 4 位 hex**（32 位）。手机屏幕横排读得下，也足够区分两台机器。 */
    const val SHOWN_GROUPS = 8
    const val GROUP_HEX = 4

    /** 一次判定的结论。只有 [FirstUse] 需要用户点一次确认。 */
    sealed class Verdict {
        val presented: String

        constructor(presented: String) {
            this.presented = presented
        }

        /** 这个地址第一次见：**必须先让用户看过指纹**，确认之后才允许继续（TOFU 的本义）。 */
        class FirstUse(presented: String) : Verdict(presented)

        /** 与记录一致：直接连。 */
        class Match(presented: String) : Verdict(presented)

        /** 与记录不一致：拦截。没有「继续」这条路，见类注释。 */
        class Changed(
            presented: String,
            val known: String,
            val knownFingerprint: String,
            val presentedFingerprint: String,
        ) : Verdict(presented)
    }

    fun decide(knownPin: String?, presentedPin: String): Verdict {
        val decision = TofuStore.decide(knownPin, presentedPin)
        return when (decision.verdict) {
            TofuStore.Verdict.FIRST_USE -> Verdict.FirstUse(decision.presentedPin)
            TofuStore.Verdict.MATCH -> Verdict.Match(decision.presentedPin)
            TofuStore.Verdict.CHANGED -> Verdict.Changed(
                presented = decision.presentedPin,
                known = decision.knownPin ?: "",
                knownFingerprint = fingerprint(decision.knownPin.orEmpty()),
                presentedFingerprint = fingerprint(decision.presentedPin),
            )
        }
    }

    /**
     * pin → `abcd:ef01:…`（前 [groups] 组，每组 [GROUP_HEX] 位）。
     *
     * 不足一整组时原文截断，不补位：补出来的位数会让两台不同的机器看起来有相同的尾巴。
     */
    fun fingerprint(pin: String, groups: Int = SHOWN_GROUPS, width: Int = GROUP_HEX): String {
        val shown = minOf(pin.length, groups * width)
        return pin.substring(0, shown).chunked(width).joinToString(":")
    }

    /**
     * 首次连接的确认文案。
     *
     * 必须同时说清三件事：连的是哪台、这台机器的指纹是什么、**以后变了会怎样**。
     * 只写「是否信任」的对话框用户没法判断；写清「下次不一样我就拒绝」，他才知道这次点了什么。
     */
    fun firstUseMessage(target: String, fingerprint: String): String =
        "$target 第一次连接。\n\n它的证书指纹（前 ${SHOWN_GROUPS} 组）：\n$fingerprint\n\n" +
            "确认后本机会记住它：以后这台机器的身份再变（换证书、重装、被人替换），" +
            "本机会拒绝连接，直到你在「${DirectPinStore.CLEAR_ENTRY}」里清掉它" +
            "（那一下会清掉全部直连身份，不只是这一台）。" +
            "如果这不是你正对着的那台机器，点「取消」。"

    /** pin 变化时的错误：一句话说清「变了、已拒绝、怎么办」。 */
    fun changedMessage(target: String, verdict: Verdict.Changed): String =
        "被控端 $target 的证书变了，" +
            "已拒绝连接（上次 ${verdict.knownFingerprint}，这次 ${verdict.presentedFingerprint}）。" +
            "如果确实是你重装了被控端或换了证书，请在「${DirectPinStore.CLEAR_ENTRY}」里清掉它再重连" +
            "（会清掉全部直连身份）。"

    /** 用户取消首次确认：不是错误，但也不能静默继续。 */
    fun cancelledMessage(target: String): String = "已取消：没有确认 $target 的身份，本次没有连接。"
}
