package com.nycdesk.server.support

/**
 * 升级清单的测试夹具。
 *
 * 放在 support/ 而不是各测试文件里：两批升级测试（清单判定、更新流程）用的是**同一份**
 * 契约样例，各写一份的直接后果是改了一个字段只有一半测试跟着变（2026-12-01 的教训）。
 */
fun manifestJson(
    version: String = "0.5.0",
    minFrom: String = "0.4.0",
    channel: String = "prod",
    platform: String = "android-arm64",
    sha: String = "ab".repeat(32),
    size: Long = 4096,
    signature: String = "cafe",
    url: String = "https://signal.example.com/upgrade/app.apk",
): String = """
    {"schema":1,"channel":"$channel","version":"$version","released_at":"2026-12-06T12:00:00Z",
     "min_from_version":"$minFrom","signing_key_id":"nycd-upgrade-test","signature":"$signature",
     "artifacts":[{"platform":"$platform","url":"$url",
                   "sha256":"$sha","size":$size,"notes":"手机端"}]}
""".trimIndent()
