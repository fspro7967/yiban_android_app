#include "kws_engine.h"

#include "assetextractor.h"
#include "kws_logic.h"
#include "local_asr.h"
#include "platform.h"

#include <QCoreApplication>
#include <QDebug>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QMetaObject>
#include <QMutex>
#include <QMutexLocker>
#include <QPointer>
#include <QSaveFile>
#include <QStandardPaths>
#include <QStringList>
#include <QTimer>
#include <QtConcurrent>

#include <cstring>
#include <utility>

#if defined(Q_OS_ANDROID)
#include <jni.h>

#include "sherpa-onnx/c-api/c-api.h"
#endif

namespace {

// 采集与模型都按 16 kHz 单声道；AudioCapture.java 里写死了同样的值。
constexpr int kSampleRate = 16000;

// 与 android/assets/models/ 下的目录同名：assets:/models/kws-... → 私有目录同名
constexpr char kAssetDirName[] = "kws-zipformer-wenetspeech-3.3M";
constexpr char kAsrDirName[] = "asr-zipformer-ctc-small-zh-2025-07-16";

// 官方包里的文件名带训练后缀，直接用原名，省掉一步人工改名。
// assets:/ 引擎不能列目录，清单必须显式给出（AssetExtractor 也要求）。
QStringList modelFiles()
{
    return {
        QStringLiteral("encoder-epoch-12-avg-2-chunk-16-left-64.int8.onnx"),
        QStringLiteral("decoder-epoch-12-avg-2-chunk-16-left-64.onnx"),
        QStringLiteral("joiner-epoch-12-avg-2-chunk-16-left-64.int8.onnx"),
        QStringLiteral("tokens.txt"),
    };
}

// 词表单独处理：AssetExtractor 只比对上次提取的清单，文件名不变就不会更新，
// 而词表和阈值要反复调。所以每次加载都用 APK 里的版本覆盖私有目录里的旧文件。
const QString kKeywordsFile = QStringLiteral("keywords.txt");

bool refreshKeywords(const QString &assetDir, const QString &targetDir, QString *err)
{
    QFile source(assetDir + QLatin1Char('/') + kKeywordsFile);
    if (!source.open(QIODevice::ReadOnly)) {
        *err = QStringLiteral("无法读取词表: %1").arg(source.fileName());
        return false;
    }
    const QByteArray content = source.readAll();
    if (content.trimmed().isEmpty()) {
        *err = QStringLiteral("词表是空的: %1").arg(source.fileName());
        return false;
    }
    QSaveFile target(targetDir + QLatin1Char('/') + kKeywordsFile);
    if (!target.open(QIODevice::WriteOnly) || target.write(content) != content.size()
            || !target.commit()) {
        *err = QStringLiteral("无法写入词表: %1").arg(target.fileName());
        return false;
    }
    return true;
}

QString modelRootDir()
{
    return QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)
        + QStringLiteral("/models");
}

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
    // 后台加载还在跑就先等它结束：worker 抓着 this，提前销毁会 UAF。
    if (m_initializing && m_initFuture.isRunning())
        m_initFuture.waitForFinished();

    // 先停采集：采集线程可能正等着 g_mutex，必须先让它退出再拿锁，否则死锁。
    stopListening();
    stopUtterance();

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
    const QStringList files = modelFiles() << kKeywordsFile;
    for (const QString &name : files) {
        const QString path = modelDir + QLatin1Char('/') + name;
        if (!QFileInfo::exists(path))
            missing << name;
    }
    if (!missing.isEmpty()) {
        const QString detail = QStringLiteral("唤醒词模型缺文件（%1）：%2")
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

    // 先建局部变量，成功后再持锁赋值给成员：后台线程写 m_spotter、主线程
    // stopListening() 读它，不加锁是数据竞争（审计 PR #18 C-1）。
    const SherpaOnnxKeywordSpotter *spotter = SherpaOnnxCreateKeywordSpotter(&config);
    if (!spotter) {
        const QString detail = QStringLiteral("唤醒词模型加载失败: %1").arg(modelDir);
        qWarning().noquote() << "kws:" << detail;
        emit errorOccurred(QStringLiteral("kws_init_failed"), detail);
        return false;
    }
    const SherpaOnnxOnlineStream *stream = SherpaOnnxCreateKeywordStream(spotter);
    if (!stream) {
        SherpaOnnxDestroyKeywordSpotter(spotter);
        const QString detail = QStringLiteral("唤醒词流创建失败");
        qWarning().noquote() << "kws:" << detail;
        emit errorOccurred(QStringLiteral("kws_stream_failed"), detail);
        return false;
    }
    {
        QMutexLocker lock(&g_mutex);
        m_spotter = spotter;
        m_stream = stream;
    }

    qInfo().noquote() << "kws: 模型已加载" << modelDir << "threshold=" << threshold;
    return true;
#else
    Q_UNUSED(modelDir)
    Q_UNUSED(threshold)
    return false;
#endif
}

void KwsEngine::initAsync()
{
#if defined(Q_OS_ANDROID)
    if (m_initializing || m_ready)
        return;
    m_initializing = true;

    const QString assetDir = QStringLiteral("assets:/models/") + QLatin1String(kAssetDirName);
    const QString targetDir = modelRootDir() + QLatin1Char('/') + QLatin1String(kAssetDirName);

    auto *watcher = new QFutureWatcher<bool>(this);
    connect(watcher, &QFutureWatcher<bool>::finished, this, [this, watcher] {
        watcher->deleteLater();
        m_initializing = false;
        if (!watcher->result()) {
            // init / 资产提取失败的具体原因已在后台 emit 过 errorOccurred；
            // 这里再发一条通用的，保证 VoiceVM 一定能收到"准备失败"（审计 B-8）。
            emit errorOccurred(QStringLiteral("kws_prepare_failed"),
                               QStringLiteral("唤醒词准备失败，可以关掉开关再打开重试"));
            emit readyChanged();
            return;
        }
        // ready 和 g_current 只在主线程置位（审计 P1-2）
        {
            QMutexLocker lock(&g_mutex);
            g_current = this;
        }
        m_ready = true;
        qInfo().noquote() << "kws: 唤醒词就绪";
        emit readyChanged();
    });
    m_initFuture = QtConcurrent::run([this, assetDir, targetDir]() -> bool {
        QString err;
        if (!AssetExtractor::ensureExtracted(assetDir, targetDir, modelFiles(), &err)) {
            qWarning().noquote() << "kws: 资产提取失败" << err;
            return false;
        }
        if (!refreshKeywords(assetDir, targetDir, &err)) {
            qWarning().noquote() << "kws: 词表更新失败" << err;
            return false;
        }
        return init(targetDir);
    });
    watcher->setFuture(m_initFuture);
#endif
}

void KwsEngine::prepare()
{
    // 用户打开开关时才真正加载（审计 PR #18 B-2）
    initAsync();
    prepareRecognizer();
}

bool KwsEngine::preparing() const
{
    return m_initializing;
}

bool KwsEngine::available() const
{
    return m_ready;
}

bool KwsEngine::startListening()
{
    m_shouldListen = true;
    if (!m_ready)
        return false;      // 还没准备好：不当成"在听"（审计 A-2）
    if (m_mode == Mode::Wake)
        return true;
    stopUtterance();

    // 真正开麦：AudioRecord 在 Java 侧，由 Platform 层统一切过去（没有权限/被占用返回 false）
    if (!Platform::startAudioCapture()) {
        qWarning().noquote() << "kws: 麦克风打不开（无权限或被占用）";
        emit errorOccurred(QStringLiteral("mic_unavailable"),
                           QStringLiteral("麦克风打不开，唤醒词暂时听不到"));
        return false;
    }
    m_mode = Mode::Wake;
    qInfo().noquote() << "kws: 开始监听";
    return true;
}

void KwsEngine::stopListening()
{
    m_shouldListen = false;
    if (m_mode == Mode::Wake) {     // "听一句"占着麦克风时不动它，那边由 stopUtterance 停
        Platform::stopAudioCapture();
        m_mode = Mode::Idle;
        qInfo().noquote() << "kws: 停止监听";
    }
    if (!m_ready)
        return;            // 未就绪时别碰句柄（审计 C-1）
#if defined(Q_OS_ANDROID)
    QMutexLocker lock(&g_mutex);
    if (m_spotter && m_stream)
        SherpaOnnxResetKeywordStream(m_spotter, m_stream);
#endif
}

void KwsEngine::handleCaptureStopped()
{
    // 采集线程不是被 stop() 停掉的（麦克风被占用、设备出错、权限被撤销）：
    // 先清标志，2 秒后重试一次；重试也失败才告诉 VoiceVM 进入 no_mic（审计第二轮 P2-9）。
    if (m_mode == Mode::Utterance) {
        stopUtterance();
        emit utteranceUnavailable(QStringLiteral("录音中断"));
        return;
    }
    if (m_mode != Mode::Wake)
        return;
    m_mode = Mode::Idle;
    qWarning().noquote() << "kws: 采集线程意外退出，2 秒后重试";
    QTimer::singleShot(2000, this, [this] {
        // 这 2 秒内关开关 / 暂停了就别再开麦（审计第三轮 S-1）
        if (!m_ready || m_mode != Mode::Idle || !m_shouldListen)
            return;
        if (Platform::startAudioCapture()) {
            m_mode = Mode::Wake;
            qInfo().noquote() << "kws: 已重新开始监听";
        } else {
            qWarning().noquote() << "kws: 重新开始监听失败";
            emit errorOccurred(QStringLiteral("mic_lost"),
                               QStringLiteral("麦克风采集中断，暂时听不到了"));
        }
    });
}

void KwsEngine::handleMicSilenced()
{
    // 后台/灭屏时 AudioRecord 不报错、只给全零（审计第二轮）：告诉上层，别让通知栏
    // 一直显示"正在听"却其实什么都没听到。
    qWarning().noquote() << "kws: 连续收到全零静音，可能被系统限制了后台麦克风";
    emit errorOccurred(QStringLiteral("mic_silenced"),
                       QStringLiteral("麦克风被系统静音了，灭屏或切到后台时可能听不到"));
}

void KwsEngine::prepareRecognizer()
{
#if defined(Q_OS_ANDROID)
    if (m_asr || m_asrLoading)
        return;
    m_asrLoading = true;

    const QString assetDir = QStringLiteral("assets:/models/") + QLatin1String(kAsrDirName);
    const QString targetDir = modelRootDir() + QLatin1Char('/') + QLatin1String(kAsrDirName);
    struct Loaded { std::shared_ptr<LocalAsr> asr; QString error; };

    auto *watcher = new QFutureWatcher<Loaded>(this);
    connect(watcher, &QFutureWatcher<Loaded>::finished, this, [this, watcher] {
        watcher->deleteLater();
        m_asrLoading = false;
        const Loaded loaded = watcher->result();
        const int noSpeechMs = std::exchange(m_pendingNoSpeechMs, 0);
        if (!loaded.asr) {
            qWarning().noquote() << "asr:" << loaded.error;
            if (noSpeechMs > 0)
                emit utteranceUnavailable(loaded.error);
            return;                  // 下次"听一句"会再试
        }
        {
            QMutexLocker lock(&g_mutex);
            m_asr = loaded.asr;
        }
        qInfo().noquote() << "asr: 整句识别就绪";
        if (noSpeechMs > 0)
            beginUtterance(noSpeechMs);
    });
    // 不捕获 this：引擎析构时不用等加载结束
    watcher->setFuture(QtConcurrent::run([assetDir, targetDir]() -> Loaded {
        Loaded out;
        auto asr = std::make_shared<LocalAsr>();
        if (AssetExtractor::ensureExtracted(assetDir, targetDir, LocalAsr::modelFiles(), &out.error)
                && asr->load(targetDir, &out.error))
            out.asr = asr;
        return out;
    }));
#endif
}

void KwsEngine::listenUtterance(int noSpeechMs)
{
    stopListening();                 // 麦克风从唤醒词让给"听一句"
    stopUtterance();
    if (m_asr) {
        beginUtterance(noSpeechMs);
        return;
    }
    m_pendingNoSpeechMs = noSpeechMs;
    prepareRecognizer();
}

void KwsEngine::beginUtterance(int noSpeechMs)
{
    {
        QMutexLocker lock(&g_mutex);
        g_current = this;            // 没开唤醒词时还没登记过
        m_asr->begin(noSpeechMs);
        m_feeding = true;
        ++m_session;
    }
    m_mode = Mode::Utterance;
    if (!Platform::startAudioCapture()) {
        stopUtterance();
        reportUnavailable(QStringLiteral("麦克风打不开"));
        return;
    }
    qInfo().noquote() << "asr: 开始听一句";
}

void KwsEngine::stopUtterance()
{
    m_pendingNoSpeechMs = 0;
    {
        QMutexLocker lock(&g_mutex);
        m_feeding = false;
        ++m_session;                 // 正在识别的那一句也作废
    }
    if (m_mode == Mode::Utterance) {
        Platform::stopAudioCapture();
        m_mode = Mode::Idle;
    }
}

void KwsEngine::reportUnavailable(const QString &reason)
{
    // 晚一拍再报：调用方可能还在 listenUtterance() 里
    QMetaObject::invokeMethod(this, [this, reason] { emit utteranceUnavailable(reason); },
                              Qt::QueuedConnection);
}

void KwsEngine::convert(const qint16 *samples, int count)
{
    m_pcm.resize(static_cast<size_t>(count));
    for (int i = 0; i < count; ++i)
        m_pcm[static_cast<size_t>(i)] = static_cast<float>(samples[i]) / 32768.0f;
}

void KwsEngine::feedUtterance(const qint16 *samples, int count)
{
#if defined(Q_OS_ANDROID)
    // 在采集线程里、已持 g_mutex。
    if (!m_feeding || !m_asr)
        return;
    convert(samples, count);
    const auto event = m_asr->feed(m_pcm.data(), count);
    if (event == UtteranceGate::Event::None)
        return;
    const quint64 session = m_session;
    if (event == UtteranceGate::Event::Started) {
        QMetaObject::invokeMethod(this, [this, session] {
            if (session == m_session)
                emit utteranceStarted();
        }, Qt::QueuedConnection);
        return;
    }
    m_feeding = false;
    std::vector<float> heard;
    if (event == UtteranceGate::Event::Done)
        heard = m_asr->takeSamples();
    QMetaObject::invokeMethod(this, [this, session, heard = std::move(heard)]() mutable {
        finishUtterance(session, std::move(heard));
    }, Qt::QueuedConnection);
#else
    Q_UNUSED(samples)
    Q_UNUSED(count)
#endif
}

void KwsEngine::finishUtterance(quint64 session, std::vector<float> samples)
{
#if defined(Q_OS_ANDROID)
    if (session != m_session || m_mode != Mode::Utterance)
        return;                      // 中途被停掉了
    Platform::stopAudioCapture();
    m_mode = Mode::Idle;
    if (samples.empty()) {
        qInfo().noquote() << "asr: 没人说话";
        emit utteranceDetected(QString());
        return;
    }
    auto *watcher = new QFutureWatcher<QString>(this);
    connect(watcher, &QFutureWatcher<QString>::finished, this, [this, watcher, session] {
        watcher->deleteLater();
        if (session == m_session)
            emit utteranceDetected(watcher->result());
    });
    watcher->setFuture(QtConcurrent::run([asr = m_asr, samples = std::move(samples)] {
        QElapsedTimer clock;
        clock.start();
        const QString text = asr->recognize(samples);
        // 只记时长和字数，不记说了什么
        qInfo().noquote() << "asr: 音频" << samples.size() * 1000 / LocalAsr::kSampleRate
                          << "ms，识别用时" << clock.elapsed() << "ms，" << text.size() << "字";
        return text;
    }));
#else
    Q_UNUSED(session)
    Q_UNUSED(samples)
#endif
}

void KwsEngine::feedPcm(const qint16 *samples, int count)
{
#if defined(Q_OS_ANDROID)
    // 调用方（JNI）已持有 g_mutex，这里不能再加锁（QMutex 非递归）。
    if (count <= 0)
        return;
    if (m_mode == Mode::Utterance) {
        feedUtterance(samples, count);
        return;
    }
    if (!m_spotter || !m_stream || m_mode != Mode::Wake)
        return;

    convert(samples, count);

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
// Java 侧：android/src/com/yiban/elder/AudioCapture.java 的两个 native 回调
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

// 采集线程自己退出了（不是 VoiceVM 叫停的）：切回主线程清标志并重试（审计 B-3）
extern "C" JNIEXPORT void JNICALL
Java_com_yiban_elder_AudioCapture_onCaptureStopped(JNIEnv *, jclass)
{
    QMetaObject::invokeMethod(QCoreApplication::instance(), [] {
        QPointer<KwsEngine> engine;
        {
            QMutexLocker lock(&g_mutex);
            engine = g_current;
        }
        if (engine)
            engine->handleCaptureStopped();
    }, Qt::QueuedConnection);
}

// 连续收到全零静音（后台/灭屏被系统静音）：切回主线程上报（审计第二轮）
extern "C" JNIEXPORT void JNICALL
Java_com_yiban_elder_AudioCapture_onMicSilenced(JNIEnv *, jclass)
{
    QMetaObject::invokeMethod(QCoreApplication::instance(), [] {
        QPointer<KwsEngine> engine;
        {
            QMutexLocker lock(&g_mutex);
            engine = g_current;
        }
        if (engine)
            engine->handleMicSilenced();
    }, Qt::QueuedConnection);
}
#endif
