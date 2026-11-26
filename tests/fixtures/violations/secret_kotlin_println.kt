// NYCDesk CI 违规夹具：Kotlin 的 println + 字符串插值（本文件不参与构建）。
// 用途：secret_leak_check.py --selftest 必须打印 DETECTED secret_kotlin_println.kt。
package com.nycdesk.fixture

fun logPairingCodeStdout(pairingCode: String) {
    println("code=$pairingCode")
}
