@file:Suppress("UnusedParameter") // 与 debug 源集保持同一签名；参数在生产实现里没有用途。

package com.nycdesk.app.net

/**
 * 开发模式（devtrust）——**release 源集**。
 *
 * 这份实现里没有开发身份、没有开关、没有环境变量读取：`enabled()` 恒为 false，
 * [DEV_DOCUMENT] 为 null。也就是说生产二进制里**根本不存在**"用开发 pin 连上去"的路径，
 * 而不是"存在但被运行期判断关掉"——后者只要有一处判错（构建号、日期、环境变量）
 * 就会变成生产事故，而这类判据没有任何测试能覆盖全。
 */
object DevTrust {

    /** release 构建没有开发身份。保留同名常量是为了让调用点不需要任何分支。 */
    val DEV_DOCUMENT: String? = null

    /** 生产构建永远返回 false（参数只为与 debug 源集保持同一签名）。 */
    fun enabled(debugBuild: Boolean = false, requested: Boolean = false): Boolean = false

    /** 生产构建没有这条路径：intent 里的 devtrust / plaintext 被完全忽略。 */
    fun requestFromIntent(intent: android.content.Intent?) = Unit

    /** 生产构建不允许会话通道明文：这个函数根本没有第二个返回值。 */
    fun allowPlaintext(debugBuild: Boolean = false, requested: Boolean = false): Boolean = false

    fun announce(reason: String) = Unit
}
