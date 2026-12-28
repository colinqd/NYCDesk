package com.nycdesk.app.connect

import android.content.SharedPreferences

/**
 * 直连配对码的**按端点留存**（用户 457 一轮反馈：首次配对成功后，后续连接免码）。
 *
 * 口径对齐信令路径的 CON-05 先例（记住上次成功的码）：码是 SRP 口令，被控端码不变时
 * 留存即免输；存的是应用私有 SharedPreferences，不进任何日志/报告/诊断串。按端点分开存
 * —— 不同被控端的码互不相干。测试宿主每次换码（--require-code-file 轮换）是测试环境
 * 的事，存过的码连不上时由调用方按「身份类失败」清掉重来（[forget]）。
 */
class DirectCodeStore(private val prefs: SharedPreferences) {

    /** 读端点的留存码；没记过 = 空串（界面据此留空输入框让用户手输）。 */
    fun get(addr: String): String = prefs.getString(KEY_PREFIX + addr, null).orEmpty()

    /** 连接成功才记；空码不覆盖（失败重连时不能把好码洗掉）。 */
    fun remember(addr: String, code: String) {
        if (code.isEmpty()) return
        prefs.edit().putString(KEY_PREFIX + addr, code).apply()
    }

    /** 身份类失败（码错/身份变了）之后忘掉：留在框里只会一次又一次失败。 */
    fun forget(addr: String) {
        prefs.edit().remove(KEY_PREFIX + addr).apply()
    }

    companion object {
        private const val KEY_PREFIX = "direct_code_"
    }
}
