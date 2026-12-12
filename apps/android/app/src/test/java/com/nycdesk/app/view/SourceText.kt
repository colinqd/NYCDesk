package com.nycdesk.app.view

import java.io.File
import org.junit.Assert.assertTrue

/**
 * 「读源码形状」用例的公共夹具。
 *
 * 为什么抽出来：本模块没有 instrumentation（MIUI 上 test APK 装不上），返回键、日志入口、
 * 媒体开关这几条只能把断言落在源码形状上；`read` 与 `occurrences` 在三个用例文件里各写一遍，
 * 而它们是同一件事的同一份读法 —— 文件读不到时的报错也该是同一句话。
 */
fun read(relative: String): String {
    val file = File(relative)
    assertTrue("找不到源文件：${file.absolutePath}", file.isFile)
    return file.readText()
}

fun occurrences(text: String, needle: String): Int = text.split(needle).size - 1
