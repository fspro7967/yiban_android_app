#pragma once

#include "voice_engine.h"

#include <QString>

#include <atomic>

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

    // 从模型目录加载（目录里要有 tokens.txt、encoder/decoder/joiner 三个 onnx 和 keywords.txt）
    bool init(const QString &modelDir, float threshold = 0.10f);

    bool available() const override;
    QString wakeWord() const override;
    void startListening() override;
    void stopListening() override;

    // 外部（JNI）喂 16 kHz 单声道 PCM16。线程安全：内部串行化。
    void feedPcm(const qint16 *samples, int count);

private:
    void drainResult();

    // sherpa 的 C API 全程用 const 指针（Create* 返回 const，Destroy*/Accept* 收 const），
    // 成员必须跟着 const，否则赋值时 const 去不掉、编译不过。
    const SherpaOnnxKeywordSpotter *m_spotter = nullptr;
    const SherpaOnnxOnlineStream *m_stream = nullptr;
    std::atomic_bool m_listening {false};
    QString m_wakeWord;
};
