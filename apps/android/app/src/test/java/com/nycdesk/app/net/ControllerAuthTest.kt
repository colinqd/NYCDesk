package com.nycdesk.app.net

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * 主控端身份登记与 SRP 码的选择（2026-11-30 P0 的规则层）。
 *
 * 现场事故：手机连被控端，日志 `PAIR_CODE_REQUIRED` + 被控端 `srp_failed code=SRP_TIMEOUT`，
 * 用户看到"没画面然后断开"。两条独立的错误：
 *   1. 主控端发了一条语义属于被控端的 register（rev 19 起必带配对码）；
 *   2. 用户敲的配对码从来没进过 SRP（只有自动化的 srp_code 会触发），而被控端 GUI
 *      启动时永远带 --require-code。
 *
 * 这里钉的是**规则**，不是调用点：Activity 里的分支在 JVM 单测里跑不到，规则挪出来才有人守。
 */
class ControllerAuthTest {

    @Test
    fun controllerNeverSendsHostScopedRegister() {
        // register 里装的是 candidates / session_pin / pair_code —— 全是被控端的东西。
        // 主控端发它只能塞进别人的码，服务端必然 PAIR_CODE_REQUIRED。
        assertFalse(ControllerAuth.SHOULD_REGISTER_IDENTITY)
        // connect 带不带 pub_key 必须与"刚登记过"同真假：不带公钥 = 不参与 TOFU 绑定，
        // 那是老路径的既有行为；而"带了公钥却没登记"会被服务端按 AUTH_FAILED 拒掉。
        assertFalse(ControllerAuth.bindOnConnect)
    }

    @Test
    fun skipLogIsStableAndGreppable() {
        // 运维要能在 logcat 里一眼看出这次会话有没有做身份绑定，所以行格式是契约。
        assertEquals("identity_register=skipped reason=controller_role_no_register_message",
            ControllerAuth.SKIP_LOG)
    }

    @Test
    fun typedPairCodeDrivesSrp() {
        // 这正是 P0：用户在界面上敲的码必须成为 SRP 口令（被控端 GUI 的 --require-code
        // 与 --pair-code 取同一个值）。
        assertEquals("123456", ControllerAuth.srpCode("123456", null))
    }

    @Test
    fun typedPairCodeIsTrimmed() {
        // 输入框里带空格是常态（粘贴、手滑），trim 掉而不是让 SRP 拿 " 123456" 算口令。
        assertEquals("123456", ControllerAuth.srpCode("  123456 ", null))
    }

    @Test
    fun automationCodeWinsOverTypedCode() {
        // 联调脚本要能覆盖界面上的值（否则自动化没法验"错码被拒"这条）。
        assertEquals("999999", ControllerAuth.srpCode("123456", "999999"))
    }

    @Test
    fun blankAutomationCodeDoesNotSuppressTypedCode() {
        // 空串不是"显式指定为空"，而是"没指定"：不能因为它而跳过 SRP。
        assertEquals("123456", ControllerAuth.srpCode("123456", ""))
        assertEquals("123456", ControllerAuth.srpCode("123456", "   "))
    }

    @Test
    fun srpCodeIsCanonicalNotRaw() {
        // 2026-12-09（NYCD-201）：宿主按 NormalizePairCode 比（去空格/连字符、转大写），
        // 本端以前只 trim —— 界面上敲 `abcd-2345` 就永远对不上（被控端只会回 AUTH_FAILED）。
        // 这条**红过**：改口径之前 srpCode("abcd-2345") 返回 "abcd-2345"。
        assertEquals("ABCD2345", ControllerAuth.srpCode("abcd-2345", null))
        assertEquals("ABCD2345", ControllerAuth.srpCode(" ab cd-23 45 ", null))
        assertEquals("ABCD2345", ControllerAuth.srpCode(null, " abcd-2345 "))
        // 6 位数字码原样（规范化对它没有可见影响，但必须不被转坏）。
        assertEquals("123456", ControllerAuth.srpCode("12-34 56", null))
    }

    @Test
    fun noCodeMeansNoSrp() {
        assertNull(ControllerAuth.srpCode(null, null))
        assertNull(ControllerAuth.srpCode("", null))
        assertNull(ControllerAuth.srpCode("   ", "  "))
    }

    @Test
    fun directConnectPathIsNotSpecialCasedAway() {
        // 直连（无信令）与走信令**用同一套规则**：以前只有直连才 SRP，走信令的
        // native/Android 客户端一律不握手 —— 被控端却永远要求握手，这就是 P0 的形态。
        // 规则函数不含"是否走了信令"这个入参，本身就是这条断言的实现。
        assertTrue(ControllerAuth.srpCode("654321", null) == "654321")
    }
}
