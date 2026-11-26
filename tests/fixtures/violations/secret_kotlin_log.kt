// NYCDesk CI 违规夹具：Kotlin 的 Log.d + 字符串插值（本文件不参与构建）。
// 用途：secret_leak_check.py --selftest 必须打印 DETECTED secret_kotlin_log.kt。
// 两重假阴性：`.kt` 不在扫描后缀里，且敏感值写在字符串插值里（字符串内容会被抹掉）。
package com.nycdesk.fixture

import android.util.Log

fun logPairingCode(pairingCode: String) {
    Log.d("nycdesk", "code=$pairingCode")
}
