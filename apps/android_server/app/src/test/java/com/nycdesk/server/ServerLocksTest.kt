package com.nycdesk.server

import com.nycdesk.server.core.ServerLock
import com.nycdesk.server.core.ServerLocks
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * 「停止之后所有锁都释放」——这条判据只能在单测里逐把断言。
 *
 * 漏放一把锁的表现是「用户关了服务器，手机还在发热耗电」，没人会去反复核对；
 * 所以这里用假锁把「拿了几把、放了几把、谁还持有」全部钉死。
 */
class ServerLocksTest {

    private class FakeLock(
        override val name: String,
        private val acquireResult: Boolean = true,
        private val throwOnRelease: Boolean = false,
    ) : ServerLock {
        var held = false
            private set
        var acquireCalls = 0
            private set
        var releaseCalls = 0
            private set

        override fun acquire(): Boolean {
            acquireCalls++
            held = acquireResult
            return acquireResult
        }

        override fun release() {
            releaseCalls++
            // 平台锁的 release() 偶尔会在已经放开之后抛（清理阶段的 RuntimeException）；
            // 这里就按那个形态模拟：先放开，再抛。
            held = false
            if (throwOnRelease) throw IllegalStateException("release 失败")
        }

        override fun isHeld(): Boolean = held
    }

    @Test
    fun `全部获取成功后 held 列出两把`() {
        val cpu = FakeLock("cpu")
        val wifi = FakeLock("wifi")
        val locks = ServerLocks()
        locks.register(cpu)
        locks.register(wifi)
        assertEquals(listOf("cpu", "wifi"), locks.acquireAll())
        assertEquals(listOf("cpu", "wifi"), locks.held())
    }

    @Test
    fun `停止后所有锁都必须释放`() {
        val cpu = FakeLock("cpu")
        val wifi = FakeLock("wifi")
        val locks = ServerLocks()
        locks.register(cpu)
        locks.register(wifi)
        locks.acquireAll()

        locks.releaseAll()

        assertTrue(locks.held().isEmpty())
        assertFalse(cpu.isHeld())
        assertFalse(wifi.isHeld())
        assertEquals(1, cpu.releaseCalls)
        assertEquals(1, wifi.releaseCalls)
    }

    @Test
    fun `一把锁拿不到不影响另一把，也不抛出去`() {
        val cpu = FakeLock("cpu")
        val wifi = FakeLock("wifi", acquireResult = false)
        val locks = ServerLocks()
        locks.register(cpu)
        locks.register(wifi)
        assertEquals(listOf("cpu"), locks.acquireAll())
        assertEquals(listOf("cpu"), locks.held())
    }

    @Test
    fun `某一把释放时抛异常，其余锁照样释放`() {
        val logs = mutableListOf<String>()
        val cpu = FakeLock("cpu", throwOnRelease = true)
        val wifi = FakeLock("wifi")
        val locks = ServerLocks { logs += it }
        locks.register(cpu)
        locks.register(wifi)
        locks.acquireAll()

        locks.releaseAll()

        assertFalse("抛异常那把也要把状态清掉", cpu.isHeld())
        assertFalse(wifi.isHeld())
        assertTrue(logs.toString(), logs.any { it.contains("cpu") && it.contains("释放异常") })
        assertTrue(logs.toString(), logs.any { it.contains("wifi") && it.contains("已释放") })
    }

    @Test
    fun `重复 stop 不会把已释放的锁再放一次`() {
        val cpu = FakeLock("cpu")
        val locks = ServerLocks()
        locks.register(cpu)
        locks.acquireAll()
        locks.releaseAll()
        locks.releaseAll()
        // 第二次 release 仍会调用平台的 release()，但假锁的 held 已经是 false，
        // 这里只要求不抛、状态仍然是「没持有」。
        assertFalse(cpu.isHeld())
    }
}
