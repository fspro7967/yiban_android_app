#include "local_asr.h"

#include "sherpa-onnx/c-api/c-api.h"

#include <QFileInfo>

#include <algorithm>
#include <cstring>

namespace {
constexpr char kModel[] = "model.int8.onnx";
constexpr char kTokens[] = "tokens.txt";
constexpr char kVad[] = "silero_vad.onnx";

// VAD 要听到一小段才确认是人声，往前多留一些，否则"对""要"的开头会被切掉。
constexpr size_t kPreRoll = LocalAsr::kSampleRate * 6 / 10;

// 音频一开头就是人声时，模型会漏掉第一个字，识别前垫一小段静音。
constexpr int kLeadIn = LocalAsr::kSampleRate / 5;
} // namespace

LocalAsr::~LocalAsr()
{
    if (m_vad)
        SherpaOnnxDestroyVoiceActivityDetector(m_vad);
    if (m_recognizer)
        SherpaOnnxDestroyOfflineRecognizer(m_recognizer);
}

QStringList LocalAsr::modelFiles()
{
    return { QLatin1String(kModel), QLatin1String(kTokens), QLatin1String(kVad) };
}

bool LocalAsr::load(const QString &modelDir, QString *errorOut)
{
    const auto path = [&modelDir](const char *name) {
        return (modelDir + QLatin1Char('/') + QLatin1String(name)).toUtf8();
    };
    // 缺文件时 sherpa 可能直接退出进程，必须先查。
    for (const QString &name : modelFiles()) {
        if (!QFileInfo::exists(modelDir + QLatin1Char('/') + name)) {
            *errorOut = QStringLiteral("语音识别模型缺文件: %1").arg(name);
            return false;
        }
    }

    const QByteArray model = path(kModel), tokens = path(kTokens), vad = path(kVad);

    SherpaOnnxOfflineRecognizerConfig asr;
    std::memset(&asr, 0, sizeof(asr));
    asr.feat_config.sample_rate = kSampleRate;
    asr.feat_config.feature_dim = 80;
    asr.model_config.zipformer_ctc.model = model.constData();
    asr.model_config.tokens = tokens.constData();
    asr.model_config.num_threads = 2;
    asr.model_config.provider = "cpu";
    asr.decoding_method = "greedy_search";
    m_recognizer = SherpaOnnxCreateOfflineRecognizer(&asr);
    if (!m_recognizer) {
        *errorOut = QStringLiteral("语音识别模型加载失败");
        return false;
    }

    SherpaOnnxVadModelConfig config;
    std::memset(&config, 0, sizeof(config));
    config.silero_vad.model = vad.constData();
    config.silero_vad.threshold = 0.25f;           // 再低会判不出"说完了"；0.5 时带噪语音漏检明显
    config.silero_vad.min_silence_duration = 0.1f; // 收尾停顿由 UtteranceGate 统一算
    config.silero_vad.min_speech_duration = 0.1f;  // "对""要"只有零点几秒
    config.silero_vad.max_speech_duration = 20.0f;
    config.silero_vad.window_size = 512;
    config.sample_rate = kSampleRate;
    config.num_threads = 1;
    config.provider = "cpu";
    m_vad = SherpaOnnxCreateVoiceActivityDetector(&config, 30.0f);
    if (!m_vad) {
        *errorOut = QStringLiteral("人声检测模型加载失败");
        return false;
    }
    return true;
}

void LocalAsr::begin(int noSpeechMs)
{
    SherpaOnnxVoiceActivityDetectorReset(m_vad);
    SherpaOnnxVoiceActivityDetectorClear(m_vad);
    m_gate.begin(noSpeechMs);
    m_samples.clear();
    m_onset = 0;
}

UtteranceGate::Event LocalAsr::feed(const float *samples, int count)
{
    m_samples.insert(m_samples.end(), samples, samples + count);
    SherpaOnnxVoiceActivityDetectorAcceptWaveform(m_vad, samples, count);
    const bool speech = SherpaOnnxVoiceActivityDetectorDetected(m_vad);
    // 音频自己存了整段，VAD 切好的小段不用，及时清掉。
    while (!SherpaOnnxVoiceActivityDetectorEmpty(m_vad))
        SherpaOnnxVoiceActivityDetectorPop(m_vad);

    const auto event = m_gate.feed(speech, count * 1000 / kSampleRate);
    if (event == UtteranceGate::Event::Started) {
        const size_t heard = m_samples.size() - size_t(count);
        m_onset = heard > kPreRoll ? heard - kPreRoll : 0;
    }
    return event;
}

std::vector<float> LocalAsr::takeSamples()
{
    std::vector<float> out(m_samples.begin() + std::ptrdiff_t(std::min(m_onset, m_samples.size())),
                           m_samples.end());
    m_samples.clear();
    m_onset = 0;
    return out;
}

QString LocalAsr::recognize(const std::vector<float> &samples) const
{
    if (samples.empty())
        return {};
    const SherpaOnnxOfflineStream *stream = SherpaOnnxCreateOfflineStream(m_recognizer);
    if (!stream)
        return {};
    // 离线接口按整段音频处理，拼成一段再喂。
    std::vector<float> padded(kLeadIn, 0.0f);
    padded.insert(padded.end(), samples.begin(), samples.end());
    SherpaOnnxAcceptWaveformOffline(stream, kSampleRate, padded.data(), int32_t(padded.size()));
    SherpaOnnxDecodeOfflineStream(m_recognizer, stream);
    QString text;
    if (const SherpaOnnxOfflineRecognizerResult *result = SherpaOnnxGetOfflineStreamResult(stream)) {
        text = QString::fromUtf8(result->text).trimmed();
        SherpaOnnxDestroyOfflineRecognizerResult(result);
    }
    SherpaOnnxDestroyOfflineStream(stream);
    return text;
}
