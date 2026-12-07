package com.nycdesk.server

import com.nycdesk.server.core.LaunchPlan
import com.nycdesk.server.core.LogRing
import com.nycdesk.server.core.ManagedProcess
import com.nycdesk.server.core.ProcessRunner
import com.nycdesk.server.core.ProcessSink
import com.nycdesk.server.core.ServerController
import com.nycdesk.server.core.ServerLaunch
import com.nycdesk.server.core.ServerPorts
import com.nycdesk.server.core.ServerState
import com.nycdesk.server.core.StartOutcome
import com.nycdesk.server.support.FakeProbe
import com.nycdesk.server.support.FakeRunner
import org.junit.Assert.*
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder
import java.io.File

class ServerControllerTest {

    @get:Rule
    val temp = TemporaryFolder()

    private val log = LogRing(500)
    private val probe = FakeProbe()
    private val ports = ServerPorts()

    private fun launch(withRelay: Boolean = true): ServerLaunch = ServerLaunch(
        plan = LaunchPlan(
            certificate = listOf("cert", "-out", "tls"),
            signaling = listOf("signaling", "-listen", "127.0.0.1:9443"),
            relay = if (withRelay) listOf("relay", "-listen", "127.0.0.1:9444") else null,
            muxd = listOf("muxd", "-listen", "0.0.0.0:8443"),
            advertisedHost = if (withRelay) "aisvr.asia" else null,
            advertisedPort = if (withRelay) 8443 else null,
        ),
        ports = ports,
        ipv6 = false,
        workDir = temp.root,
        env = mapOf("NYCDESK_RELAY_SECRET" to "a".repeat(64)),
        advertisedHost = if (withRelay) "aisvr.asia" else null,
    )

    private fun controller(runner: FakeRunner, timeoutMs: Long = 8000) =
        ServerController(runner, probe, log, readyTimeoutMs = timeoutMs)

    @Test
    fun `三条进程按 信令 中继 入口 的顺序拉起并进入运行中`() {
        val runner = FakeRunner()
        val controller = controller(runner)
        val outcome = controller.start(launch())
        assertEquals(StartOutcome.Started, outcome)
        assertEquals(listOf("signaling", "relay", "muxd"), runner.started.map { it.name })
        assertTrue(controller.state is ServerState.Running)
        // 环境变量只在这一处进进程：中继密钥不进命令行。
        assertTrue(runner.envs.all { it["NYCDESK_RELAY_SECRET"] == "a".repeat(64) })
        assertTrue(log.asText(), log.asText().contains("运行中"))
    }

    @Test
    fun `中继关闭时只起信令与入口两件`() {
        // 没有对外入口 ⇒ 中继不启动。这里是「用户没填」那种配置在控制器层面的形态：
        // 两件进程、状态照常进 Running、日志说明中继没启用（而不是报启动失败）。
        val runner = FakeRunner()
        val controller = controller(runner)
        val outcome = controller.start(launch(withRelay = false))

        assertEquals(StartOutcome.Started, outcome)
        assertEquals(listOf("signaling", "muxd"), runner.started.map { it.name })
        assertTrue(controller.state is ServerState.Running)
        assertTrue(log.asText(), log.asText().contains("中继未启用"))
        assertFalse(runner.started.first { it.name == "muxd" }.argv.contains("-relay"))
    }

    @Test
    fun `停止之后进程真的没了`() {
        val runner = FakeRunner()
        val controller = controller(runner)
        controller.start(launch())

        controller.stop()

        assertEquals(ServerState.Stopped, controller.state)
        for (process in runner.started) {
            assertFalse("${process.name} 在停止后还活着", process.isAlive())
            assertEquals("${process.name} 应该被停一次", 1, process.stopCalls)
        }
        assertTrue(controller.components().isEmpty())
    }

    @Test
    fun `停止顺序先入口后后端`() {
        val order = mutableListOf<String>()
        val runner = FakeRunner()
        val controller = controller(runner)
        controller.start(launch())
        // 用日志里的停止顺序断言：控制器按 STOP_ORDER 遍历，写入日志的就是实际顺序。
        controller.stop()
        val stopLines = log.snapshot().filter { it.contains("event=component_stop") }
        assertEquals(3, stopLines.size)
        order += stopLines.map { line -> listOf("muxd", "relay", "signaling").first { line.contains("name=$it ") } }
        assertEquals(listOf("muxd", "relay", "signaling"), order)
    }

    @Test
    fun `某个组件启动即退出时整体失败并且已起的被收掉`() {
        val runner = FakeRunner { process ->
            if (process.name == "signaling") {
                process.emit("signaling 参数错误：--tls-cert 与 --tls-key 必须同时提供")
                process.exit(2)
            } else {
                FakeRunner.readyLine(process.name)?.let(process::emit)
            }
        }
        val controller = controller(runner)
        val outcome = controller.start(launch())

        assertTrue(outcome is StartOutcome.Failed)
        val message = (outcome as StartOutcome.Failed).message
        assertTrue(message, message.contains("signaling 启动即退出（code=2）"))
        assertTrue("失败原因里要带上游日志：$message", message.contains("--tls-cert"))
        assertTrue(controller.state is ServerState.Failed)
        assertTrue("失败后不能留下孤儿进程", runner.started.none { it.isAlive() })
        // 「掉线时能指认是哪个组件退的」：退出必须留下带 exit= 的一行，而不是只有一句"失败"。
        assertTrue(log.asText(), log.asText().contains("event=component_exit name=signaling exit="))
    }

    @Test
    fun `端口被占时一个进程都不起`() {
        probe.occupy("tcp", "0.0.0.0", 8443)
        val runner = FakeRunner()
        val controller = controller(runner)
        val outcome = controller.start(launch())

        assertTrue(outcome is StartOutcome.Rejected)
        assertTrue((outcome as StartOutcome.Rejected).conflicts.any { it.port == 8443 })
        assertTrue(runner.started.isEmpty())
        assertTrue(controller.state is ServerState.Failed)
    }

    @Test
    fun `运行中某个组件意外退出会把剩下的收掉并置为失败`() {
        val runner = FakeRunner()
        val controller = controller(runner)
        controller.start(launch())
        assertEquals(ServerState.Running, controller.state)

        runner.byName("muxd").exit(1)

        val state = controller.state
        assertTrue("实际状态：$state", state is ServerState.Failed)
        assertTrue((state as ServerState.Failed).message.contains("muxd 意外退出（code=1）"))
        // 收剩下的发生在另一个线程里，等它落地（最多 1 秒）。
        val deadline = System.currentTimeMillis() + 1000
        while (System.currentTimeMillis() < deadline && controller.components().isNotEmpty()) {
            Thread.sleep(10)
        }
        assertTrue(controller.components().isEmpty())
        assertFalse(runner.byName("signaling").isAlive())
    }

    @Test
    fun `没有就绪行但进程还活着时按运行中处理并记一行`() {
        val runner = FakeRunner { /* 什么都不打印 */ }
        val controller = controller(runner, timeoutMs = 120)
        val outcome = controller.start(launch())
        assertEquals(StartOutcome.Started, outcome)
        assertTrue(log.asText(), log.asText().contains("没有就绪行"))
    }

    @Test
    fun `重复启动会被拒绝而不是起第二套进程`() {
        val runner = FakeRunner()
        val controller = controller(runner)
        controller.start(launch())
        val again = controller.start(launch())
        assertTrue(again is StartOutcome.Failed)
        assertEquals(3, runner.started.size)
    }

    @Test
    fun `停止后再启动能起一套新的进程`() {
        val runner = FakeRunner()
        val controller = controller(runner)
        controller.start(launch())
        controller.stop()
        assertEquals(StartOutcome.Started, controller.start(launch()))
        assertEquals(6, runner.started.size)
        assertTrue(controller.state is ServerState.Running)
    }

    @Test
    fun `进程起不来时给出二进制缺失的解释`() {
        val runner = object : com.nycdesk.server.core.ProcessRunner {
            override fun start(
                name: String,
                argv: List<String>,
                env: Map<String, String>,
                dir: File,
                sink: com.nycdesk.server.core.ProcessSink,
            ): com.nycdesk.server.core.ManagedProcess = throw java.io.IOException("Cannot run program")
        }
        val failing = ServerController(runner, probe, log, readyTimeoutMs = 200)
        val outcome = failing.start(launch())
        assertTrue(outcome is StartOutcome.Failed)
        assertTrue((outcome as StartOutcome.Failed).message.contains("二进制缺失或不可执行"))
    }
}
