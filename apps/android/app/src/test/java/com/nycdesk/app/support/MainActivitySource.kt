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
    val text: String by lazy {
        val candidates = listOf(
            File("src/main/java/com/nycdesk/app/MainActivity.kt"),
            File("app/src/main/java/com/nycdesk/app/MainActivity.kt"),
        )
        (candidates.firstOrNull { it.isFile }
            ?: error(
                "找不到 MainActivity.kt（工作目录 ${File(".").absolutePath}）：" +
                    "这条断言不能静默跳过",
            )).readText()
    }
}
