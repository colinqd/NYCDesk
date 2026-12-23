package com.nycdesk.app.connect

import android.content.Intent
import android.content.SharedPreferences
import android.util.Log
import com.nycdesk.app.net.DirectAddress
import com.nycdesk.app.net.DirectTargetBook
import com.nycdesk.app.net.ServerBook

/**
 * 连接页表单的**状态与持久化**：服务器列表 / 直连目标列表的读写与选中，以及 intent 预填。
 *
 * 为什么单独一层：这两张列表是「格式权威在 net/、渲染在 Activity、写盘也夹在中间」的三明治，
 * 以前读一次要跨 `loadServerBook` → `selectServer` → `renderServerRow` → `renderControlled`
 * 四个地方确认。搬出来之后只有本类改状态，界面通过 [ConnectFormUi] 知道"该重画哪一行"。
 *
 * 本类不含 View：下拉、提示行、对话框仍在 Activity（它们才知道页面 z 序与焦点）。
 */
interface ConnectFormUi {
    /** 服务器列表变了（选中/删除/新增）：刷新服务器下拉；被控端那行也要跟着看新值。 */
    fun onServerBookChanged()

    /** 直连目标列表变了：刷新直连下拉。 */
    fun onDirectBookChanged()

    /** 把 intent 预填的结果落到控件上（文本 / 方式 / 自动化开关 / 手势诊断）。 */
    fun applyPrefill(prefill: ConnectPrefill)

    /** 默认端口（与设置页同一个来源）。 */
    fun defaultPort(): Int

    /** 进连接日志。 */
    fun note(text: String)

    /** `direct_pins` 里记住的地址（首次升级时迁进直连列表用）。 */
    fun directPinAddresses(): List<String>
}

/**
 * intent 预填的结论。
 *
 * 「预填、不自动连」是既有规矩（[ConnectPrefill.autoConnect] 只对显式 `--ez auto_connect true`
 * 成立），所以这里只描述"该把控件摆成什么样"，什么时候连由 Activity 决定。
 */
data class ConnectPrefill(
    val connectText: String? = null,
    val sessionPin: String? = null,
    val directCode: String? = null,
    val modeDirect: Boolean = false,
    val autoConnect: Boolean = false,
    val srpCode: String? = null,
    val diagGesture: Boolean = false,
)

/** 两张连接目标列表 + 它们的落盘与 intent 预填。 */
class ConnectFormController(
    internal val ui: ConnectFormUi,
    private val prefs: SharedPreferences,
) {
    var serverBook: ServerBook.Book = ServerBook.Book(emptyList(), null)
        private set

    var directBook: DirectTargetBook.Book = DirectTargetBook.Book(emptyList(), null)
        private set

    /**
     * 读服务器列表。旧数据（只有 host/port）在这里补上名称/pin/时间的空位并**写回一次**：
     * 迁移时间必须落盘，否则每次启动都拿到一个新的「迁移时间」，列表顺序会随启动漂移。
     */
    @Suppress("TooGenericExceptionCaught") // 解析失败一律当「没保存过」处理，但必须先在日志里留痕。
    fun loadServerBook() {
        val raw = prefs.getString(KEY_SERVER_BOOK, null)
        serverBook = try {
            ServerBook.decode(raw, System.currentTimeMillis())
        } catch (e: Exception) {
            // 坏记录当「没保存过」处理，但**要留痕**：读不出来与从来没有记录是两件事，
            // 后者会让下次连接重新走首次信任，而第一条错误一旦只在界面上一闪就没人知道。
            Log.w(TAG, "server_book unreadable: ${e.message}")
            ServerBook.Book(emptyList(), null)
        }
        if (raw != null && ServerBook.encode(serverBook) != raw) persistServerBook()
        ui.onServerBookChanged()
    }

    private fun persistServerBook() {
        prefs.edit().putString(KEY_SERVER_BOOK, ServerBook.encode(serverBook)).apply()
    }

    /** 选中之后的界面收尾：下拉、被控端那一行都跟着刷。 */
    fun selectServer(book: ServerBook.Book, persist: Boolean) {
        serverBook = book
        if (persist) persistServerBook()
        ui.onServerBookChanged()
    }

    /**
     * 读直连目标列表。
     *
     * 第一次升级（prefs 里还没有这个键）时用 `direct_pins` 里记住的地址**迁一次**：以前连过的
     * 那几台应当直接出现在下拉里，而不是让用户重新填一遍。只在那一次（raw == null）做，
     * 删光之后不会再长回来。
     */
    @Suppress("TooGenericExceptionCaught") // 同 loadServerBook：坏记录当空表，但要留下是哪条坏了。
    fun loadDirectBook() {
        val raw = prefs.getString(KEY_DIRECT_TARGETS, null)
        directBook = try {
            DirectTargetBook.decode(raw, System.currentTimeMillis())
        } catch (e: Exception) {
            Log.w(TAG, "direct_targets unreadable: ${e.message}")
            DirectTargetBook.Book(emptyList(), null)
        }
        if (raw == null) {
            val seeded = seedDirectTargets()
            if (seeded.targets.isNotEmpty()) {
                directBook = seeded
                persistDirectBook()
                ui.note("已把 ${seeded.targets.size} 台连过的被控端加进直连列表")
            }
        } else if (DirectTargetBook.encode(directBook) != raw) {
            persistDirectBook()
        }
        ui.onDirectBookChanged()
    }

    @Suppress("SwallowedException") // 单条地址坏掉只跳过它（异常里没有比地址本身更多的信息）。
    private fun seedDirectTargets(): DirectTargetBook.Book {
        var seeded = DirectTargetBook.Book(emptyList(), null)
        for (address in ui.directPinAddresses()) {
            val entry = try {
                DirectTargetBook.fromAddress(address)
            } catch (e: DirectAddress.FormatException) {
                Log.w(TAG, "direct_pins entry skipped: $address")
                continue
            }
            seeded = DirectTargetBook.upsert(seeded, entry)
        }
        // 迁移只负责「让它们出现在下拉里」：不替用户选一台，也不往连接框里填任何东西。
        return seeded.copy(selected = null)
    }

    private fun persistDirectBook() {
        prefs.edit().putString(KEY_DIRECT_TARGETS, DirectTargetBook.encode(directBook)).apply()
    }

    /** 选中之后：落盘、刷新下拉。选中的那台就是连接目标（没有别的控件要同步）。 */
    fun selectDirectTarget(book: DirectTargetBook.Book, persist: Boolean) {
        directBook = book
        if (persist) persistDirectBook()
        ui.onDirectBookChanged()
    }

    /**
     * 允许用 intent extras 预填（配对二维码/自动化联调用），默认不自动连接。
     *
     * 解析本身按**源集隔离**：`src/debug/.../IntentPrefill.kt` 读 extras，
     * `src/release/.../IntentPrefill.kt` 是空操作。导出的 MainActivity 在 release 构建里
     * 收不到任何自动化参数（与 [com.nycdesk.app.net.DevTrust] 同一套闸门：不是运行期开关，
     * 而是解析代码根本不进生产二进制）—— 否则任意应用可用显式 intent 把攻击者 host + pin
     * 写进服务器列表并自动连接。
     */
    fun prefillFromIntent(intent: Intent?) {
        IntentPrefill.apply(this, intent)
    }

    companion object {
        /** 与 MainActivity 的 PREFS_NAME 同一个文件（表单的落盘只走这一条）。 */
        const val PREFS_NAME = "nycdesk"
        const val KEY_SERVER_BOOK = "server_book"
        const val KEY_DIRECT_TARGETS = "direct_targets"

        /** 与 MainActivity 的 TAG 同值：日志行必须能被同一个 grep 抓到。 */
        internal const val TAG = "NycDeskMain"
    }
}
