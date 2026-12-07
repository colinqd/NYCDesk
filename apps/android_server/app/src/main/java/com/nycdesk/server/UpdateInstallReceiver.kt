package com.nycdesk.server

import android.app.PendingIntent
import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import android.content.pm.PackageInstaller
import android.widget.Toast

/**
 * 安装结果回调。
 *
 * 这里必须处理 STATUS_PENDING_USER_ACTION：系统的「安装」确认界面**正是**通过这个
 * 状态携带的 Intent 打开的。不 startActivity 的话，session.commit() 之后什么都不会发生，
 * 用户看到的是「点了检查更新，然后没反应」。
 */
class UpdateInstallReceiver : BroadcastReceiver() {
    override fun onReceive(context: Context, intent: Intent) {
        val status = intent.getIntExtra(PackageInstaller.EXTRA_STATUS, PackageInstaller.STATUS_FAILURE)
        when (status) {
            PackageInstaller.STATUS_PENDING_USER_ACTION -> {
                @Suppress("DEPRECATION")
                val confirm = intent.getParcelableExtra<Intent>(Intent.EXTRA_INTENT)
                if (confirm != null) {
                    confirm.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)
                    runCatching { context.startActivity(confirm) }
                        .onFailure { toast(context, "无法打开安装界面：${it.message}") }
                } else {
                    toast(context, "系统没有给出安装界面（版本包可能无签名）")
                }
            }
            PackageInstaller.STATUS_SUCCESS ->
                toast(context, "新版本已安装；服务器组件随 App 一起更新")
            else ->
                toast(context, "安装未完成（status=$status）：${intent.getStringExtra(PackageInstaller.EXTRA_STATUS_MESSAGE) ?: ""}")
        }
    }

    private fun toast(context: Context, text: String) {
        Toast.makeText(context.applicationContext, text, Toast.LENGTH_LONG).show()
    }

    companion object {
        private const val ACTION = "com.nycdesk.server.UPDATE_INSTALL_STATUS"
        private const val REQUEST_CODE = 4101

        fun statusIntentSender(context: Context, sessionId: Int): android.content.IntentSender {
            val intent = Intent(context, UpdateInstallReceiver::class.java).setAction(ACTION)
            val pending = PendingIntent.getBroadcast(
                context,
                REQUEST_CODE + sessionId,
                intent,
                PendingIntent.FLAG_UPDATE_CURRENT or PendingIntent.FLAG_IMMUTABLE,
            )
            return pending.intentSender
        }
    }
}
