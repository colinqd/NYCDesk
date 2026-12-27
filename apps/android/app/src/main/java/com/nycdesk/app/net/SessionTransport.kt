package com.nycdesk.app.net

/**
 * 会话通道（P2P 媒体/键鼠）的传输方式判定：**默认必须加密，明文只能是显式开发开关**。
 *
 * 这条判据单独成文件是因为它决定的是安全问题，而不是 UI 细节：
 *   - 会话通道承载的是被控端的键盘/鼠标/画面。明文意味着同网段任何人都能看见密码与画面
 *     （远程解锁上线后更是如此），所以「没有身份」不能被默认解释成「那就明文吧」；
 *   - 之前的行为是无 session_pins 时静默降级成明文，只在状态条里写一行字。用户不会为了
 *     一行灰字去翻配置，而这一行一旦被忽略，后面整场会话都是裸奔的。
 *
 * 所以这里把三种结局写成显式类型：
 *   - [Mode.Tls]：有 pin 就走 TLS 1.3 首选、1.2 回退 + pin 校验，**不退回**明文；
 *   - [Mode.PlaintextDev]：只有调试构建 + 显式请求（`--ez plaintext true`，或 devtrust）才允许，
 *     并且调用方必须让 [Decision.badge] **持续可见**——不是 toast，也不是一条会被状态文案冲掉的行；
 *   - [Mode.TlsUnpinned]：**没有 pin 但有配对码**时也走 TLS 1.3 首选、1.2 回退，只是不钉身份，
 *     身份由 SRP-6a 认（v1.19，方案 §P1）。它与 [Mode.Tls] 分开，界面才写得清"凭什么信对端"；
 *   - [Mode.Refused]：其余一切情况，含「既没 pin 也没码」，错误信息要直接告诉用户缺什么。
 *
 * 纯 Kotlin，不碰 Android API，因此 JVM 单测能直接钉住每一条分支。
 */
object SessionTransport {

    enum class Mode {
        /** TLS + pin：对端身份由钉住的叶子 SPKI 校验。 */
        Tls,

        /**
         * TLS + 配对码：**不钉身份**，身份由 SRP-6a 认（v1.19，方案 §P1）。
         *
         * 与 [Tls] 分开而不是合成一个"TLS"档：这两种会话的身份证据不同，界面那一行
         * 必须如实写出"是 pin 校验过，还是配对码认过"，否则「留空 pin」会被读成"没校验"。
         * 与 native `SessionTlsConfig` 同一条判据：**认证不能两头都空**。
         */
        TlsUnpinned,

        PlaintextDev,
        Refused,

        /** 本地没有任何身份，但 lookup 还没发生：**不是拒绝**，到了连接时再判（见 [decide] 的 lookupPending）。 */
        Deferred,
    }

    data class Decision(
        val mode: Mode,
        /** 仅 [Mode.Tls]：要依次尝试的 pin（轮换期可能有多条，用户手填时只有一条）。 */
        val pins: List<String>,
        /** 状态条文案（例如「TLS · pin 已校验」/「明文（联调模式）」）。 */
        val label: String,
        /** 持续显示的未加密标识；TLS 时为 null（没有要说的话就不占画面）。 */
        val badge: String?,
        /** Refused 时给用户看的原因，其他情况为 null。 */
        val error: String?,
    ) {
        /** 未加密 = 界面上必须有常驻标识。 */
        val unencrypted: Boolean get() = mode == Mode.PlaintextDev
    }

    const val PLAINTEXT_BADGE = "未加密 · 明文传输（仅联调）"
    const val PLAINTEXT_LABEL = "明文（联调模式）"
    const val DEFERRED_LABEL = "TLS · 身份待配对码下发"
    const val SRP_LABEL = "TLS · 配对码认证"

    /**
     * 判定本次会话通道怎么连。
     *
     * @param configured 端点配置/签名 manifest 里的 `session_pins`（可空 = 没有会话身份）
     * @param typed 用户在连接页手填的 pin（已 trim；空串按 null 处理）
     * @param allowPlaintext 调试构建 + 显式请求才为 true（见 [DevTrust] 的说明）
     * @param fromLookup 信令 lookup 回包里的 `device.session_pin`（schema_rev 15）
     * @param lookupPending lookup **还没发生**（用户才刚填完码、还没查配对码）。这一位只区分
     *   「以后可能会到」和「到了但是空的」：前者给 [Mode.Deferred] 让流程继续走，
     *   后者照样拒绝。没有这一位，连上之前的预检会把「用户只输 6 位码」这条正常路径判成缺身份。
     * @param pairingCode 这次连接**真的会拿去跑 SRP-6a** 的那个码（调用方传的是同一个值，
     *   不是"界面上有个码输入框"）。非空 = 空 pin 也放行，走 [Mode.TlsUnpinned]。
     *   为什么必须由调用方给：这一层判的是"这次连接还有没有别的身份判据"，而"会不会跑 SRP"
     *   只有建链那一侧知道；在这里按输入框有没有内容猜，就等于把一条没认证的会话标成安全的。
     *
     * 优先级：**手填 > 签名 manifest/端点配置 > lookup 下发 > 配对码认证 > 拒绝**。
     * 为什么 manifest 排在 lookup 前面：manifest 是**签名**过的（`ManifestTrust` 验过链），
     * 而 lookup 那条只能保证「传过来的时候没被改」——它来自信令服务器，服务器本身可以替换它。
     * 两者都缺时才拒绝，并且错误信息要说清两条路（手填 / 让被控端上报）。
     */
    fun decide(
        configured: List<String>,
        typed: String?,
        allowPlaintext: Boolean,
        fromLookup: String? = null,
        lookupPending: Boolean = false,
        pairingCode: String? = null,
    ): Decision {
        val manual = typed?.trim()?.takeIf { it.isNotEmpty() }
        if (manual != null) {
            val normalized = try {
                TlsPin.normalizePin(manual)
            } catch (e: IllegalArgumentException) {
                return refused("会话 pin 格式不对：${e.message}")
            }
            // 手填优先：用户改 pin 的唯一目的就是覆盖配置（换服务器、轮换中的新 pin），
            // 悄悄与配置层合并会让「我明明改了」变成一句空话。
            return tls(listOf(normalized))
        }
        val pins = configured.mapNotNull { pin ->
            try {
                TlsPin.normalizePin(pin)
            } catch (_: IllegalArgumentException) {
                null
            }
        }.distinct()
        if (pins.isNotEmpty()) {
            return tls(pins)
        }
        // lookup 下发只在「本地没有任何身份」时生效：它是**服务器转述**的身份，
        // 不该盖过用户手填或签名 manifest 给的更可信来源。
        val forwarded = fromLookup?.trim()?.takeIf { it.isNotEmpty() }?.let { pin ->
            try {
                TlsPin.normalizePin(pin)
            } catch (_: IllegalArgumentException) {
                null
            }
        }
        if (forwarded != null) {
            return tls(listOf(forwarded))
        }
        // 空 pin + 有码：仍然走 TLS，只是不钉身份 —— 身份由配对码（SRP-6a）承担。
        // 这条排在明文之前：加密 + 码比"明文但刺眼"好，用户没有任何理由为了联网降级。
        val srp = pairingCode?.trim()?.takeIf { it.isNotEmpty() }
        if (srp != null) {
            return Decision(
                mode = Mode.TlsUnpinned,
                pins = emptyList(),
                label = SRP_LABEL,
                badge = null,
                error = null,
            )
        }
        if (allowPlaintext) {
            return Decision(
                mode = Mode.PlaintextDev,
                pins = emptyList(),
                label = PLAINTEXT_LABEL,
                badge = PLAINTEXT_BADGE,
                error = null,
            )
        }
        if (lookupPending) {
            // 身份只能靠宿主注册时上报、信令在 lookup_reply 里回传——那就是连接时才有的事。
            return Decision(
                mode = Mode.Deferred,
                pins = emptyList(),
                label = DEFERRED_LABEL,
                badge = null,
                error = null,
            )
        }
        return refused(
            "会话通道没有可信身份：没有会话 pin，也没有配对码可用。" +
                "被控端没有上报会话证书 pin（旧版本）时，请在连接页手填「会话 pin」" +
                "（被控端叶子证书的 SPKI，64 位 hex），或在端点配置里填 session_pins；" +
                "也可以输入配对码（由 SRP-6a 认两端），或请升级被控端后重试。" +
                "未加密的连接会被拒绝。",
        )
    }

    private fun tls(pins: List<String>) = Decision(
        mode = Mode.Tls,
        pins = pins,
        label = "TLS · pin 已校验",
        badge = null,
        error = null,
    )

    private fun refused(reason: String) = Decision(
        mode = Mode.Refused,
        pins = emptyList(),
        label = "未连接",
        badge = null,
        error = reason,
    )
}
