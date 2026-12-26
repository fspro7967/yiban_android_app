#pragma once

#include "utterance_gate.h"

#include <QString>
#include <QStringList>

#include <vector>

struct SherpaOnnxOfflineRecognizer;
struct SherpaOnnxVoiceActivityDetector;

// 本机整句识别：sherpa-onnx 的中文 Zipformer CTC + silero VAD，不联网，声音不交给别的 App。
//
// 只管"音频 → 文字"：不开麦克风、不发信号、不判业务，由 KwsEngine 喂音频。
// 线程：begin / feed / takeSamples 由调用方加锁；recognize 可以在后台线程同时跑。
class LocalAsr
{
public:
    static constexpr int kSampleRate = 16000;

    LocalAsr() = default;
    ~LocalAsr();
    LocalAsr(const LocalAsr &) = delete;
    LocalAsr &operator=(const LocalAsr &) = delete;

    static QStringList modelFiles();
    // 同步阻塞，放后台线程调。
    bool load(const QString &modelDir, QString *errorOut);

    void begin(int noSpeechMs);
    UtteranceGate::Event feed(const float *samples, int count);
    // 取走这一句的音频（从开口前一点开始）。
    std::vector<float> takeSamples();

    QString recognize(const std::vector<float> &samples) const;

private:
    const SherpaOnnxOfflineRecognizer *m_recognizer = nullptr;
    const SherpaOnnxVoiceActivityDetector *m_vad = nullptr;
    UtteranceGate m_gate;
    std::vector<float> m_samples;
    size_t m_onset = 0;
};
