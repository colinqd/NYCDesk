package com.nycdesk.app.net

/**
 * 主控端在这条连接上「该不该登记自己的设备身份」与「该不该跑 SRP」。
 *
 * 这两件事以前都写死在 `MainActivity` 的建链流程里，于是两个独立的错误粘在一起：
 *
 * 1. **登记**：schema_rev 19 起，`signaling.register` 的 `pair_code` 变成所有注册都必填
 *    （服务端彻底删掉了随机码，码只能由被控端主人设定）。而 `register` 的语义本来就是
 *    「**被控端**把自己登记给服务器」——它里面装的 candidates / session_pin / pair_code
 *    全是被控端的东西。主控端拿自己的身份去走这条消息，只能塞进**别人的**配对码，
 *    服务端当然回 PAIR_CODE_REQUIRED。主控端与该消息不是"参数没填对"，是"根本不该发"。
 *
 * 2. **SRP**：会话层的配对码认证只在"用户实际给了码"时才该跑。以前只有自动化用的
 *    `srp_code` intent 会触发，于是**普通用户在界面上敲的 6 位码从来没进过 SRP** ——
 *    而被控端 GUI 启动时永远带 `--require-code`，结果就是每次连都是 SRP_TIMEOUT。
 *
 * 放在这里而不是留在 Activity 里的理由：这两条都是"看一眼输入就能判"的规则，而
 * Activity 里逻辑跑不到 JVM 单测里（`android.*` 依赖），回归只能靠真机手点。
 */
object ControllerAuth {

    /**
     * 主控端是否应该发 `signaling.register`。
     *
     * 当前恒为 false。要做的是"主控端身份绑定"这条**另一条**协议路径（需要协议先有
     * 面向主控端的登记消息），而不是借用被控端那条。在那之前，`connect` 不带 `pub_key`
     * 就是正确行为：服务端的 TOFU 判定是「带了公钥就必须与本连接上注册过的值一致」，
     * 不带公钥等于不参与 TOFU 绑定 —— 这是老路径，一直能连。
     */
    const val SHOULD_REGISTER_IDENTITY: Boolean = false

    /** 登记被跳过时的日志行（固定格式，便于 grep 与事后核对）。 */
    const val SKIP_LOG = "identity_register=skipped reason=controller_role_no_register_message"

    /**
     * 主控端是否参与 TOFU 绑定 —— 与 [SHOULD_REGISTER_IDENTITY] 同源。
     *
     * 单独留一个名字是因为调用点问的是"connect 要不要带 pub_key"，而带公钥的前提
     * 是刚在本连接上登记过；两件事永远同真假，写成一个函数反而容易有人只改一半。
     */
    val bindOnConnect: Boolean get() = SHOULD_REGISTER_IDENTITY

    /**
     * 本次会话该用哪个码跑 SRP-6a；null = 不跑。
     *
     * 顺序：自动化传入的 `srp_code` 优先（联调脚本要能覆盖界面上的值），否则用用户在界面上
     * 敲的配对码。被控端 GUI 启动时 `--require-code` 与 `--pair-code` 取同一个值，所以
     * 用户敲的那个码**就是** SRP 口令 —— 这也解释了以前为什么必超时：码只在 lookup 用了一次，
     * 到了会话层手里是空的。
     */
    fun srpCode(typedCode: String?, srpIntentExtra: String?): String? {
        val explicit = srpIntentExtra?.trim().orEmpty()
        if (explicit.isNotEmpty()) return canonOrNull(explicit)
        val typed = typedCode?.trim().orEmpty()
        return canonOrNull(typed)
    }

    /**
     * SRP 口令只能取 [ConnectCode.normalize] 的**规范形式**。
     *
     * 2026-12-09 实测：宿主按 `NormalizePairCode` 比（去空格/连字符、转大写），而这里以前只
     * `trim()` —— 于是界面上敲 `abcd-2345` 的主控端和嗒 `ABCD2345` 的宿主算出来是两个不同的
     * 口令，被控端只会回 `AUTH_FAILED`（NYCD-201 的模拟机取证就卡在这里）。规范化必须是
     * 两端逐字节同一份规则，`ConnectCode.normalize` 就是那份（三端同口径，带单测）。
     */
    private fun canonOrNull(code: String): String? =
        ConnectCode.normalize(code).let { if (it.isEmpty()) null else it }

    private fun nonEmptyOrNull(code: String): String? = if (code.isEmpty()) null else code
}
