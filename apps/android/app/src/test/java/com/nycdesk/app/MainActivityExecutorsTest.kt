package com.nycdesk.app

import com.nycdesk.app.support.MainActivitySource
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * F-12：`fileIo` 线程池必须可随 Activity 销毁收掉，且线程是命名守护线程。
 *
 * 为什么读源码：JVM 单测建不出真 MainActivity（会起 socket/前台服务），而漏掉
 * shutdownNow 的后果是每次重建泄漏一条非守护线程。
 */
class MainActivityExecutorsTest {

    @Test
    fun `fileIo 线程是命名守护线程且 onDestroy 会 shutdownNow`() {
        val main = MainActivitySource.textOf("MainActivity.kt")
        val decl = MainActivitySource.sectionIn(main, "private val fileIo", "// 被控端设备 id")
        assertTrue("fileIo 必须用守护线程工厂：$decl", decl.contains("isDaemon = true"))
        assertTrue("fileIo 线程必须有名字：$decl", decl.contains("nycdesk-file-io"))
        val destroy = MainActivitySource.section("override fun onDestroy()", "internal fun isCameraCanvasInitialized(")
        assertTrue("onDestroy 必须 shutdownNow fileIo", destroy.contains("fileIo.shutdownNow()"))
    }
}
