package com.yiban.elder;

import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.Service;
import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.content.pm.ServiceInfo;
import android.os.Build;
import android.os.IBinder;
import android.util.Log;

/**
 * 唤醒词监听的前台服务（AG2 · S4 / W3）。
 *
 * Android 9 起，后台 App 的 AudioRecord 不会报错，只会一直收到全零静音；灭屏后想继续听
 * 唤醒词，必须用 microphone 类型的前台服务把进程顶在前台。本服务只做两件事：
 *   1. 发常驻通知，告诉用户"正在听"，点通知可回到 App 里关掉；
 *   2. 维持前台优先级，音频采集仍由 AudioCapture.java 的线程完成。
 *
 * 只跟着"用户打开/关闭「叫一声就应」开关"起停，不要跟着每次暂停采集一起停——
 * 播一次"我在"、到点提醒、听一句都会暂停采集，服务跟着停的话灭屏保活就没了
 * （审计 PR #18 第二轮 P1-2）。
 *
 * 只能在 Activity 可见时启动（Android 12+ 从后台启动 microphone 类型前台服务会抛异常），
 * 所以由 VoiceVM 在用户刚点了开关 / 采集真的开始时经 Platform 调过来。
 */
public final class ListenService extends Service {

    private static final String TAG = "kws.ListenService";
    private static final String CHANNEL_ID = "listen";
    private static final int NOTIF_ID = 9100;
    private static final String ACTION_STOP = "com.yiban.elder.LISTEN_STOP";
    // 启动次数：延迟 stop 时用来判断中间是否又启动过（审计第三轮 n06：600ms 内关再开，旧 stop 会停掉新服务）
    private static volatile long sStartGeneration = 0;

    private BroadcastReceiver mStopReceiver;

    public static void start(Context ctx) {
        if (ctx == null) {
            return;
        }
        try {
            sStartGeneration++;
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
        // 如果 startForegroundService 之后紧接着 stop，部分系统版本会判"起了前台服务却没调
        // startForeground"而崩溃（审计第二轮 P1-8）。延迟 600ms 再停，给 onStartCommand 跑完的机会。
        final Context app = ctx.getApplicationContext();
        final long generation = sStartGeneration;
        new android.os.Handler(android.os.Looper.getMainLooper()).postDelayed(() -> {
            if (generation != sStartGeneration) {
                return;      // 这 600ms 内又启动过：不能把新服务停掉
            }
            try {
                app.stopService(new Intent(app, ListenService.class));
            } catch (Throwable ignored) {
            }
        }, 600);
    }

    @Override
    public int onStartCommand(Intent intent, int flags, int startId) {
        ensureChannel();
        int icon = getApplicationInfo().icon;
        if (icon == 0) {
            icon = android.R.drawable.ic_dialog_info;
        }
        // 点通知回到 App（看护人可以在设置里关掉"叫一声就应"）
        android.app.PendingIntent contentIntent = null;
        try {
            Intent launch = getPackageManager().getLaunchIntentForPackage(getPackageName());
            if (launch != null) {
                launch.addFlags(Intent.FLAG_ACTIVITY_SINGLE_TOP | Intent.FLAG_ACTIVITY_CLEAR_TOP);
                int piFlags = android.app.PendingIntent.FLAG_UPDATE_CURRENT;
                if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.M) {
                    piFlags |= android.app.PendingIntent.FLAG_IMMUTABLE;
                }
                contentIntent = android.app.PendingIntent.getActivity(this, 0, launch, piFlags);
            }
        } catch (Throwable ignored) {
        }
        Notification.Builder builder = Build.VERSION.SDK_INT >= Build.VERSION_CODES.O
                ? new Notification.Builder(this, CHANNEL_ID)
                : new Notification.Builder(this);
        builder.setSmallIcon(icon)
                .setContentTitle("颐伴正在听「小伴小伴」")
                // 文案要和实际行为一致：唤醒词在本机识别；唤醒后说的话交给手机自带的语音识别服务
                // （可能联网），对话内容还会上传到云端陪伴记录（审计 PR #18 第二轮 P0-1）。
                .setContentText("唤醒词只在本机识别；唤醒后说的话由手机语音服务处理")
                .setOngoing(true);
        if (contentIntent != null) {
            builder.setContentIntent(contentIntent);
        }
        // 通知栏「关闭」按钮：看护人不用进 App 也能停（审计第二轮 P2-8）。
        // 用动态广播接收器（服务还在跑时一定收得到），收到后通知 C++ 关掉开关。
        try {
            Intent stopIntent = new Intent(ACTION_STOP).setPackage(getPackageName());
            int stopFlags = android.app.PendingIntent.FLAG_UPDATE_CURRENT;
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.M) {
                stopFlags |= android.app.PendingIntent.FLAG_IMMUTABLE;
            }
            android.app.PendingIntent stopPi =
                    android.app.PendingIntent.getBroadcast(this, 1, stopIntent, stopFlags);
            builder.addAction(android.R.drawable.ic_menu_close_clear_cancel, "关闭", stopPi);
        } catch (Throwable ignored) {
        }
        Notification n = builder.build();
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
        // 不要 START_STICKY：进程被杀后别留下一个没人管的"正在听"通知（审计第二轮 P2-8）
        return START_NOT_STICKY;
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
    public void onCreate() {
        super.onCreate();
        // 通知栏「关闭」按钮 → 让 C++ 关掉「叫一声就应」开关（会停采集、停本服务）
        mStopReceiver = new BroadcastReceiver() {
            @Override
            public void onReceive(Context context, Intent intent) {
                try {
                    YibanPlatform.onListenStopRequested();
                } catch (Throwable ignored) {
                }
                stopSelf();
            }
        };
        IntentFilter filter = new IntentFilter(ACTION_STOP);
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
            registerReceiver(mStopReceiver, filter, Context.RECEIVER_NOT_EXPORTED);
        } else {
            registerReceiver(mStopReceiver, filter);
        }
    }

    @Override
    public void onDestroy() {
        super.onDestroy();
        if (mStopReceiver != null) {
            try {
                unregisterReceiver(mStopReceiver);
            } catch (Throwable ignored) {
            }
            mStopReceiver = null;
        }
    }

    @Override
    public IBinder onBind(Intent intent) {
        return null;
    }
}
