package com.nycdesk.app.connect

import android.content.Intent
import android.util.Log
import com.nycdesk.app.net.ConnectCode
import com.nycdesk.app.net.DirectTargetBook
import com.nycdesk.app.net.PinHex
import com.nycdesk.app.net.ServerBook

/**
 * 连接页 intent 预填 —— **debug 源集专用**。
 *
 * 这个文件在 `src/debug/` 里：release 构建用的是 `src/release/.../IntentPrefill.kt`，
 * 那份是空操作，连 `getStringExtra` 都不存在。导出的 MainActivity 在 release 构建里
 * 收到任意应用发来的 `host/port/pin/session_pin/code/auto_connect/...` 时，服务器列表、
 * 直连目标与界面控件一律不变 —— 这是靠**源集**保证的，不是靠运行期判断（同 DevTrust）。
 */
object IntentPrefill {

    /** 读 extras 并把结果写进服务器/直连列表、通知界面。只给 `ConnectFormController` 调用。 */
    fun apply(form: ConnectFormController, intent: Intent?) {
        if (intent == null) return
        var connectText: String? = null
        // 连接串（`--es connect 'ABCD-1234@主机:端口'`）：真机联调、扫码回调都走这一个入口。
        // 带服务器的串在界面上只属于「直连」页，信令这一页只收码 —— 所以 intent 这条
        // 自动化入口也照同一条规矩拆开：服务器写进列表并选中，字段里只留码。
        // 不拆的话，`--es connect 'CODE@server:port'` 会被上面的防线挡下来，联调直接失效。
        intent.getStringExtra("connect")?.let { raw ->
            val parsed = runCatching { ConnectCode.parse(raw) }.getOrNull()
            if (parsed?.carriesServer == true) {
                parsed.server?.let { server ->
                    form.selectServer(
                        ServerBook.upsert(
                            form.serverBook,
                            ServerBook.Entry(server.host, server.port),
                            System.currentTimeMillis(),
                        ),
                        persist = true,
                    )
                }
                connectText = parsed.code.orEmpty()
            } else {
                connectText = raw
            }
        }
        // 地址与 pin（`--es host --es port --es pin`）：地址没有输入框了，这一组 extras 的语义
        // 就是「把这台加进列表并选中」（自动化脚本与联调都靠它）。pin 只跟着**同一个地址**落盘：
        // 旧实现把它放在一个不分地址的框里，现场 NYCD-143 因此把一台机器的 pin 用到了另一台上。
        prefillServerFromIntent(form, intent)
        // 直连（NYCD-163）：`--es mode direct --es direct_host 192.168.1.10 --es direct_code ABCD-2345`。
        // 只预填、不自动连 —— 与上面 `connect` 那条同一个规矩。
        // 自动化/联调入口：直连目标没有输入框了，带进来的地址就**存进列表并选中**，
        // 否则 `--es direct_host` 这条既有流程会静默失效。
        var modeDirect = false
        intent.getStringExtra("direct_host")?.let { host ->
            val port = intent.getIntExtra("direct_port", 0).takeIf { it in 1..65535 } ?: form.ui.defaultPort()
            val entry = runCatching { DirectTargetBook.fromInput(null, host, port.toString()) }.getOrNull()
            if (entry != null) {
                form.selectDirectTarget(DirectTargetBook.upsert(form.directBook, entry), persist = true)
            }
            modeDirect = true
        }
        form.ui.applyPrefill(
            ConnectPrefill(
                connectText = intent.getStringExtra("code") ?: connectText,
                // 会话通道的服务端 pin：真机联调时用 `--es session_pin <64 hex>` 传，
                // 免得在手机上逐个字符敲 64 位 hex（敲错的表现只是 TLS_PIN_MISMATCH）。
                sessionPin = intent.getStringExtra("session_pin"),
                directCode = intent.getStringExtra("direct_code"),
                modeDirect = modeDirect,
                autoConnect = intent.getBooleanExtra("auto_connect", false),
                // 可选：直连场景被控端开了 --require-code 时，用 srp_code 做会话层 SRP-6a 握手。
                srpCode = intent.getStringExtra("srp_code"),
                // 手势诊断（默认关）：`--ez diag_gesture true` 起会话，自动化就能直接录判定值。
                // 顶部诊断信息条不跟着开 —— 它有自己的按钮开关（COL-80）。
                diagGesture = intent.getBooleanExtra("diag_gesture", false),
            ),
        )
    }

    /**
     * `--es host --es port --es pin`：把这台写进列表并选中。
     *
     * 写坏的值不当场连：pin 格式不对只记一行日志并丢弃 pin（地址仍然可用，只是「缺 pin，
     * 不能使用」），地址不合法则整条忽略 —— 让自动化拿到一条看得懂的结果，而不是一个静默的空操作。
     */
    private fun prefillServerFromIntent(form: ConnectFormController, intent: Intent) {
        val host = intent.getStringExtra("host")?.trim().orEmpty()
        val port = intent.getIntExtra("port", 0)
        if (host.isEmpty() || port !in 1..65535) return
        val server = try {
            ConnectCode.parseServerText("$host:$port")
        } catch (e: ConnectCode.FormatException) {
            Log.w(ConnectFormController.TAG, "intent.server.ignored reason=${e.message}")
            return
        }
        val identity = try {
            PinHex.normalize(intent.getStringExtra("pin"))
        } catch (e: IllegalArgumentException) {
            Log.w(ConnectFormController.TAG, "intent.identity.ignored addr=${server.addr} reason=${e.message}")
            null
        }
        form.selectServer(
            ServerBook.upsert(
                form.serverBook,
                ServerBook.Entry(server.host, server.port, pin = identity),
                System.currentTimeMillis(),
            ),
            persist = true,
        )
        // 只记「有没有身份」，不记值本身：身份指纹是安全材料，`secret` 门禁对此零容忍。
        Log.i(ConnectFormController.TAG, "intent.server addr=${server.addr} identity=${identity != null}")
    }
}
