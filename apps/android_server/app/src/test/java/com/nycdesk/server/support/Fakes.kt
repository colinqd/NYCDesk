package com.nycdesk.server.support

import com.nycdesk.server.core.ManagedProcess
import com.nycdesk.server.core.PortProbe
import com.nycdesk.server.core.ProcessRunner
import com.nycdesk.server.core.ProcessSink
import java.io.File

/**
 * 单测用的假端口探针：按 (协议, 主机, 端口) 精确地「占住」某个口。
 *
 * 用假探针而不是真绑口的原因是控制器要覆盖「入口被占」「STUN 备用端口被占」这类分支，
 * 真绑在 CI 上会互相抢端口；而探针本身有没有真的在探测，由 [RealPortProbeTest] 单独证明。
 */
class FakeProbe : PortProbe {
    private val busy = mutableMapOf<String, String>()

    fun occupy(protocol: String, host: String, port: Int, reason: String = "Address already in use") {
        busy[key(protocol, host, port)] = reason
    }

    override fun tcp(host: String, port: Int): String? = busy[key("tcp", host, port)]

    override fun udp(host: String, port: Int): String? = busy[key("udp", host, port)]

    private fun key(protocol: String, host: String, port: Int) = "$protocol://$host:$port"
}

/** 一条假进程：由测试决定它何时打印就绪行、何时退出。 */
class FakeProcess(
    override val name: String,
    private val sink: ProcessSink,
    val argv: List<String>,
    var pidValue: Long = 4200,
) : ManagedProcess {
    @Volatile
    var alive: Boolean = true
        private set

    var stopCalls: Int = 0
        private set

    /** 停止时是否「乖乖退出」；false 用来模拟宽限期到了还活着、需要强杀。 */
    var exitsOnStop: Boolean = true

    override val pid: Long get() = pidValue

    override fun isAlive(): Boolean = alive

    override fun stop(graceMs: Long): Boolean {
        stopCalls++
        if (!exitsOnStop) {
            alive = false
            return false
        }
        alive = false
        return true
    }

    fun emit(line: String) = sink.line(name, line)

    /** 进程自己退出（例如端口被占时 Go 打印一行然后 exit 2）。 */
    fun exit(code: Int) {
        alive = false
        sink.exited(name, code)
    }
}

/**
 * 假进程启动器。
 *
 * [onStart] 在 `runner.start` 返回**之前**执行 —— 就绪行的语义就是「进程一起来就打」，
 * 这样控制器拿到的状态与真进程一致（先有进程对象，再有日志行）。
 */
class FakeRunner(
    private val onStart: (FakeProcess) -> Unit = { process -> readyLine(process.name)?.let(process::emit) },
) : ProcessRunner {
    val started = mutableListOf<FakeProcess>()
    val envs = mutableListOf<Map<String, String>>()

    override fun start(
        name: String,
        argv: List<String>,
        env: Map<String, String>,
        dir: File,
        sink: ProcessSink,
    ): ManagedProcess {
        val process = FakeProcess(name, sink, argv, pidValue = 4200L + started.size)
        started += process
        envs += env
        onStart(process)
        return process
    }

    fun byName(name: String): FakeProcess = started.first { it.name == name }

    companion object {
        /** 与三个 Go 入口实际打印的就绪行同形（见 docs/ingress.md §3.3 与 relay/app 的日志）。 */
        fun readyLine(name: String): String? = when (name) {
            // 真机日志里的那一行就是 `ready=127.0.0.1:9443`（server/signaling/internal/app/launch.go:262）
            "signaling" -> "ready=127.0.0.1:9443"
            "relay" -> "event=relay_ready listen=127.0.0.1:9444 chunk=32768 queue=4 idle=1m0s"
            "muxd" -> "event=muxd_ready listen=0.0.0.0:8443 signaling=127.0.0.1:9443 tunnel=off relay=127.0.0.1:9444"
            else -> null
        }
    }
}
