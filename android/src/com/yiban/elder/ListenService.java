package com.yiban.elder;

import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.PendingIntent;
import android.app.Service;
import android.content.Context;
import android.content.Intent;
import android.os.Build;
import android.os.IBinder;
import android.os.PowerManager;
import android.util.Log;

import androidx.core.app.NotificationCompat;

/**
 * AG2 第二阶段 S4：全天候监听的麦克风前台服务。
 *
 * 只做保活，不做识别：挂一条常驻通知 + 一个 partial wake lock，让系统在
 * 灭屏/切后台时既不挂起麦克风，也不冻住 Qt 主循环（KWS/ASR 都在 C++ 侧）。
 * 识别结果仍走 YibanPlatform.onVoiceResult 的 native 回调。
 *
 * 关掉"一直听"时必须由 Platform.stopListenService 停掉，通知随即消失。
 * 呼救词不经这个开关：SOS 按钮和呼救词检测始终可用（ADR-0001）。
 */
public class ListenService extends Service {
    private static final String TAG = "YibanListen";
    public static final String ACTION_START = "com.yiban.elder.LISTEN_START";
    public static final String ACTION_STOP = "com.yiban.elder.LISTEN_STOP";
    private static final String CHANNEL_ID = "yiban_listen";
    private static final int NOTIFICATION_ID = 9103;

    private boolean started = false;
    private PowerManager.WakeLock wakeLock;

    @Override
    public IBinder onBind(Intent intent) { return null; }

    @Override
    public int onStartCommand(Intent intent, int flags, int startId) {
        String action = intent == null ? null : intent.getAction();
        if (ACTION_STOP.equals(action)) {
            stopSelf();
            return START_NOT_STICKY;
        }
        if (!started) {
            ensureChannel();
            try {
                if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
                    startForeground(NOTIFICATION_ID, buildNotification(),
                            android.content.pm.ServiceInfo.FOREGROUND_SERVICE_TYPE_MICROPHONE);
                } else {
                    startForeground(NOTIFICATION_ID, buildNotification());
                }
                acquireWakeLock();
                started = true;
                Log.i(TAG, "麦克风监听前台服务已启动");
            } catch (Throwable t) {
                // 没声明 microphone 类型权限 / 没给麦克风权限时别崩，降级为按钮确认。
                Log.w(TAG, "startForeground 失败，全天候监听降级为按住说话", t);
                stopSelf();
            }
        }
        return START_NOT_STICKY;
    }

    private void ensureChannel() {
        if (Build.VERSION.SDK_INT < Build.VERSION_CODES.O) return;
        NotificationManager nm = (NotificationManager) getSystemService(NOTIFICATION_SERVICE);
        if (nm == null || nm.getNotificationChannel(CHANNEL_ID) != null) return;
        NotificationChannel ch = new NotificationChannel(
                CHANNEL_ID, "语音监听", NotificationManager.IMPORTANCE_LOW);
        ch.setDescription("颐伴正在听您说话，灭屏也能唤醒；不响铃不振动");
        ch.enableVibration(false);
        ch.setSound(null, null);
        nm.createNotificationChannel(ch);
    }

    private Notification buildNotification() {
        Intent open = YibanPlatform.launchIntent(this);
        int flags = PendingIntent.FLAG_UPDATE_CURRENT;
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.M) flags |= PendingIntent.FLAG_IMMUTABLE;
        PendingIntent pi = PendingIntent.getActivity(this, 0, open, flags);
        return new NotificationCompat.Builder(this, CHANNEL_ID)
                .setSmallIcon(android.R.drawable.ic_btn_speak_now)
                .setContentTitle("颐伴正在听您说话")
                .setContentText("说“救命”会直接呼救；点这里回到颐伴")
                .setContentIntent(pi)
                .setOngoing(true)
                .setCategory(Notification.CATEGORY_SERVICE)
                .build();
    }

    private void acquireWakeLock() {
        PowerManager pm = (PowerManager) getSystemService(Context.POWER_SERVICE);
        if (pm == null) return;
        wakeLock = pm.newWakeLock(PowerManager.PARTIAL_WAKE_LOCK, "yiban:listen");
        wakeLock.setReferenceCounted(false);
        try {
            wakeLock.acquire();
        } catch (Throwable t) {
            Log.w(TAG, "wake lock 获取失败", t);
            wakeLock = null;
        }
    }

    @Override
    public void onDestroy() {
        if (wakeLock != null && wakeLock.isHeld()) {
            wakeLock.release();
            wakeLock = null;
        }
        if (started) {
            stopForeground(true);
            started = false;
        }
        super.onDestroy();
    }
}
