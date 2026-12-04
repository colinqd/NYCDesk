package com.nycdesk.app.view

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Test
import java.io.File

/**
 * 六枚自绘图标的**资源**存在且是矢量（仓库没有任何图标库，图标只能自己画）。
 *
 * 为什么要单测一张 XML：图标指错资源名时，`setImageResource` 会在真机上抛
 * `Resources$NotFoundException` —— 那是一条崩溃，而且只在进会话那一刻出现；
 * 而「资源文件少了一个」在编译期毫无信号（`R.drawable.*` 只有在被引用时才检查）。
 *
 * 文件名由 [SessionDock.Icon] 的名字拼出来（`ic_dock_<小写>`），所以模型里加一个图标、
 * 忘了画文件，这里立刻变红。
 */
class DockIconsTest {

    /** 单元测试的工作目录是模块目录（app/）；兼容从仓库根跑的情况。 */
    private fun drawableDir(): File {
        val candidates = listOf(
            File("src/main/res/drawable"),
            File("app/src/main/res/drawable"),
        )
        return candidates.firstOrNull { it.isDirectory }
            ?: throw AssertionError("找不到 res/drawable（工作目录 ${File(".").absolutePath}）")
    }

    private fun iconFile(icon: SessionDock.Icon): File =
        File(drawableDir(), "ic_dock_" + icon.name.lowercase() + ".xml")

    @Test
    fun `每个图标都有对应的 vector 文件`() {
        for (icon in SessionDock.Icon.entries) {
            val file = iconFile(icon)
            if (!file.isFile) throw AssertionError("缺少图标资源：" + file.path)
            val text = file.readText()
            if (!text.contains("<vector")) throw AssertionError(file.name + " 不是 <vector>：没引图标库，图标必须自绘")
            if (!text.contains("android:width=\"24dp\"")) throw AssertionError(file.name + " 的宽度不是 24dp")
            if (!text.contains("android:viewportWidth=\"24\"")) throw AssertionError(file.name + " 的视口不是 24")
            val paths = Regex("<path").findAll(text).count()
            if (paths < 1) throw AssertionError(file.name + " 里一条 path 都没有，画出来是空白")
        }
    }

    @Test
    fun `模型里用到的图标全部有文件——底栏不会拿一个空图片去显示`() {
        val used = SessionDock.slots("1.00x").map { it.icon } + SessionDock.Icon.POWER + SessionDock.Icon.CAMERA
        for (icon in used.toSet()) {
            val file = iconFile(icon)
            if (!file.isFile) throw AssertionError("底栏/抽屉要用 " + icon + "，但没有 " + file.path)
        }
    }

    @Test
    fun `自绘图标是单色白，靠运行时 tint 上色`() {
        // 白色 + tint 是这套图标的约定：一个文件同时服务「常态（前景色）」与「生效中（强调色）」。
        // 写死成某个主题色，抽屉里那枚红色电源图标就得再画一份一模一样的。
        for (icon in SessionDock.Icon.entries) {
            val text = iconFile(icon).readText()
            if (!text.contains("#FFFFFFFF")) throw AssertionError(icon.name + " 没有用白色笔画，运行时 tint 会失效")
        }
    }

    @Test
    fun `缺文件名会找不到——检查本身不是恒真`() {
        // 反向证据：同一个查找逻辑，用一个不存在的名字必须找不到文件。
        val missing = File(drawableDir(), "ic_dock_nonexistent.xml")
        assertFalse("不存在的图标名居然找到了文件：" + missing.path, missing.isFile)
        assertNotNull("drawable 目录本身必须在（否则上面几条全是假绿）", drawableDir().listFiles())
        assertEquals("图标名字是唯一键：两个图标不许指向同一个文件", SessionDock.Icon.entries.size, SessionDock.Icon.entries.map { iconFile(it).name }.toSet().size)
    }
}
