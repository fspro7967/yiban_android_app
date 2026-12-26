package com.yiban.elder;

import android.media.AudioAttributes;
import android.media.AudioFormat;
import android.media.AudioTrack;
import android.util.Log;

import java.util.concurrent.LinkedBlockingQueue;
import java.util.concurrent.TimeUnit;

/**
 * 放 App 自带声音：C++ 侧边合成边把 PCM 送过来，这里边收边放。
 *
 * begin() 一调用就算"正在说话"（合成首段要 0.2 秒以上），直到最后一个采样真的放完：
 * 闹钟服务靠它让路，界面靠它决定什么时候开麦。
 * 同一时刻只有一段；新的一段开始时，旧的立刻停。
 */
final class VoicePlayer {
    private static final String TAG = "YibanVoice";
    /** 合成端这么久没送来下一段就当它不会来了，不能一直占着"正在说话"。 */
    private static final long STARVED_SEC = 10;
    private static final byte[] END = new byte[0];

    private static Session sSession;

    private VoicePlayer() {
    }

    static synchronized void begin() {
        stop();
        sSession = new Session();
        sSession.start();
    }

    /** int16 单声道小端。没有 begin 或已经停了就丢掉。 */
    static synchronized void write(byte[] pcm, int sampleRate) {
        if (sSession != null && pcm.length > 0) {
            sSession.sampleRate = sampleRate;
            sSession.queue.offer(pcm);
        }
    }

    /** 没有更多声音了：放完手里的就结束。 */
    static synchronized void end() {
        if (sSession != null) {
            sSession.queue.offer(END);
        }
    }

    static synchronized void stop() {
        if (sSession != null) {
            sSession.cancel();
            sSession = null;
        }
    }

    static synchronized boolean isActive() {
        return sSession != null && !sSession.finished;
    }

    private static final class Session extends Thread {
        final LinkedBlockingQueue<byte[]> queue = new LinkedBlockingQueue<>();
        volatile int sampleRate;
        volatile boolean finished;
        private volatile boolean cancelled;
        private volatile AudioTrack track;

        Session() {
            super("yiban-voice");
        }

        void cancel() {
            cancelled = true;
            queue.offer(END);
            final AudioTrack t = track;
            if (t != null) {
                try {
                    // 立刻静音，并让卡在 write() 里的线程返回；release 由播放线程自己做
                    t.pause();
                    t.flush();
                } catch (IllegalStateException ignored) {
                }
            }
        }

        @Override
        public void run() {
            try {
                play();
            } catch (Exception e) {
                Log.w(TAG, "播放失败: " + e);
            } finally {
                final AudioTrack t = track;
                track = null;
                if (t != null) {
                    t.release();
                }
                finished = true;
            }
        }

        private void play() throws InterruptedException {
            long frames = 0;
            int bufferFrames = 0;
            while (!cancelled) {
                final byte[] pcm = queue.poll(STARVED_SEC, TimeUnit.SECONDS);
                if (pcm == null || pcm == END) {
                    break;
                }
                if (track == null) {
                    final int minBytes = AudioTrack.getMinBufferSize(sampleRate,
                            AudioFormat.CHANNEL_OUT_MONO, AudioFormat.ENCODING_PCM_16BIT);
                    final AudioTrack t = open(sampleRate, Math.max(minBytes, sampleRate / 5));
                    bufferFrames = t.getBufferSizeInFrames();
                    track = t;
                    t.play();
                }
                writeFully(pcm);
                frames += pcm.length / 2;
            }
            if (track == null || cancelled) {
                return;
            }
            // 垫一段静音：声音比缓冲区还短时（"我在"），不填满系统不会开始放。
            // 不用 track.stop() 收尾，它之后读到的播放位置是 0，没法知道放完没有。
            writeFully(new byte[bufferFrames * 2]);
            long deadline = System.currentTimeMillis() + bufferFrames * 1000L / sampleRate + 1_000L;
            while (!cancelled && System.currentTimeMillis() < deadline
                    && (track.getPlaybackHeadPosition() & 0xFFFFFFFFL) < frames) {
                Thread.sleep(20);
            }
        }

        private void writeFully(byte[] pcm) {
            int off = 0;
            while (off < pcm.length && !cancelled) {
                final int n = track.write(pcm, off, pcm.length - off);
                if (n < 0) {
                    throw new IllegalStateException("AudioTrack.write " + n);
                }
                off += n;
            }
        }

        private static AudioTrack open(int sampleRate, int bufferBytes) {
            // 和系统 TTS 一样走媒体音量，换了声音不改变老人习惯的音量键
            return new AudioTrack.Builder()
                    .setAudioAttributes(new AudioAttributes.Builder()
                            .setUsage(AudioAttributes.USAGE_MEDIA)
                            .setContentType(AudioAttributes.CONTENT_TYPE_SPEECH)
                            .build())
                    .setAudioFormat(new AudioFormat.Builder()
                            .setSampleRate(sampleRate)
                            .setEncoding(AudioFormat.ENCODING_PCM_16BIT)
                            .setChannelMask(AudioFormat.CHANNEL_OUT_MONO)
                            .build())
                    .setBufferSizeInBytes(bufferBytes)
                    .setTransferMode(AudioTrack.MODE_STREAM)
                    .build();
        }
    }
}
