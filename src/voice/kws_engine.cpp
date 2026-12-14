#include "kws_engine.h"

#include <QMutex>
#include <QMutexLocker>
#include <QStringList>

#include <cstring>
#include <vector>

#if defined(ANDROID)
#include <jni.h>

#include "sherpa-onnx/c-api/c-api.h"
#endif

namespace {

// 采集与模型都按 16 kHz 单声道；AudioCapture.java 里写死了同样的值。
constexpr int kSampleRate = 16000;
// 关键词文件的默认名，放在模型目录里
constexpr char kKeywordsFile[] = "keywords.txt";

// feedPcm 可能从 Java 的采集线程进来，而 decode 不能被两个线程同时进。
QMutex g_feedMutex;

// 当前存活的引擎：JNI 采集回调只认这个指针（同一时刻只有一个语音实例）
KwsEngine *g_current = nullptr;

} // namespace

KwsEngine::KwsEngine(QObject *parent)
    : VoiceEngine(parent)
{
    g_current = this;
}

KwsEngine::~KwsEngine()
{
    if (g_current == this)
        g_current = nullptr;
#if defined(ANDROID)
    if (m_spotter) {
        if (m_stream)
            SherpaOnnxDestroyOnlineStream(m_stream);
        SherpaOnnxDestroyKeywordSpotter(m_spotter);
    }
#endif
    m_spotter = nullptr;
    m_stream = nullptr;
}

bool KwsEngine::init(const QString &modelDir, float threshold)
{
#if defined(ANDROID)
    if (m_spotter)
        return true;

    const QByteArray tokens = (modelDir + QStringLiteral("/tokens.txt")).toUtf8();
    const QByteArray encoder = (modelDir + QStringLiteral("/encoder.int8.onnx")).toUtf8();
    const QByteArray decoder = (modelDir + QStringLiteral("/decoder.onnx")).toUtf8();
    const QByteArray joiner = (modelDir + QStringLiteral("/joiner.int8.onnx")).toUtf8();
    const QByteArray keywords = (modelDir + QLatin1Char('/') + QLatin1String(kKeywordsFile)).toUtf8();

    SherpaOnnxKeywordSpotterConfig config;
    std::memset(&config, 0, sizeof(config));

    config.feat_config.sample_rate = kSampleRate;
    config.feat_config.feature_dim = 80;

    config.model_config.transducer.encoder = encoder.constData();
    config.model_config.transducer.decoder = decoder.constData();
    config.model_config.transducer.joiner = joiner.constData();
    config.model_config.tokens = tokens.constData();
    config.model_config.num_threads = 2;
    config.model_config.provider = "cpu";
    config.model_config.debug = 0;

    config.max_active_paths = 4;
    config.num_trailing_blanks = 1;
    config.keywords_score = 1.0f;
    config.keywords_threshold = threshold;
    config.keywords_file = keywords.constData();

    m_spotter = SherpaOnnxCreateKeywordSpotter(&config);
    if (!m_spotter) {
        emit errorOccurred(QStringLiteral("kws_init_failed"),
                           QStringLiteral("唤醒词模型加载失败: %1").arg(modelDir));
        return false;
    }
    m_stream = SherpaOnnxCreateKeywordStream(m_spotter);
    if (!m_stream) {
        SherpaOnnxDestroyKeywordSpotter(m_spotter);
        m_spotter = nullptr;
        emit errorOccurred(QStringLiteral("kws_stream_failed"), QStringLiteral("唤醒词流创建失败"));
        return false;
    }
    return true;
#else
    Q_UNUSED(modelDir)
    Q_UNUSED(threshold)
    return false;
#endif
}

bool KwsEngine::available() const
{
    return m_spotter != nullptr;
}

QString KwsEngine::wakeWord() const
{
    // 真正的词表在 keywords.txt 里；这里只给界面展示用（设置页显示"当前唤醒词"）
    return m_wakeWord.isEmpty() ? QStringLiteral("小伴小伴") : m_wakeWord;
}

void KwsEngine::startListening()
{
    if (!m_spotter)
        return;
    m_listening = true;
}

void KwsEngine::stopListening()
{
    m_listening = false;
#if defined(ANDROID)
    if (m_spotter && m_stream) {
        QMutexLocker lock(&g_feedMutex);
        SherpaOnnxResetKeywordStream(m_spotter, m_stream);
    }
#endif
}

void KwsEngine::feedPcm(const qint16 *samples, int count)
{
#if defined(ANDROID)
    if (!m_spotter || !m_stream || !m_listening || count <= 0)
        return;

    QMutexLocker lock(&g_feedMutex);
    // sherpa 吃的是 float 采样（-1.0 ~ 1.0），麦克风给的是 int16，这里转换。
    // 转换缓冲复用一个成员以外的局部 vector：每块 0.1 秒左右，分配开销可以忽略。
    std::vector<float> pcm(static_cast<size_t>(count));
    for (int i = 0; i < count; ++i)
        pcm[static_cast<size_t>(i)] = static_cast<float>(samples[i]) / 32768.0f;

    SherpaOnnxOnlineStreamAcceptWaveform(m_stream, kSampleRate, pcm.data(), count);
    while (SherpaOnnxIsKeywordStreamReady(m_spotter, m_stream)) {
        SherpaOnnxDecodeKeywordStream(m_spotter, m_stream);
    }
    drainResult();
#else
    Q_UNUSED(samples)
    Q_UNUSED(count)
#endif
}

void KwsEngine::drainResult()
{
#if defined(ANDROID)
    if (!m_spotter || !m_stream)
        return;
    const SherpaOnnxKeywordResult *result = SherpaOnnxGetKeywordResult(m_spotter, m_stream);
    if (!result)
        return;
    QString word;
    if (result->keyword && *result->keyword)
        word = QString::fromUtf8(result->keyword);
    SherpaOnnxDestroyKeywordResult(result);
    if (word.isEmpty())
        return;

    // 命中后清流再继续听：否则同一句话会被重复触发多次
    SherpaOnnxResetKeywordStream(m_spotter, m_stream);
    emit wakeWordDetected(word);
#endif
}

#if defined(ANDROID)
// ---------------------------------------------------------------- JNI 入口
// Java 侧：android/src/com/yiban/elder/AudioCapture.java 的 native onPcm(short[], int)
extern "C" JNIEXPORT void JNICALL
Java_com_yiban_elder_AudioCapture_onPcm(JNIEnv *env, jclass, jshortArray samples, jint count)
{
    KwsEngine *engine = g_current;
    if (!engine || !samples || count <= 0)
        return;
    jboolean isCopy = JNI_FALSE;
    jshort *data = env->GetShortArrayElements(samples, &isCopy);
    if (!data)
        return;
    engine->feedPcm(reinterpret_cast<const qint16 *>(data), int(count));
    env->ReleaseShortArrayElements(samples, data, JNI_ABORT);
}
#endif
