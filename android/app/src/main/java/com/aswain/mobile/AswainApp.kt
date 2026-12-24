package com.aswain.mobile

import android.app.Application
import android.app.NotificationChannel
import android.app.NotificationManager
import android.os.Build

class AswainApp : Application() {
    val prefs: Prefs by lazy { Prefs(this) }
    val backend: AppBackend by lazy { AppBackend(prefs) }

    override fun onCreate() {
        super.onCreate()
        instance = this
        createPlaybackChannel()
    }

    private fun createPlaybackChannel() {
        if (Build.VERSION.SDK_INT < Build.VERSION_CODES.O) return
        try {
            val mgr = getSystemService(NotificationManager::class.java) ?: return
            if (mgr.getNotificationChannel(CHANNEL_PLAYBACK) != null) return
            val channel = NotificationChannel(
                CHANNEL_PLAYBACK,
                getString(R.string.notification_channel_name),
                NotificationManager.IMPORTANCE_LOW
            ).apply {
                description = getString(R.string.notification_channel_desc)
                setShowBadge(false)
                enableLights(false)
                enableVibration(false)
            }
            mgr.createNotificationChannel(channel)
        } catch (_: Exception) {
        }
    }

    companion object {
        const val CHANNEL_PLAYBACK = "aswain_playback"
        const val NOTIFICATION_ID = 4201

        lateinit var instance: AswainApp
            private set
    }
}
