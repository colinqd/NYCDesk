package com.nycdesk.app.net

import android.util.Log

/**
 * 开发模式（devtrust）——**debug 源集专用**。
 *
 * 这个文件在 `src/debug/` 里：release 构建用的是 `src/release/.../DevTrust.kt`，
 * 那份**没有**开发身份常量，`enabled()` 恒为 false。所以"生产构建里这条路径必须不存在"
 * 是靠**源集**保证的，而不是靠运行期判断——没有开关能被忘关，因为那份代码根本没被编译进去。
 *
 * 另外还要显式请求才算数（`nycdesk.devtrust=on`，默认关），并打印醒目告警：
 * 真的用了开发身份时，日志里必须看得到 `devtrust=on`，否则"这次连的是不是我以为的那台"
 * 事后无人能回答。
 *
 * 文案里不出现任何 pin 值：开发身份泄露不致命，但"该伪造哪个 pin"的清单不该进日志。
 */
object DevTrust {

    /** 现役 devcert 签出的开发身份（未签名）。只在 debug 源集里存在。 */
    const val DEV_DOCUMENT: String =
        "{\"schema\":1,\"version\":20261126,\"endpoints\":[{\"host\":\"signal.aisvr.asia\"," +
            "\"port\":3000,\"pins\":[\"c4086715c4d1ebb1570bc104892f94b8ba0fddd517b9b2655186a94ab303b559\"]," +
            "\"session_pins\":[\"7a6707d8933ea52dd50cdce1429746d8fa1b354332caf4012341e2224faddc80\"]}]," +
            "\"valid_from\":\"2026-11-26T00:00:00Z\",\"valid_until\":\"2099-12-31T00:00:00Z\"," +
            "\"signing_key_id\":null,\"signature\":null}"

    private const val REQUEST_PROPERTY = "nycdesk.devtrust"

    /**
     * intent 里的显式请求（`adb shell am start ... --ez devtrust true`）。
     *
     * 为什么需要这条：Android 应用进程没有 `-D` 入口，`System.getProperty` 在真机上永远是
     * null —— 也就是说只靠属性开关，devtrust 在真机上**根本打不开**，联调只能跑单测。
     * 这条仍然要求 debug 源集 + 显式 intent，不改变「默认关、生产不存在」的口径。
     */
    @Volatile
    private var requestedByIntent = false

    /**
     * 会话通道明文请求（`--ez plaintext true`）。
     *
     * 与 devtrust 分开的一个开关：devtrust 决定「身份值从哪来」，明文决定「没有身份时是不是
     * 干脆不加密」。合成一个会让「想用开发 pin」变成「顺便允许明文」，而这正是最不该被顺带
     * 打开的东西。
     */
    @Volatile
    private var plaintextRequested = false

    /** 由 Activity 在解析信任前调用；只有 debug 源集有这个实现。 */
    fun requestFromIntent(intent: android.content.Intent?) {
        if (intent?.getBooleanExtra("devtrust", false) == true) requestedByIntent = true
        if (intent?.getBooleanExtra("plaintext", false) == true) plaintextRequested = true
    }

    /**
     * 开发模式是否生效：显式请求 + 默认为关。
     *
     * @param debugBuild 只在单测里注入；生产路径恒为 true（debug 源集本身就是判据）。
     */
    fun enabled(
        debugBuild: Boolean = true,
        requested: Boolean = requestedByIntent || System.getProperty(REQUEST_PROPERTY) == "on",
    ): Boolean = debugBuild && requested

    /**
     * 是否允许会话通道走明文：只在**调试构建**且显式请求时为 true。
     *
     * 参数只为单测注入；生产路径上「是不是 debug 源集」本身就是判据。
     */
    fun allowPlaintext(debugBuild: Boolean = true, requested: Boolean = plaintextRequested): Boolean =
        debugBuild && requested

    /** 真的用了开发身份时调用：把"为什么走这条路"写进日志。 */
    fun announce(reason: String) {
        Log.w("NYCDESK", "!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!")
        Log.w("NYCDESK", "!! devtrust=on：正在使用未签名的开发身份（仅限本地开发/联调）")
        Log.w("NYCDESK", "!! 这次连接的 pin 不来自任何签名 manifest，任何人都能冒充服务端")
        Log.w("NYCDESK", "!! 原因：$reason")
        Log.w("NYCDESK", "!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!")
    }
}
