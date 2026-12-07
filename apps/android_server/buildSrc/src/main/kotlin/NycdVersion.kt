import java.io.File

/**
 * 版本号推导：仓库根 VERSION（semver）→ APK 的 versionName / versionCode。
 *
 * 为什么单独成 buildSrc 而不是写在 app/build.gradle.kts 里：NYCD-163 要给主控 App 用
 * 同一套规则，两个 build 脚本各写一份的下场是"两个 App 的 versionCode 推算方式不同"
 * —— 那会让"同一版本线"这件事在最需要它的时候（升级判定）失效。
 *
 * versionCode 规则：major*10000 + minor*100 + patch。
 *   - 每个分量必须 < 100（0..99）：Android 的 versionCode 上限是 2100000000，
 *     而三段各两位足够覆盖这个项目的生命周期；
 *   - 预发布段（-rc.1）**不参与**：同一 x.y.z 的预发布与正式版不能有相同 versionCode，
 *     所以发布正式版时把 patch 递增，而不是靠预发布后缀区分（系统只看 versionCode）。
 */
object NycdVersion {
    fun text(versionFile: File): String {
        require(versionFile.isFile) { "找不到版本文件：$versionFile（仓库根 VERSION 是唯一真源）" }
        return versionFile.readText().trim().also {
            require(it.isNotEmpty()) { "$versionFile 是空的" }
        }
    }

    fun code(semver: String): Int {
        val core = semver.substringBefore('-').substringBefore('+')
        val parts = core.split('.')
        require(parts.size == 3) { "版本 \"$semver\" 不是 MAJOR.MINOR.PATCH" }
        val numbers = parts.map { part ->
            part.toIntOrNull()?.takeIf { it in 0..99 }
                ?: error("版本 \"$semver\" 的段 \"$part\" 必须是 0..99 的整数（versionCode 规则）")
        }
        require(parts.all { it.all(Char::isDigit) && (it.length == 1 || it[0] != '0') }) {
            "版本 \"$semver\" 含前导零或非数字段"
        }
        return numbers[0] * 10_000 + numbers[1] * 100 + numbers[2]
    }
}
