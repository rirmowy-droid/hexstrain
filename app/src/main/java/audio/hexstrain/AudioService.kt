package audio.hexstrain

import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.PendingIntent
import android.app.Service
import android.content.Context
import android.content.Intent
import android.content.pm.ServiceInfo
import android.os.IBinder

/** Keeps HEX▲STRAIN playing with the screen off or another app in front (Android needs a notification for that). */
class AudioService : Service() {
    override fun onBind(intent: Intent?): IBinder? = null

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
        val nm = getSystemService(NotificationManager::class.java)
        if (nm.getNotificationChannel(CHANNEL) == null) {
            nm.createNotificationChannel(NotificationChannel(CHANNEL, "Odtwarzanie", NotificationManager.IMPORTANCE_LOW).apply {
                description = "Widoczne, gdy HEX▲STRAIN gra"
                setShowBadge(false)
            })
        }
        val open = PendingIntent.getActivity(this, 0,
            Intent(this, MainActivity::class.java).addFlags(Intent.FLAG_ACTIVITY_SINGLE_TOP), PendingIntent.FLAG_IMMUTABLE)
        val n = Notification.Builder(this, CHANNEL)
            .setSmallIcon(R.drawable.ic_stat_hex)
            .setContentTitle("HEX▲STRAIN")
            .setContentText("Gra. Dotknij, żeby wrócić.")
            .setContentIntent(open)
            .setOngoing(true)
            .setCategory(Notification.CATEGORY_SERVICE)
            .build()
        startForeground(1, n, ServiceInfo.FOREGROUND_SERVICE_TYPE_MEDIA_PLAYBACK)
        return START_NOT_STICKY
    }

    override fun onTaskRemoved(rootIntent: Intent?) { NativeAudio.stop(); stopSelf() }

    companion object {
        private const val CHANNEL = "playback"
        fun start(c: Context) { c.startForegroundService(Intent(c, AudioService::class.java)) }
        fun stop(c: Context) { c.stopService(Intent(c, AudioService::class.java)) }
    }
}
