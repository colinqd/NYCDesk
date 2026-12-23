package com.nycdesk.app.connect

/**
 * 连接页 intent 预填 —— **release 源集**。
 *
 * 生产构建不读取任何 intent 自动化参数（`host/port/pin/session_pin/code/srp_code/
 * direct_host/direct_code/auto_connect/diag_gesture`）。与 [com.nycdesk.app.net.DevTrust]
 * 同一套闸门：不是运行期开关，而是这些解析代码根本不被编进生产包 —— 导出的 MainActivity
 * 收到任意应用发来的显式 intent 时，服务器列表、直连目标与控件状态一律不变，
 * 也不存在「把攻击者 host + pin 落盘并自动连接」的路径。
 */
object IntentPrefill {

    /** release 构建忽略全部 intent extras（参数只为与 debug 源集保持同一签名）。 */
    @Suppress("UnusedParameter")
    fun apply(form: ConnectFormController, intent: android.content.Intent?) = Unit
}
