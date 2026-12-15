#include "kws_engine.h"

#include "kws_logic.h"

#include <QDebug>
#include <QFileInfo>
#include <QMetaObject>
#include <QMutex>
#include <QMutexLocker>
#include <QStringList>

#include <cstring>

#if defined(Q_OS_ANDROID)
#include <jni.h>

#include "sherpa-onnx/c-api/c-api.h"
#endif

namespace {

// 采集与模型都按 16 kHz 单声道；AudioCapture.java 里写死了同样的值。
constexpr int kSampleRate = 16000;

// 官方包里的文件名带训练后缀，直接用原名，省掉一步人工改名。
// 放进 assets 时：android/assets/models/kws-zipformer-wenetspeech-3.3M/
const char *const kModelFiles[] = {
    "encoder-epoch-12-avg-2-chunk-16-left-64.int8.onnx",
    "decoder-epoch-12-avg-2-chunk-16-left-64.onnx",
    "joiner-epoch-12-avg-2-chunk-16-left-64.int8.onnx",
    "tokens.txt",
    "keywords.txt",
};

// 同时保护 g_current 和 sherpa 句柄：JNI 线程、引擎析构、start/stop 都要拿它。
QMutex g_mutex;
KwsEngine *g_current = nullptr;

} // namespace

KwsEngine::KwsEngine(QObject *parent)
    : VoiceEngine(parent)
{
    // 注意：这里不设置 g_current。init 成功后才登记（审计 P0-2），
    // 否则一个失败/未初始化的实例会抢走 JNI 回调。
}

KwsEngine::~KwsEngine()
{
    // 先停采集：采集线程可能正等着 g_mutex，必须先让它退出再拿锁，否则死锁。
    stopListening();

    QMutexLocker lock(&g_mutex);
    if (g_current == this)
        g_current = nullptr;
#if defined(Q_OS_ANDROID)
    if (m_stream) {
        SherpaOnnxDestroyOnlineStream(m_stream);
        m_stream = nullptr;
    }
    if (m_spotter) {
        SherpaOnnxDestroyKeywordSpotter(m_spotter);
        m_spotter = nullptr;
    }
#endif
    m_ready = false;
}

bool KwsEngine::init(const QString &modelDir, float threshold)
{
#if defined(Q_OS_ANDROID)
    if (m_spotter)
        return true;

    // 缺文件要报出来：以前是静默 NULL，现场只会看到"唤醒词失灵"。
    QStringList missing;
    for (const char *name : kModelFiles) {
        const QString path = modelDir + QLatin1Char('/') + QLatin1String(name);
        if (!QFileInfo::exists(path))
            missing << QLatin1String(name);
    }
    if (!missing.isEmpty()) {
        const QString detail = QStringLiteral("唤醒词模型缺文件（%1）：%2 %3")
                .arg(modelDir, missing.join(QStringLiteral(", ")));
        qWarning().noquote() << "kws:" << detail;
        emit errorOccurred(QStringLiteral("kws_model_missing"), detail);
        return false;
    }

    const QByteArray tokens = (modelDir + QStringLiteral("/tokens.txt")).toUtf8();
    const QByteArray encoder =
            (modelDir + QStringLiteral("/encoder-epoch-12-avg-2-chunk-16-left-64.int8.onnx")).toUtf8();
    const QByteArray decoder =
            (modelDir + QStringLiteral("/decoder-epoch-12-avg-2-chunk-16-left-64.onnx")).toUtf8();
    const QByteArray joiner =
            (modelDir + QStringLiteral("/joiner-epoch-12-avg-2-chunk-16-left-64.int8.onnx")).toUtf8();
    const QByteArray keywords = (modelDir + QStringLiteral("/keywords.txt")).toUtf8();

    SherpaOnnxKeywordSpotterConfig config;
    std::memset(&config, 0, sizeof(config));

    config.feat_config.sample_rate = kSampleRate;
    config.feat_config.feature_dim = 80;

    config.model_config.transducer.encoder = encoder.constData();
    config.model_config.transducer.decoder = decoder.constData();
    config.model_config.transducer.joiner = joiner.constData();
    config.model_config.tokens = tokens.constData();
    // 对齐 c-api.h 里同一个模型（kws-zipformer-wenetspeech-3.3M）的官方示例：
    // num_threads=1、keywords_score=3.0。3.3M 开两线程几乎不提速，常驻更耗电。
    config.model_config.num_threads = 1;
    config.model_config.provider = "cpu";
    config.model_config.debug = 0;

    config.max_active_paths = 4;
    config.num_trailing_blanks = 1;
    config.keywords_score = 3.0f;
    config.keywords_threshold = threshold;
    config.keywords_file = keywords.constData();

    m_spotter = SherpaOnnxCreateKeywordSpotter(&config);
    if (!m_spotter) {
        const QString detail = QStringLiteral("唤醒词模型加载失败: %1").arg(modelDir);
        qWarning().noquote() << "kws:" << detail;
        emit errorOccurred(QStringLiteral("kws_init_failed"), detail);
        return false;
    }
    m_stream = SherpaOnnxCreateKeywordStream(m_spotter);
    if (!m_stream) {
        SherpaOnnxDestroyKeywordSpotter(m_spotter);
        m_spotter = nullptr;
        const QString detail = QStringLiteral("唤醒词流创建失败");
        qWarning().noquote() << "kws:" << detail;
        emit errorOccurred(QStringLiteral("kws_stream_failed"), detail);
        return false;
    }

    m_ready = true;
    {
        QMutexLocker lock(&g_mutex);
        g_current = this;
    }
    qInfo().noquote() << "kws: 模型已加载" << modelDir << "threshold=" << threshold;
    return true;
#else
    Q_UNUSED(modelDir)
    Q_UNUSED(threshold)
    return false;
#endif
}

bool KwsEngine::available() const
{
    return m_ready;
}

void KwsEngine::startListening()
{
    // 真正的开麦由 Platform 层负责（下一份 PR 接线）；这里只切标志。
    if (!m_ready)
        return;
    m_listening = true;
    qInfo().noquote() << "kws: 开始监听";
}

void KwsEngine::stopListening()
{
    m_listening = false;
#if defined(Q_OS_ANDROID)
    QMutexLocker lock(&g_mutex);
    if (m_spotter && m_stream)
        SherpaOnnxResetKeywordStream(m_spotter, m_stream);
#endif
}

void KwsEngine::feedPcm(const qint16 *samples, int count)
{
#if defined(Q_OS_ANDROID)
    // 调用方（JNI）已持有 g_mutex，这里不能再加锁（QMutex 非递归）。
    if (!m_spotter || !m_stream || !m_listening || count <= 0)
        return;

    m_pcm.resize(static_cast<size_t>(count));
    for (int i = 0; i < count; ++i)
        m_pcm[static_cast<size_t>(i)] = static_cast<float>(samples[i]) / 32768.0f;

    SherpaOnnxOnlineStreamAcceptWaveform(m_stream, kSampleRate, m_pcm.data(), count);

    // 每 decode 一块就取一次结果：同一批里命中两次也能分别处理（审计 P2-1）。
    while (SherpaOnnxIsKeywordStreamReady(m_spotter, m_stream)) {
        SherpaOnnxDecodeKeywordStream(m_spotter, m_stream);

        const SherpaOnnxKeywordResult *result =
                SherpaOnnxGetKeywordResult(m_spotter, m_stream);
        if (!result)
            continue;
        QString word;
        if (result->keyword && *result->keyword)
            word = QString::fromUtf8(result->keyword);
        SherpaOnnxDestroyKeywordResult(result);
        if (word.isEmpty())
            continue;

        // 命中后清流再继续听：否则同一句话会被重复触发多次。
        SherpaOnnxResetKeywordStream(m_spotter, m_stream);
        qInfo().noquote() << "kws: 命中" << word;

        // 切回引擎所在线程再发信号：现在还在 JNI 线程里、并且持着 g_mutex。
        // 对象已析构时这条事件会被 Qt 直接丢弃。
        QMetaObject::invokeMethod(this, [this, word] {
            if (KwsLogic::isSosKeyword(word))
                emit sosWordDetected(word);
            else
                emit wakeWordDetected(word);
        }, Qt::QueuedConnection);
    }
#else
    Q_UNUSED(samples)
    Q_UNUSED(count)
#endif
}

#if defined(Q_OS_ANDROID)
// ---------------------------------------------------------------- JNI 入口
// Java 侧：android/src/com/yiban/elder/AudioCapture.java 的 native onPcm(short[], int)
extern "C" JNIEXPORT void JNICALL
Java_com_yiban_elder_AudioCapture_onPcm(JNIEnv *env, jclass, jshortArray samples, jint count)
{
    if (!samples || count <= 0 || count > env->GetArrayLength(samples))
        return;
    jshort *data = env->GetShortArrayElements(samples, nullptr);
    if (!data)
        return;
    {
        // 读指针和喂数据在同一把锁里完成，析构不会在两者之间把句柄释放掉（审计 P0-2）
        QMutexLocker lock(&g_mutex);
        if (KwsEngine *e = g_current)
            e->feedPcm(reinterpret_cast<const qint16 *>(data), int(count));
    }
    env->ReleaseShortArrayElements(samples, data, JNI_ABORT);
}
#endif
