package com.nycdesk.server.core

/**
 * 一条「让进程活得更久」的系统锁（wake lock / wifi lock）。
 *
 * 抽成接口是为了可测：真锁要一台设备才拿得到，而「停止之后所有锁都释放」这条判据
 * 必须在单测里逐条断言 —— 漏放一把锁的表现是「用户关了服务器，手机还在发热耗电」，
 * 那种问题没人会去反复核对。
 */
interface ServerLock {
    val name: String

    /** 返回是否真的持有（系统可能因为权限/资源拒绝）。 */
    fun acquire(): Boolean

    fun release()

    fun isHeld(): Boolean
}

/**
 * 一组锁的统一生命周期：一起拿、一起放、随时可查。
 *
 * 为什么不用裸的 WakeLock 字段：本卡要同时持两把（CPU + Wi-Fi），以后可能更多；
 * 每多一把就多一个"忘了在停止路径里 release"的机会，而这正是要防的东西。
 */
class ServerLocks(private val log: (String) -> Unit = {}) {
    private val locks = mutableListOf<ServerLock>()

    fun register(lock: ServerLock) = synchronized(locks) { locks.add(lock) }

    /** 逐把拿，失败只记日志（拿不到 Wi-Fi 锁不该让服务器起不来）。 */
    fun acquireAll(): List<String> {
        val acquired = mutableListOf<String>()
        for (lock in snapshot()) {
            val ok = runCatching { lock.acquire() }.getOrDefault(false)
            log("锁 ${lock.name}：${if (ok) "已持有" else "获取失败"}")
            if (ok) acquired.add(lock.name)
        }
        return acquired
    }

    /** 逐把放，异常吞掉但记日志：停止路径不允许因为一把锁失败而中断。 */
    fun releaseAll() {
        for (lock in snapshot()) {
            val wasHeld = runCatching { lock.isHeld() }.getOrDefault(false)
            runCatching { lock.release() }.onFailure { log("锁 ${lock.name} 释放异常：${it.message}") }
            if (wasHeld) {
                log("锁 ${lock.name}：已释放")
            }
        }
    }

    fun held(): List<String> = snapshot()
        .filter { runCatching { it.isHeld() }.getOrDefault(false) }
        .map { it.name }

    private fun snapshot(): List<ServerLock> = synchronized(locks) { locks.toList() }
}
