package com.yiban.elder;

import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.Service;
import android.content.Context;
import android.content.Intent;
import android.content.pm.ServiceInfo;
import android.os.Build;
import android.os.IBinder;
import android.util.Log;

/**
 * 唤醒词监听的前台服务（AG2 · S4 / W3）。
 *
 * Android 9 起，后台 App 的 AudioRecord 不会报错，只会一直收到全零静音；灭屏后想继续听
 * 唤醒词，必须用 microphone 类型的前台服务把进程顶在前台。本服务只做两件事：
 *   1. 发常驻通知，告诉用户"正在听"，并提供"关闭"；
 *   2. 维持前台优先级，音频采集仍由 AudioCapture.java 的线程完成。
 *
 * 只能在 Activity 可见时启动（Android 12+ 从后台启动 microphone 类型前台服务会抛异常），
 * 所以由 KwsEngine::startListening()（用户刚点了开关）经 Platform 调过来。
 */
public final class ListenService extends Service {

    private static final String TAG = "kws.ListenService";
    private static final String CHANNEL_ID = "listen";
    private static final int NOTIF_ID = 9100;

    public static void start(Context ctx) {
        if (ctx == null) {
            return;
        }
        try {
            Intent i = new Intent(ctx, ListenService.class);
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
                ctx.startForegroundService(i);
            } else {
                ctx.startService(i);
            }
        } catch (Throwable t) {
            // 后台启动被系统拒绝时降级：没有前台服务，采集仍可跑（只是灭屏会被静音）
            Log.w(TAG, "启动前景服务失败: " + t);
        }
    }

    public static void stop(Context ctx) {
        if (ctx == null) {
            return;
        }
        try {
            ctx.stopService(new Intent(ctx, ListenService.class));
        } catch (Throwable ignored) {
        }
    }

    @Override
    public int onStartCommand(Intent intent, int flags, int startId) {
        ensureChannel();
        int icon = getApplicationInfo().icon;
        if (icon == 0) {
            icon = android.R.drawable.ic_dialog_info;
        }
        Notification.Builder builder = Build.VERSION.SDK_INT >= Build.VERSION_CODES.O
                ? new Notification.Builder(this, CHANNEL_ID)
                : new Notification.Builder(this);
        Notification n = builder
                .setSmallIcon(icon)
                .setContentTitle("颐伴正在听「小伴小伴」")
                .setContentText("声音只在本机识别，不上传")
                .setOngoing(true)
                .build();
        try {
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
                startForeground(NOTIF_ID, n, ServiceInfo.FOREGROUND_SERVICE_TYPE_MICROPHONE);
            } else {
                startForeground(NOTIF_ID, n);
            }
        } catch (Throwable t) {
            Log.w(TAG, "startForeground 失败: " + t);
            stopSelf();
            return START_NOT_STICKY;
        }
        return START_STICKY;
    }

    private void ensureChannel() {
        if (Build.VERSION.SDK_INT < Build.VERSION_CODES.O) {
            return;
        }
        NotificationManager nm = (NotificationManager) getSystemService(NOTIFICATION_SERVICE);
        if (nm == null) {
            return;
        }
        NotificationChannel ch = new NotificationChannel(CHANNEL_ID, "叫一声就应",
                NotificationManager.IMPORTANCE_LOW);
        ch.setDescription("唤醒词监听正在运行");
        nm.createNotificationChannel(ch);
    }

    @Override
    public void onDestroy() {
        super.onDestroy();
    }

    @Override
    public IBinder onBind(Intent intent) {
        return null;
    }
}
