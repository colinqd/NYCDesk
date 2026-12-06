package com.nycdesk.server

import com.nycdesk.server.core.ManagedProcess
import com.nycdesk.server.core.PlatformCompat
import com.nycdesk.server.core.ProcessSink
import com.nycdesk.server.core.RuntimeProcessRunner
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder
import java.io.File

/**
 * 版本分叉的期望表。
 *
 * 为什么要按 21/23/26/33/35 逐档写死：本卡的目标是「老手机也能装」，而 21-25 上
 * 通知渠道、`startForegroundService`、运行时权限、免电池优化全都不存在。只测当前这台
 * 机器的 SDK 等于什么都没测（真机是 33+，它会全绿）。
 */
class PlatformCompatTest {

    @Test
    fun `启动前台服务的方式按 26 分界`() {
        assertEquals(PlatformCompat.ServiceStart.START_SERVICE, PlatformCompat.serviceStart(21))
        assertEquals(PlatformCompat.ServiceStart.START_SERVICE, PlatformCompat.serviceStart(23))
        assertEquals(PlatformCompat.ServiceStart.START_SERVICE, PlatformCompat.serviceStart(25))
        assertEquals(PlatformCompat.ServiceStart.START_FOREGROUND_SERVICE, PlatformCompat.serviceStart(26))
        assertEquals(PlatformCompat.ServiceStart.START_FOREGROUND_SERVICE, PlatformCompat.serviceStart(33))
        assertEquals(PlatformCompat.ServiceStart.START_FOREGROUND_SERVICE, PlatformCompat.serviceStart(35))
    }

    @Test
    fun `通知渠道只在 26 以上存在`() {
        assertEquals(false, PlatformCompat.needsNotificationChannel(21))
        assertEquals(false, PlatformCompat.needsNotificationChannel(25))
        assertEquals(true, PlatformCompat.needsNotificationChannel(26))
        assertEquals(true, PlatformCompat.needsNotificationChannel(35))
    }

    @Test
    fun `POST_NOTIFICATIONS 运行时权限从 33 开始`() {
        assertEquals(false, PlatformCompat.needsPostNotificationsPermission(21))
        assertEquals(false, PlatformCompat.needsPostNotificationsPermission(26))
        assertEquals(false, PlatformCompat.needsPostNotificationsPermission(32))
        assertEquals(true, PlatformCompat.needsPostNotificationsPermission(33))
        assertEquals(true, PlatformCompat.needsPostNotificationsPermission(35))
    }

    @Test
    fun `运行时权限 API 从 23 开始`() {
        assertEquals(false, PlatformCompat.usesRuntimePermissions(21))
        assertEquals(false, PlatformCompat.usesRuntimePermissions(22))
        assertEquals(true, PlatformCompat.usesRuntimePermissions(23))
        assertEquals(true, PlatformCompat.usesRuntimePermissions(35))
    }

    @Test
    fun `免电池优化只在 23 以上存在`() {
        assertEquals(false, PlatformCompat.supportsBatteryOptimizationExemption(21))
        assertEquals(false, PlatformCompat.supportsBatteryOptimizationExemption(22))
        assertEquals(true, PlatformCompat.supportsBatteryOptimizationExemption(23))
        assertEquals(true, PlatformCompat.supportsBatteryOptimizationExemption(35))
    }

    @Test
    fun `PendingIntent 的不可变标志按 23 分界`() {
        assertEquals(0, PlatformCompat.pendingIntentFlags(21))
        assertEquals(0, PlatformCompat.pendingIntentFlags(22))
        assertEquals(PlatformCompat.FLAG_IMMUTABLE, PlatformCompat.pendingIntentFlags(23))
        assertEquals(PlatformCompat.FLAG_IMMUTABLE, PlatformCompat.pendingIntentFlags(35))
    }

    @Test
    fun `撤销前台服务的带参重载按 24 分界`() {
        assertFalse(PlatformCompat.usesStopForegroundFlags(21))
        assertFalse(PlatformCompat.usesStopForegroundFlags(23))
        assertTrue(PlatformCompat.usesStopForegroundFlags(24))
        assertTrue(PlatformCompat.usesStopForegroundFlags(35))
    }

    @Test
    fun `重写的平台常量必须与 AOSP 数值一致`() {
        // 这两个值在源文件里是手写的（直接引用平台字段会让 lint 报 NewApi），
        // 所以用一条断言钉住它们：写错就会在真机上表现为「通知点了没反应 / 撤销不掉」。
        assertEquals(0x04000000, PlatformCompat.FLAG_IMMUTABLE)
        assertEquals(26, PlatformCompat.MIN_SDK_NOTIFICATION_CHANNEL)
        assertEquals(26, PlatformCompat.MIN_SDK_FOREGROUND_SERVICE)
        assertEquals(23, PlatformCompat.MIN_SDK_RUNTIME_PERMISSIONS)
        assertEquals(23, PlatformCompat.MIN_SDK_BATTERY_OPTIMIZATION)
        assertEquals(23, PlatformCompat.MIN_SDK_PENDING_INTENT_IMMUTABLE)
        assertEquals(24, PlatformCompat.MIN_SDK_STOP_FOREGROUND_REMOVE)
        assertEquals(33, PlatformCompat.MIN_SDK_POST_NOTIFICATIONS)
    }
}

/**
 * 21 上能用的进程探活方式（`exitValue()` + 轮询）必须真的能观察到退出。
 *
 * 这条用**真进程**跑：假进程证明不了「没有 isAlive() 的平台上还认得出进程死了」——
 * 而那正是 21 与 26 之间唯一的行为差异所在。
 */
class ProcessRunnerCompatTest {

    @get:Rule
    val temp = TemporaryFolder()

    private class Sink : ProcessSink {
        val lines = mutableListOf<String>()
        val exits = mutableListOf<Int>()

        override fun line(source: String, text: String) {
            synchronized(lines) { lines += text }
        }

        override fun exited(source: String, code: Int) {
            synchronized(exits) { exits += code }
        }
    }

    @Test
    fun `真进程退出后 isAlive 变 false 且退出码与输出都被收到`() {
        val sink = Sink()
        val runner = RuntimeProcessRunner()
        val windows = (System.getProperty("os.name") ?: "").lowercase().contains("win")
        val command = if (windows) {
            listOf("cmd", "/c", "echo hello-from-test")
        } else {
            listOf("sh", "-c", "echo hello-from-test")
        }
        val process: ManagedProcess = runner.start("probe", command, emptyMap(), temp.root, sink)
        val deadline = System.currentTimeMillis() + 5000
        while (System.currentTimeMillis() < deadline && process.isAlive()) {
            Thread.sleep(10)
        }
        assertFalse("进程已经退出，isAlive 必须为 false（21 上靠 exitValue 判断）", process.isAlive())
        val exitDeadline = System.currentTimeMillis() + 2000
        while (System.currentTimeMillis() < exitDeadline && sink.exits.isEmpty()) {
            Thread.sleep(10)
        }
        assertEquals(listOf(0), sink.exits)
        assertTrue(sink.lines.toString(), sink.lines.any { it.contains("hello-from-test") })
    }

    @Test
    fun `停止一个还在跑的进程时 destroy 之后 isAlive 变 false`() {
        val sink = Sink()
        val runner = RuntimeProcessRunner()
        val windows = (System.getProperty("os.name") ?: "").lowercase().contains("win")
        val command = if (windows) {
            listOf("cmd", "/c", "ping", "-n", "30", "127.0.0.1")
        } else {
            listOf("sh", "-c", "sleep 30")
        }
        val process = runner.start("long", command, emptyMap(), temp.root, sink)
        assertTrue("刚起来的进程应该是活的", process.isAlive())
        val stopped = process.stop(graceMs = 2000)
        assertTrue("destroy() 之后进程必须退出", stopped)
        assertFalse(process.isAlive())
    }
}
