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
//   * Android 上是 KwsEngine（sherpa-onnx KWS，只在用户打开开关时后台加载）；
//   * 桌面 / 没有语音后端时是 NullEngine，state 一直是 "unavailable"，不会崩溃；
//   * 真引擎在 voice_engine.cpp 的工厂里注册，本类不用改。
class VoiceVM : public QObject
{
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON

    // idle / listening（待机听唤醒词）/ thinking（已唤醒）
    // / speaking（正在播报）/ off（用户关了语音）/ unavailable（没有语音后端）
    // / preparing（正在后台加载唤醒词模型）/ no_mic（没有麦克风权限或麦克风被占用）
    // / paused（临时让出麦克风：提醒页语音确认等）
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
    // 单测用：注入假引擎（审计 PR #18 B-11）。对象不挂到 QCoreApplication，由调用方 delete；
    // 假引擎没有 parent 时会被挂到本对象下一起释放。
    static VoiceVM *createForTest(VoiceEngine *engine);

    // 单测用：缩短开麦失败后的重试间隔
    void setMicRetryIntervalForTest(int ms);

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

    // 授权回来后重试开麦（DeviceVM::refreshPermissions 发现麦克风从无到有时调；审计 A-2）
    Q_INVOKABLE void retryListening();

    // 临时让出麦克风：提醒页"说话确认"、呼救页期间先暂停 KWS 采集，结束后 resume（审计 A-4）
    Q_INVOKABLE void pauseListening();
    Q_INVOKABLE void resumeListening();

    // 提醒页"说话确认"：不要求打开"叫一声就应"。听完发一次 confirmHeard（没听清是空串），
    // 期间暂停唤醒词。stopConfirmListening 取消，不发结果。只给 DeviceVM 用，麦克风权限由它先查。
    bool canRecognize() const;
    void prepareRecognizer();
    bool startConfirmListening();
    void stopConfirmListening();

    // **唯一出声入口**：清洗（去符号、控长度、数字口语化）→ 交给播报器。
    // tag：reminder / care / agent / sos……，结尾决定播完听不听：
    //   "-ask"  问句，播完一定听回答；
    //   "-chat" 聊天里的回话，唤醒后还在聊就接着听下一句，不在聊就不听（比如打字问的）；
    //   其他    播完只听唤醒词，正在聊的也到此为止。
    Q_INVOKABLE void say(const QString &text, const QString &tag = QString());
    Q_INVOKABLE void cancelSpeech();

    // 连续对话：唤醒后一直聊，不用每句都喊。没人说话、道别、来了提醒或呼救就结束。
    // 一次唤醒最多答这么多轮。只用来兜底：电视一直响时，不能把电视里的话没完没了发给大模型。
    // 正常聊天不该碰到它（5 轮真机上嫌少，12/24 放宽）。
    static constexpr int kMaxChatTurns = 30;
    void endChat();
    // 要响铃了：正在聊或正在听的一句当场停掉，回去听唤醒词。
    // 只 endChat() 不够，已经开着的麦克风会把铃声录成老人说的话。
    void interruptChat();

    // 播报风格清洗：纯函数，单测/工具可以直接用。
    //   - 去掉 markdown 记号、括号注释、连续空白
    //   - 8:30、1.5 换成念法（8点30分、1点5）
    //   - 标点只留句号、逗号、问号、叹号；句号要留着，系统 TTS 靠它收尾
    //   - 超长截断到 maxChars（S5：≤2 句、≤40 字），优先在整句处断
    static QString cleanForSpeech(const QString &text, int maxChars = 40);

    // 引擎回调（不进 QML）：语音后端从这里把结果送上来
    void handleWakeWord(const QString &word);
    void handleUtterance(const QString &text);
    // "听一句"起不来（模型加载失败、麦克风打不开……）：念出来，别没反应
    void handleUtteranceUnavailable(const QString &reason);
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
    void confirmHeard(const QString &text);
    // 应答或问句播完开始听，以及老人刚开口时各发一次。等回答的计时从这里算起。
    void utteranceListening();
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
    // 指定引擎（单测注入假引擎）；QML 不会用到这个重载。
    explicit VoiceVM(VoiceEngine *engine, QObject *parent = nullptr);

    void setState(const QString &state);
    void enterNoMic();
    void retryMic();
    void restartIdleTimer();
    void finishConfirm(const QString &text);
    void syncEngineState();
    void ensureListenService();
    void stopListenServiceIfOn();

    VoiceEngine *m_engine = nullptr;
    QTimer *m_idleTimer = nullptr;
    QTimer *m_micRetryTimer = nullptr;   // no_mic 期间定时重新开麦
    bool m_micRetrying = false;          // 正在自动重试：失败不重复弹提示、写日志
    QTimer *m_bgTimer = nullptr;   // 切后台 15 秒后停采集（审计 B-6）
    QString m_state;
    bool m_enabled = false;   // 默认关闭：常开麦克风要用户明确同意（审计 P1-4）
    QString m_lastUtterance;
    int m_idleTimeoutSec = 8;
    bool m_pauseWhileSpeaking = true;
    bool m_speaking = false;
    // 临时让出麦克风的来源计数：呼救页和提醒页语音确认可能同时暂停，
    // 用计数才不会一方 resume 就把另一方的暂停也解掉（审计 PR #18 第二轮 P2-2）。
    int m_pauseCount = 0;
    bool m_awaitingUtterance = false;   // 这句播完后要切到"听一句"
    bool m_chatting = false;            // 唤醒后正在连续对话
    int m_chatTurns = 0;                // 这次唤醒已经答了几轮
    bool m_listeningUtterance = false;  // 引擎正在"听一句"（超时/要停它时用）
    bool m_confirmListening = false;    // 引擎正在给提醒页"说话确认"听
    bool m_serviceOn = false;           // ListenService（前台服务）当前是否在跑
    bool m_inBackground = false;        // 已切到后台超过 15 秒：停采集，回前台恢复
};
