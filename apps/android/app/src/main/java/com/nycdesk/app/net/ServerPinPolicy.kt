package com.nycdesk.app.net

/**
 * 服务器身份（pin）从哪来、要不要先确认（NYCD-186 修复批次的第二条追加）。
 *
 * 为什么需要这一层：pin 是自签证书下**唯一**能证明「连的是那台服务器」的东西，所以不能删；
 * 但让用户手打 64 位十六进制既不可能也没必要 —— 三条来源按优先级自动给：
 *
 *   1. **已保存**：这条记录自己带 pin（用户手动指定、或上一次首次连接时确认过的）；
 *   2. **内置配置**：签名 manifest 为这个**地址**给出了身份（官方服务器用户永远不用管 pin）；
 *   3. **首次连接确认**：都没有 → 连上去取指纹，弹一次确认；确认才落盘，取消则不落盘、不可用。
 *
 * 绝不静默信任：第 3 条的 `needsConfirmation` 为真时，条目在确认之前**不可选**。
 *
 * 纯 Kotlin，零 `android.*`，JVM 单测直接跑。
 */
object ServerPinPolicy {

    /** 这条 pin 是从哪来的。界面用来解释「为什么不用你填」。 */
    enum class Source(val label: String) {
        SAVED("已保存的身份"),
        CONFIG("内置配置"),
        FIRST_USE("首次连接确认"),
        NONE("未确认身份"),
    }

    /**
     * 一次判决。
     *
     * [needsConfirmation] 为真表示「连上去要弹一次确认」。未确认的条目**可以选中**：
     * 用户选它、点连接，才有机会看到确认框；确认之前不会建立任何会话。
     */
    data class Decision(
        val pin: String?,
        val source: Source,
        val needsConfirmation: Boolean,
        val identityKnown: Boolean,
    )

    /** 用户还没确认过的条目在列表里的状态词。 */
    const val UNCONFIRMED_TEXT = "未确认身份"

    /** 折叠起来的那个高安全入口。它不是必经之路，默认收起。 */
    const val ADVANCED_LABEL = "高级：手动指定服务端指纹"

    const val FIRST_USE_TITLE = "确认服务器身份"

    /**
     * 首次连接的确认框正文：说清这是什么、之后会怎样、换证书要重新确认。
     * 指纹用 [DirectPin.fingerprint] 的分组写法（同一直连那套，不另写一份）。
     */
    fun firstUseMessage(addr: String, pin: String): String =
        "这是第一次连接 $addr，之后会固定这个身份；如果你换过服务器证书，需要重新确认。\n\n" +
            "服务器身份指纹：${DirectPin.fingerprint(pin)}\n\n确认添加这台服务器？"

    /** 用户取消/超时之后给用户的那句话（不能只说「连接失败」）。 */
    const val DECLINED_MESSAGE =
        "已取消：没有确认这台服务器的身份，pin 未保存；它仍标记为「未确认身份」。下次连接会再问一次。"

    /**
     * [savedPin] 是这条记录自带的 pin，[configPin] 是签名 manifest 为同一地址给出的 pin。
     * 优先级：已保存 > 内置配置 > 首次连接确认。
     */
    fun decide(savedPin: String?, configPin: String?): Decision = when {
        savedPin != null -> Decision(savedPin, Source.SAVED, needsConfirmation = false, identityKnown = true)
        configPin != null -> Decision(configPin, Source.CONFIG, needsConfirmation = false, identityKnown = true)
        else -> Decision(null, Source.FIRST_USE, needsConfirmation = true, identityKnown = false)
    }

    /**
     * 保存/编辑对话框里那条记录最终的 pin。
     *
     * - 高级展开：就是用户手填的值（规范化由调用方做；空串 = 清掉）。
     * - 高级收起：**地址没变**就保留原 pin（换名称不该丢身份）；地址变了就取新地址的内置配置。
     *   取不到就是 null = 未确认，等下次连接走首次确认。
     */
    fun pinOnSave(
        existingAddr: String?,
        existingPin: String?,
        typedAddr: String,
        advancedOpen: Boolean,
        advancedPin: String?,
        configPin: String?,
    ): String? = when {
        advancedOpen -> advancedPin?.trim()?.takeIf { it.isNotEmpty() }
        existingAddr != null && existingAddr == typedAddr -> existingPin
        else -> configPin
    }

    /**
     * 首次连接确认的**结论**：确认 → 先把身份记住，握手才继续；取消/超时 → 抛
     * [FirstUseDeclinedException]，握手立刻中止、一个字节都不落盘。
     *
     * 为什么单独成函数：这两条是一对不可分割的约束（「不落盘」只有在「抛出去」成立时才有意义），
     * 而它们原先写在 TLS 回调里，JVM 用例碰不到。抽出来的这一份是唯一实现，
     * [com.nycdesk.app.MainActivity] 的 Tofu 分支直接调它。
     */
    fun firstUse(confirmed: Boolean, remember: () -> Unit): Unit {
        if (!confirmed) throw FirstUseDeclinedException()
        remember()
    }
}

/**
 * 首次确认被用户取消：握手必须中止，但这不是网络故障。
 *
 * 单列一个类型是为了让界面能把它与「连不上」分开：用户看到的是
 * [ServerPinPolicy.DECLINED_MESSAGE]（已取消、没保存 pin），不是「连接失败：SSLException」。
 */
class FirstUseDeclinedException : java.security.cert.CertificateException("TLS_FIRST_USE_DECLINED")
