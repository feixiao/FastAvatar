package com.avatar.android.service

import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.PendingIntent
import android.app.Service
import android.content.Context
import android.content.Intent
import android.content.pm.ServiceInfo
import android.os.Binder
import android.os.Build
import android.os.IBinder
import androidx.core.app.NotificationCompat
import com.avatar.android.VoiceApplication
import com.avatar.android.core.audio.AudioPrivacyGuard
import com.avatar.android.core.state.SessionState
import com.avatar.android.core.state.SessionStateMachine
import com.avatar.android.ui.MainActivity
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.cancel
import kotlinx.coroutines.launch

class VoiceSessionService : Service() {

    private val binder = LocalBinder()
    private val scope = CoroutineScope(Dispatchers.Main + SupervisorJob())
    private lateinit var app: VoiceApplication
    private lateinit var stateMachine: SessionStateMachine
    private lateinit var privacyGuard: AudioPrivacyGuard
    private lateinit var notificationManager: NotificationManager

    private val agentListener = object : com.ai.audioagent.nativebridge.AudioAgentListener {
        override fun onStateChanged(newState: com.ai.audioagent.nativebridge.AgentState, oldState: com.ai.audioagent.nativebridge.AgentState) {}
        override fun onAsrPartial(partialText: String) {}
        override fun onAsrFinal(finalText: String) {}
        override fun onTtsSentenceStart(sentence: String) {}
        override fun onToolCall(toolJson: String) {}
        override fun onBargeIn(spokenTextRetained: String) {}
        override fun onWatchdogFallback(reason: String) {}
        override fun onWakeWord(keyword: String) {
            postWakeWordNotification(keyword)
        }
    }
    inner class LocalBinder : Binder() {
        fun getService(): VoiceSessionService = this@VoiceSessionService
    }

    override fun onCreate() {
        super.onCreate()
        app = application as VoiceApplication
        stateMachine = app.stateMachine
        privacyGuard = app.privacyGuard
        notificationManager = getSystemService(Context.NOTIFICATION_SERVICE) as NotificationManager

        createNotificationChannel()
        privacyGuard.register()
        com.ai.audioagent.manager.AudioAgentManager.getInstance(this).addListener(agentListener)

        scope.launch {
            app.activeSessionState.collect { state ->
                updateNotification(state)
            }
        }
    }

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
        when (intent?.action) {
            ACTION_STOP_SESSION -> {
                if (app.appSettings.engineMode == com.avatar.android.core.config.AppSettings.ENGINE_NATIVE_C_EDGE) {
                    val audioAgent = com.ai.audioagent.manager.AudioAgentManager.getInstance(applicationContext)
                    audioAgent.stop()
                    app.syncActiveEngineState()
                } else {
                    stateMachine.stopSession()
                }
                stopForeground(STOP_FOREGROUND_REMOVE)
                stopSelf()
                return START_NOT_STICKY
            }
            ACTION_START_FOREGROUND -> {
                startForegroundWithTypes()
            }
        }
        return START_NOT_STICKY // PRD: No auto-restart after kill
    }

    private fun startForegroundWithTypes() {
        val notification = buildNotification(app.activeSessionState.value)
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
            val serviceType = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
                ServiceInfo.FOREGROUND_SERVICE_TYPE_MICROPHONE or ServiceInfo.FOREGROUND_SERVICE_TYPE_MEDIA_PLAYBACK
            } else {
                ServiceInfo.FOREGROUND_SERVICE_TYPE_MEDIA_PLAYBACK
            }
            startForeground(NOTIFICATION_ID, notification, serviceType)
        } else {
            startForeground(NOTIFICATION_ID, notification)
        }
    }

    private fun updateNotification(state: SessionState) {
        if (state == SessionState.STOPPED) {
            stopForeground(STOP_FOREGROUND_REMOVE)
            stopSelf()
            return
        }
        val notification = buildNotification(state)
        notificationManager.notify(NOTIFICATION_ID, notification)
    }

    private fun buildNotification(state: SessionState): Notification {
        val openAppIntent = Intent(this, MainActivity::class.java).apply {
            flags = Intent.FLAG_ACTIVITY_SINGLE_TOP
        }
        val openAppPendingIntent = PendingIntent.getActivity(
            this,
            0,
            openAppIntent,
            PendingIntent.FLAG_UPDATE_CURRENT or PendingIntent.FLAG_IMMUTABLE
        )

        val stopIntent = Intent(this, VoiceSessionService::class.java).apply {
            action = ACTION_STOP_SESSION
        }
        val stopPendingIntent = PendingIntent.getService(
            this,
            1,
            stopIntent,
            PendingIntent.FLAG_UPDATE_CURRENT or PendingIntent.FLAG_IMMUTABLE
        )

        return NotificationCompat.Builder(this, CHANNEL_ID)
            .setContentTitle("Avatar 语音伴侣")
            .setContentText("状态: ${state.displayName} (${state.description})")
            .setSmallIcon(android.R.drawable.ic_btn_speak_now)
            .setOngoing(true)
            .setContentIntent(openAppPendingIntent)
            .addAction(android.R.drawable.ic_menu_close_clear_cancel, "结束会话", stopPendingIntent)
            .setPriority(NotificationCompat.PRIORITY_LOW)
            .build()
    }

    private fun postWakeWordNotification(keyword: String) {
        val openAppIntent = Intent(this, MainActivity::class.java).apply {
            flags = Intent.FLAG_ACTIVITY_SINGLE_TOP or Intent.FLAG_ACTIVITY_NEW_TASK
        }
        val openAppPendingIntent = PendingIntent.getActivity(
            this,
            2,
            openAppIntent,
            PendingIntent.FLAG_UPDATE_CURRENT or PendingIntent.FLAG_IMMUTABLE
        )

        val wakeNotification = NotificationCompat.Builder(this, CHANNEL_ID_WAKE)
            .setContentTitle("🎙️ 语音唤醒: \"$keyword\"")
            .setContentText("Avatar 伴侣正在聆听您的指示，点击即可对话")
            .setSmallIcon(android.R.drawable.ic_btn_speak_now)
            .setAutoCancel(true)
            .setContentIntent(openAppPendingIntent)
            .setPriority(NotificationCompat.PRIORITY_HIGH)
            .setDefaults(NotificationCompat.DEFAULT_VIBRATE)
            .build()

        notificationManager.notify(NOTIFICATION_ID_WAKE, wakeNotification)
    }

    private fun createNotificationChannel() {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
            val channel = NotificationChannel(
                CHANNEL_ID,
                "Avatar 语音会话状态",
                NotificationManager.IMPORTANCE_LOW
            ).apply {
                description = "展示锁屏与息屏下持续运行的语音会话状态"
            }
            notificationManager.createNotificationChannel(channel)
            val wakeChannel = NotificationChannel(
                CHANNEL_ID_WAKE,
                "Avatar 语音唤醒通知",
                NotificationManager.IMPORTANCE_HIGH
            ).apply {
                description = "锁屏或后台检测到唤醒词时的高优先级通知与震动提示"
                enableVibration(true)
            }
            notificationManager.createNotificationChannel(wakeChannel)
        }
    }

    override fun onDestroy() {
        com.ai.audioagent.manager.AudioAgentManager.getInstance(this).removeListener(agentListener)
        privacyGuard.unregister()
        scope.cancel()
        super.onDestroy()
    }

    override fun onBind(intent: Intent?): IBinder = binder

    companion object {
        const val NOTIFICATION_ID = 1001
        const val NOTIFICATION_ID_WAKE = 1002
        const val CHANNEL_ID_WAKE = "avatar_wake_alert"
        const val CHANNEL_ID = "avatar_voice_session"
        const val ACTION_START_FOREGROUND = "com.avatar.android.action.START_FOREGROUND"
        const val ACTION_STOP_SESSION = "com.avatar.android.action.STOP_SESSION"

        fun start(context: Context) {
            val intent = Intent(context, VoiceSessionService::class.java).apply {
                action = ACTION_START_FOREGROUND
            }
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
                context.startForegroundService(intent)
            } else {
                context.startService(intent)
            }
        }

        fun stop(context: Context) {
            val intent = Intent(context, VoiceSessionService::class.java).apply {
                action = ACTION_STOP_SESSION
            }
            context.startService(intent)
        }
    }
}
