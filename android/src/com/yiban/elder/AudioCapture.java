package com.yiban.elder;

import android.Manifest;
import android.content.Context;
import android.content.pm.PackageManager;
import android.media.AudioFormat;
import android.media.AudioRecord;
import android.media.MediaRecorder;
import android.util.Log;

/**
 * 麦克风采集（AG2 · S4）：把 16 kHz 单声道 PCM16 连续交给 C++ 的唤醒词引擎。
 *
 * 边界：
 *   - 本类只采集，不判断"听到了什么"——关键词判定在 src/voice/kws_engine.cpp；
 *   - 采集线程的异常一律降级为"停止采集"，绝不抛给调用方（老人端不能因为麦克风
 *     被别的 App 占用就崩）；
 *   - 灭屏后能否继续采，取决于有没有前台服务；这里只管音频本身。
 *
 * C++ 侧入口：Java_com_yiban_elder_AudioCapture_onPcm(short[], int)，
 * 见 src/voice/kws_engine_jni.cpp。
 */
public final class AudioCapture {

    private static final String TAG = "AudioCapture";
    /** 与 kws_engine.cpp 的 kSampleRate 必须一致。 */
    private static final int SAMPLE_RATE = 16000;

    private static AudioRecord sRecord;
    private static Thread sThread;
    private static volatile boolean sRunning;

    private AudioCapture() {
    }

    /** 有没有麦克风权限（没有就安静地返回 false，由界面提示去开）。 */
    public static boolean canRecord(Context ctx) {
        if (ctx == null) {
            return false;
        }
        return ctx.checkSelfPermission(Manifest.permission.RECORD_AUDIO)
                == PackageManager.PERMISSION_GRANTED;
    }

    /** 开始采集。重复调用是安全的；没有权限时返回 false。 */
    public static synchronized boolean start(Context ctx) {
        if (sRunning) {
            return true;
        }
        if (!canRecord(ctx)) {
            Log.w(TAG, "没有 RECORD_AUDIO 权限，不采集");
            return false;
        }

        final int minBuf = AudioRecord.getMinBufferSize(SAMPLE_RATE,
                AudioFormat.CHANNEL_IN_MONO, AudioFormat.ENCODING_PCM_16BIT);
        if (minBuf <= 0) {
            Log.w(TAG, "设备不支持 16 kHz 单声道采集");
            return false;
        }
        final int bufSize = Math.max(minBuf, SAMPLE_RATE / 2); // 至少 0.5 秒，减少欠载

        try {
            sRecord = new AudioRecord(MediaRecorder.AudioSource.VOICE_RECOGNITION,
                    SAMPLE_RATE, AudioFormat.CHANNEL_IN_MONO,
                    AudioFormat.ENCODING_PCM_16BIT, bufSize * 2);
        } catch (SecurityException e) {
            Log.w(TAG, "创建 AudioRecord 被拒: " + e.getMessage());
            sRecord = null;
            return false;
        }
        if (sRecord.getState() != AudioRecord.STATE_INITIALIZED) {
            Log.w(TAG, "AudioRecord 未能初始化");
            sRecord.release();
            sRecord = null;
            return false;
        }

        sRunning = true;
        sRecord.startRecording();
        sThread = new Thread(() -> loop(bufSize), "yiban-audio-capture");
        sThread.start();
        return true;
    }

    private static void loop(int bufSize) {
        final short[] buffer = new short[bufSize];
        while (sRunning) {
            final int read = sRecord.read(buffer, 0, buffer.length);
            if (read <= 0) {
                if (read < 0) {
                    Log.w(TAG, "AudioRecord.read 返回 " + read + "，停止采集");
                    break;
                }
                continue;
            }
            // 直接交给 C++；失败不重试，也不抛异常
            onPcm(buffer, read);
        }
        // 这里不要拿 AudioCapture.class 的锁：stop() 正握着它等本线程退出，会死锁。
        sRunning = false;
    }

    /**
     * 停止采集。重复调用是安全的。
     *
     * 顺序很重要：先让循环退出并 join，再 release。反过来的话，采集线程可能正卡在
     * read() 里、对着已经释放的 AudioRecord 继续读，直接抛 IllegalStateException。
     */
    public static synchronized void stop() {
        sRunning = false;
        final Thread t = sThread;
        sThread = null;
        if (t != null && t != Thread.currentThread()) {
            try {
                t.join(500);
            } catch (InterruptedException ignored) {
                Thread.currentThread().interrupt();
            }
        }
        if (sRecord != null) {
            try {
                sRecord.stop();
            } catch (IllegalStateException ignored) {
                // 没在录的时候 stop 会抛，忽略即可
            }
            sRecord.release();
            sRecord = null;
        }
    }

    /** C++ 实现：src/voice/kws_engine.cpp 的 Java_com_yiban_elder_AudioCapture_onPcm */
    private static native void onPcm(short[] samples, int count);
}
