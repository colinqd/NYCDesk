package com.nycdesk.app.net.host

import org.junit.Assert.*
import org.junit.Test

/** 状态机与启动闸门：每条"不该发生的转移"都必须被忽略且状态不变。 */
class HostUiControllerTest {

    @Test
    fun `启动闸门——没设码、码格式不对、端口不合法都要给出可直接显示的原因`() {
        assertEquals(HostTexts.PAIR_CODE_REQUIRED, HostUiController.startBlock("", "7812"))
        assertEquals(HostTexts.PAIR_CODE_REQUIRED, HostUiController.startBlock("   ", "7812"))
        assertEquals("配对码至少 6 位（当前 3 位）", HostUiController.startBlock("ABC", "7812"))
        assertEquals(HostTexts.PORT_INVALID, HostUiController.startBlock("ABCD-2345", "0"))
        assertEquals(HostTexts.PORT_INVALID, HostUiController.startBlock("ABCD-2345", "70000"))
        assertEquals(HostTexts.PORT_INVALID, HostUiController.startBlock("ABCD-2345", "abc"))
        assertNull(HostUiController.startBlock("abcd-2345", " 7812 "))
        assertNull(HostUiController.startBlock("123456", "1"))
    }

    @Test
    fun `完整状态流转 idle-consent-waiting-controlling-stopping-idle`() {
        val controller = HostUiController()
        assertEquals(HostUiController.State.IDLE, controller.state)

        assertTrue(controller.beginConsent())
        assertEquals(HostUiController.State.CONSENT, controller.state)

        // 系统授权通过：进入监听中（端口还没绑上时先显示"正在启动"）。
        assertFalse("CONSENT 不能直接跳到 WAITING 的 listening；由启动流程改状态", controller.listening(7812))

        val fresh = HostUiController()
        assertTrue(fresh.beginStart("ABCD2345"))
        assertEquals(HostUiController.State.WAITING, fresh.state)
        assertEquals("ABCD-2345", fresh.snapshot().activePairCode)
        assertNull(fresh.snapshot().listeningPort)

        assertTrue(fresh.listening(7812))
        assertEquals(7812, fresh.snapshot().listeningPort)

        assertTrue(fresh.clientConnected("Pixel 8（Android）"))
        assertEquals(HostUiController.State.CONTROLLING, fresh.state)
        assertEquals("Pixel 8（Android）", fresh.snapshot().clientLabel)

        // 用户主动断开走 STOPPING → IDLE 那一支；对端结束走下面的专用用例。
        assertTrue(fresh.stopRequested())
        assertEquals(HostUiController.State.STOPPING, fresh.state)

        assertTrue(fresh.stopped("被控已断开"))
        assertEquals(HostUiController.State.IDLE, fresh.state)
        assertNull(fresh.snapshot().listeningPort)
        assertNull(fresh.snapshot().activePairCode)
    }

    /**
     * 会话结束必须回 IDLE，不能留在 WAITING：一张 MediaProjection 授权只能服务一条会话，
     * 端口还开着但下一次连接必然被系统拒绝复用。回 IDLE 之后「允许被控」要重新走授权。
     */
    @Test
    fun `会话结束后回 IDLE，下一次允许重新走屏幕录制授权`() {
        val controller = HostUiController()
        assertTrue(controller.beginStart("ABCD2345"))
        assertTrue(controller.listening(7812))
        assertTrue(controller.clientConnected("Pixel 8（Android）"))

        val ended = "会话已结束：对端断开了会话。要再次被控请重新点「允许被控」（会重新请求屏幕录制授权）。"
        assertTrue(controller.clientClosed(ended))
        assertEquals(HostUiController.State.IDLE, controller.state)
        assertNull("端口必须回到未知：它已经关了", controller.snapshot().listeningPort)
        assertNull("旧配对码必须作废", controller.snapshot().activePairCode)
        // IDLE 也要能读到会话结束原因，不能只剩一句「未开启」：
        // 界面那一行（被控页按钮下方）读的就是这个字段。
        assertEquals(ended, controller.snapshot().detail)

        assertTrue("再次允许必须重新走系统授权", controller.beginConsent())
        assertEquals(HostUiController.State.CONSENT, controller.state)
    }

    @Test
    fun `非法转移被忽略且不改状态`() {
        val controller = HostUiController()
        assertFalse("空闲时不能 report 已连接", controller.clientConnected("x"))
        assertFalse("空闲时不能请求断开", controller.stopRequested())
        assertFalse(controller.clientClosed("x"))
        assertFalse(controller.stopped(null))

        assertTrue(controller.beginStart("ABCD2345"))
        assertFalse("重复点允许被控不能开第二个会话", controller.beginStart("ABCD2345"))
        assertFalse("等待中不能再次进入授权", controller.beginConsent())

        assertTrue(controller.clientConnected("x"))
        assertFalse("被控中不能再 beginStart", controller.beginStart("ABCD2345"))

        assertTrue(controller.stopRequested())
        assertFalse("正在断开时不能再次请求断开", controller.stopRequested())
        assertFalse("正在断开时不能被对端断开拉回等待", controller.clientClosed("x"))
        assertEquals(HostUiController.State.STOPPING, controller.state)
    }

    @Test
    fun `先等屏幕录制授权再启动时，允许从 CONSENT 进入等待`() {
        val controller = HostUiController()
        assertTrue(controller.beginConsent())
        assertEquals(HostUiController.State.CONSENT, controller.state)
        assertTrue("授权回来后必须能真正启动", controller.beginStart("ABCD2345"))
        assertEquals(HostUiController.State.WAITING, controller.state)
        assertTrue(controller.listening(7812))
    }

    @Test
    fun `一次被拒的连接不结束监听，只留下原因`() {
        val controller = HostUiController()
        controller.beginStart("ABCD2345")
        controller.listening(7812)
        assertTrue(controller.clientRejected("配对码不匹配"))
        assertEquals(HostUiController.State.WAITING, controller.state)
        assertEquals("配对码不匹配", controller.snapshot().detail)
    }

    @Test
    fun `启动失败回到空闲但保留原因`() {
        val controller = HostUiController()
        controller.beginStart("ABCD2345")
        controller.fail("端口 7812 已被占用")
        assertEquals(HostUiController.State.IDLE, controller.state)
        assertEquals("端口 7812 已被占用", controller.snapshot().failure)
    }

    @Test
    fun `启动失败亮红灯并在灯旁给出原因，改输入后清掉旧失败`() {
        // NYCD-497：启动失败（端口占用、授权被拒）只亮红灯不显示原因是既有缺口；
        // 灯的词、颜色判据与灯旁那一行原因都必须读同一个 snapshot.failure。
        val controller = HostUiController()
        assertFalse(HostTexts.lampFailed(controller.snapshot()))
        assertEquals(HostTexts.LAMP_IDLE, HostTexts.lampLabel(controller.snapshot()))
        assertNull(HostTexts.lampReason(controller.snapshot()))

        controller.beginStart("ABCD2345")
        assertFalse("启动中还没失败，不许提前亮红灯", HostTexts.lampFailed(controller.snapshot()))
        assertNull(HostTexts.lampReason(controller.snapshot()))
        assertFalse("非空闲态没有可清的失败原因", controller.clearFailure())

        controller.fail("端口 7812 已被占用")
        assertTrue(HostTexts.lampFailed(controller.snapshot()))
        assertEquals(HostTexts.LAMP_FAILED, HostTexts.lampLabel(controller.snapshot()))
        assertEquals("端口 7812 已被占用", HostTexts.lampReason(controller.snapshot()))

        // 重试（开始新一轮启动）也会清掉上一次失败；成功监听时灯旁不显示任何原因。
        assertTrue(controller.beginStart("ABCD2345"))
        assertNull(controller.snapshot().failure)
        assertFalse(HostTexts.lampFailed(controller.snapshot()))
        assertEquals(HostTexts.LAMP_WAITING, HostTexts.lampLabel(controller.snapshot()))
        assertNull(HostTexts.lampReason(controller.snapshot()))
        assertTrue(controller.listening(7812))
        assertNull(HostTexts.lampReason(controller.snapshot()))
        controller.stopRequested()
        controller.stopped("用户断开")

        controller.fail("端口 7812 已被占用")
        assertTrue("改输入后清掉旧失败态", controller.clearFailure())
        assertFalse(HostTexts.lampFailed(controller.snapshot()))
        assertEquals(HostTexts.LAMP_IDLE, HostTexts.lampLabel(controller.snapshot()))
        assertNull(HostTexts.lampReason(controller.snapshot()))
        assertFalse("已经清过就不再报变化", controller.clearFailure())

        // 屏幕录制授权被拒走同一盏红灯与同一行原因。
        assertTrue(controller.beginConsent())
        assertTrue(controller.consentDenied(HostTexts.CONSENT_DENIED))
        assertTrue(HostTexts.lampFailed(controller.snapshot()))
        assertEquals(HostTexts.LAMP_FAILED, HostTexts.lampLabel(controller.snapshot()))
        assertEquals(HostTexts.CONSENT_DENIED, HostTexts.lampReason(controller.snapshot()))
    }

    @Test
    fun `状态机给出端口、被控对象与按钮`() {
        // 那句「一句话状态」已删（2026-12-13）：被控页不再印状态词（归底部状态条），
        // 页面只读这里的事实字段（端口 / 被控对象 / 失败原因）。断言因此改成钉字段本身。
        val controller = HostUiController()
        controller.beginStart("ABCD2345")
        assertEquals(HostUiController.State.WAITING, controller.state)
        assertNull("还没监听起来：端口未知，界面不许编一个", controller.snapshot().listeningPort)
        controller.listening(7812)
        assertEquals(7812, controller.snapshot().listeningPort)
        // 三态按钮（用户 2026-12-18）：无连接时是「等待连接」，有连接时才是「连接中」。
        assertEquals(HostTexts.BUTTON_WAITING, HostTexts.buttonLabel(controller.snapshot()))
        assertFalse(HostTexts.canStart(controller.snapshot()))
        assertTrue(HostTexts.canStop(controller.snapshot()))

        controller.clientConnected("Pixel")
        assertEquals("Pixel", controller.snapshot().clientLabel)
        assertEquals(HostUiController.State.CONTROLLING, controller.state)
        assertEquals(HostTexts.BUTTON_CONNECTED, HostTexts.buttonLabel(controller.snapshot()))

        controller.stopRequested()
        assertEquals(HostTexts.BUTTON_STOPPING, HostTexts.buttonLabel(controller.snapshot()))
        assertFalse(HostTexts.canStop(controller.snapshot()))
    }

    @Test
    fun `三态按钮的说明与读屏：每个相位都说清"再点一次会发生什么"`() {
        // 人审 finding 4（NYCD-285）：按下即断开这件事必须有说明，读屏用户也只能靠 description。
        // NYCD-493：说明精简为单行关键提示（机制解释与复述状态全删），逐相位钉住新文案。
        val controller = HostUiController()
        assertEquals("点按钮开始监听，主控端用配对码接入", HostTexts.listenHint(controller.snapshot()))
        assertEquals("开启监听：开始监听本机端口", HostTexts.buttonDescription(controller.snapshot()))

        controller.beginStart("ABCD2345")
        controller.listening(7812)
        assertEquals("再点一次停止监听", HostTexts.listenHint(controller.snapshot()))
        assertEquals("等待连接：再点一次停止监听", HostTexts.buttonDescription(controller.snapshot()))

        controller.clientConnected("Pixel")
        assertEquals("再点一次结束这次被控", HostTexts.listenHint(controller.snapshot()))
        assertEquals("连接中：再点一次结束这次被控", HostTexts.buttonDescription(controller.snapshot()))
    }

    @Test
    fun `被控端说明文案精简为单行关键提示`() {
        // NYCD-493：每个元素最多一行、只留操作必需的关键文字（去掉 SPKI、自签证书等机制解释）。
        assertEquals("会话指纹", HostTexts.FINGERPRINT_LABEL)
        assertEquals("主控端用它核对身份", HostTexts.FINGERPRINT_HINT)
        assertEquals("8 位字母数字", HostTexts.PAIR_CODE_HINT)
        assertEquals("请先填写配对码", HostTexts.PAIR_CODE_REQUIRED)
        assertEquals("端口须为 1–65535", HostTexts.PORT_INVALID)
        assertEquals("未获得屏幕录制授权", HostTexts.CONSENT_DENIED)

        val controller = HostUiController()
        assertFalse(HostTexts.listenHint(controller.snapshot()).contains("\n"))
        assertFalse(HostTexts.buttonDescription(controller.snapshot()).contains("\n"))
        controller.beginConsent()
        assertEquals("允许后自动开始监听", HostTexts.listenHint(controller.snapshot()))
        assertEquals("等待系统授权：允许后开始监听", HostTexts.buttonDescription(controller.snapshot()))
        controller.beginStart("ABCD2345")
        controller.stopRequested()
        assertEquals("正在停止…", HostTexts.listenHint(controller.snapshot()))
        assertEquals("正在停止", HostTexts.buttonDescription(controller.snapshot()))
    }

    @Test
    fun `红绿灯与三态按钮同源：四个相位各有自己的词`() {
        // 用户 2026-12-18：连接红绿灯必须与三态按钮读同一份状态，不许另造一份。
        // 这条用例逐相位对一遍，任何一格错位都会让"灯说在等、按钮说已连"这种假状态出现。
        val controller = HostUiController()
        assertEquals(HostTexts.LAMP_IDLE, HostTexts.lampLabel(controller.snapshot()))

        controller.beginStart("ABCD2345")
        assertEquals(HostTexts.LAMP_WAITING, HostTexts.lampLabel(controller.snapshot()))

        controller.listening(7812)
        assertEquals(HostTexts.LAMP_WAITING, HostTexts.lampLabel(controller.snapshot()))

        controller.clientConnected("Pixel")
        assertEquals(HostTexts.LAMP_CONNECTED, HostTexts.lampLabel(controller.snapshot()))

        controller.stopRequested()
        assertEquals(HostTexts.LAMP_STOPPING, HostTexts.lampLabel(controller.snapshot()))

        controller.stopped("用户断开")
        assertEquals(HostTexts.LAMP_IDLE, HostTexts.lampLabel(controller.snapshot()))
    }

    @Test
    fun `三态按钮：未监听是开启监听，等连接，有连接，最后停止`() {
        // 用户 2026-12-18 定的三态：开启监听（蓝）→ 等待连接（红）→ 连接中（绿）。
        // 名字与状态一一对应，任何一格错位都会让用户把"没人连"读成"有人正在操作我"。
        val controller = HostUiController()
        assertEquals(HostTexts.BUTTON_START, HostTexts.buttonLabel(controller.snapshot()))
        // 未监听时没有当前码：Kotlin 会把 (String?, String) 解析成 JUnit 的 (message, object) 重载，
        // 所以这里不带 message（否则断言变成"消息字符串必须为 null"）。
        assertNull(controller.snapshot().activePairCode)

        controller.beginStart("ABCD2345")
        assertEquals(HostTexts.BUTTON_WAITING, HostTexts.buttonLabel(controller.snapshot()))
        assertEquals("ABCD-2345", controller.snapshot().activePairCode)

        controller.listening(7812)
        assertEquals(HostTexts.BUTTON_WAITING, HostTexts.buttonLabel(controller.snapshot()))

        controller.clientConnected("Pixel")
        assertEquals(HostTexts.BUTTON_CONNECTED, HostTexts.buttonLabel(controller.snapshot()))

        // 会话结束回到 IDLE（一张 projection 授权只能服务一条会话），按钮必须回到「开启监听」。
        controller.clientClosed("对端断开")
        assertEquals(HostTexts.BUTTON_START, HostTexts.buttonLabel(controller.snapshot()))
        assertNull(controller.snapshot().listeningPort)
    }

    @Test
    fun `配对码生成长度与字符集符合生成口径`() {
        val code = HostPairCode.generate()
        assertEquals(8, code.length)
        assertTrue(code.all { it in "23456789ABCDEFGHJKMNPQRSTUVWXYZ" })
        assertTrue(HostPairCode.isValid(code))
        assertEquals("ABCD-2345", HostPairCode.display("abcd2345"))
        // 受理侧（用户 2026-12-09 定）：≥ 6 位、字符不限 —— 下划线这类特殊字符原样保留。
        assertEquals("ABCD_234", HostPairCode.normalize("abcd_234"))
        assertTrue(HostPairCode.isValid("123456"))
        assertTrue(HostPairCode.isValid("abc!#123"))
        assertFalse("含 @ 的码不能用：它是连接串分隔符", HostPairCode.isValid("abc@#123"))
        assertFalse("不够长才是反例", HostPairCode.isValid("ABC"))
    }

    @Test
    fun `通知文案点名断开动作`() {
        assertEquals("NYCDesk 被控中 · 点按断开", HostTexts.NOTIFICATION_TITLE)
        assertEquals("端口 7812 · 点按断开", HostTexts.notificationText(7812))
    }
}
