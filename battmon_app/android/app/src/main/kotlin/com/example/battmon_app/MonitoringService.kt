package com.example.battmon_app

import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.PendingIntent
import android.app.Service
import android.content.pm.PackageManager
import android.content.Context
import android.content.Intent
import android.os.Build

/** Keeps one user-initiated monitoring session alive when its Flutter activity is detached. */
class MonitoringService : Service() {
    internal companion object {
        private const val MONITOR_CHANNEL = "monitor"
        private const val ALERT_CHANNEL = "warnings"
        private const val SERVICE_ID = 1

        // Process-local, main-thread handoff between the service and successive Flutter engines.
        var session: BattMonBluetooth? = null
            private set

        fun start(context: Context, client: BattMonBluetooth): Boolean {
            if (session === client) return true
            val intent = Intent(context, MonitoringService::class.java)
            val started = try {
                if (Build.VERSION.SDK_INT >= 26) context.startForegroundService(intent)
                else context.startService(intent)
            } catch (_: IllegalStateException) {
                // Android can revoke foreground start eligibility as the screen is hidden.
                null
            } catch (_: SecurityException) {
                null
            }
            if (started == null) return false
            session = client
            return true
        }

        fun stop(context: Context, client: BattMonBluetooth) {
            if (session !== client) return
            session = null
            context.stopService(Intent(context, MonitoringService::class.java))
        }

        fun alertsEnabled(context: Context): Boolean {
            if (Build.VERSION.SDK_INT >= 33 &&
                context.checkSelfPermission(android.Manifest.permission.POST_NOTIFICATIONS) !=
                    PackageManager.PERMISSION_GRANTED) return false
            val manager = context.getSystemService(NotificationManager::class.java) ?: return false
            if (Build.VERSION.SDK_INT >= 24 && !manager.areNotificationsEnabled()) return false
            if (Build.VERSION.SDK_INT >= 26) {
                val channel = manager.getNotificationChannel(ALERT_CHANNEL)
                if (channel?.importance == NotificationManager.IMPORTANCE_NONE) return false
            }
            return true
        }

        @Suppress("DEPRECATION")
        private fun builder(context: Context, monitoring: Boolean): Notification.Builder {
            val builder = if (Build.VERSION.SDK_INT >= 26) {
                val channel = if (monitoring) {
                    NotificationChannel(MONITOR_CHANNEL, "Bluetooth monitoring", NotificationManager.IMPORTANCE_LOW)
                } else {
                    NotificationChannel(ALERT_CHANNEL, "Battery warnings", NotificationManager.IMPORTANCE_HIGH)
                }
                context.getSystemService(NotificationManager::class.java)?.createNotificationChannel(channel)
                Notification.Builder(context, channel.id)
            } else {
                Notification.Builder(context).apply {
                    if (monitoring) setPriority(Notification.PRIORITY_LOW)
                    else setPriority(Notification.PRIORITY_HIGH).setDefaults(Notification.DEFAULT_SOUND)
                }
            }
            val open = Intent(context, MainActivity::class.java)
                .addFlags(Intent.FLAG_ACTIVITY_CLEAR_TOP or Intent.FLAG_ACTIVITY_SINGLE_TOP)
            return builder.setSmallIcon(R.drawable.ic_stat_battery)
                .setContentIntent(PendingIntent.getActivity(context, 0, open, PendingIntent.FLAG_IMMUTABLE))
        }

        /** Use a stable notification slot per monitor/type so retries never stack up. */
        fun postWarning(
            context: Context, address: String, name: String, warning: Warning, active: Boolean, missed: Boolean
        ): Boolean {
            if (!alertsEnabled(context)) return false
            val manager = context.getSystemService(NotificationManager::class.java) ?: return false
            val text = when {
                !active -> "Missed warning on $name. It has cleared."
                missed -> "Missed warning on $name. It was active when delivered."
                else -> "$name reported this warning. Tap to check the latest reading."
            }
            val notification = builder(context, false).setContentTitle(warning.title)
                .setContentText(text).setStyle(Notification.BigTextStyle().bigText(text))
                .setAutoCancel(true).build()
            return try {
                manager.notify(address, warning.ordinal, notification)
                true
            } catch (_: SecurityException) {
                false
            }
        }
    }

    override fun onBind(intent: Intent?) = null

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
        val client = session
        if (client == null) {
            stopSelf(startId)
            return START_NOT_STICKY
        }
        val notification = builder(this, true).setContentTitle("BattMon monitoring")
            .setContentText("Tap to view readings or disconnect.").setOngoing(true).build()
        try {
            startForeground(SERVICE_ID, notification)
        } catch (_: SecurityException) {
            // Permission may have been revoked between requesting and starting this service.
            client.serviceStopped()
            stopSelf(startId)
        } catch (_: IllegalStateException) {
            // The app lost foreground eligibility before Android dispatched the start.
            client.serviceStopped()
            stopSelf(startId)
        }
        return START_NOT_STICKY
    }
}
