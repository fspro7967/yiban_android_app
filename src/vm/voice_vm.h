#pragma once

#include <QObject>
#include <QString>
#include <QtQml/qqmlregistration.h>

class QJSEngine;
class QQmlEngine;
class QTimer;
class VoiceEngine;

// 语音链路 facade（AG2 实现）：唤醒 → 识别 → 交给 agent；agent 回话 → 清洗 → 播报。
//
// 分工口径（第二阶段 §3.1）：
//   * 本类只做"听"和"说"的链路，不判业务：什么意图、要不要确认，都由 AssistantVM /
//     AppCore 决定；
//   * **所有出声都走 say()**（包括提醒播报、关怀话术），这样"播报风格清洗"和
//     "播报期间暂停监听"只需要在这里实现一处；
//   * 呼救词不走 agent：识别到直接发 sosWordHeard，由 SOS 流程接管（ADR-0001）。
//
// 引擎是可替换的：
//   * 默认 NullEngine —— 没接语音后端时 state 一直是 "unavailable"，不会崩溃；
//   * 真引擎（sherpa-onnx 的 KWS + 流式 ASR）落地后，在 voice_engine.cpp 里注册即可，
//     本类不用改。这样 F1 可以先用 QML 假数据把界面接出来。
class VoiceVM : public QObject
{
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON

    // idle / listening（待机听唤醒词）/ thinking（已唤醒，正在听一句话）
    // / speaking（正在播报）/ off（用户关了语音）/ unavailable（没有语音后端）
    Q_PROPERTY(QString state READ state NOTIFY stateChanged)
    Q_PROPERTY(bool enabled READ enabled WRITE setEnabled NOTIFY enabledChanged)
    Q_PROPERTY(bool available READ available NOTIFY stateChanged)
    // 当前唤醒词（设置页展示用，真正的词表在引擎里）
    Q_PROPERTY(QString wakeWord READ wakeWord NOTIFY configChanged)
    // 最近一次识别到的文字，QML 可以用来做"没听清，请再说一遍"的提示
    Q_PROPERTY(QString lastUtterance READ lastUtterance NOTIFY utteranceChanged)
    // 多少秒没听到有效的话就回到待机（避免一直开着麦克风）
    Q_PROPERTY(int idleTimeoutSec READ idleTimeoutSec WRITE setIdleTimeoutSec NOTIFY configChanged)
    // 播报期间暂停监听：避免自己的声音被自己识别成用户说话（回声）
    Q_PROPERTY(bool pauseListeningWhileSpeaking READ pauseListeningWhileSpeaking
                   WRITE setPauseListeningWhileSpeaking NOTIFY configChanged)

public:
    // C++ 侧（DeviceVM 接线）与 QML 用的是同一个对象，写法同 AssistantVM。
    static VoiceVM *instance();
    static VoiceVM *create(QQmlEngine *qmlEngine, QJSEngine *jsEngine);

    ~VoiceVM() override;

    QString state() const;
    bool enabled() const;
    bool available() const;
    QString wakeWord() const;
    QString lastUtterance() const;
    int idleTimeoutSec() const;
    bool pauseListeningWhileSpeaking() const;

    void setEnabled(bool enabled);
    void setIdleTimeoutSec(int seconds);
    void setPauseListeningWhileSpeaking(bool pause);

    // 开始/停止待机监听。enabled=false 或引擎不可用时是空操作。
    Q_INVOKABLE void startListening();
    Q_INVOKABLE void stopListening();

    // **唯一出声入口**：清洗（去符号、控长度、数字口语化）→ 交给播报器。
    // tag 只用于日志/埋点（reminder / care / agent / sos）。
    Q_INVOKABLE void say(const QString &text, const QString &tag = QString());
    Q_INVOKABLE void cancelSpeech();

    // 播报风格清洗：纯函数，单测/工具可以直接用。
    //   - 去掉 markdown 记号、括号注释、连续空白
    //   - 句号逗号分号等符号读不出来，换成短停顿
    //   - 超长截断到 maxChars（S5：≤2 句、≤40 字）
    static QString cleanForSpeech(const QString &text, int maxChars = 40);

    // 引擎回调（不进 QML）：语音后端从这里把结果送上来
    void handleWakeWord(const QString &word);
    void handleUtterance(const QString &text);
    void handleSpeechStarted();
    void handleSpeechFinished();
    void handleEngineError(const QString &code, const QString &message);

signals:
    void stateChanged();
    void enabledChanged();
    void configChanged();
    void utteranceChanged();

    // 唤醒后识别出的一句话 → 由 QML/AG1 转给 AssistantVM.ask()
    void utteranceRecognized(const QString &text);
    // 听到呼救词 → 直接进 SOS，不经过 agent（ADR-0001）
    void sosWordHeard(const QString &word);
    // 请平台层真正出声（DeviceVM / Platform::speak）。已经清洗过，调用方不用再处理。
    void speechRequested(const QString &text, const QString &tag);
    // 请平台层立刻停止播报（老人说"别念了"、来了 SOS、页面被关）
    void speechCancelled();
    void failed(const QString &code, const QString &message);

private slots:
    void onIdleTimeout();

private:
    // 必须是私有的：构造函数公开时，Qt 会绕过 create() 直接 new 一个给 QML，
    // 结果设置页开关和 DeviceVM 的播报/呼救连线不在同一个对象上（喊醒了也没反应）。
    explicit VoiceVM(QObject *parent = nullptr);

    void setState(const QString &state);
    void restartIdleTimer();
    void syncEngineState();

    VoiceEngine *m_engine = nullptr;
    QTimer *m_idleTimer = nullptr;
    QString m_state;
    bool m_enabled = false;   // 默认关闭：常开麦克风要用户明确同意（审计 P1-4）
    QString m_lastUtterance;
    int m_idleTimeoutSec = 8;
    bool m_pauseWhileSpeaking = true;
    bool m_speaking = false;
};
