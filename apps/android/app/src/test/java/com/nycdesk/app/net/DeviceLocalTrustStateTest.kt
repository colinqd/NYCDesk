package com.nycdesk.app.net

import java.io.File
import javax.xml.parsers.DocumentBuilderFactory
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertTrue
import org.junit.Test
import org.w3c.dom.Element

/**
 * 信任与端点状态必须是**设备本地**的：换一台手机，这些值一条都不成立。
 *
 * 为什么这条要钉在清单里而不是运行期判断：应用私有数据里装的全是「连哪台、信哪张证书」——
 * `files/endpoint.json`（运维下发的地址 + pins，`TrustResolver` 还把它当签名 manifest 读）、
 * `files/endpoint.last-good.json`（验过的副本）、SharedPreferences 里的用户地址、会话 pin、
 * 服务器列表与 TOFU 记录。Android 的 Auto Backup 与**设备间迁移**默认把
 * `file/`、`sharedpref/` 原样搬到另一台物理设备上，于是旧机的这些值跟着备份落到新机：
 * 新机拿着一台它从没连过的机器的身份去握手。运行期分辨不了「这个 pin 是旧机的」——
 * 旧机的 pin 在这台机器上看起来完全合法；只有"不要搬"这一刀切得干净。
 *
 * 为什么 `allowBackup="false"` 不够：targetSdk ≥ 31 之后，设备间迁移由
 * `android:dataExtractionRules` 的 `<device-transfer>` 决定，`allowBackup` 只挡云备份。
 * 两条都要有，缺一条就仍然有一条路把旧机的信任搬到新机。
 */
class DeviceLocalTrustStateTest {

    /** 单元测试的工作目录是模块目录（app/）；兼容从仓库根跑的情况。 */
    private fun appFile(path: String): File {
        val candidates = listOf(File(path), File("app/$path"))
        return candidates.firstOrNull { it.isFile }
            ?: throw AssertionError("找不到 $path（工作目录 ${File(".").absolutePath}）")
    }

    private fun parse(file: File): Element {
        // 关掉 DTD/外部实体：测试读的是仓库里的文件，但一条"解析 XML 就允许拉外网"的路不该留。
        val factory = DocumentBuilderFactory.newInstance().apply {
            isNamespaceAware = false
            isExpandEntityReferences = false
            setFeature("http://apache.org/xml/features/disallow-doctype-decl", true)
        }
        val document = factory.newDocumentBuilder().parse(file)
        return document.documentElement
    }

    private fun children(parent: Element, tag: String): List<Element> {
        val nodes = parent.getElementsByTagName(tag)
        return (0 until nodes.length).map { nodes.item(it) as Element }
    }

    @Test
    fun `清单声明不备份且设备间迁移也不搬`() {
        val manifest = parse(appFile("src/main/AndroidManifest.xml"))
        val application = children(manifest, "application").singleOrNull()
            ?: throw AssertionError("AndroidManifest.xml 里没有唯一的 <application>")

        assertEquals(
            "应用数据里装的是「连哪台、信哪张证书」，必须声明 android:allowBackup=\"false\"" +
                "（缺省 = true，旧机的 endpoint.json / pin / TOFU 会跟着云备份落到新机）",
            "false",
            application.getAttribute("android:allowBackup"),
        )

        val rules = application.getAttribute("android:dataExtractionRules")
        assertTrue(
            "缺少 android:dataExtractionRules：targetSdk 34 下设备间迁移不看 allowBackup，" +
                "没有这份规则旧机的信任仍会被搬到新机（实际值 \"$rules\"）",
            rules.startsWith("@xml/"),
        )
        val rulesFile = appFile("src/main/res/" + rules.removePrefix("@") + ".xml")
        assertExcludesEverything(parse(rulesFile), rulesFile.name)
    }

    /** 两份规则都必须整份排除：没有"只备份一部分"的中间态可信。 */
    private fun assertExcludesEverything(rules: Element, name: String) {
        val domains = listOf("root", "file", "database", "sharedpref", "external")
        for (section in listOf("cloud-backup", "device-transfer")) {
            val blocks = children(rules, section)
            assertEquals("$name 里必须有且只有一个 <$section>", 1, blocks.size)
            val excluded = children(blocks[0], "exclude")
                .filter { it.getAttribute("path").trimEnd('/') in setOf(".", "") }
                .map { it.getAttribute("domain") }
                .toSet()
            val missing = domains.filterNot { it in excluded }
            assertTrue(
                "$name 的 <$section> 没有整份排除这些域：$missing —— " +
                    "任何一个域留下来，旧机的一条信任就会跟着迁移过去",
                missing.isEmpty(),
            )
            // 显式的 include 会把 exclude 抵消掉：两者同时出现说明这份规则没想清楚。
            assertTrue("$name 的 <$section> 不该有 <include>", children(blocks[0], "include").isEmpty())
        }
    }

    @Test
    fun `信任状态的文件都在被排除的那几个域里`() {
        // 反向的证据：这两个名字就是设备状态的实际落点（见 TrustResolver 与 MainActivity 的
        // PREFS_NAME）。它们所在目录一旦被备份，换手机就会继承旧机的身份。
        assertNotNull("manifest 副本身份文件名变了？先确认它仍在 files/ 下", TrustResolver.LAST_GOOD_FILE_NAME)
        assertTrue(
            "endpoint.json 是应用私有目录里的文件（domain=file），必须被上面那份规则排除",
            EndpointConfig.CONFIG_FILE_NAME == "endpoint.json",
        )
    }
}
