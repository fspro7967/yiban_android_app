#pragma once

#include "voice_engine.h"

#include <QString>
#include <QFuture>

#include <atomic>
#include <memory>
#include <vector>

class LocalAsr;

struct SherpaOnnxKeywordSpotter;
struct SherpaOnnxOnlineStream;

// 唤醒词引擎（AG2 · S4）：sherpa-onnx 的 KeywordSpotter，本地跑、不联网。
//
// 两种模式共用一个麦克风：平时听唤醒词；"听一句"时把 PCM 交给 LocalAsr 识别整句。不判业务。
// 麦克风由 android/src/com/yiban/elder/AudioCapture.java 采集，经 JNI 调 feedPcm()。
//
// 只在 Android 编译（和 SpeechSynthesizer 一样：桌面构建不编 sherpa）。
class KwsEngine : public VoiceEngine
{
public:
    explicit KwsEngine(QObject *parent = nullptr);
    ~KwsEngine() override;

    // 从模型目录加载（同步阻塞；调用方自己放到后台线程）。加载成功只把句柄准备好，
    // 就绪标志与 g_current 由 initAsync 的回主线程回调设置（见下）。
    bool init(const QString &modelDir, float threshold = 0.10f);

    // 后台提取 assets + 加载模型；完成后在主线程置 ready 并 emit readyChanged()。
    // 由 VoiceVM 在用户打开开关时调用（审计 PR #18 B-2），不在启动时跑。
    void initAsync();

    void prepare() override;
    bool preparing() const override;

    bool available() const override;
    bool startListening() override;
    void stopListening() override;
    void listenUtterance(int noSpeechMs) override;
    void stopUtterance() override;
    bool canRecognize() const override { return true; }
    void prepareRecognizer() override;

    // 采集线程自己退出时（JNI 回调）在主线程调：清标志并尝试重连（审计 PR #18 B-3）
    void handleCaptureStopped();
    // 连续收到全零静音（后台/灭屏被系统静音）时上报（审计第二轮）
    void handleMicSilenced();

    // 外部（JNI）喂 16 kHz 单声道 PCM16。调用方必须持有全局锁（见 kws_engine.cpp）。
    void feedPcm(const qint16 *samples, int count);

private:
    enum class Mode { Idle, Wake, Utterance };

    void beginUtterance(int noSpeechMs);
    void feedUtterance(const qint16 *samples, int count);
    void finishUtterance(quint64 session, std::vector<float> samples);
    void reportUnavailable(const QString &reason);
    void convert(const qint16 *samples, int count);

    bool m_ready = false;
    bool m_initializing = false;
    QFuture<bool> m_initFuture;   // 析构时等后台加载结束，避免 worker 用到已析构的 this

    const SherpaOnnxKeywordSpotter *m_spotter = nullptr;
    const SherpaOnnxOnlineStream *m_stream = nullptr;
    std::atomic<Mode> m_mode {Mode::Idle};      // 麦克风现在归谁

    // m_asr、m_feeding、m_session 都由 g_mutex 保护（采集线程也读）。
    std::shared_ptr<LocalAsr> m_asr;            // 识别线程各持一份，引擎析构时不用等它
    bool m_asrLoading = false;
    int m_pendingNoSpeechMs = 0;                // >0：模型加载完就开始听
    bool m_feeding = false;                     // 这一句还在收音
    quint64 m_session = 0;                      // 每次"听一句"递增，作废迟到的结果
    // "现在应该听吗"：startListening 置 true，stopListening 开头置 false。
    // 采集异常后的 2 秒重试先看它，关开关 / 暂停期间不会偷偷把麦克风再打开（审计第三轮 S-1）。
    std::atomic_bool m_shouldListen {false};
    std::vector<float> m_pcm;   // 复用，避免每块分配
};
