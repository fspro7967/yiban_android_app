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
 *   - 灭屏后能否继续采，取决于有没有前台服务（W3，ListenService）；这里只管音频本身。
 *
 * 并发约定（审计 P0-3 / P2-2）：
 *   - 每个会话有自己的 AudioRecord 和 running 标志，由采集线程在 finally 里释放；
 *   - start() 先等上一次的线程彻底退出，再建新会话，避免两个线程交替喂同一引擎；
 *   - stop() 先 rec.stop() 让阻塞的 read 立刻返回，再 join；不在这里 release。
 *
 * C++ 入口：src/voice/kws_engine.cpp 末尾的 Java_com_yiban_elder_AudioCapture_onPcm。
 */
public final class AudioCapture {

    private static final String TAG = "kws.AudioCapture";
    /** 与 kws_engine.cpp 的 kSampleRate 必须一致。 */
    private static final int SAMPLE_RATE = 16000;
    /** 每次读 100 ms，单位是样本数。读得太长会拖长 stop 的等待，也让 overrun 更容易。 */
    private static final int CHUNK_SAMPLES = SAMPLE_RATE / 10;

    private static final class Session {
        final AudioRecord rec;
        volatile boolean running = true;
        Thread thread;

        Session(AudioRecord rec) {
            this.rec = rec;
        }
    }

    /** 只在 synchronized 方法里读写。 */
    private static Session sSession;
    private static Thread sLastThread;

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

    /** 开始采集。重复调用是安全的；没有权限或麦克风不可用时返回 false。 */
    public static synchronized boolean start(Context ctx) {
        if (sSession != null && sSession.running) {
            return true;
        }
        if (sLastThread != null && sLastThread.isAlive()) {
            // 上一个会话还没收尾：等它彻底退出再开新的，否则两个线程会抢着读
            try {
                sLastThread.join(1000);
            } catch (InterruptedException e) {
                Thread.currentThread().interrupt();
            }
            if (sLastThread.isAlive()) {
                Log.w(TAG, "旧采集线程未退出，暂不重启");
                return false;
            }
        }
        if (!canRecord(ctx)) {
            Log.w(TAG, "没有 RECORD_AUDIO 权限，不采集");
            return false;
        }

        // getMinBufferSize 返回的是字节数；环形缓冲给 1 秒，留足 overrun 余量。
        final int minBytes = AudioRecord.getMinBufferSize(SAMPLE_RATE,
                AudioFormat.CHANNEL_IN_MONO, AudioFormat.ENCODING_PCM_16BIT);
        if (minBytes <= 0) {
            Log.w(TAG, "设备不支持 16 kHz 单声道采集");
            return false;
        }
        final int bufBytes = Math.max(minBytes, SAMPLE_RATE * 2);

        final AudioRecord rec;
        try {
            rec = new AudioRecord(MediaRecorder.AudioSource.VOICE_RECOGNITION, SAMPLE_RATE,
                    AudioFormat.CHANNEL_IN_MONO, AudioFormat.ENCODING_PCM_16BIT, bufBytes);
        } catch (RuntimeException e) {
            Log.w(TAG, "创建 AudioRecord 失败: " + e);
            return false;
        }
        if (rec.getState() != AudioRecord.STATE_INITIALIZED) {
            rec.release();
            Log.w(TAG, "AudioRecord 未能初始化");
            return false;
        }
        try {
            rec.startRecording();
        } catch (IllegalStateException e) {
            rec.release();
            Log.w(TAG, "startRecording 抛出异常: " + e);
            return false;
        }
        // 麦克风被通话/别的 App 占用时，startRecording 不抛异常，只是状态还停在 STOPPED。
        if (rec.getRecordingState() != AudioRecord.RECORDSTATE_RECORDING) {
            Log.w(TAG, "麦克风被占用，startRecording 未生效");
            rec.release();
            return false;
        }

        final Session s = new Session(rec);
        s.thread = new Thread(() -> loop(s), "yiban-audio-capture");
        sSession = s;
        sLastThread = s.thread;
        s.thread.start();
        Log.i(TAG, "开始采集");
        return true;
    }

    private static void loop(Session s) {
        android.os.Process.setThreadPriority(android.os.Process.THREAD_PRIORITY_URGENT_AUDIO);
        final short[] buffer = new short[CHUNK_SAMPLES];
        int zeroReads = 0;
        int silentChunks = 0;
        boolean silenceReported = false;
        try {
            while (s.running) {
                final int read = s.rec.read(buffer, 0, buffer.length);
                if (read < 0) {
                    Log.w(TAG, "read=" + read + "，停止采集");
                    break;
                }
                if (read == 0) {
                    // 防忙等：读不到数据时不要空转占满一个核
                    if (++zeroReads > 50) {
                        Log.w(TAG, "连续读到 0，判定麦克风不可用");
                        break;
                    }
                    Thread.sleep(20);
                    continue;
                }
                zeroReads = 0;
                // 静音检测（审计第二轮）：Android 9+ 后台/灭屏时 AudioRecord 不报错，只会一直给全零。
                // 连续 25 块（约 2.5 秒）全零才上报一次，避免把正常停顿当成故障。
                boolean allZero = true;
                for (int i = 0; i < read; i++) {
                    if (buffer[i] != 0) {
                        allZero = false;
                        break;
                    }
                }
                if (allZero) {
                    if (++silentChunks >= 25 && !silenceReported) {
                        silenceReported = true;
                        Log.w(TAG, "连续收到全零，可能被系统静音");
                        try {
                            onMicSilenced();
                        } catch (Throwable ignored) {
                        }
                    }
                } else {
                    silentChunks = 0;
                    silenceReported = false;
                }
                onPcm(buffer, read);
            }
        } catch (Throwable t) {
            // 包括 UnsatisfiedLinkError：采集线程里未捕获的 Throwable 会杀掉整个进程，
            // 闹钟/SOS/设备心跳都会跟着挂，所以这里必须兜住。
            Log.w(TAG, "采集线程异常，停止采集", t);
        } finally {
            // s.running 还是 true = 不是 stop() 叫停的，是线程自己退出来的（出错/麦克风没了）：
            // 通知 C++ 清标志并重试（审计 PR #18 B-3）。
            final boolean unexpected = s.running;
            s.running = false;   // 只改本会话的标志
            try {
                s.rec.stop();
            } catch (IllegalStateException ignored) {
                // 没在录的时候 stop 会抛，忽略即可
            }
            s.rec.release();     // 由采集线程负责释放
            if (unexpected) {
                try {
                    onCaptureStopped();
                } catch (Throwable ignored) {
                }
            }
        }
    }

    /** 停止采集。重复调用是安全的。 */
    public static synchronized void stop() {
        final Session s = sSession;
        sSession = null;
        if (s == null) {
            return;
        }
        s.running = false;
        try {
            s.rec.stop();   // 让阻塞的 read 立即返回
        } catch (IllegalStateException ignored) {
        }
        if (s.thread != null && s.thread != Thread.currentThread()) {
            try {
                s.thread.join(1000);
            } catch (InterruptedException e) {
                Thread.currentThread().interrupt();
            }
        }
        Log.i(TAG, "停止采集");
    }

    /** C++ 实现：src/voice/kws_engine.cpp 的 Java_com_yiban_elder_AudioCapture_onPcm */
    private static native void onPcm(short[] samples, int count);

    /** C++ 实现：采集线程意外退出时通知（kws_engine.cpp 的 onCaptureStopped） */
    private static native void onCaptureStopped();

    /** C++ 实现：连续收到全零静音时上报（kws_engine.cpp 的 onMicSilenced） */
    private static native void onMicSilenced();
}
