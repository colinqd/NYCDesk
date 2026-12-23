package com.nycdesk.app.support

import java.io.File

/**
 * 读 `MainActivity.kt` 源码的夹具：JVM 单测建不出 Activity（`onCreate` 会起 socket、前台服务与
 * 权限），所以「删掉的东西必须真的不在了」这类断言只能读源码。
 *
 * 为什么抽出来：`ControllerPageTest` 与 `CameraCanvasWiringTest` 各抄了一份「两个候选路径 →
 * 找不到就 error，不 skip」。**「找不到直接失败」这条口径本身就是要守的纪律**（一条永远绿的
 * 断言等于没有断言），抄两份的后果是只有一份会跟着纪律改。
 */
object MainActivitySource {
    /** 源码根：R-16 起断言会跨多个文件，路径解析只在这里做一次。 */
    private val sourceRoot: File by lazy {
        val candidates = listOf(
            File("src/main/java/com/nycdesk/app"),
            File("app/src/main/java/com/nycdesk/app"),
        )
        candidates.firstOrNull { it.isDirectory }
            ?: error(
                "找不到 apps/android 源码根（工作目录 ${File(".").absolutePath}）：" +
                    "这条断言不能静默跳过",
            )
    }

    /**
     * `MainActivity` 的源码：主文件 + 拆分出的 `MainActivity*.kt` partial 文件按文件名拼接。
     *
     * 为什么拼接：NYCD-371 把 1 万行的 Activity 按内聚拆成多个文件后，断言「某段接线还在
     * Activity 里」的用例不该因为代码换了个文件就变红或变绿 —— 它们守的是行为接线，不是
     * 文件位置。需要精确截取某一段时仍用 [textOf] + [sectionIn] 指定文件。
     */
    val text: String by lazy {
        val partials = sourceRoot.listFiles { file ->
            file.isFile && file.name.startsWith("MainActivity") && file.name.endsWith(".kt")
        }?.sortedBy { it.name } ?: emptyList()
        check(partials.any { it.name == "MainActivity.kt" }) {
            "找不到 MainActivity.kt（源码根 ${sourceRoot.absolutePath}）：这条断言不能静默跳过"
        }
        partials.joinToString("\n") { it.readText() }
    }

    /**
     * 读同一棵源码树里的另一个文件（相对 `com/nycdesk/app/`）。
     *
     * 为什么需要：R-16 第 1 步把文件面板搬进了 `files/FilePaneController.kt`，
     * 「发送文件入口在文件面板里」这条断言的目标文件随之换人 —— 断言本身不变，
     * 换的是它读哪一份源码。找不到照样直接失败。
     */
    fun textOf(relative: String): String {
        val file = File(sourceRoot, relative)
        check(file.isFile) { "找不到 $relative（源码根 ${sourceRoot.absolutePath}）：这条断言不能静默跳过" }
        return file.readText()
    }

    /** 从 [text] 里截出 `start` 到 `end` 之间的源码段；找不到直接失败，不静默跳过。 */
    fun sectionIn(text: String, start: String, end: String): String {
        val from = text.indexOf(start)
        check(from >= 0) { "找不到源码段起点：$start" }
        val to = text.indexOf(end, from + start.length)
        check(to > from) { "找不到源码段终点：$end" }
        return text.substring(from, to)
    }

    /** 在 `MainActivity.kt` 里截出 `start` 到 `end` 之间的源码段。 */
    fun section(start: String, end: String): String = sectionIn(text, start, end)
}
