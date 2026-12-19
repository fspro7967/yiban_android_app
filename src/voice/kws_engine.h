#pragma once

#include "voice_engine.h"

#include <QString>

#include <atomic>
#include <vector>

struct SherpaOnnxKeywordSpotter;
struct SherpaOnnxOnlineStream;

// 唤醒词引擎（AG2 · S4）：sherpa-onnx 的 KeywordSpotter，本地跑、不联网。
//
// 只做一件事：把 PCM 喂进去，命中关键词就发信号。不判业务、不开麦克风——
// 麦克风由 android/src/com/yiban/elder/AudioCapture.java 采集，经 JNI 调 feedPcm()。
//
// 只在 Android 编译（和 SpeechSynthesizer 一样：桌面构建不编 sherpa）。
class KwsEngine : public VoiceEngine
{
public:
    explicit KwsEngine(QObject *parent = nullptr);
    ~KwsEngine() override;

    // 从模型目录加载。目录里要有官方原名的 4 个文件 + keywords.txt：
    //   tokens.txt
    //   encoder-epoch-12-avg-2-chunk-16-left-64.int8.onnx
    //   decoder-epoch-12-avg-2-chunk-16-left-64.onnx
    //   joiner-epoch-12-avg-2-chunk-16-left-64.int8.onnx
    //   keywords.txt（自己生成，见 docs/语音唤醒词_S4_设计.md）
    bool init(const QString &modelDir, float threshold = 0.10f);

    bool available() const override;
    void startListening() override;
    void stopListening() override;

    // 外部（JNI）喂 16 kHz 单声道 PCM16。调用方必须持有全局锁（见 kws_engine.cpp）。
    void feedPcm(const qint16 *samples, int count);

private:
    bool m_ready = false;

    const SherpaOnnxKeywordSpotter *m_spotter = nullptr;
    const SherpaOnnxOnlineStream *m_stream = nullptr;
    std::atomic_bool m_listening {false};
    std::vector<float> m_pcm;   // 复用，避免每块分配
};
